#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Writes the small purpose-made boards in this folder. Each one isolates a case where HyperDRC
must agree with KiCad; the kicad-compare CI job checks every board here with both (through
tools/bench.py) and checks KiCad's own answers against expect.json (check_kicad.py).

  python3 tests/kicad/make_boards.py      # rewrites the boards; commit the result

Coordinates are in mm. Item uuids are derived from the board name and a counter, so the files
are identical every time they are written.
"""
import json
import os
import sys
import uuid

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import schematic  # noqa: E402
from schematic import NO_CONNECT, quote  # noqa: E402

NAMESPACE = uuid.UUID("6f0c6d3e-1c39-4a3c-9a49-6d1f0c2a7e11")


class Board:
    def __init__(self, name, inner=0, rules=None, severities=None, classes=None, dru=None, default_class=None):
        self.name = name
        self.inner = inner
        self.nets = [""]
        self.items = []
        self.n = 0
        self.rules = {"min_clearance": 0.0, "min_copper_edge_clearance": 0.0, "min_hole_clearance": 0.0,
                      "min_hole_to_hole": 0.0, "min_through_hole_diameter": 0.0, "min_track_width": 0.0,
                      "min_via_annular_width": 0.0, "min_via_diameter": 0.0}
        self.rules.update(rules or {})
        self.severities = severities
        self.classes = classes or []
        self.dru = dru
        self.default_class = default_class or {}
        self.project_patterns = []
        self.net_settings = True      # False: a project file without net_settings
        self.symbols = None   # tools/schematic.py: a schematic beside the board
        self.text = None      # the whole board file, instead of the items
        self.paste = False     # list the paste layers (KiCad then reads the pads' paste layers)

    def uuid(self, fixed=None):
        if fixed:
            return fixed
        self.n += 1
        return str(uuid.uuid5(NAMESPACE, "%s/%d" % (self.name, self.n)))

    def net(self, name):
        if not name:
            return 0
        if name not in self.nets:
            self.nets.append(name)
        return self.nets.index(name)

    def copper(self):
        return ["F.Cu"] + ["In%d.Cu" % i for i in range(1, self.inner + 1)] + ["B.Cu"]

    def track(self, x0, y0, x1, y1, w, layer, net, uid=None):
        self.items.append('\t(segment (start %g %g) (end %g %g) (width %g) (layer "%s") (net %d) (uuid "%s"))' % (
            x0, y0, x1, y1, w, layer, self.net(net), self.uuid(uid)))
        return self

    def arc(self, s, m, e, w, layer, net, uid=None):
        self.items.append('\t(arc (start %g %g) (mid %g %g) (end %g %g) (width %g) (layer "%s") (net %d) (uuid "%s"))' % (
            s[0], s[1], m[0], m[1], e[0], e[1], w, layer, self.net(net), self.uuid(uid)))
        return self

    def via(self, x, y, size, drill, net, layers=("F.Cu", "B.Cu"), extra="", uid=None):
        self.items.append('\t(via%s (at %g %g) (size %g) (drill %g) (layers "%s" "%s") (net %d) (uuid "%s"))' % (
            extra, x, y, size, drill, layers[0], layers[1], self.net(net), self.uuid(uid)))
        return self

    def outline(self, x0, y0, x1, y1):
        self.items.append('\t(gr_rect (start %g %g) (end %g %g) (stroke (width 0.05) (type default)) (fill no) '
                          '(layer "Edge.Cuts") (uuid "%s"))' % (x0, y0, x1, y1, self.uuid()))
        return self

    def footprint(self, ref, x, y, angle, pads, back=False, extra="", uid=None):
        """A footprint at (x, y) turned by angle; pads are (number, kind, shape, (px, py),
        local angle, body) with body the rest of the pad's s-expression. Pad angles in the file
        are board-absolute, so the footprint's angle is added."""
        side = "B" if back else "F"
        out = ['\t(footprint "hyperdrc:%s" (layer "%s.Cu") (uuid "%s") (at %g %g %g)' % (ref, side, self.uuid(uid), x, y, angle),
               '\t\t(property "Reference" "%s" (at 0 -3 %g) (layer "%s.SilkS") (uuid "%s") (effects (font (size 1 1))))' % (
                   ref, angle, side, self.uuid())]
        if extra:
            out.append("\t\t" + extra)
        for number, kind, shape, (px, py), local, body in pads:
            out.append('\t\t(pad "%s" %s %s (at %g %g %g) %s (uuid "%s"))' % (
                number, kind, shape, px, py, (angle + local) % 360, body.replace("$S", side), self.uuid()))
        out.append("\t)")
        self.items.append("\n".join(out))
        return self

    def raw(self, text):
        self.items.append(text)
        return self

    def pcb(self):
        if self.text is not None:
            return self.text
        cu = self.copper()
        ids = [0] + [4 + 2 * (i - 1) for i in range(1, self.inner + 1)] + [2]
        layers = "\n".join('\t\t(%d "%s" signal)' % (i, n) for i, n in zip(ids, cu))
        layers += ('\n\t\t(5 "F.SilkS" user "F.Silkscreen")\n\t\t(7 "B.SilkS" user "B.Silkscreen")'
                   '\n\t\t(1 "F.Mask" user)\n\t\t(3 "B.Mask" user)\n\t\t(25 "Edge.Cuts" user)'
                   '\n\t\t(31 "F.CrtYd" user "F.Courtyard")\n\t\t(29 "B.CrtYd" user "B.Courtyard")'
                   '\n\t\t(35 "F.Fab" user)\n\t\t(33 "B.Fab" user)')
        if self.paste:
            layers += '\n\t\t(13 "F.Paste" user)\n\t\t(15 "B.Paste" user)'
        nets = "\n".join('\t(net %d "%s")' % (i, n) for i, n in enumerate(self.nets))
        return ('(kicad_pcb\n\t(version 20241229)\n\t(generator "hyperdrc-tests")\n\t(generator_version "9.0")\n'
                '\t(general\n\t\t(thickness 1.6)\n\t\t(legacy_teardrops no)\n\t)\n\t(paper "A4")\n'
                '\t(layers\n%s\n\t)\n\t(setup\n\t\t(pad_to_mask_clearance 0)\n\t)\n%s\n%s\n)\n') % (
                    layers, nets, "\n".join(self.items))

    def project(self):
        ds = {"rules": self.rules}
        if self.severities is not None:
            ds["rule_severities"] = self.severities
        default = {"name": "Default", "clearance": 0.2, "track_width": 0.2, "via_diameter": 0.6, "via_drill": 0.3,
                   "diff_pair_gap": 0.25, "diff_pair_width": 0.2, "priority": 2147483647}
        default.update(self.default_class)
        classes = [default] + self.classes
        ns = {"classes": classes, "meta": {"version": 4}}
        if self.project_patterns:
            ns["netclass_patterns"] = self.project_patterns
        project = {"board": {"design_settings": ds}, "meta": {"filename": self.name + ".kicad_pro", "version": 3}}
        if self.net_settings:
            project["net_settings"] = ns
        return project

    def write(self, folder=HERE):
        with open(os.path.join(folder, self.name + ".kicad_pcb"), "w", encoding="utf-8", newline="\n") as f:
            f.write(self.pcb())
        with open(os.path.join(folder, self.name + ".kicad_pro"), "w", encoding="utf-8", newline="\n") as f:
            json.dump(self.project(), f, indent=2)
            f.write("\n")
        dru = os.path.join(folder, self.name + ".kicad_dru")
        if self.dru:
            with open(dru, "w", encoding="utf-8", newline="\n") as f:
                f.write(self.dru)
        elif os.path.exists(dru):
            os.remove(dru)
        if self.symbols is not None:
            with open(os.path.join(folder, self.name + ".kicad_sch"), "w", encoding="utf-8", newline="\n") as f:
                f.write(schematic.schematic(self.name, self.symbols, self.uuid))


def kicad_limits():
    """Item 1 (One-Air-Max): KiCad reports at most 199 findings of a type, so 210 vias with too
    small a drill give 199 KiCad findings and 210 of ours. And a track 0.1 mm short of the
    clearance from the joint of two connected tracks: KiCad stops at its first finding per track
    and layer unless --all-track-errors, so only then does it report both pairs."""
    b = Board("kicad_limits", rules={"min_through_hole_diameter": 0.4})
    b.outline(-5, -5, 75, 75)
    for i in range(210):
        b.via(2 + 2.5 * (i % 28), 10 + 2.5 * (i // 28), 0.6, 0.3, "GND")
    # Uuids in this order make the VBAT track the one KiCad tests first, as on One-Air-Max.
    b.track(5, 0.3, 5, 4, 0.2, "F.Cu", "VBAT", uid="00000000-0000-4000-8000-000000000001")
    b.track(0, 0, 5, 0, 0.2, "F.Cu", "SYS", uid="00000000-0000-4000-8000-000000000002")
    b.track(5, 0, 10, 0, 0.2, "F.Cu", "SYS", uid="00000000-0000-4000-8000-000000000003")
    return b


def incomplete_arcs():
    """Reduced cases for item 26. Run separately until the chord checks are implemented."""
    edge = Board("polygon_arc", rules={"min_copper_edge_clearance": 0.2})
    edge.outline(0, 0, 100, 20)
    # Keep all six decimal places. Rounding to six significant digits moves the track.
    edge.raw('(gr_poly (pts (arc (start 80.019902 6.009745) (mid 83.087887 2.941761) (end 86.155871 6.009745))) '
             '(stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % edge.uuid())
    edge.raw('(segment (start 81.918927 2.851193) (end 82.013215 2.817880) (width 0.2) (layer "F.Cu") '
             '(net %d) (uuid "%s"))' % (edge.net("A"), edge.uuid()))
    large = Board("large_arc")
    large.outline(0, 0, 60, 20)
    large.arc((10, 10), (30, 10.1), (50, 10), 0.2, "F.Cu", "A")
    large.track(19.99, 9.66, 20.01, 9.66, 0.2, "F.Cu", "B")
    return edge, large


def outline_curve():
    """KiCad finds a track 0.1 mm from a Bezier curve on Edge.Cuts. HyperDRC does not read the
    curve, so it reports an incomplete check. The control points are on one line, so the curve is
    that line."""
    b = Board("outline_curve", rules={"min_copper_edge_clearance": 0.5})
    b.raw('\t(gr_curve (pts (xy 0 0) (xy 10 0) (xy 20 0) (xy 30 0)) (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "%s"))'
          % b.uuid())
    for x0, y0, x1, y1 in ((30, 0, 30, 20), (30, 20, 0, 20), (0, 20, 0, 0)):
        b.raw('\t(gr_line (start %g %g) (end %g %g) (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "%s"))'
              % (x0, y0, x1, y1, b.uuid()))
    b.track(10, 0.2, 20, 0.2, 0.2, "F.Cu", "A")
    return b


def large_circle():
    """An outline circle with a radius of about 1.076 m. KiCad measures its diameter from the end
    point, and the track crosses that diameter 424 mm from the centre."""
    b = Board("large_circle", rules={"min_copper_edge_clearance": 0.2})
    b.raw('(gr_circle (center 1065 1065) (end 1825.8469 1825.8469) (stroke (width 0.05) (type default)) (fill no) '
          '(layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    b.raw('(segment (start 1364.5 1365) (end 1365.5 1365) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
          % (b.net("A"), b.uuid()))
    return b


def full_circle_arc(kind):
    """A common start and end with a different midpoint represents a full circle."""
    b = Board("full_" + kind, rules={"min_copper_edge_clearance": 0.2})
    b.outline(0, 0, 100, 80)
    points = "(start 40 30) (mid 20 30) (end 40 30)"
    edge = '(stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "%s")'
    if kind == "polygon":
        b.raw("(gr_poly (pts (arc %s)) (fill none) %s)" % (points, edge % b.uuid()))
    elif kind == "graphic":
        b.raw("(gr_arc %s %s)" % (points, edge % b.uuid()))
    elif kind == "track":
        b.arc((40, 30), (20, 30), (40, 30), 0.2, "F.Cu", "A")
    elif kind == "pad":
        b.footprint("P1", 40, 30, 0, [("1", "smd", "custom", (0, 0), 0,
                    '(size 0.2 0.2) (layers "F.Cu" "F.Mask") (net %d "A") (options (clearance outline) (anchor circle))'
                    ' (primitives (gr_arc (start 0 0) (mid -20 0) (end 0 0) (width 0.2)))' % b.net("A"))])
    elif kind == "circle":
        b.raw("(gr_circle (center 30 30) (end 40 30) (fill no) %s)" % (edge % b.uuid()))
    else:
        raise ValueError(kind)
    return b.track(29.9, 20.15, 30.1, 20.15, 0.2, "F.Cu", "B")


def many_shorts():
    """Run in a temporary directory. The number of fallback clearances varies with KiCad's threads."""
    b = Board("many_shorts")
    b.outline(0, 0, 115, 52)
    for i in range(230):
        x, y = 3 + 4 * (i % 28), 3 + 4 * (i // 28)
        smd_pad(b, "A%d" % i, x, y, 1, 1, "A", shape="circle")
        smd_pad(b, "B%d" % i, x + 0.5, y, 1, 1, "B", shape="circle")
    return b


def via_over_via():
    """Item 2: two through vias of different nets overlapping, and two 0.1 mm short of the
    clearance, on a four-layer board. Does KiCad report one finding per pair or one per layer?"""
    b = Board("via_over_via", inner=2)
    b.outline(-5, -5, 25, 25)
    b.via(0, 0, 0.6, 0.3, "A").via(0.4, 0, 0.6, 0.3, "B")       # copper overlaps on every layer
    b.via(10, 0, 0.6, 0.3, "A").via(10.7, 0, 0.6, 0.3, "B")     # gap 0.1 on every layer
    b.via(10, 10, 0.6, 0.3, "A", ("F.Cu", "In1.Cu")).via(10.7, 10, 0.6, 0.3, "B", ("In1.Cu", "B.Cu"))  # one layer
    return b


def arc_touch():
    """Item 2: tracks_crossing is for two straight tracks only; an arc crossing or touching a
    straight track of another net is a short."""
    b = Board("arc_touch")
    b.outline(-5, -5, 25, 25)
    b.arc((0, 0), (2, 2), (4, 0), 0.2, "F.Cu", "A").track(2, -1, 2, 4, 0.2, "F.Cu", "B")      # crossing
    b.arc((10, 0), (12, 2), (14, 0), 0.2, "F.Cu", "A").track(14, 0, 18, 0, 0.2, "F.Cu", "B")  # end to end
    b.track(0, 10, 4, 10, 0.2, "F.Cu", "A").track(2, 10, 2, 14, 0.2, "F.Cu", "B")             # straight T
    return b


def colocated():
    """Item 2: holes at the same place. The project lists no severity for holes_co_located or
    hole_to_hole, so KiCad's defaults (warning) apply."""
    b = Board("colocated", rules={"min_hole_to_hole": 0.25}, severities={"clearance": "error"})
    b.outline(-5, -5, 25, 25)
    b.via(0, 0, 0.6, 0.3, "A").via(0, 0, 0.6, 0.3, "A")          # same net, same place
    b.via(10, 0, 0.6, 0.3, "A").via(10.0002, 0, 0.6, 0.3, "B")   # other nets, 0.2 um apart
    b.via(0, 10, 0.6, 0.3, "A").via(0.5, 10, 0.6, 0.3, "A")      # holes 0.2 mm apart: hole_to_hole
    return b


def custom_rules():
    """Item 9: custom rules whose conditions use nets, classes, item types and layers, applied to
    tracks and vias. One pair per rule, 10 mm apart."""
    dru = """(version 1)
# a class relaxed against itself
(rule hs_relax (condition "A.NetClass == 'HS' && B.NetClass == 'HS'") (constraint clearance (min 0.1mm)))
# tighter on inner layers only
(rule inner_tight (layer inner) (condition "A.NetName == 'SIG*'") (constraint clearance (min 0.4mm)))
# || binds tighter than && in KiCad: X && (Y || P2), never true; read the usual way it would be
(rule precedence (condition "A.NetName == 'X' && A.NetName == 'Y' || A.NetName == 'P2'") (constraint clearance (min 0.5mm)))
(rule widths (condition "A.NetName == 'GND'") (constraint track_width (min 0.2mm) (max 0.3mm)))
(rule vias (layer outer) (condition "A.Type == 'Via'") (constraint via_diameter (min 0.7mm)))
(rule holes (condition "A.Via_Type != 'Micro'") (constraint hole_size (max 0.25mm)))
(rule warn (severity warning) (condition "A.NetName == 'W1'") (constraint clearance (min 0.5mm)))
(rule dp (condition "AB.isCoupledDiffPair()") (constraint clearance (min 0.05mm)))
# a property tracks don't have is undefined: != is false too, so this never applies to them
(rule undefined (condition "A.Via_Type != 'Through'") (constraint clearance (min 1mm)))
# a rule HyperDRC can't apply yet must not stop the rest
(rule later (condition "A.fromTo('U1-1', 'U2-1')") (constraint clearance (min 3mm)))
"""
    b = Board("custom_rules", inner=2, dru=dru,
              classes=[{"name": "HS", "clearance": 0.3, "priority": 0}])
    b.project_patterns = [{"netclass": "HS", "pattern": "HS_*"}]
    b.outline(-5, -5, 115, 25)
    b.track(0, 0, 5, 0, 0.2, "F.Cu", "HS_A").track(0, 0.35, 5, 0.35, 0.2, "F.Cu", "HS_B")         # gap 0.15: ok
    b.track(10, 0, 15, 0, 0.2, "F.Cu", "HS_C").track(10, 0.35, 15, 0.35, 0.2, "F.Cu", "N1")       # gap 0.15 < 0.3
    b.track(20, 0, 25, 0, 0.2, "In1.Cu", "SIG1").track(20, 0.5, 25, 0.5, 0.2, "In1.Cu", "N2")    # gap 0.3 < 0.4
    b.track(20, 5, 25, 5, 0.2, "F.Cu", "SIG2").track(20, 5.5, 25, 5.5, 0.2, "F.Cu", "N3")        # gap 0.3: ok outer
    b.track(30, 0, 35, 0, 0.2, "F.Cu", "P2").track(30, 0.5, 35, 0.5, 0.2, "F.Cu", "N4")          # gap 0.3: ok
    b.track(40, 0, 45, 0, 0.4, "F.Cu", "GND").track(40, 5, 45, 5, 0.25, "F.Cu", "GND")           # 0.4 > max 0.3
    b.via(50, 0, 0.6, 0.3, "N5")                                                                   # dia < 0.7, drill > 0.25
    b.track(60, 0, 65, 0, 0.2, "F.Cu", "W1").track(60, 0.5, 65, 0.5, 0.2, "F.Cu", "W2")          # 0.3 < 0.5: warning
    b.track(70, 0, 75, 0, 0.2, "F.Cu", "USB_DP").track(70, 0.3, 75, 0.3, 0.2, "F.Cu", "USB_DN")  # 0.1: ok as a pair
    b.track(80, 0, 85, 0, 0.2, "F.Cu", "U1").track(80, 0.5, 85, 0.5, 0.2, "F.Cu", "U2")          # 0.3: ok
    return b


def pad_shapes():
    """Item 4: every pad shape KiCad has, in footprints turned by 0, 90, 180, 270 and 33 degrees,
    on the front and the back, with offsets, slots, padstacks and custom shapes. Nothing is
    near anything else, so KiCad finds nothing; tests/kicad/check_pads.py compares the pads
    HyperDRC reads with KiCad's own."""
    smd = '(size %s) (layers "$S.Cu" "$S.Mask")'
    pth = '(size %s) (drill %s) (layers "*.Cu" "*.Mask")'
    pads = [
        ("1", "smd", "circle", (0, 0), 0, smd % "1 1"),
        ("2", "thru_hole", "oval", (3, 0), 0, pth % ("1.6 0.9", "oval 1.0 0.5")),
        ("3", "smd", "rect", (6, 0), 15, smd % "1.2 0.7"),
        ("4", "smd", "trapezoid", (9, 0), 0, (smd % "1.2 0.8") + " (rect_delta 0.3 0)"),
        ("5", "smd", "trapezoid", (12, 0), 0, (smd % "1.2 0.8") + " (rect_delta 0 0.2)"),
        ("6", "smd", "roundrect", (0, 3), 0, (smd % "1.4 0.8") + " (roundrect_rratio 0.25)"),
        ("7", "smd", "roundrect", (3, 3), 0, (smd % "1.4 1.0") +
         " (roundrect_rratio 0.2) (chamfer_ratio 0.2) (chamfer top_left bottom_right)"),
        ("8", "smd", "rect", (6, 3), 0, (smd % "1.2 1.0") +
         " (chamfer_ratio 0.25) (chamfer top_left top_right bottom_left bottom_right)"),
        ("9", "thru_hole", "circle", (9, 3), 0, pth % ("1.7 1.7", "0.8 (offset 0.3 0.1)")),
        ("10", "np_thru_hole", "circle", (12, 3), 0, pth % ("1.2 1.2", "1.2")),
        ("11", "smd", "custom", (0, 6.5), 0, (smd % "0.6 0.6") +
         ' (options (clearance outline) (anchor rect)) (primitives'
         ' (gr_poly (pts (xy 0 -0.8) (xy 0.9 -0.3) (xy 0.5 0.6) (xy -0.4 0.4)) (width 0) (fill yes))'
         ' (gr_line (start -0.9 0) (end -0.9 0.9) (width 0.2))'
         ' (gr_arc (start 0.6 0.8) (mid 1.0 1.1) (end 1.3 0.7) (width 0.15))'
         ' (gr_circle (center -0.6 -0.7) (end -0.3 -0.7) (width 0) (fill yes))'
         ' (gr_circle (center 1.1 -0.9) (end 1.3 -0.9) (width 0.1) (fill no))'
         ' (gr_rect (start -1.4 0.9) (end -1.0 1.3) (width 0.1) (fill no)))'),
        ("12", "smd", "custom", (4, 6.5), 0, (smd % "0.7 0.7") +
         ' (options (clearance convexhull) (anchor circle)) (primitives'
         ' (gr_poly (pts (xy 0.2 -0.3) (xy 1.2 -0.3) (xy 1.2 0.3) (xy 0.2 0.3)) (width 0.1))'
         ' (gr_rect (start -1.2 -0.3) (end -0.6 0.3) (width 0.05) (fill yes)))'),
        ("13", "thru_hole", "circle", (8, 6.5), 0, (pth % ("1.4 1.4", "0.7")) +
         ' (padstack (mode front_inner_back) (layer "Inner" (shape circle) (size 0.9 0.9))'
         ' (layer "B.Cu" (shape rect) (size 1.6 1.2)))'),
        ("14", "thru_hole", "circle", (12, 6.5), 0, (pth % ("1.4 1.4", "0.7")) +
         ' (padstack (mode custom) (layer "In1.Cu" (shape oval) (size 1.5 0.9))'
         ' (layer "In2.Cu" (shape roundrect) (size 1.2 1.2) (roundrect_rratio 0.3)))'),
        ("15", "smd", "oval", (0, 9.5), 0, smd % "0.6 1.5"),
        ("16", "smd", "roundrect", (3, 9.5), 0, (smd % "0.5 0.5") + " (roundrect_rratio 0.5)"),
    ]
    b = Board("pad_shapes", inner=2)
    b.outline(-10, -10, 190, 50)
    for i, angle in enumerate((0, 90, 180, 270, 33)):
        b.footprint("F%d" % (i + 1), 5 + 36 * i, 5, angle, pads)
        b.footprint("B%d" % (i + 1), 5 + 36 * i, 32, angle, pads, back=True)
    return b


def padstacks():
    """Item 58: one pad for each message of KiCad's pad checks (padstack, padstack_invalid and
    through_hole_pad_without_hole) that a file can give, some pads near a limit with no finding,
    padstacks with the fault on some of their layers, and net ties whose drawn copper joins
    pads (shorting_items). Every pad is alone in its footprint, and nothing is near it."""
    b = Board("padstacks", inner=2)
    b.paste = True
    b.outline(0, 0, 100, 80)
    front, both = '(layers "F.Cu" "F.Mask" "F.Paste")', '(layers "*.Cu" "*.Mask")'
    prop = "(property pad_prop_%s)"
    custom = '(options (clearance outline) (anchor circle)) (primitives %s)'
    rect = "(gr_rect (start %s) (end %s) (width 0) (fill yes))"

    def smd(shape="rect", body="", layers=front, size="1 1", kind="smd"):
        return "1", kind, shape, "(size %s) %s %s" % (size, layers, body)

    def hole(kind, shape, drill, body="", layers=both):
        return "1" if kind == "thru_hole" else "", kind, shape, "(size 1 1) %s %s %s" % (drill, layers, body)

    def pth(*a, **k):
        return hole("thru_hole", *a, **k)

    def npth(*a, **k):
        return hole("np_thru_hole", *a, **k)

    def on(*names):
        return smd(layers="(layers %s)" % " ".join('"%s"' % n for n in names))
    own_layers = '(stackup (layer "F.Cu") (layer "In1.Cu") (layer "In2.Cu") (layer "B.Cu"))'
    small = " ".join('(layer "%s" (shape circle) (size 0.8 0.8))' % n for n in ("In1.Cu", "B.Cu"))
    cases = [
        ("nodrill", pth("circle", "")), ("drill0", pth("circle", "(drill 0)")), ("npth0", npth("circle", "(drill 0)")),
        ("npthnodrill", npth("rect", "")), ("slot0", pth("oval", "(drill oval 0.5 0)")),
        ("drill4nm", pth("circle", "(drill 0.000004)")), ("drill5nm", pth("circle", "(drill 0.000005)")),
        ("allhole", pth("circle", "(drill 1)")), ("ring", pth("circle", "(drill 0.9)")),
        ("corners", pth("rect", "(drill 1)")), ("slotover", pth("rect", "(drill oval 2 1.2)")),
        ("holeoutside", npth("rect", "(drill 0.5 (offset 2 0))")), ("holeonedge", npth("rect", "(drill 0.5 (offset 0.5 0))")),
        ("clearance", smd(body="(clearance -0.1)")), ("mask", smd(body="(solder_mask_margin -1.1)")),
        ("maskequal", smd(body="(solder_mask_margin -1)")), ("paste", smd(body="(solder_paste_margin -1)")),
        ("pasteboth", smd(body="(solder_paste_margin -0.5) (solder_paste_margin_ratio -0.5)")),
        ("pasteless", smd(body="(solder_paste_margin -0.999999)")),
        ("chamferlow", smd("roundrect", "(chamfer_ratio -0.1) (chamfer top_left)")),
        ("chamferhigh", smd("roundrect", "(chamfer_ratio 50.1) (chamfer top_left)", size="0.02 0.02")),
        ("delta", smd("trapezoid", "(rect_delta 1.000001 0)")), ("deltaequal", smd("trapezoid", "(rect_delta 0 1)")),
        ("islands", smd("custom", custom % (rect % ("1 0", "2 1")), size="0.4 0.4")),
        ("corner", smd("custom", custom % (rect % ("0 0", "1 1") + rect % ("1 1", "2 2")), size="0.4 0.4")),
        ("side", smd("custom", custom % (rect % ("0 0", "1 1") + rect % ("1 0", "2 1")), size="0.4 0.4")),
        # KiCad moves the arc's middle point and draws the short part of this circle.
        ("arcother", smd("custom", custom % "(gr_arc (start 1.2 -1.33124) (mid 1.08879 0.5) (end 1 -0.69332) (width 0.1))",
                         size="0.4 0.4")),
        # The loop that turns the other way goes away when KiCad grows the polygon by its line.
        ("crossed", smd("custom", custom % ("(gr_poly (pts (xy 0 -1) (xy 2 1) (xy 2 -0.6) (xy 0 0.6)) (width 0.1) (fill yes))"),
                        size="0.4 0.4")),
        ("maskparts", smd("custom", (custom % "(gr_line (start 0 0) (end 1 0) (width 0.2))") + " (solder_mask_margin -0.3)",
                          size="0.4 0.4")),
        ("fiducial", npth("rect", "(drill 0.5)", prop % "fiducial_glob")), ("local", npth("rect", "(drill 0.5)", prop % "fiducial_loc")),
        ("testpoint", npth("rect", "(drill 0.5)", prop % "testpoint")), ("heatsink", npth("rect", "(drill 0.5)", prop % "heatsink")),
        ("castellated", smd(body=prop % "castellated")), ("mechanical", smd(body=prop % "mechanical")),
        ("bga", pth("rect", "(drill 0.5)", prop % "bga")), ("pressfit", pth("rect", "(drill oval 0.6 0.4)", prop % "pressfit")),
        ("connector", smd(kind="connect")), ("bothsides", on("F.Cu", "B.Cu")), ("maskside", on("F.Cu", "B.Mask")),
        ("pasteside", on("F.Cu", "B.Paste")), ("inner", on("In1.Cu")), ("pasteonly", on("F.Paste")),
        ("innerhole", pth("circle", "(drill 0.5)", layers='(layers "In1.Cu")')),
        ("ownlayers", pth("circle", "(drill 0.5)", layers='(layers "In1.Cu")'), own_layers),
        ("three", smd(body="(clearance -0.1) (padstack (mode front_inner_back))")),
        ("size0", smd(body='(padstack (mode custom) (layer "B.Cu" (shape rect)))')),
        ("twolayers", pth("circle", "(drill 0.9)", "(padstack (mode custom) %s)" % small)),
    ]
    place = iter([(5 + 7 * i, 5 + 7 * j) for j in range(11) for i in range(13)])
    for ref, (number, kind, shape, body), *extra in cases:
        x, y = next(place)
        b.footprint(ref, x, y, 0, [(number, kind, shape, (0, 0), 0, body)], extra=extra[0] if extra else "")

    def line(layer="F.Cu", x0=0, x1=2, w=0.2):
        return ('(fp_line (start %g 0.05) (end %g 0) (stroke (width %g) (type solid)) (layer "%s") (uuid "%s"))'
                % (x0, x1, w, layer, b.uuid()))

    def tie(ref, extra, numbers=("1", "2"), angle=0):
        x, y = next(place)
        b.footprint(ref, x, y, angle, [(n, "smd", "rect", (1.9 * i, 0.1 * i), 0, '(size 1 1) (layers "F.Cu" "F.Mask")')
                                       for i, n in enumerate(numbers)], extra=extra)
    together, apart = '(net_tie_pad_groups "1,2") ', '(net_tie_pad_groups "1" "2") '
    tie("tieok", together + line())
    tie("tie", apart + line())
    tie("tienogroup", together + line(), ("1", "3"))
    tie("tieinner", apart + line("In1.Cu") + line("In2.Cu"))
    tie("tietwice", apart + line() + line("B.Cu"))
    tie("tieshort", apart + line(x1=0.9))
    tie("tieturned", apart + '(fp_poly (pts (xy 0 -0.2) (xy 2 -0.3) (xy 2.1 0.2) (xy 0.1 0.3)) (stroke (width 0) (type solid))'
        ' (fill yes) (layer "F.Cu") (uuid "%s"))' % b.uuid(), angle=33)
    # An unplated pad has its shape on each layer, also where it has no copper.
    x, y = next(place)
    b.footprint("tieunplated", x, y, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask")'),
                                         ("", "np_thru_hole", "circle", (2, 0), 0, '(size 1 1) (drill 0.4) (layers "*.Mask")')],
                extra=together + line(x1=1.5))
    return b


def footprint_faults():
    """KiCad 10.0.9 checks the type and each distinct unknown pad number on the footprint."""
    b = Board("footprint_faults", severities={"footprint_type_mismatch": "warning"})
    b.outline(0, 0, 90, 40)
    b.paste = True
    smd = ("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "$S.Cu" "$S.Mask")')
    pth = ("2", "thru_hole", "circle", (3, 0), 0, '(size 1 1) (drill 0.5) (layers "*.Cu" "*.Mask")')
    hole = ("3", "np_thru_hole", "circle", (6, 0), 0, '(size 1 1) (drill 1) (layers "*.Cu" "*.Mask")')
    aperture = ("4", "smd", "rect", (9, 0), 0, '(size 1 1) (layers "$S.Paste")')
    connector = ("5", "connect", "rect", (12, 0), 0, smd[-1])
    b.footprint("MIX", 5, 8, 0, [smd, pth], extra='(attr smd board_only exclude_from_bom)')
    b.footprint("OK", 25, 8, 0, [pth, smd], extra='(attr through_hole)')
    b.footprint("BACK", 45, 8, 90, [smd], back=True, extra='(attr through_hole dnp)')
    b.footprint("BOTH", 65, 8, 0, [smd], extra='(attr smd through_hole)')
    b.footprint("NONE", 5, 18, 0, [smd, pth], extra='(attr board_only)')
    b.footprint("SKIP", 25, 18, 0, [hole, aperture, connector], extra='(attr through_hole) (net_tie_pad_groups "3,4,5")')
    b.footprint("MECH", 45, 18, 0, [smd, pth[:-1] + (pth[-1] + " (property pad_prop_mechanical)",)], extra='(attr smd)')
    b.footprint("EMPTY", 65, 18, 0, [], extra='(attr smd) (net_tie_pad_groups "A")')
    b.footprint("TIE", 5, 28, 0, [smd, pth], back=True,
                extra='(attr smd) (net_tie_pad_groups " 1, 2, X, ,X " "1, Y, X")')
    b.footprint("DEFAULT", 45, 28, 0, [("1", "smd", "rect", (0, 0), 0, "(size 1 1)")],
                extra='(attr through_hole) (net_tie_pad_groups "1")')
    b.footprint("ESC", 25, 28, 0, [("A,B",) + smd[1:]], extra=r'(net_tie_pad_groups "A\\,B" "A\\,B")')
    return b


def pad_rules():
    """Item 5: pads against tracks, vias, pads and the outline, and KiCad's pad exemptions: pads
    without a net, one logical pad on two nets, net ties, clearance overrides, free pads,
    connector and castellated pads at the edge, a non-plated slot as outline, and vias and pads
    without their pad on unconnected layers. Free pads take a net only from copper overlapping
    them: a second track of that net touching (gap 0) or 0.6 nm off is a short. One case per
    footprint, 10 mm apart."""
    b = Board("pad_rules", inner=2, rules={"min_copper_edge_clearance": 0.5, "min_hole_clearance": 0.25})
    b.outline(-5, -5, 125, 45)
    def pad(num, kind, shape, at, body, net=""):
        if net:
            body += ' (net %d "%s")' % (b.net(net), net)
        return (num, kind, shape, at, 0, body)
    smd = '(size 1 1) (layers "F.Cu" "F.Mask")'
    pth = '(size 1.6 1.6) (drill 0.8) (layers "*.Cu" "*.Mask")'
    # pads of other nets 0.1 apart, no-net pads 0.1 apart, overlapping other nets, overlap with no net
    b.footprint("P1", 0, 0, 0, [pad("1", "smd", "rect", (0, 0), smd, "A"), pad("2", "smd", "rect", (1.1, 0), smd, "B")])
    b.footprint("P2", 10, 0, 0, [pad("1", "smd", "rect", (0, 0), smd), pad("2", "smd", "rect", (1.1, 0), smd)])
    b.footprint("P3", 20, 0, 0, [pad("1", "smd", "rect", (0, 0), smd, "A"), pad("2", "smd", "rect", (0.5, 0), smd, "B")])
    b.footprint("P4", 30, 0, 0, [pad("1", "smd", "rect", (0, 0), smd, "A"), pad("2", "smd", "rect", (0.5, 0), smd)])
    # one logical pad on two nets; on unconnected nets; net ties (one group, two groups)
    b.footprint("P5", 40, 0, 0, [pad("5", "smd", "rect", (0, 0), smd, "A"), pad("5", "smd", "rect", (1.15, 0), smd, "B")])
    b.footprint("P6", 50, 0, 0, [pad("5", "smd", "rect", (0, 0), smd, "unconnected-(P6-Pad5)"),
                                 pad("5", "smd", "rect", (1.15, 0), smd, "unconnected-(P6-Pad5b)")])
    b.footprint("P7", 60, 0, 0, [pad("1", "smd", "rect", (0, 0), smd, "A"), pad("2", "smd", "rect", (0.8, 0), smd, "B")],
                extra='(net_tie_pad_groups "1,2")')
    b.footprint("P8", 70, 0, 0, [pad("1", "smd", "rect", (0, 0), smd, "A"), pad("2", "smd", "rect", (0.8, 0), smd, "B")],
                extra='(net_tie_pad_groups "1" "2")')
    b.track(59, 0, 60.35, 0, 0.2, "F.Cu", "A")  # into the tie's other pad, inside its own
    # clearance overrides: pad 0.5, footprint 0.4, tiny (floored by the board minimum 0)
    b.footprint("P9", 80, 0, 0, [pad("1", "smd", "rect", (0, 0), smd + " (clearance 0.5)", "A")])
    b.track(78, 0.9, 82, 0.9, 0.2, "F.Cu", "B")
    b.footprint("P10", 90, 0, 0, [pad("1", "smd", "rect", (0, 0), smd, "A")], extra="(clearance 0.4)")
    b.track(88, 0.9, 92, 0.9, 0.2, "F.Cu", "B")
    # tracks against pads: near, over (short), no net against no net
    b.footprint("P11", 100, 0, 0, [pad("1", "smd", "rect", (0, 0), smd, "A"), pad("2", "smd", "rect", (5, 0), smd)])
    b.track(98, 0.65, 102, 0.65, 0.2, "F.Cu", "B")
    b.track(104.8, -2, 104.8, 2, 0.2, "F.Cu", "")
    b.footprint("P12", 110, 0, 0, [pad("1", "smd", "rect", (0, 0), smd, "A")])
    b.track(108, 0, 112, 0, 0.2, "F.Cu", "B")
    # a free pad and the track touching it; a plated pad's hole near a track
    b.footprint("P13", 0, 15, 0, [pad("1", "thru_hole", "circle", (0, 0), pth + ' (pintype "free")', "unconnected-(P13-Pad1)")])
    b.track(0, 15, 3, 15, 0.2, "F.Cu", "A")
    b.footprint("P14", 10, 15, 0, [pad("1", "thru_hole", "circle", (0, 0), pth + " (remove_unused_layers yes)", "A")])
    b.track(8, 15.6, 12, 15.6, 0.2, "In1.Cu", "B")  # 0.1 from its bare hole on In1.Cu, over its pad elsewhere
    b.via(20, 15, 0.8, 0.4, "A", extra="")
    b.raw('\t(via (at 30 15) (size 0.8) (drill 0.4) (layers "F.Cu" "B.Cu") (remove_unused_layers yes) (net %d) (uuid "%s"))' % (
        b.net("A"), b.uuid()))
    b.track(30, 15, 33, 15, 0.2, "F.Cu", "A")
    b.track(18, 15.4, 22, 15.4, 0.2, "In1.Cu", "B")  # over the kept via pad: a short
    b.track(28, 15.4, 32, 15.4, 0.2, "In1.Cu", "B")  # 0.1 from the bare hole: clearance
    # free pads that take net A from a track overlapping them, and a second track of A that only
    # touches (a gap of 0 on P15) or is 0.6 nm off (P16, a diagonal end): not connected, a short
    for ref, x, dx in (("P15", 80, 0.54), ("P16", 90, 0.540001)):
        b.footprint(ref, x, 30, 0, [pad("1", "thru_hole", "circle", (0, 0), pth + ' (pintype "free")', "unconnected-(%s-Pad1)" % ref)])
        b.track(x, 30, x + 3, 30, 0.2, "F.Cu", "A")
        # written out in full: track() writes %g, six digits, which would round 90.540001
        b.raw('\t(segment (start %.6f 30.72) (end %.6f 31.52) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))' % (
            x + dx, x + dx + 0.6, b.net("A"), b.uuid()))
    # pads at the edge: plain, connector, castellated; a slot as outline
    b.footprint("E1", 40, -4.7, 0, [pad("1", "smd", "rect", (0, 0), smd, "A")])
    b.footprint("E2", 50, -4.7, 0, [pad("1", "connect", "rect", (0, 0), '(size 1 1) (layers "F.Cu" "F.Mask")', "A")])
    b.footprint("E3", 60, -4.7, 0, [pad("1", "smd", "rect", (0, 0), smd + " (property pad_prop_castellated)", "A")])
    b.footprint("E4", 70, 15, 0, [pad("", "np_thru_hole", "oval", (0, 0), '(size 1 2) (drill oval 1 2) (layers "*.Cu" "*.Mask")')])
    b.track(70.9, 12, 70.9, 18, 0.2, "F.Cu", "A")
    return b


def pad_holes():
    """Item 6: pad holes and slots. Hole to hole between pads and vias (slots don't count, nor
    two microvias), pads drilled at one place, pad hole sizes against the min and max (the
    narrow side of a slot against the min, the long side against the max), and annular rings:
    simple shapes by KiCad's formula, an offset pad and a custom pad measured, and two pads
    with one number sharing a hole."""
    b = Board("pad_holes", inner=2, rules={"min_hole_to_hole": 0.5, "min_through_hole_diameter": 0.3,
                                           "min_via_annular_width": 0.15},
              severities={"holes_co_located": "error", "hole_to_hole": "error"},
              dru="""(version 1)
(rule big_holes (condition "A.Type == 'Pad'") (constraint hole_size (max 2.5mm)))
""")
    b.outline(-5, -5, 95, 25)
    def pad(num, kind, shape, at, body, net="", angle=0):
        if net:
            body += ' (net %d "%s")' % (b.net(net), net)
        return (num, kind, shape, at, angle, body)
    pth = '(size %s) (drill %s) (layers "*.Cu" "*.Mask")'
    # two pads 0.3 apart (hole to hole), a pad and a via 0.3 apart, two slots 0.3 apart (not tested)
    b.footprint("H1", 0, 0, 0, [pad("1", "thru_hole", "circle", (0, 0), pth % ("1.2 1.2", "0.8"), "A"),
                                pad("2", "thru_hole", "circle", (1.1, 0), pth % ("1.2 1.2", "0.8"), "B")])
    b.footprint("H2", 10, 0, 0, [pad("1", "thru_hole", "circle", (0, 0), pth % ("1.2 1.2", "0.8"), "A")])
    b.via(10.85, 0, 0.6, 0.3, "A")
    b.footprint("H3", 20, 0, 0, [pad("1", "thru_hole", "oval", (0, 0), pth % ("1.2 2", "oval 0.8 1.6"), "A"),
                                 pad("2", "thru_hole", "oval", (1.1, 0), pth % ("1.2 2", "oval 0.8 1.6"), "B")])
    # two microvias close (not tested against each other)
    b.via(30, 0, 0.3, 0.1, "A", ("F.Cu", "In1.Cu"), extra=" micro")
    b.via(30.3, 0, 0.3, 0.1, "B", ("F.Cu", "In1.Cu"), extra=" micro")
    # one footprint with two pads numbered 1 drilled at one place
    b.footprint("H4", 40, 0, 0, [pad("1", "thru_hole", "circle", (0, 0), pth % ("1.6 1.6", "1.0"), "A"),
                                 pad("1", "thru_hole", "rect", (0, 0), pth % ("1.2 1.2", "1.0"), "A")])
    # hole sizes: too small, a slot narrow side too small, too large (custom rule max)
    b.footprint("S1", 50, 0, 0, [pad("1", "thru_hole", "circle", (0, 0), pth % ("0.8 0.8", "0.25"), "A"),
                                 pad("2", "thru_hole", "oval", (3, 0), pth % ("1 2", "oval 0.25 1.5"), "A"),
                                 pad("3", "np_thru_hole", "circle", (6, 0), pth % ("3 3", "3"))])
    # annular rings: narrow round, narrow rect side, a turned oval, offset copper, custom copper
    b.footprint("A1", 0, 15, 0, [pad("1", "thru_hole", "circle", (0, 0), pth % ("1.0 1.0", "0.8"), "A"),
                                 pad("2", "thru_hole", "rect", (3, 0), pth % ("1.6 1.0", "0.8"), "A"),
                                 pad("3", "thru_hole", "oval", (6, 0), pth % ("2 1.1", "0.8"), "A", angle=30),
                                 pad("4", "thru_hole", "circle", (9, 0), pth % ("1.6 1.6", "0.8 (offset 0.3 0)"), "A"),
                                 pad("5", "thru_hole", "custom", (12, 0), pth % ("1.0 1.0", "0.6") +
                                     ' (options (clearance outline) (anchor circle)) (primitives'
                                     ' (gr_poly (pts (xy 0 -0.4) (xy 1.2 -0.4) (xy 1.2 0.4) (xy 0 0.4)) (width 0) (fill yes)))', "A")])
    return b


UVIA_CLASSES = [{"name": "ULARGE", "priority": 0, "microvia_diameter": 0.35, "microvia_drill": 0.15},
                {"name": "USMALL", "priority": 1, "microvia_diameter": 0.15, "microvia_drill": 0.05},
                {"name": "PLAIN", "priority": 2, "clearance": 0.2}]
UVIA_PATTERNS = [{"netclass": "ULARGE", "pattern": "UL*"}, {"netclass": "USMALL", "pattern": "U*S*"},
                 {"netclass": "PLAIN", "pattern": "PL*"}]


def via_types():
    """Item 2 (plan): micro, blind and buried vias, which KiCad checks against their own
    minimums. KiCad 10.0.8 applies min_microvia_diameter and min_microvia_drill to microvias
    (an implicit rule "A.Via_Type == 'Micro'") and the through-via minimums to blind and buried
    vias; the old "allow microvias / blind and buried vias" settings are read and ignored.
    Item 62: a net class's microvia diameter replaces the board's minimum for the microvias of
    that class, a smaller one too. Its microvia drill is only a preferred size, so the board's
    drill minimum stays. A class without the value, and a via without a class or a net, get
    Default's; of two classes the one with the higher priority decides. Hole to hole: two vias are
    tested only when they share a copper layer (blind and buried holes are drilled before
    lamination), and two microvias never. Every pair is on one net, so only holes are tested."""
    b = Board("via_types", inner=4,
              rules={"min_via_diameter": 0.5, "min_through_hole_diameter": 0.3, "min_microvia_diameter": 0.2,
                     "min_microvia_drill": 0.1, "min_via_annular_width": 0.1, "min_hole_to_hole": 0.25},
              default_class={"microvia_diameter": 0.25, "microvia_drill": 0.1}, classes=UVIA_CLASSES)
    b.project_patterns = UVIA_PATTERNS
    b.outline(-5, -5, 55, 25)
    micro = ("F.Cu", "In1.Cu")
    # Sizes, one via each.
    b.via(0, 0, 0.15, 0.1, "M1", micro, extra=" micro")      # diameter < 0.25; ring 0.025 < 0.1
    b.via(5, 0, 0.3, 0.08, "M2", micro, extra=" micro")      # drill < 0.1: microvia_drill_out_of_range
    b.via(10, 0, 0.3, 0.1, "M3", micro, extra=" micro")      # fine as a microvia (too small for a through via)
    b.via(15, 0, 0.45, 0.25, "B1", ("F.Cu", "In2.Cu"), extra=" blind")    # diameter < 0.5, drill < 0.3
    b.via(20, 0, 0.6, 0.3, "B2", ("In4.Cu", "B.Cu"), extra=" blind")      # fine
    b.via(25, 0, 0.6, 0.3, "U1", ("In1.Cu", "In4.Cu"), extra=" buried")   # fine
    b.via(30, 0, 0.6, 0.45, "U2", ("In1.Cu", "In3.Cu"), extra=" buried")  # ring 0.075 < 0.1
    # Hole to hole, holes 0.2 apart (< 0.25) unless said otherwise.
    b.via(0, 10, 0.6, 0.3, "H1", ("F.Cu", "In1.Cu"), extra=" blind")      # no shared layer: not tested
    b.via(0.5, 10, 0.6, 0.3, "H1", ("In2.Cu", "B.Cu"), extra=" blind")
    b.via(5, 10, 0.6, 0.3, "H2", ("F.Cu", "In2.Cu"), extra=" blind")      # In1 and In2 shared: tested
    b.via(5.5, 10, 0.6, 0.3, "H2", ("In1.Cu", "B.Cu"), extra=" blind")
    b.via(10, 10, 0.3, 0.1, "H3", micro, extra=" micro")                  # two microvias: never
    b.via(10.3, 10, 0.3, 0.1, "H3", micro, extra=" micro")
    b.via(15, 10, 0.3, 0.1, "H4", micro, extra=" micro")                  # microvia and through via: tested
    b.via(15.4, 10, 0.6, 0.3, "H4")
    b.via(20, 10, 0.3, 0.1, "H5", micro, extra=" micro")                  # microvia, buried below it: not tested
    b.via(20.4, 10, 0.6, 0.3, "H5", ("In2.Cu", "In4.Cu"), extra=" buried")
    b.via(25, 10, 0.6, 0.3, "H6", ("In1.Cu", "In3.Cu"), extra=" buried")  # buried and blind sharing In1: tested
    b.via(25.5, 10, 0.6, 0.3, "H6", ("F.Cu", "In1.Cu"), extra=" blind")
    # A pad's hole against a microvia: tested (pads are drilled after lamination).
    b.footprint("J1", 35, 10, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                                   '(size 1.2 1.2) (drill 0.8) (layers "*.Cu" "*.Mask") (net %d "H7")' % b.net("H7"))])
    b.via(35.7, 10, 0.3, 0.1, "H7", micro, extra=" micro")                 # holes 0.25 apart: fine
    b.via(34.35, 10, 0.3, 0.1, "H7", micro, extra=" micro")                # holes 0.2 apart: hole_to_hole
    # Microvias of net classes. The rings under 0.1 are annular_width findings as well.
    b.via(0, 20, 0.3, 0.1, "UL1", micro, extra=" micro")      # over the board's 0.2, under the class's 0.35
    b.via(5, 20, 0.35, 0.12, "UL2", micro, extra=" micro")    # fine: the class's drill, 0.15, is no minimum
    b.via(10, 20, 0.17, 0.1, "US1", micro, extra=" micro")    # under the board's 0.2, over the class's 0.15: no diameter finding
    b.via(15, 20, 0.14, 0.1, "US2", micro, extra=" micro")    # under the class's 0.15
    b.via(20, 20, 0.32, 0.08, "US3", micro, extra=" micro")   # the class's drill, 0.05, doesn't relax the board's 0.1
    b.via(25, 20, 0.3, 0.1, "ULS1", micro, extra=" micro")    # in both classes: ULARGE has the higher priority
    b.via(30, 20, 0.22, 0.1, "PL1", micro, extra=" micro")    # a class without the value: Default's 0.25
    b.via(35, 20, 0.22, 0.1, "D1", micro, extra=" micro")     # no class: Default's
    b.via(40, 20, 0.22, 0.1, "", micro, extra=" micro")       # no net: Default's
    return b


def uvia_default_unset():
    """Item 62: the Default class has no microvia diameter. A via without a class then keeps the
    board's minimum. A class without the value has no minimum at all: KiCad copies Default's
    missing value into the net's class as -1 (NET_SETTINGS::addMissingDefaults). A net assigned
    to Default by a pattern has a class in this sense."""
    b = Board("uvia_default_unset", inner=2, rules={"min_microvia_diameter": 0.2, "min_microvia_drill": 0.1},
              classes=UVIA_CLASSES)
    b.project_patterns = UVIA_PATTERNS + [{"netclass": "Default", "pattern": "DEF*"}]
    b.outline(-5, -5, 25, 5)
    # PL1 and DEF1 are not reported.
    for i, (net, size) in enumerate([("D1", 0.18), ("PL1", 0.18), ("UL1", 0.3), ("", 0.18), ("DEF1", 0.18)]):
        b.via(5 * i, 0, size, 0.1, net, ("F.Cu", "In1.Cu"), extra=" micro")
    return b


def uvia_no_classes():
    """Item 62: a project without net_settings. KiCad's own Default class is then used, with a
    microvia diameter of 0.3 mm, whatever the board's minimum is."""
    b = Board("uvia_no_classes", inner=2, rules={"min_microvia_diameter": 0.2, "min_microvia_drill": 0.1})
    b.net_settings = False
    b.outline(-5, -5, 25, 5)
    for i, (net, size) in enumerate([("D1", 0.29), ("D1", 0.3), ("", 0.29)]):                   # 0.3 is fine
        b.via(5 * i, 0, size, 0.1, net, ("F.Cu", "In1.Cu"), extra=" micro")
    return b


def codex_pins():
    """Item 2 (plan), review threads of pull request #3 that were answered by hand. A front
    footprint whose B.CrtYd courtyard lies inside a B.Cu keepout barring footprints: KiCad 10.0.8
    reports nothing (a footprint is on its own layer only, so the area and the footprint share
    no layer); the same footprint mounted on the back is reported. And an annular width rule:
    KiCad checks a normal padstack's ring on its first layer only (F.Cu), so a B.Cu-only rule
    gives no finding on a plain through-hole pad and the same rule on F.Cu gives one."""
    dru = """(version 1)
(rule ring_back (layer "B.Cu") (condition "A.NetName == 'R1'") (constraint annular_width (min 0.3mm)))
(rule ring_front (layer "F.Cu") (condition "A.NetName == 'R2'") (constraint annular_width (min 0.3mm)))
"""
    b = Board("codex_pins", dru=dru)
    b.outline(0, 0, 60, 30)
    rule_area(b, "no_fp_back", ["B.Cu"], [(5, 5), (25, 5), (25, 25), (5, 25)],
              tracks=False, vias=False, pads=False, pours=False)
    # Front footprint, courtyard drawn on B.CrtYd inside the keepout: no finding.
    b.footprint("F1", 10, 15, 0, [("1", "smd", "rect", (0, 0), 0, SMD)], extra=courtyard(b, -2, -2, 2, 2, "B"))
    # The same on the back: items_not_allowed.
    b.footprint("F2", 20, 15, 0, [("1", "smd", "rect", (0, 0), 0, SMD)], back=True, extra=courtyard(b, -2, -2, 2, 2, "B"))
    pth = '(size 1 1) (drill 0.6) (layers "*.Cu" "*.Mask") (net %d "%s")'
    b.footprint("R1", 40, 10, 0, [("1", "thru_hole", "circle", (0, 0), 0, pth % (b.net("R1"), "R1"))])  # ring 0.2: B.Cu rule not checked
    b.footprint("R2", 50, 10, 0, [("1", "thru_hole", "circle", (0, 0), 0, pth % (b.net("R2"), "R2"))])  # ring 0.2 < 0.3 on F.Cu
    return b


def c_ring(cx, cy, r_in, r_out, reverse=False):
    """Half a ring (the half above cy) as polygon points: the outer arc from the right foot over
    the top to the left foot, the inner arc back. reverse runs it the other way round, so every
    arc runs in the opposite direction (clockwise against counter-clockwise). Each arc's chord
    is the ring's base line, which crosses the hollow."""
    outer = ((cx + r_out, cy), (cx, cy - r_out), (cx - r_out, cy))
    inner = ((cx - r_in, cy), (cx, cy - r_in), (cx + r_in, cy))
    if reverse:
        outer, inner = inner[::-1], outer[::-1]
    def arc(p):
        return "(arc (start %g %g) (mid %g %g) (end %g %g))" % (p[0] + p[1] + p[2])
    def xy(q):
        return "(xy %g %g)" % q
    return "(pts %s %s %s %s)" % (xy(outer[0]), arc(outer), xy(inner[0]), arc(inner))


def cw_arcs():
    """Item 2 (plan), the bug of pull request #5: arcs in polygon outlines, in both directions.
    Half rings (inner radius 1, outer 2) whose outlines are two arcs: a custom pad, a rule area
    barring tracks, a courtyard named by a rule barring tracks, and a footprint's own rule area
    barring tracks; each drawn counter-clockwise and clockwise (one of its two arcs runs each
    way). A track of another net crosses the hollow of every ring through its centre, over the
    ring's base line, 0.65 mm from its copper: no finding. An arc read backwards (the bug)
    adds its chord to the outline, along that base line, and the tracks in the three areas are
    flagged (a custom pad's primitives are merged into one polygon, where the doubled chord
    cancels, so the pad pins KiCad's answer but did not show the bug). One track
    per kind shows the check runs: inside the ring's left side for the three areas, and
    0.1 mm above the pad's ring (not touching it: a track touching a pad takes the pad's net
    when KiCad reads the board)."""
    dru = """(version 1)
(rule no_track_c1 (condition "A.Type == 'Track' && A.intersectsCourtyard('C1')") (constraint disallow track))
(rule no_track_c2 (condition "A.Type == 'Track' && A.intersectsCourtyard('C2')") (constraint disallow track))
"""
    b = Board("cw_arcs", dru=dru)
    b.outline(0, 0, 100, 30)
    def hollow(cx, cy):
        b.track(cx, cy - 0.3, cx, cy + 0.3, 0.1, "F.Cu", "T")              # across the base line
    def crossing(cx, cy):
        b.track(cx - 1.5, cy - 0.5, cx - 1.5, cy - 0.1, 0.1, "F.Cu", "T")  # inside the ring's left side
    for i, rev in enumerate((False, True)):
        y = 8 + 14 * i
        # Custom pad: the ring around (-1.5, 0) from the pad, whose anchor sits in the ring's foot.
        prims = '(primitives (gr_poly %s (width 0) (fill yes)))' % c_ring(-1.5, 0, 1, 2, rev)
        b.footprint("P%d" % (i + 1), 11.5, y, 0, [("1", "smd", "custom", (0, 0), 0,
                    '(size 0.3 0.3) (layers "F.Cu" "F.Mask") (net %d "P") (options (clearance outline) (anchor circle)) %s'
                    % (b.net("P"), prims))])
        hollow(10, y)
        # A rule area barring tracks.
        b.items.append('	(zone (net 0) (net_name "") (layers "F.Cu") (uuid "%s") (name "ring%d") (hatch edge 0.5)'
                       ' (connect_pads (clearance 0)) (min_thickness 0.25) (filled_areas_thickness no)'
                       ' (keepout (tracks not_allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))'
                       ' (placement (enabled no) (sheetname "")) (fill (thermal_gap 0.5) (thermal_bridge_width 0.5))'
                       ' (polygon %s))' % (b.uuid(), i + 1, c_ring(35, y, 1, 2, rev)))
        hollow(35, y)
        # A courtyard named by a rule barring tracks.
        cy_ = '(fp_poly %s (stroke (width 0.05) (type default)) (fill no) (layer "F.CrtYd") (uuid "%s"))' % (
            c_ring(0, 0, 1, 2, rev), b.uuid())
        b.footprint("C%d" % (i + 1), 60, y, 0, [("1", "smd", "rect", (0, 2.5), 0, SMD)], extra=cy_)
        hollow(60, y)
        # A footprint's own rule area barring tracks (its outline is in board coordinates).
        own = ('(zone (net 0) (net_name "") (layers "F.Cu") (uuid "%s") (hatch edge 0.5) (connect_pads (clearance 0))'
               ' (min_thickness 0.25) (filled_areas_thickness no)'
               ' (keepout (tracks not_allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))'
               ' (placement (enabled no) (sheetname "")) (fill (thermal_gap 0.5) (thermal_bridge_width 0.5))'
               ' (polygon %s))' % (b.uuid(), c_ring(85, y, 1, 2, rev)))
        b.footprint("K%d" % (i + 1), 85, y, 0, [("1", "smd", "rect", (0, 2.5), 0, SMD)], extra=own)
        hollow(85, y)
        if not rev:
            b.track(9.5, y - 2.15, 10.5, y - 2.15, 0.1, "F.Cu", "T")   # 0.1 from the pad's ring: clearance
            for cx in (35, 60, 85):
                crossing(cx, y)
    return b


def touching():
    """Item 3 (plan), found by tools/parity_fuzz.py: copper exactly touching at a required distance
    of 0. KiCad's Collide reports a distance of 0 or below the threshold, and segments (tracks,
    holes) and circles (vias, round pads) add their radius to the threshold, so touching collides
    only for shapes measured from their outline (rectangles, arcs; a via against a circle on the
    outline, which KiCad holds as an arc). One case per column, 8 mm apart: touching, then 1 nm
    clear (nothing), then 1 nm over (always a finding). Then copper of other nets touching: a
    short whichever side has no net (KiCad's track test; two pads need a net each); a gap of
    0.41 nm on turned tracks is a short too (KiCad truncates the gap to whole nm); 1 nm apart is
    a clearance finding."""
    b = Board("touching", rules={"min_clearance": 0.0}, default_class={"clearance": 0.1})
    b.outline(0, 0, 260, 60)
    x = 0
    for eps in (0, 0.000001, -0.000001):
        x += 8; b.raw('\t(segment (start %g %.6f) (end %g %.6f) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))' % (
            x, 0.1 + eps, x + 2, 0.1 + eps, b.net("T"), b.uuid()))                                  # track at the edge
        x += 8; b.raw('\t(via (at %g %.6f) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net %d) (uuid "%s"))' % (
            x, 0.3 + eps, b.net("V"), b.uuid()))                                                     # via at the edge
        x += 8; b.footprint("R%d" % x, x, 0.5 + eps, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask")')])
        x += 8; b.footprint("C%d" % x, x, 0.5 + eps, 0, [("1", "smd", "circle", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask")')])
        x += 8; b.raw('\t(arc (start %g %.6f) (mid %g %.6f) (end %g %.6f) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))' % (
            x - 1, 1.1 + eps, x, 0.1 + eps, x + 1, 1.1 + eps, b.net("A"), b.uuid()))                # arc at the edge
        for kind in ("via", "track"):                                                                # at a circle cut out
            x += 8
            b.raw('\t(gr_circle (center %g 20) (end %g 20) (stroke (width 0.05) (type default)) (fill no) '
                  '(layer "Edge.Cuts") (uuid "%s"))' % (x, x + 1, b.uuid()))
            if kind == "via":
                b.raw('\t(via (at %g %.6f) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net %d) (uuid "%s"))' % (
                    x, 18.7 - eps, b.net("V"), b.uuid()))
            else:
                b.raw('\t(segment (start %g %.6f) (end %g %.6f) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))' % (
                    x - 1, 18.9 - eps, x + 1, 18.9 - eps, b.net("T"), b.uuid()))
        x += 8                                                                                       # track at an NPTH hole
        b.footprint("H%d" % x, x, 30, 0, [("", "np_thru_hole", "circle", (0, 0), 0, '(size 1 1) (drill 1) (layers "*.Cu" "*.Mask")')])
        b.raw('\t(segment (start %g %.6f) (end %g %.6f) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))' % (
            x - 1, 29.4 + eps, x + 1, 29.4 + eps, b.net("T"), b.uuid()))
    # Shorts: touching tracks, the first or the second without a net, each uuid order.
    k = 0
    for na, nb in (("S1", ""), ("", "S1"), ("S1", "S2")):
        for lo in (True, False):
            k += 1
            ua = "00000000-0000-4000-8000-0000000003%02d" % k
            ub = "ffffffff-0000-4000-8000-0000000003%02d" % k
            b.track(10 * k, 40, 10 * k, 44, 0.2, "F.Cu", na, uid=ua if lo else ub)
            b.track(10 * k + 0.2, 40, 10 * k + 0.2, 44, 0.2, "F.Cu", nb, uid=ub if lo else ua)
    # A track over a pad without a net (the track's uuid smaller): a short.
    b.footprint("P1", 80, 42, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask")')])
    b.track(79, 42.6, 81, 42.6, 0.2, "F.Cu", "S1", uid="00000000-0000-4000-8000-000000000390")
    # Turned tracks 0.41 nm apart (tools/parity_fuzz.py seed 4): a short. On the axes 1 nm apart:
    # a clearance finding.
    b.raw('\t(segment (start 103.211662 44.465418) (end 106.788338 45.534582) (width 0.12) (layer "F.Cu") (net %d) (uuid "%s"))'
          % (b.net("S1"), b.uuid()))
    b.raw('\t(segment (start 103.172997 44.594763) (end 106.471811 45.580868) (width 0.15) (layer "F.Cu") (net 0) (uuid "%s"))'
          % b.uuid())
    b.raw('\t(segment (start 110 40) (end 114 40) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))' % (b.net("S1"), b.uuid()))
    b.raw('\t(segment (start 110 40.200001) (end 114 40.200001) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))' % (
        b.net("S2"), b.uuid()))
    return b


def short_severity(*, ignore=False):
    """Seed 148. The clearance rule labels gaps. A short uses the board severity."""
    b = Board("short_ignored" if ignore else "short_severity",
              severities={"shorting_items": "ignore"} if ignore else None,
              dru="(version 1)\n(rule warn (severity warning) (constraint clearance (min 0.3mm)))\n")
    b.outline(0, 0, 30, 20)
    smd_pad(b, "P1", 5, 5, 1, 0.5, "A", shape="roundrect", extra=" (roundrect_rratio 0.5)")
    smd_pad(b, "P2", 5, 5.61465, 1, 1, "B", shape="circle")
    smd_pad(b, "P3", 10, 5, 1, 1, "A", shape="circle")
    smd_pad(b, "P4", 15, 5, 1, 1, "B", shape="circle")
    b.track(10, 5, 15, 5, 0.25, "F.Cu", "A")
    b.track(10, 10, 15, 10, 0.25, "F.Cu", "A")
    b.track(10, 10.4, 15, 10.4, 0.25, "F.Cu", "B")

    return b


def short_ignored():
    """With shorts disabled, KiCad reports both overlaps as clearance warnings."""
    return short_severity(ignore=True)


def layer_severity():
    """KiCad tests a pair on each layer and uses that layer's rule: an error with a small minimum
    on F.Cu, a warning with a larger one on B.Cu, In1.Cu ignored and In2.Cu without a rule. Pairs of vias, a via and a
    plated pad, a via and a zone on two layers, and two such zones. In each group the first pair
    breaks both rules and the second one breaks only the warning (12 findings of the 5,000 seeds
    of the PR #25 nightly run)."""
    def rule(layer, severity, what, net, value):
        return ('(rule "%s %s"\n\t(layer "%s")\n\t(severity %s)\n\t(condition "A.NetName == \'%s\'")\n\t(constraint %s (min %gmm)))\n'
                % (what, layer, layer, severity, net, what, value))
    b = Board("layer_severity", inner=2, dru="(version 1)\n" + "".join(
        rule(layer, severity, what, net, value) for what, net, front, back in (
            ("clearance", "A", 0.3, 0.6), ("hole_clearance", "H", 0.6, 0.8))
        for layer, severity, value in (("F.Cu", "error", front), ("In1.Cu", "ignore", 2), ("B.Cu", "warning", back))))
    b.outline(0, 0, 50, 40)
    for i, gap in enumerate((0.25, 0.45)):
        y = 5 + 5 * i
        b.via(5, y, 0.6, 0.3, "A")
        b.via(5.6 + gap, y, 0.6, 0.3, "B")
        b.via(15, y, 0.6, 0.3, "A")
        b.footprint("J%d" % (i + 1), 15.8 + gap, y, 0, [
            ("1", "thru_hole", "circle", (0, 0), 0, '(size 1 1) (drill 0.5) (layers "*.Cu" "*.Mask") (net %d "B")' % b.net("B"))])
        # copper to hole: 0.15 mm more than the copper gap
        b.via(25, y, 0.6, 0.3, "H")
        b.via(25.6 + gap - 0.02, y, 0.6, 0.3, "G")

    def fill(net, x0, y0, x1, y1, slant=0):
        pts = "(pts (xy %g %g) (xy %g %g) (xy %g %g) (xy %g %g))" % (x0, y0, x1, y0, x1 + slant, y1, x0 + slant, y1)
        b.raw('\t(zone (net %d) (net_name "%s") (layers "F.Cu" "B.Cu") (uuid "%s") (hatch edge 0.5) (connect_pads (clearance 0))'
              ' (min_thickness 0.25) (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))'
              ' (polygon %s) (filled_polygon (layer "F.Cu") %s) (filled_polygon (layer "B.Cu") %s))'
              % (b.net(net), net, b.uuid(), pts, pts, pts))
    for i, gap in enumerate((0.25, 0.45)):
        y = 20 + 8 * i
        b.via(5, y, 0.6, 0.3, "A")
        fill("B", 5.3 + gap, y - 2, 10, y + 2)
        # KiCad compares two pours only if their boxes overlap: the facing edges are at an angle.
        fill("A", 20, y - 2, 25, y + 2, slant=1)
        fill("B", 25 + gap * 17 ** 0.5 / 4, y - 2, 30, y + 2, slant=1)
    return b


def crossing_tracks(name, other):
    """Keep the touching tracks on their own nets with one pad at each free end."""
    b = Board(name, severities={"clearance": "ignore", other: "ignore"})
    b.outline(0, 0, 25, 25)
    for i, (x, y, end_x, end_y, net) in enumerate([(2, 2, 10, 10, "A"), (2, 10, 10, 2, "B"),
                                                  (2, 18, 10, 18, "A"), (12, 18.1, 4, 18.1, "B")]):
        smd_pad(b, "P%d" % (i + 1), x, y, 0.6, 0.6, net, shape="circle")
        b.track(x, y, end_x, end_y, 0.2, "F.Cu", net)
    return b


def crossing_no_shorts():
    return crossing_tracks("crossing_no_shorts", "shorting_items")


def crossing_no_holes():
    return crossing_tracks("crossing_no_holes", "hole_clearance")


def fuzz_found(*, with_net_pad=True):
    """Item 3 (plan), found by tools/parity_fuzz.py. A GND pad sets the net of three
    connected vias. The +5V track is only 0.1 mm from the largest via. Without the pad,
    KiCad can select either net. Keep that case for the HyperDRC regression test.
    Edge clearance rules are evaluated on no layer (UNDEFINED_LAYER), so an F.Cu-only rule holds
    a buried In1-In2 via; and the outline is a connected item with net 0, so "A.Net != B.Net"
    holds between a track and it and relaxes the board's 0.5 mm. A round plated pad turned by
    67.6 degrees whose ring is exactly the 0.1 mm minimum: KiCad measures it between turned,
    rounded points, 0.099999 mm."""
    dru = """(version 1)
(rule other_net (condition "A.Net != B.Net") (constraint edge_clearance (min 0.1mm)))
(rule front_only (layer "F.Cu") (condition "A.NetName == 'GND'") (constraint edge_clearance (min 0.8mm)))
"""
    b = Board("fuzz_found", inner=2, dru=dru, rules={"min_copper_edge_clearance": 0.5, "min_via_annular_width": 0.1})
    b.outline(0, 0, 60, 30)
    b.via(10, 10, 0.8, 0.3, "GND").via(10, 10.5, 0.6, 0.3, "+5V").via(10, 11, 0.6, 0.3, "+5V")
    b.footprint("N1", 10, 9.6, 0, [("1", "smd", "rect", (0, 0), 0, '(size 0.4 0.4) (layers "F.Cu" "F.Mask")')])
    b.track(10.6, 9, 10.6, 12, 0.2, "F.Cu", "+5V")                      # 0.1 from the vias' copper
    b.via(30, 0.6, 0.6, 0.3, "GND", ("In1.Cu", "In2.Cu"), extra=" buried")  # 0.3 from the edge < 0.8
    b.track(40, 0.3, 45, 0.3, 0.2, "F.Cu", "SIG")                       # 0.2 from the edge: fine at 0.1
    pth = '(size 0.8 0.8) (drill 0.6) (layers "*.Cu" "*.Mask") (net %d "PAD")' % b.net("PAD")
    b.footprint("A1", 50, 15, 67.6, [("1", "thru_hole", "circle", (0, 0), 0, pth)])
    b.footprint("A2", 55, 15, 0, [("1", "thru_hole", "circle", (0, 0), 0, pth)])     # on the axes: exactly 0.1, fine
    if with_net_pad:
        pad = '(size 0.4 0.4) (layers "F.Cu" "F.Mask") (net %d "GND")' % b.net("GND")
        b.footprint("P1", 10, 11, 0, [("1", "smd", "circle", (0, 0), 0, pad)])
    return b


def nm(*values):
    """nm as millimetre strings: %g, as in Board's own methods, keeps six digits only."""
    return tuple("%.6f" % (v / 1e6) for v in values)


# (kind, footprint x y angle, the arc's three points in the frame of its file, the track's ends),
# nm. In each pair the first is inside the limit on KiCad's circle and the second is not; on the
# exact circle through the three points it is the other way round, by 30 to 40 nm.
ARC_CENTRES = [
    ("track", None, (199876029, 80956432, 200525015, 80639546, 200259470, 79967917), (200617685, 81143729, 200451675, 81255267)),
    ("track", None, (68107149, 56462389, 69271070, 57024579, 69787851, 55839797), (69881675, 57064417, 69732615, 57197763)),
    ("pad", (128, 56, 30), (116741, -502152, 1858655, 97589, 432864, 1264240), (130279322, 55708313, 130283084, 55908278)),
    ("pad", (56, 20, 30), (1685580, 1156193, -826851, 808816, 639060, -1260987), (55819513, 21624180, 55641246, 21533511)),
    ("edge", None, (173842910, 81768558, 177265169, 82728181, 179061732, 79661409), (176558982, 83217932, 176359764, 83235598)),
    ("edge", None, (200633527, 93088562, 200157109, 91809308, 199357897, 92915981), (199880658, 91512127, 200080196, 91498541)),
    ("fp_edge", (200, 8, 33), (-1761471, 203481, -1014978, -1627792, 914872, -2059637), (198056923, 6867390, 198141330, 6686075)),
    ("fp_edge", (164, 8, 33), (-1008051, 2037831, 1305605, 2601403, 2241999, 411932), (166733728, 9686208, 166618838, 9849916)),
    # An arc of 300 degrees with its mid point 20 degrees from the start. KiCad has the other 60
    # degrees of the circle: in each pair the first track is at those, the second at the 300.
    ("edge", None, (50000000, 150000000, 49396926, 153420201, 45000000, 141339746), (48876760, 144875000, 49959292, 144250000)),
    ("edge", None, (80000000, 150000000, 79396926, 153420201, 75000000, 141339746), (61123240, 155125000, 60040708, 155750000)),
    ("pad", (100, 150, 0), (10000000, 0, 9396926, 3420201, 5000000, -8660254), (108876760, 144875000, 109959292, 144250000)),
    ("pad", (130, 150, 0), (10000000, 0, 9396926, 3420201, 5000000, -8660254), (121123240, 155125000, 120040708, 155750000)),
]


def arc_centres():
    """Item 23 (plan), nightly seed 103902843. KiCad does not measure an arc on the circle through
    its three points: CalcArcCenter moves the centre to a multiple of 100 or 10 nm inside its
    estimate of the rounding error, and the radius is taken from the start point. Arc tracks, a
    custom pad's arc in a turned footprint, an arc of the outline and one in a turned footprint,
    two of each: a track at the limit (0.2 mm less KiCad's 500 nm) that only KiCad's circle puts
    inside it, and one that only the exact circle does. An outline arc and a pad's arc with
    the mid point far from the middle are the rest of the circle for KiCad (SetArcGeometry)."""
    b = Board("arc_centres", rules={"min_copper_edge_clearance": 0.2})
    b.outline(0, 0, 240, 200)
    arc = "(start %s %s) (mid %s %s) (end %s %s)"
    edge = '(stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "%s")'
    for i, (kind, at, points, track) in enumerate(ARC_CENTRES):
        a, t, ref = "A%d" % i, "T%d" % i, "J%d" % i
        points = arc % nm(*points)
        if kind == "track":
            b.raw('\t(arc %s (width 0.15) (layer "F.Cu") (net %d) (uuid "%s"))' % (points, b.net(a), b.uuid()))
        elif kind == "edge":
            b.raw("\t(gr_arc %s %s)" % (points, edge % b.uuid()))
        elif kind == "fp_edge":
            b.footprint(ref, *at, [], extra="(fp_arc %s %s)" % (points, edge % b.uuid()))
        else:
            b.footprint(ref, *at, [("1", "smd", "custom", (0, 0), 0,
                                    '(size 0.1 0.1) (layers "F.Cu" "F.Mask") (net %d "%s") (options (clearance outline) (anchor circle))'
                                    ' (primitives (gr_arc %s (width 0.15)))' % (b.net(a), a, points))])
        b.raw('\t(segment (start %s %s) (end %s %s) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))' % (
            nm(*track) + (b.net(t), b.uuid())))
    return b


def turned_pads():
    """Item 23 (plan), nightly seed 104042263: round pads of radius 0.4 and 0.5 mm, 0.9 mm apart in
    a footprint turned by 343.2 degrees. The second pad's place is rounded to a nanometre after
    the turn, and the pads then overlap: a short. One nanometre more in the file (0.900001, as
    KiCad saves this pad) leaves a gap of about 1.5 nm: a clearance finding, not a short."""
    b = Board("turned_pads")
    b.outline(0, 0, 60, 30)
    for x, y2 in ((20, "0.9"), (40, "0.900001")):
        nets = [(b.net("%s%d" % (n, x)), "%s%d" % (n, x)) for n in "AB"]
        pad = '(size %g %g) (layers "F.Cu" "F.Mask") (net %d "%s")'
        b.footprint("Q%d" % x, x, 15, 343.2, [("1", "smd", "circle", (0, 0), 0, pad % ((0.8, 0.8) + nets[0])),
                                              ("2", "smd", "circle", (0, float(y2)), 0, pad % ((1, 1) + nets[1]))])
    return b


def net_of_group():
    """Item 23 (plan), nightly seeds 103913726, 103941488 and 103946669: touching items of two
    nets, where the net of the group chooses the rule. Without a pad KiCad takes the net of the
    first item in memory, so its answer changes from run to run (tools/parity_fuzz_ignore.json)
    and no board can pin it. With one pad KiCad always takes the pad's net: here both items of a
    group are found when that net has the stricter rule (S*), and neither when it does not (L*).
    A microvia stays a microvia whatever its net (PCB_VIA::GetViaType)."""
    dru = """(version 1)
(rule drill (condition "A.NetName == 'S*'") (constraint hole_size (min 0.25mm)))
(rule size (condition "A.NetName == 'S*'") (constraint via_diameter (min 0.7mm)))
(rule width (condition "A.NetName == 'S*'") (constraint track_width (min 0.3mm)))
"""
    b = Board("net_of_group", inner=2, dru=dru)
    b.outline(0, 0, 60, 30)
    micro, blind = ("F.Cu", "In1.Cu"), ("F.Cu", "In2.Cu")
    pad = '(size 0.3 0.3) (layers "F.Cu" "F.Mask") (net %d "%s")'

    def group(x, y, net):       # the pad that gives the group its net
        b.footprint("P%d_%d" % (x, y), x, y, 0, [("1", "smd", "rect", (0, 0), 0, pad % (b.net(net), net))])
    group(10, 10, "S1")
    b.via(10, 10, 0.8, 0.2, "S1", micro, extra=" micro").via(10.3, 10, 0.8, 0.2, "L1", blind, extra=" blind")   # both drills
    group(20, 10, "L2")
    b.via(20, 10, 0.8, 0.2, "S2", micro, extra=" micro").via(20.3, 10, 0.8, 0.2, "L2", blind, extra=" blind")   # neither
    group(30, 10, "S3")
    b.via(30, 10, 0.6, 0.3, "S3").via(30.5, 10, 0.6, 0.3, "L3")                          # both diameters
    group(40, 10, "S4")
    b.track(40, 10, 44, 10, 0.2, "F.Cu", "S4").track(44, 10, 48, 10, 0.2, "F.Cu", "L4")   # both widths
    group(40, 20, "L5")
    b.track(40, 20, 44, 20, 0.2, "F.Cu", "L5").track(44, 20, 48, 20, 0.2, "F.Cu", "S5")   # neither
    return b


def no_hole_to_hole():
    """Item 3 (plan), found by tools/parity_fuzz.py: with no hole to hole rule above 0 (the board's
    minimum 0, no custom rule) KiCad 10.0.8 doesn't run its hole to hole test at all
    (QueryWorstConstraint), so neither co-located holes nor holes 0.1 mm apart are reported."""
    b = Board("no_hole_to_hole", rules={"min_hole_to_hole": 0.0})
    b.outline(-5, -5, 25, 25)
    b.via(0, 0, 0.6, 0.3, "A").via(0, 0, 0.6, 0.3, "A")
    b.via(10, 0, 0.6, 0.3, "A").via(10.4, 0, 0.6, 0.3, "A")
    return b


def hole_spacing_limit():
    """Item 22 (plan), issue #22: holes at the hole to hole limit, 0.2995 mm (the rule's 0.3 mm less
    KiCad's 500 nm epsilon), so 0.5995 mm between the centres. On the axis: exactly at the limit
    (allowed) and 1 nm nearer (a finding). At an angle: 6 nm nearer (a finding) and 6 nm farther
    (allowed). KiCad rounds the distance between the centres to whole nm, so nearer to the limit
    at an angle the rounding decides (item 28)."""
    b = Board("hole_spacing_limit", inner=2, rules={"min_hole_to_hole": 0.3})
    b.outline(-5, -5, 25, 25)
    pth = '(size 0.4 0.4) (drill 0.3) (layers "*.Cu" "*.Mask") (net %d "A")' % b.net("A")

    def via(x, y, kind="", layers='"F.Cu" "B.Cu"'):       # Board.via's %g drops the last nm
        b.raw('\t(via%s (at %.6f %.6f) (size 0.4) (drill 0.3) (layers %s) (net 1) (uuid "%s"))' % (
            kind, x, y, layers, b.uuid()))

    def pad(number, x=0, y=0):
        return (number, "thru_hole", "circle", (x, y), 0, pth)
    for i, (dx, dy) in enumerate([(0.5995, 0), (0.599499, 0), (0.372655, 0.469597), (-0.51371, -0.309046)]):
        x = 5 * i
        via(x, 0)
        via(x + dx, dy)
        via(x, 5, " buried", '"In1.Cu" "In2.Cu"')
        via(x + dx, 5 + dy)
        b.footprint("P%d" % i, x, 10, 0, [pad("1")])
        via(x + dx, 10 + dy)
        b.footprint("Q%d" % i, x, 15, 0, [pad("1"), pad("2", dx, dy)])
    return b


def group(b, name, members, uid=None):
    """A group of the items with these uuids; its own uuid."""
    uid = b.uuid(uid)
    b.raw('\t(group "%s" (uuid "%s") (members %s))' % (name, uid, " ".join('"%s"' % m for m in members)))
    return uid


def membership_argument(name, arg):
    """An invalid group argument also disables the independent width rule."""
    b = Board(name, dru="""(version 1)
(rule good (constraint track_width (min 0.4mm)))
(rule test (condition "A.memberOfGroup(%s)") (constraint track_width (min 0.5mm)))
""" % arg)
    b.outline(0, 0, 40, 30)
    b.track(5, 5, 12, 5, 0.2, "F.Cu", "N")
    b.track(12, 5, 6, 8, 0.3, "F.Cu", "N")
    return b


def group_number():
    return membership_argument("group_number", "1")


def group_property():
    return membership_argument("group_property", "A.Reference")


def group_literal():
    return membership_argument("group_literal", "'unused'")


def rule_members():
    """Item 65 (plan): memberOfGroup(), memberOfSheet() and memberOfSheetOrChildren().

    Group patterns (top): a row of tracks for each pattern, one in the group 'Buck A', one in
    'Buck A out' inside it, one in a group with no name inside that, one in 'boost' and one in no
    group. A track that the rule finds is too thin.
    Sheet patterns (bottom): a row of footprints for each pattern, one on each sheet and one on
    none. A pad that the rule finds is not allowed.
    Between them, the items other than tracks: vias of each kind, a pour, a tuning pattern, a
    track that two groups name, footprints in a group (one with a group inside it, which its pad
    is in instead) and the board's edges: a line, a line of a footprint and a slot."""
    sheets = ["/", "/power/", "/power/buck/", "/io/", "/a\\\\/b/c/", None]        # \\ in the file is one \
    group_patterns = ["Buck A", "Buck*", "*out", "buck a", "Buck ?", "Buck A*?", "*k?A", "boost", "*"]
    sheet_patterns = [("memberOfSheet", p) for p in ("/", "//", "/power", "/power/", "/POWER/", "/power/*", "/p*?r", "*")]
    sheet_patterns += [("memberOfSheetOrChildren", p) for p in (
        "/", "//", "/power", "/power/buck/", "/power/buck/x", "/*/buck", "/p?wer/*", "power", "/a/b", "/a\\/b")]
    dru = ["(version 1)"]
    for i, p in enumerate(group_patterns):
        dru.append('(rule group_%d (condition "A.NetName == \'G%d\' && A.memberOfGroup(\'%s\')") (constraint track_width (min 0.3mm)))'
                   % (i, i, p))
    for i, (fn, p) in enumerate(sheet_patterns):
        dru.append('(rule sheet_%d (condition "A.Reference == \'S%d_*\' && A.%s(\'%s\')") (constraint disallow pad))'
                   % (i, i, fn, p.replace("\\", "\\\\")))
    dru += [
        '(rule via (condition "A.memberOfGroup(\'vias\')") (constraint via_diameter (min 0.8mm)))',
        '(rule every_via (condition "A.memberOfGroup(\'every via\')") (constraint disallow via))',
        '(rule pour (condition "A.memberOfGroup(\'pours\')") (constraint disallow zone))',
        '(rule tuned (condition "A.memberOfGroup(\'Tuning Pattern\')") (constraint track_width (min 0.3mm)))',
        '(rule tuned_name (condition "A.memberOfGroup(\'my meander\')") (constraint track_width (min 0.4mm)))',
        '(rule first (condition "A.memberOfGroup(\'first\')") (constraint track_width (min 0.3mm)))',
        '(rule second (condition "A.memberOfGroup(\'second\')") (constraint track_width (min 0.4mm)))',
        '(rule parts (condition "A.memberOfGroup(\'parts\')") (constraint clearance (min 0.5mm)))',
        '(rule parts_fp (condition "A.memberOfGroup(\'parts\')") (constraint disallow footprint))',
        '(rule pins (condition "A.memberOfGroup(\'pins\')") (constraint clearance (min 0.7mm)))',
        '(rule edges (condition "A.memberOfGroup(\'edges\')") (constraint edge_clearance (min 1mm)))',
        '(rule edges_io (condition "A.memberOfSheet(\'/io\')") (constraint edge_clearance (min 1.5mm)))',
        '(rule edges_u (condition "A.memberOfFootprint(\'E3\')") (constraint edge_clearance (min 2mm)))',
        '(rule member (condition "A.memberOfFootprint(\'F1\')") (constraint disallow footprint pad))',
        '(rule not_member (condition "A.Reference == \'F2\' && !A.memberOfFootprint(\'F2\')") (constraint disallow footprint pad))',
    ]
    b = Board("rule_members", inner=2, dru="\n".join(dru) + "\n")

    def track(x, y, net, length=3, vertical=False):
        uid = b.uuid()
        b.track(x, y, x + (0 if vertical else length), y + (length if vertical else 0), 0.2, "F.Cu", net, uid=uid)
        return uid

    b.outline(-20, -20, 80, 110)
    slots = [[], [], [], [], []]
    for i in range(len(group_patterns)):
        for j, slot in enumerate(slots):
            slot.append(track(6 * j, 1.5 * i, "G%d" % i))
    unnamed = group(b, "", slots[2])
    out = group(b, "Buck A out", slots[1] + [unnamed])
    group(b, "Buck A", [out] + slots[0])                             # the inner group first in the file
    group(b, "boost", slots[3])

    for i in range(len(sheet_patterns)):
        for j, sheet in enumerate(sheets):
            b.footprint("S%d_%d" % (i, j), 4 * j, 40 + 3 * i, 0, [("1", "smd", "rect", (0, 0), 0, SMD)],
                        extra='(sheetname "%s") (sheetfile "s.kicad_sch")' % sheet if sheet is not None else "")

    vias = [b.uuid(), b.uuid()]
    b.via(40, 0, 0.6, 0.3, "V", uid=vias[0]).via(43, 0, 0.6, 0.3, "V", uid=vias[1])
    group(b, "vias", vias[:1])
    kinds = [b.uuid() for _ in range(4)]                             # "via" in a rule is each kind of via
    b.via(50, 0, 0.6, 0.3, "V", uid=kinds[0]).via(53, 0, 0.6, 0.3, "V", ("F.Cu", "In1.Cu"), " blind", uid=kinds[1])
    b.via(56, 0, 0.6, 0.3, "V", ("In1.Cu", "In2.Cu"), " buried", uid=kinds[2])
    b.via(59, 0, 0.6, 0.3, "V", ("F.Cu", "In1.Cu"), " micro", uid=kinds[3])
    group(b, "every via", kinds)
    pours = [b.uuid(), b.uuid()]
    for x, uid in zip((40, 45), pours):
        pts = "(pts (xy %g 5) (xy %g 5) (xy %g 8) (xy %g 8))" % (x, x + 3, x + 3, x)
        b.raw('\t(zone (net %d) (net_name "P") (layer "F.Cu") (uuid "%s") (hatch edge 0.5) (connect_pads (clearance 0.2))'
              ' (min_thickness 0.25) (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))'
              ' (polygon %s) (filled_polygon (layer "F.Cu") %s))' % (b.net("P"), uid, pts, pts))
    group(b, "pours", pours[:1])
    tuned = track(40, 12, "T")
    both = track(40, 14, "T")
    group(b, "first", [both])
    group(b, "second", [both])
    b.raw('\t(generated (uuid "%s") (type tuning_pattern) (name "my meander") (layer "F.Cu") (members) (members "%s"))' % (b.uuid(), tuned))

    # Pads 0.4 mm from a track. The pads of M1 and the first pad of M2 get the rule of their
    # footprint's group. The second pad of M2 is in a group inside M2, so it gets that group's
    # rule. N1 is in no group.
    parts = [b.uuid(), b.uuid()]
    pin = b.uuid()
    for x, uid in ((40, parts[0]), (48, None)):
        b.footprint("M1" if uid else "N1", x, 20, 0, [("1", "smd", "rect", (0, 0), 0, SMD), ("2", "smd", "rect", (3, 0), 0, SMD)], uid=uid)
        track(x - 0.5, 21, "M", 1)
        track(x + 2.5, 21, "M", 1)
    b.footprint("M2", 40, 25, 0, [("1", "smd", "rect", (0, 0), 0, SMD)], uid=parts[1], extra=(
        '(pad "2" smd rect (at 3 0) (size 1 1) (layers "F.Cu" "F.Mask") (uuid "%s")) (group "pins" (uuid "%s") (members "%s"))'
        % (pin, b.uuid(), pin)))
    track(39.5, 26, "M", 1)
    track(42.5, 26, "M", 1)
    group(b, "parts", parts + [pin])                                  # KiCad leaves the pad out: not the board's own item

    # Edges, each 0.7 mm from a track: a line in a group and one in none, then a line and a slot of
    # each of four footprints (one in a group, one on a sheet, one that a rule names, one other).
    lines = [b.uuid(), b.uuid()]
    for x, uid in zip((40, 46), lines):
        b.raw('\t(gr_line (start %g 32) (end %g 36) (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "%s"))' % (x, x, uid))
        track(x + 0.8, 32, "E", 4, True)
    slot = ("", "np_thru_hole", "oval", (3, 2), 0, '(size 1 2) (drill oval 1 2) (layers "*.Cu" "*.Mask")')
    line = '(fp_line (start 0 0) (end 0 4) (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "%s"))'
    grouped = b.uuid()
    for i, (ref, sheet, uid) in enumerate((("E1", "/", grouped), ("E2", "/io/", None), ("E3", "/", None), ("E4", "/", None))):
        x = 40 + 8 * i
        b.footprint(ref, x, 40, 0, [slot], extra='(sheetname "%s") ' % sheet + line % b.uuid(), uid=uid)
        track(x + 0.8, 40, "E", 4, True)
        track(x + 4.3, 40, "E", 4, True)
    group(b, "edges", [lines[0], grouped])

    # A footprint is not a member of itself: of F1 the rule finds the pad, of F2 the footprint.
    for x, ref in ((40, "F1"), (48, "F2")):
        b.footprint(ref, x, 50, 0, [("1", "smd", "rect", (0, 0), 0, SMD)])

    # At y = 17 the first two tracks belong to separate lists in one group.
    # Only a link to the last id or uuid puts the child in Buck A.
    left, right = track(0, 17, "G0"), track(6, 17, "G0")
    b.raw('\t(group "Buck A" (uuid "%s") (members) (members "%s") (members "%s"))' % (b.uuid(), left, right))
    for x, field, use_last in ((12, "uuid", True), (18, "id", True), (24, "uuid", False)):
        member, old, final = track(x, 17, "G0"), b.uuid(), b.uuid()
        b.raw('\t(group "child" (uuid "%s") (%s "%s") (members "%s"))' % (old, field, final, member))
        group(b, "Buck A", [final if use_last else old])
    return b


# ---------------------------------------------------------------------------------------------
# Creepage (docs/PLAN.md, item 15). Each board is small, its paths chosen so KiCad's graph finds
# the true shortest one; the distances in the comments are those paths.

HV_RULE = "(rule hv (condition \"A.NetName == 'HV*' || B.NetName == 'HV*'\") (constraint creepage (min 6mm)))\n"


def creep_board(name, dru, outline=(0, 0, 40, 30), **kw):
    b = Board(name, dru="(version 1)\n" + dru, **kw)
    if outline:
        b.outline(*outline)
    return b


def smd_pad(b, ref, x, y, w, h, net, shape="rect", angle=0, extra="", layer="F"):
    body = '(size %g %g) (layers "%s.Cu" "%s.Mask")%s (net %d "%s")' % (w, h, layer, layer, extra, b.net(net), net)
    b.footprint(ref, x, y, angle, [("1", "smd", shape, (0, 0), 0, body)], back=(layer == "B"))


def creep_gap():
    """One rule with no condition (KiCad then resolves each pair with placeholder tracks): tracks
    4.8 mm apart (short of 5 mm), 7.8 mm apart (not)."""
    b = creep_board("creep_gap", "(rule all (constraint creepage (min 5mm)))\n")
    b.track(5, 5, 15, 5, 0.2, "F.Cu", "A").track(5, 10, 15, 10, 0.2, "F.Cu", "B")
    b.track(25, 5, 35, 5, 0.2, "F.Cu", "C").track(25, 13, 35, 13, 0.2, "F.Cu", "D")
    return b


def creep_conditional():
    """A base rule and a stricter one for HV nets: the last rule that matches decides."""
    b = creep_board("creep_conditional", "(rule base (constraint creepage (min 1mm)))\n" + HV_RULE)
    b.track(5, 5, 15, 5, 0.2, "F.Cu", "HV1").track(5, 10, 15, 10, 0.2, "F.Cu", "LV1")    # 4.8 < 6
    b.track(5, 20, 15, 20, 0.2, "F.Cu", "LV2").track(5, 21, 15, 21, 0.2, "F.Cu", "LV3")  # 0.8 < 1
    b.track(25, 20, 35, 20, 0.2, "F.Cu", "LV4").track(25, 22, 35, 22, 0.2, "F.Cu", "LV5")  # 1.8: ok
    return b


def creep_slot():
    """A routed slot (an Edge.Cuts rectangle inside the outline) between two pads: round its end,
    corner to corner: 2 * hypot(4.5, 4) + 1 = 13.04 mm."""
    b = creep_board("creep_slot", HV_RULE.replace("6mm", "15mm"))
    smd_pad(b, "P1", 6, 15, 2, 2, "HV")
    smd_pad(b, "P2", 18, 15, 2, 2, "LV")
    b.raw('\t(gr_rect (start 11.5 10) (end 12.5 20) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    return b


def creep_round_slot():
    """creep_slot with rounded cutouts: a slot whose ends are half circles, and a wider one with a
    corner radius. The path goes round both."""
    b = creep_board("creep_round_slot", HV_RULE.replace("6mm", "25mm"))
    smd_pad(b, "P1", 6, 15, 2, 2, "HV")
    smd_pad(b, "P2", 23, 15, 2, 2, "LV")
    for x0, x1, r in ((10.5, 11.5, 0.5), (15, 18, 1)):
        b.raw('\t(gr_rect (start %g 10) (end %g 20) (radius %g) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % (
            x0, x1, r, b.uuid()))
    return b


def creep_npth():
    """An unplated hole between two pads: round it."""
    b = creep_board("creep_npth", HV_RULE)
    smd_pad(b, "P1", 10, 15, 1, 1, "HV", shape="circle")
    smd_pad(b, "P2", 16, 15, 1, 1, "LV", shape="circle")
    b.footprint("H1", 13, 15, 0, [("", "np_thru_hole", "circle", (0, 0), 0, '(size 2 2) (drill 2) (layers "*.Cu" "*.Mask")')])
    return b


def creep_npth_slot():
    """An unplated slot across the line between two pads: round one of its ends."""
    b = creep_board("creep_npth_slot", HV_RULE.replace("6mm", "10mm"))
    smd_pad(b, "P1", 10, 15, 1, 1, "HV", shape="circle")
    smd_pad(b, "P2", 16, 15, 1, 1, "LV", shape="circle")
    b.footprint("H1", 13, 15, 0, [("", "np_thru_hole", "oval", (0, 0), 0, '(size 1 4) (drill oval 1 4) (layers "*.Cu" "*.Mask")')])
    return b


def creep_notch():
    """A notch in the board edge between two pads near it: round its two inner corners,
    2 * hypot(2.5, 7.5) + 4 = 19.81 mm."""
    b = creep_board("creep_notch", HV_RULE.replace("6mm", "25mm"), outline=None)
    b.raw('\t(gr_poly (pts (xy 0 0) (xy 40 0) (xy 40 30) (xy 22 30) (xy 22 20) (xy 18 20) (xy 18 30) (xy 0 30))'
          ' (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    smd_pad(b, "P1", 15, 28, 1, 1, "HV")
    smd_pad(b, "P2", 25, 28, 1, 1, "LV")
    return b


def creep_arcs():
    """A round-ended notch in the board edge (an arc) between two pads: tangent, round, tangent."""
    b = creep_board("creep_arcs", HV_RULE.replace("6mm", "25mm"), outline=None)
    for args in [((0, 0), (40, 0)), ((40, 0), (40, 30)), ((40, 30), (22, 30)), ((18, 30), (0, 30)), ((0, 30), (0, 0)),
                 ((22, 30), (22, 22)), ((18, 22), (18, 30))]:
        (x0, y0), (x1, y1) = args
        b.raw('\t(gr_line (start %g %g) (end %g %g) (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "%s"))' % (
            x0, y0, x1, y1, b.uuid()))
    b.raw('\t(gr_arc (start 22 22) (mid 20 20) (end 18 22) (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    smd_pad(b, "P1", 15, 28, 1, 1, "HV")
    smd_pad(b, "P2", 25, 28, 1, 1, "LV")
    return b


def creep_pads():
    """Pad shapes as conductors: circle, oval, rounded rectangle, a rotated rectangle and a
    trapezoid, each against a rectangle 3 mm away."""
    b = creep_board("creep_pads", HV_RULE, outline=(0, 0, 60, 30))
    smd_pad(b, "P1", 5, 5, 2, 2, "HV1", shape="circle")
    smd_pad(b, "Q1", 10, 5, 2, 2, "LV1")
    smd_pad(b, "P2", 20, 5, 3, 1.5, "HV2", shape="oval")
    smd_pad(b, "Q2", 26, 5, 2, 2, "LV2")
    smd_pad(b, "P3", 36, 5, 2, 2, "HV3", shape="roundrect", extra=" (roundrect_rratio 0.25)")
    smd_pad(b, "Q3", 41, 5, 2, 2, "LV3")
    smd_pad(b, "P4", 5, 20, 2, 2, "HV4", angle=30)
    smd_pad(b, "Q4", 10, 20, 2, 2, "LV4")
    smd_pad(b, "P5", 20, 20, 2, 2, "HV5", shape="trapezoid", extra=" (rect_delta 0 0.5)")
    smd_pad(b, "Q5", 25, 20, 2, 2, "LV5")
    return b


def creep_layers():
    """Pairs on the back and on an inner layer, a rule for the outer layers only, and plated pads
    on every layer (one finding for the pair: KiCad reports an item pair once)."""
    dru = HV_RULE + "(rule outer_lv (layer outer) (condition \"A.NetName == 'LV*' && B.NetName == 'LV*'\") (constraint creepage (min 3mm)))\n"
    b = creep_board("creep_layers", dru, inner=2)
    b.track(5, 5, 15, 5, 0.2, "B.Cu", "HV1").track(5, 10, 15, 10, 0.2, "B.Cu", "LV1")     # 4.8 < 6, back
    b.track(25, 5, 35, 5, 0.2, "In1.Cu", "HV2").track(25, 10, 35, 10, 0.2, "In1.Cu", "LV2")  # 4.8 < 6, inner
    b.track(5, 20, 15, 20, 0.2, "F.Cu", "LV3").track(5, 22, 15, 22, 0.2, "F.Cu", "LV4")   # 1.8 < 3, outer
    b.track(25, 20, 35, 20, 0.2, "In2.Cu", "LV5").track(25, 22, 35, 22, 0.2, "In2.Cu", "LV6")  # inner: no rule
    pth = '(size 1.6 1.6) (drill 0.8) (layers "*.Cu" "*.Mask") (net %d "%s")'
    b.footprint("J1", 25, 26, 0, [("1", "thru_hole", "circle", (0, 0), 0, pth % (b.net("HV3"), "HV3")),
                                   ("2", "thru_hole", "circle", (4, 0), 0, pth % (b.net("LV7"), "LV7"))])
    return b


def creep_vias():
    """Vias as conductors (on every layer they span), against a track."""
    b = creep_board("creep_vias", HV_RULE)
    b.via(10, 10, 0.8, 0.4, "HV")
    b.track(5, 14, 15, 14, 0.2, "F.Cu", "LV")   # 4 - 0.4 - 0.1 = 3.5
    return b


def creep_block():
    """A track of a third net between two pads: KiCad's paths may not cross a track's centre line
    and only bend at board edges and the two nets' copper, so it finds the way round the
    board edge or none; the physical surface crosses the track for free."""
    b = creep_board("creep_block", HV_RULE.replace("6mm", "30mm"), outline=(0, 0, 40, 30))
    smd_pad(b, "P1", 20, 10, 1, 1, "HV")
    smd_pad(b, "P2", 20, 20, 1, 1, "LV")
    b.track(5, 15, 35, 15, 0.2, "F.Cu", "GND")
    return b


def creep_severity():
    """A rule's severity labels its findings; a rule with severity ignore asks nothing."""
    dru = ("(rule warn (severity warning) (condition \"A.NetName == 'W*' || B.NetName == 'W*'\") (constraint creepage (min 6mm)))\n"
           "(rule quiet (severity ignore) (condition \"A.NetName == 'Q*' || B.NetName == 'Q*'\") (constraint creepage (min 6mm)))\n")
    b = creep_board("creep_severity", dru)
    b.track(5, 5, 15, 5, 0.2, "F.Cu", "W1").track(5, 10, 15, 10, 0.2, "F.Cu", "X1")
    b.track(25, 5, 35, 5, 0.2, "F.Cu", "Q1").track(25, 10, 35, 10, 0.2, "F.Cu", "X2")
    return b


def creep_arc_tracks():
    """Arc tracks as conductors: an arc bulging towards a straight track (1.3 mm), and two arcs
    bulging towards each other (1.8 mm). (KiCad 10.0.8 finds no path from a track to an arc
    when the track crosses the arc's whole circle, so an arc's ends facing a track aren't
    measured there: not a case for the comparison.)"""
    b = creep_board("creep_arc_tracks", HV_RULE)
    b.arc((5, 10), (10, 11.5), (15, 10), 0.2, "F.Cu", "HV1")
    b.track(5, 13, 15, 13, 0.2, "F.Cu", "LV1")
    b.arc((25, 10), (30, 11.5), (35, 10), 0.2, "F.Cu", "HV2")
    b.arc((25, 15), (30, 13.5), (35, 15), 0.2, "F.Cu", "LV2")
    return b


def creep_no_net():
    """Copper with no net is a net of its own for creepage (KiCad checks every pair of net codes,
    0 included)."""
    b = creep_board("creep_no_net", HV_RULE)
    b.track(5, 5, 15, 5, 0.2, "F.Cu", "HV")
    smd_pad(b, "P1", 10, 9, 1, 1, "")
    return b


# Cases from the review of pull request #16: each pins KiCad's answer where the first version of
# the check got it wrong or where it was only argued.

def creep_panel():
    """Two boards in one file, the same two nets on both: 9 mm apart on one board, 4 mm on the
    other. Each board is searched."""
    b = creep_board("creep_panel", HV_RULE, outline=(0, 0, 30, 30))
    b.raw('\t(gr_rect (start 40 0) (end 70 30) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    smd_pad(b, "P1", 5, 15, 1, 1, "HV")
    smd_pad(b, "P2", 15, 15, 1, 1, "LV")
    smd_pad(b, "P3", 50, 15, 1, 1, "HV")
    smd_pad(b, "P4", 55, 15, 1, 1, "LV")
    return b


def creep_round():
    """A round board drawn as two half-circle arcs, with a round cutout between two pads: the
    cutout is a hole in the board (round it, 5.10 mm), not a second board (5 mm straight)."""
    b = creep_board("creep_round", HV_RULE, outline=None)
    for start, mid, end in [((0, 15), (20, -5), (40, 15)), ((40, 15), (20, 35), (0, 15))]:
        b.raw('\t(gr_arc (start %g %g) (mid %g %g) (end %g %g) (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "%s"))' % (
            start + mid + end + (b.uuid(),)))
    b.raw('\t(gr_circle (center 20 15) (end 21 15) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    smd_pad(b, "P1", 17, 15, 1, 1, "HV")
    smd_pad(b, "P2", 23, 15, 1, 1, "LV")
    return b


def creep_max_only():
    """A later rule that matches and sets only a maximum leaves the earlier rule's minimum
    standing: 4.8 mm < 6 mm."""
    b = creep_board("creep_max_only", "(rule base (constraint creepage (min 6mm)))\n"
                                      "(rule cap (condition \"A.NetName == 'HV' || B.NetName == 'HV'\") (constraint creepage (max 10mm)))\n")
    b.track(5, 5, 15, 5, 0.2, "F.Cu", "HV").track(5, 10, 15, 10, 0.2, "F.Cu", "LV")
    return b


def creep_back_rule():
    """A rule for the back layer only, the two nets nearer on the front (1 mm, nothing asked)
    than on the back (4 mm < 6 mm): the back is checked on its own."""
    b = creep_board("creep_back_rule", '(rule back (layer "B.Cu") (constraint creepage (min 6mm)))\n', outline=(0, 0, 60, 30))
    smd_pad(b, "P1", 10, 15, 1, 1, "A")
    smd_pad(b, "P2", 12, 15, 1, 1, "B")
    smd_pad(b, "P3", 40, 15, 1, 1, "A", layer="B")
    smd_pad(b, "P4", 45, 15, 1, 1, "B", layer="B")
    return b


def creep_hole_track():
    """An unplated hole between two pads with a third net's track through its middle: the way
    round the hole crosses the track's centre line at the rim, which KiCad's paths may not."""
    b = creep_board("creep_hole_track", HV_RULE)
    smd_pad(b, "P1", 10, 15, 1, 1, "HV", shape="circle")
    smd_pad(b, "P2", 16, 15, 1, 1, "LV", shape="circle")
    b.footprint("H1", 13, 15, 0, [("", "np_thru_hole", "circle", (0, 0), 0, '(size 2 2) (drill 2) (layers "*.Cu" "*.Mask")')])
    b.track(13, 1, 13, 29, 0.2, "F.Cu", "GND")
    return b


def creep_kicad_arcs():
    """Arc tracks in KiCad's model, where KiCad 10.0.8's distance is not the surface one and
    --creepage-kicad reproduces it (kicad_creep.cpp; Lee's decision, PLAN section 3). From
    tools/parity_fuzz.py's seeds 119 and 174: a track crossing an arc's circle near its end
    (KiCad finds no path, though the copper is 0.13 mm apart), and two arcs whose rings face each
    other (KiCad 0.2244 mm, the copper 0.149 mm apart). Then a via inside an arc's ring, measured
    to the ring from inside. Copper that touches, which KiCad also measures its own way: two
    overlapping round pads (no path: KiCad's overlapping circles have none), two crossing tracks
    (no path: KiCad's candidate runs along a centre line), a track inside a round-rect pad (no
    path: KiCad holds the pad as its edges' strokes). A custom pad's stroked arc primitive,
    which KiCad measures as it does an arc track (seed 1744; under this 1 mm rule KiCad does
    find its 0.5994 mm). An unfilled circle in a custom pad, a whole ring 0.2 mm from a round
    pad. Round pads overlapping turned round rects, one with an inner rectangle of no height."""
    b = creep_board("creep_kicad_arcs", "(rule all (constraint creepage (min 1mm)))\n", outline=(0, 0, 60, 40))
    b.arc((14.367868, 12.468093), (16.176874, 12.670813), (17.41325, 14.00684), 0.25, "F.Cu", "A1")
    b.track(15.614796, 12.885524, 16.116525, 13.102012, 0.3, "F.Cu", "B1")
    b.arc((36.326071, 21.156619), (35.977563, 21.463079), (35.561056, 21.667767), 0.25, "F.Cu", "A2")
    b.arc((33.664774, 18.367487), (33.623601, 21.597953), (36.812317, 21.078626), 0.15, "F.Cu", "B2")
    b.arc((47.598076, 7.5), (48, 10), (47.598076, 12.5), 0.3, "F.Cu", "A3")
    b.via(47.2, 10, 0.4, 0.2, "B3")
    smd_pad(b, "P1", 10, 30, 1, 1, "A4", shape="circle")
    smd_pad(b, "P2", 10.9, 30, 1, 1, "B4", shape="circle")
    b.track(20, 30, 22, 30, 0.2, "F.Cu", "A5").track(21, 29, 21, 31, 0.2, "F.Cu", "B5")
    smd_pad(b, "P3", 30, 30, 4, 4, "A6", shape="roundrect", extra=" (roundrect_rratio 0.25)")
    b.track(29.5, 30, 30.5, 30, 0.2, "F.Cu", "B6")
    # A custom pad's stroked arc primitive, a SHAPE_ARC in KiCad like an arc track (parity_fuzz
    # seed 1744): KiCad finds no path to the track, the copper 0.5993 mm away.
    body = ('(size 0.4 0.4) (layers "F.Cu" "F.Mask") (options (clearance outline) (anchor circle))'
            ' (primitives (gr_poly (pts (xy -0.5 0.4) (xy 0.5 0.4) (arc (start 0.5 -0.3) (mid 0 -0.6) (end -0.5 -0.3)))'
            ' (width 0) (fill yes)) (gr_arc (start 0.3 0.3) (mid 0.8 0.7) (end 1.2 0.4) (width 0.15))) (net %d "A8")' % b.net("A8"))
    b.footprint("P5", 25, 10, 45, [("1", "smd", "custom", (0, 0), 0, body)])
    b.track(25.826508, 11.022826, 26.022826, 10.826508, 0.2, "F.Cu", "B8")
    # An unfilled circle in a custom pad: KiCad's SHAPE_ARC of 360 degrees from the circle's end
    # point, a whole ring, 0.2 mm from a round pad of another net.
    body = ('(size 0.4 0.4) (layers "F.Cu" "F.Mask") (options (clearance outline) (anchor circle))'
            ' (primitives (gr_circle (center 0 0) (end 2 0) (width 0.2) (fill no))) (net %d "A9")' % b.net("A9"))
    b.footprint("P6", 50, 30, 0, [("1", "smd", "custom", (0, 0), 0, body)])
    smd_pad(b, "P7", 47.5, 30, 0.4, 0.4, "B9", shape="circle")
    # A round pad overlapping a turned round-rect pad of another net (parity_fuzz seed
    # 103888923). A 1 x 0.5 mm round rect of ratio 0.5 has an inner rectangle of no height, and
    # KiCad adds none of its edges, so it reports the overlap, 0.1834 mm. Of ratio 0.4 the inner
    # rectangle is 0.1 mm high and its near edge 0.05 mm from the round pad, which KiCad reports.
    for ref, x, y, ratio, off, na, nb in (("P8", 10, 36, 0.5, 0.816575, "A10", "B10"), ("P10", 40, 36, 0.4, 0.85, "A11", "B11")):
        round_pad = '(size 1.5 1.5) (layers "F.Cu" "F.Mask") (net %d "%s")' % (b.net(na), na)
        rr = '(size 1 0.5) (layers "F.Cu" "F.Mask") (roundrect_rratio %g) (net %d "%s")' % (ratio, b.net(nb), nb)
        b.footprint(ref, x, y, 106.1, [("1", "smd", "circle", (0, 0), 0, round_pad), ("2", "smd", "roundrect", (0, off), 0, rr)])
    return b


def creep_renet(*, with_net_pad=True):
    """Nightly seed 103885465. The N1 pad is inside the blind via. It sets the net
    without changing the gap to D_N. KiCad must name the blind via N1 in the finding.
    The original case without the pad can give either N1 or HV2 in KiCad."""
    b = creep_board("creep_renet", "(rule c (condition \"A.Net != B.Net\") (constraint creepage (min 3mm)))\n",
                    inner=4)
    b.via(20.07, 15, 0.3, 0.1, "N1", ("In4.Cu", "B.Cu"), extra=" micro")
    b.via(20, 15, 0.45, 0.3, "HV2", ("In1.Cu", "B.Cu"), extra=" blind")
    b.via(18, 15, 0.6, 0.4, "D_N")
    if with_net_pad:
        pad = '(size 0.35 0.35) (layers "B.Cu" "B.Mask") (net %d "N1")' % b.net("N1")
        b.footprint("P1", 20, 15, 0, [("1", "smd", "circle", (0, 0), 0, pad)], back=True)
    return b


def edge_rect(b, x0, y0, x1, y1):
    """A rectangular cutout."""
    b.raw('\t(gr_rect (start %g %g) (end %g %g) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % (
        x0, y0, x1, y1, b.uuid()))


def edge_circle(b, x, y, r):
    """A round cutout."""
    b.raw('\t(gr_circle (center %g %g) (end %g %g) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % (
        x, y, x + r, y, b.uuid()))


def creep_target():
    """Found by the nightly parity run (issue #22, seed 103919167 and 18 more): where a rule has a
    condition, KiCad looks for connections up to the largest creepage of all the rules (3 mm
    here, for nets that aren't on this board), and which connections it draws depends on that
    limit: it leaves an arc's half width out when it sifts the shapes by distance. So the track
    0.0635 mm from the arc is found under this 0.1 mm rule. creep_target_alone has the same
    copper and no larger rule, and KiCad finds nothing."""
    return creep_target_board("creep_target", '(rule far (condition "A.NetName == \'HV*\'") (constraint creepage (min 3mm)))\n')


def creep_target_alone():
    """creep_target without its 3 mm rule: the limit is 0.1 mm and KiCad finds nothing."""
    return creep_target_board("creep_target_alone", "")


def creep_target_board(name, more):
    b = creep_board(name, '(rule near (condition "A.Net != B.Net") (constraint creepage (min 0.1mm)))\n' + more)
    b.arc((6.2, 5.4), (5.7629, 5.70147), (5.3, 5.3), 0.15, "F.Cu", "A")
    b.track(4.79663, 5.62225, 5.20337, 5.62225, 0.15, "F.Cu", "B")
    return b


def creep_edge_copper():
    """Copper beside and over a round cutout, a round unplated hole and a cutout's corner, as
    KiCad connects it to the wall (CU_SHAPE_*::Paths to BE_SHAPE_CIRCLE and BE_SHAPE_POINT;
    issue #22, seeds 103901753, 103906493 and 103929539). Two round pads 0.05 mm from a cutout of radius 3:
    their centres are 3.2 mm from its centre, over the 3 mm limit, so KiCad draws no tangent and
    finds no path, though the surface distance is about 2.4 mm. A via over the wall of a cutout:
    the tangent weighs 0. A track that ends inside an unplated hole: its sides still connect to
    the wall. A track over a cutout's corner: KiCad measures to the corner from inside the copper."""
    b = creep_board("creep_edge_copper", '(rule all (condition "A.Net != B.Net") (constraint creepage (min 3mm)))\n', outline=(0, 0, 60, 30))
    edge_circle(b, 8, 10, 3)
    smd_pad(b, "P1", 10.9002, 8.6476, 0.3, 0.3, "A1", shape="circle")
    smd_pad(b, "P2", 10.9002, 11.3524, 0.3, 0.3, "B1", shape="circle")
    edge_circle(b, 22, 10, 1.5)
    b.via(20.48, 10, 0.6, 0.3, "A2")
    b.via(22, 7.9, 0.6, 0.3, "B2")
    b.footprint("H1", 36, 10, 0, [("", "np_thru_hole", "circle", (0, 0), 0, '(size 1 1) (drill 1) (layers "*.Cu" "*.Mask")')])
    b.track(33, 10, 35.7, 10.1, 0.2, "F.Cu", "A3")
    b.via(36.9, 10.3, 0.4, 0.2, "B3")
    edge_rect(b, 48, 8, 50, 12)
    b.track(45, 8.05, 48.1, 8.05, 0.2, "F.Cu", "A4")
    b.track(50.3, 7, 53, 7, 0.2, "F.Cu", "B4")
    return b


def creep_edge_track():
    """Steps along the board's edge aren't blocked by tracks: KiCad makes the connections between
    points of the edge once for all layers, and tests them against no track. The path from HV to
    LV goes round a slot, along its long side, and a third net's track ends over that side."""
    b = creep_board("creep_edge_track", HV_RULE)
    edge_rect(b, 15, 10, 17, 13)
    b.track(14, 7, 14, 9.5, 0.2, "F.Cu", "HV")
    b.track(18, 9.5, 18, 13.5, 0.2, "F.Cu", "LV")
    b.track(16, 9, 16, 11, 0.2, "F.Cu", "GND")
    return b


def creep_round_rects():
    """Round-rect pads of ratio 0.5 beside round pads (issue #22, seed 103948442 and 5 more). The
    inner rectangle of a pad higher than wide has no width: KiCad holds two points and two
    straight strokes between them, and no stroke of no length at the ends. One wider than high
    keeps one at its first corner. The connections from a round pad that overlaps such an end by
    a little depend on those strokes: KiCad finds no path where 0.2 mm was reported."""
    b = creep_board("creep_round_rects", '(rule all (condition "A.Net != B.Net") (constraint creepage (min 1mm)))\n', outline=(0, 0, 60, 30))
    n = 0
    for y, (w, h) in ((8, (0.8, 1)), (16, (1, 0.8)), (24, (1, 0.5))):
        for x, dx, dy in ((6, 0, 0.3), (14, 0, -0.8983), (22, 0.3, 0), (30, -0.8983, 0), (38, 0, 0.7236), (46, 0.8983, 0)):
            n += 1
            smd_pad(b, "R%d" % n, x, y, w, h, "A%d" % n, shape="roundrect", extra=" (roundrect_rratio 0.5)")
            smd_pad(b, "C%d" % n, x + dx, y + dy, 0.8, 0.8, "B%d" % n, shape="circle")
    return b


def add_rotated_slot(b):
    b.footprint("H4", 40, 10, 200.5, [("", "np_thru_hole", "oval", (0, 0), 0, '(size 0.9 0.6) (drill oval 0.9 0.6) (layers "*.Cu" "*.Mask")')])
    b.track(39.8452, 9.922, 37.1213, 11.179, 0.25, "F.Cu", "A4")
    b.track(40.3312, 9.529, 40.5234, 9.759, 0.25, "F.Cu", "B4")


def creep_coarse_slot():
    """The slot width is 1 nm below max_error. Its polygon still blocks the path."""
    b = creep_board("creep_coarse_slot", '(rule all (condition "A.Net != B.Net") (constraint creepage (min 3mm)))\n',
                    outline=(35, 5, 45, 15))
    b.rules["max_error"] = 0.600001
    add_rotated_slot(b)
    return b


def creep_round_walls():
    """Copper over round walls (probe boards, plan item 21). KiCad tests the middle of each step
    against a polygon of the board, which is up to 5 um inside an unplated hole and up to 2.5 um to
    each side of a round cutout, and drops a crossing within 50 nm of a step's end. So where
    copper touches a wall, a step a few um long decides whether there is a path. Five pairs of
    nets: at a round hole, at two round cutouts, at a slot's side and at a slot's end."""
    b = creep_board("creep_round_walls", '(rule all (condition "A.Net != B.Net") (constraint creepage (min 3mm)))\n', outline=(0, 0, 60, 20))
    b.footprint("H1", 10, 10, 0, [("", "np_thru_hole", "circle", (0, 0), 0, '(size 2 2) (drill 2) (layers "*.Cu" "*.Mask")')])
    smd_pad(b, "P1", 9.3859, 9.5135, 0.8, 0.8, "A1", shape="circle")
    b.track(10.7899, 9.1379, 10.5678, 9.3395, 0.25, "F.Cu", "B1")
    edge_circle(b, 20, 10, 0.5)
    b.via(19.818, 10.6783, 0.4, 0.2, "A2")
    b.via(19.571, 9.5036, 0.8, 0.4, "B2")
    edge_circle(b, 30, 10, 1)
    b.via(28.922, 10.2041, 0.8, 0.4, "A3")
    b.via(30.8, 8.5644, 0.2, 0.1, "B3")
    add_rotated_slot(b)
    b.footprint("H5", 50, 10, 0, [("", "np_thru_hole", "oval", (0, 0), 0, '(size 2.3 2) (drill oval 2.3 2) (layers "*.Cu" "*.Mask")')])
    smd_pad(b, "P5", 50.4404, 10.851, 1, 0.5, "A5", shape="roundrect", angle=30, extra=" (roundrect_rratio 0.5)")
    b.track(49.2904, 11.055, 49.3046, 10.756, 0.25, "F.Cu", "B5")
    return b


def creep_fine_walls():
    """The same walls with a project tolerance of 1 um instead of the default 5 um."""
    b = creep_round_walls()
    b.name = "creep_fine_walls"
    b.rules["max_error"] = 0.001
    return b


def net_limits(*limits):
    """A creepage rule for each net A1, A2, ..."""
    return "".join("(rule end%d (condition \"A.NetName == 'A%d' || B.NetName == 'A%d'\") "
                   '(constraint creepage (min %smm)))\n' % (n, n, n, limit) for n, limit in enumerate(limits, 1))


def creep_slot_limits():
    """Three rotated slots. Rounding the centres of the end arcs changes each decision."""
    b = creep_board("creep_slot_limits", net_limits("2.4898", "1.5363", "0.2906"), outline=(0, 0, 200, 160))
    for n, (x, y, angle, size) in enumerate(((110, 30, 30, "3 1"), (30, 90, 30, "4 2"), (170, 150, 200.5, "2 1")), 1):
        body = '(size %s) (drill oval %s) (layers "*.Cu" "*.Mask")' % (size, size)
        b.footprint("H%d" % n, x, y, angle, [("", "np_thru_hole", "oval", (0, 0), 0, body)])
    smd_pad(b, "P1", 110.818, 29.3646, 0.8, 0.8, "A1", shape="circle")
    b.track(110.434, 30.9531, 113.312, 31.7999, 0.25, "F.Cu", "B1")
    b.via(29.8956, 88.6589, 0.2, 0.1, "A2")
    b.via(31.6405, 88.8332, 0.8, 0.4, "B2")
    b.via(170.963, 149.615, 0.4, 0.2, "A3")
    b.via(170.901, 150.499, 0.8, 0.4, "B3")
    return b


def creep_slot_sides():
    """Paths that leave a slot at an end of its straight side. KiCad has the sides and their ends as
    shapes of their own: the path goes along the side (1.9760 mm), or from the track to the side's
    end (1.0196 mm; 1.1209 mm without that end)."""
    b = creep_board("creep_slot_sides", net_limits("2", "1.05"), outline=(0, 0, 40, 20))
    b.footprint("H1", 10, 10, 30, [("", "np_thru_hole", "oval", (0, 0), 0, '(size 1.3 1) (drill oval 1.3 1) (layers "*.Cu" "*.Mask")')])
    b.via(8.717, 10.467, 0.2, 0.1, "A1")
    b.via(10.52, 9.4253, 0.2, 0.1, "B1")
    b.footprint("H2", 30, 10, 200.5, [("", "np_thru_hole", "oval", (0, 0), 0, '(size 0.9 0.6) (drill oval 0.9 0.6) (layers "*.Cu" "*.Mask")')])
    b.track(28.91645, 9.90733, 28.00295, 10.3142, 0.25, "F.Cu", "A2")
    b.via(30.3431, 9.6434, 0.8, 0.4, "B2")
    return b


def creep_small_cutouts():
    """Round cutouts of radius 0.3 mm with max_error 1 mm. KiCad's arc has no polygon when the radius
    is below half of max_error, so KiCad tests only the crossings of the wall: 0.5249 and 0.2553 mm
    (findings), and 0.8965 mm (none; 0.7192 mm where the wall is tested exactly)."""
    b = creep_board("creep_small_cutouts", net_limits("0.7", "0.3", "0.8"), outline=(0, 0, 60, 20))
    b.rules["max_error"] = 1.0
    for x in (10, 30, 50):
        edge_circle(b, x, 10, 0.3)
    b.track(10, 10.0394, 12.678, 8.6867, 0.1, "F.Cu", "A1")
    b.via(9.303, 10.3199, 0.8, 0.4, "B1")
    b.via(29.7682, 9.68655, 0.4, 0.2, "A2")
    smd_pad(b, "P2", 30.4439, 10.211, 0.8, 0.8, "B2", shape="circle", angle=30)
    b.via(50.281, 10.52, 0.4, 0.2, "A3")
    b.track(49.584, 9.801, 49.868, 9.9, 0.1, "F.Cu", "B3")
    return b


def creep_track_ends():
    """Steps that pass within a nanometre of a track's centre line, which blocks them (SEG::Intersects
    on whole nanometres, with no tolerance; nearest points are truncated). A path of 0 mm from a
    track's end to a round-rect pad (fuzz seed 104056804) and to a turned chamfered pad (seed
    104059010); a via that touches a track's side: no finding, because the step has no length and is
    in the track's box; two pads over a cutout, 0.3567 mm. Tracks that end on the right and on the
    left edge of a rect pad: KiCad's edges run round the rectangle, so the nearest point is exact on
    the right edge (a step of no length; the next path is 0.1079 mm, more than the limit) and 1 nm
    lower on the left edge (0 mm)."""
    b = creep_board("creep_track_ends", net_limits("0.3", "0.25", "0.3", "1", "0.1", "0.1"), outline=(0, 0, 50, 20))
    b.rules["max_error"] = 0.1

    def exact(short, full):  # each nanometre counts here, and %g keeps six digits
        assert short in b.items[-1]
        b.items[-1] = b.items[-1].replace(short, full)

    b.track(4.7124, 10.434735, 5.2876, 10.434735, 0.1, "F.Cu", "A1")
    exact(" 10.4347)", " 10.434735)")
    pth = '(size %g %g) (drill %g) (layers "*.Cu" "*.Mask")%s'  # no net, as in the seeds
    b.footprint("P1", 5, 10, 0, [("1", "thru_hole", "roundrect", (0, 0), 0, pth % (0.8, 1, 0.5, " (roundrect_rratio 0.1)"))], back=True)
    b.track(15, 10, 15.474069, 11.423116, 0.2, "F.Cu", "A2")
    exact("15.4741 11.4231", "15.474069 11.423116")
    chamfer = " (roundrect_rratio 0) (chamfer_ratio 0.2) (chamfer top_left bottom_right)"
    b.footprint("P2", 14.684719, 9.780153, 30.7, [("1", "thru_hole", "roundrect", (0, 0), 0, pth % (1, 0.7, 0.2, chamfer))])
    exact("14.6847 9.78015", "14.684719 9.780153")
    b.track(24.82, 9.76, 25.18, 10.24, 0.2, "F.Cu", "A3").via(25.3403, 9.8704, 0.5, 0.25, "B3")
    edge_circle(b, 45, 10, 0.3)
    smd_pad(b, "P5", 44.9894, 9.63321, 1, 0.5, "A4", angle=90)
    smd_pad(b, "P6", 45.0542, 9.98994, 1, 0.5, "B4", shape="oval", angle=90)
    for x, side, n in ((30, 1, 5), (38, -1, 6)):
        b.footprint("P%d" % (n + 2), x, 5, 90, [("1", "smd", "rect", (0, 0), 0, '(size 0.8 1) (layers "F.Cu" "F.Mask")')])
        b.track(x + side * 0.5, 5.23208, x + side * 2, 5.23208, 0.12, "F.Cu", "A%d" % n)
    return b


def creep_zero_tracks():
    """Tracks of no length (probe boards, plan item 21). KiCad holds one as a segment, not as a
    circle, and a segment's connections to a round wall, to a slot and to an arc track are others:
    no path past a round cutout, 1.2797 mm round a hole, 2.9474 mm round a slot, and no path to an
    arc 0.5 mm away."""
    b = creep_board("creep_zero_tracks", '(rule all (condition "A.Net != B.Net") (constraint creepage (min 3mm)))\n', outline=(0, 0, 50, 20))
    edge_circle(b, 10, 10, 1.5)
    b.track(9.4727, 7.8618, 9.4727, 7.8618, 0.1, "F.Cu", "A1")
    b.via(11.3032, 9.1082, 0.2, 0.1, "B1")
    b.footprint("H2", 20, 10, 0, [("", "np_thru_hole", "circle", (0, 0), 0, '(size 3 3) (drill 3) (layers "*.Cu" "*.Mask")')])
    b.track(21.6099, 9.99656, 21.6099, 9.99656, 0.25, "F.Cu", "A2")
    smd_pad(b, "P2", 20.8272, 11.0779, 0.8, 0.8, "B2", shape="circle")
    b.footprint("H3", 30, 10, 200.5, [("", "np_thru_hole", "oval", (0, 0), 0, '(size 2.3 2) (drill oval 2.3 2) (layers "*.Cu" "*.Mask")')])
    b.track(30.4685, 11.6822, 30.4685, 11.6822, 0.6, "F.Cu", "A3")
    b.via(28.2324, 9.2569, 0.8, 0.4, "B3")
    b.track(40.03, 9.7981, 40.03, 9.7981, 0.25, "F.Cu", "A4")
    b.arc((40.688, 10.1124), (40.457, 10.639), (39.888, 10.7285), 0.2, "F.Cu", "B4")
    return b


def track_precision():
    """These angles need full precision before formatting the result."""
    b = Board("track_precision", dru="""(version 1)
(rule all (constraint track_angle (min 120)))
(rule lower (condition "A.NetName == 'LOW'") (constraint track_angle (min 45)))
(rule upper (condition "A.NetName == 'HIGH'") (constraint track_angle (max 45)))
""")
    b.outline(0, 0, 85, 30)
    for i, (name, dx, dy) in enumerate([("UP", 0.5, 0.052583), ("DOWN", 0.5, 0.056327),
                                         ("TINY", 7, 0.000001), ("LOW", 5, 4.999956), ("HIGH", 5, 5.000044)]):
        x = 12 + i * 15
        b.track(x - 7, 10, x, 10, 0.2, "F.Cu", name)
        b.raw('\t(segment (start %d 10) (end %.6f %.6f) (width 0.2) (layer "F.Cu") '
              '(net %d) (uuid "%s"))' % (x, x - dx, 10 + dy, b.net(name), b.uuid()))
    return b


def track_directed():
    """Rounding the joint gives 26.565 degrees one way and 63.435 the other."""
    b = Board("track_directed", dru="""(version 1)
(rule both (condition "A.NetName == 'BOTH'") (constraint track_angle (min 120)))
(rule low (condition "A.NetName == 'LOW'") (constraint track_angle (min 45)))
(rule high (condition "A.NetName == 'HIGH'") (constraint track_angle (max 45)))
(rule neither (condition "A.NetName == 'NEITHER'") (constraint track_angle (max 90)))
""")
    b.outline(0, 0, 70, 30)
    for x, name in enumerate(("BOTH", "LOW", "HIGH", "NEITHER")):
        end = 12 + x * 15
        b.track(end - 7, 10, end, 10, 0.2, "F.Cu", name)
        b.raw('\t(segment (start %d 9.999999) (end %.1f 10.999999) (width 0.2) (layer "F.Cu") '
              '(net %d) (uuid "%s"))' % (end, end - 0.5, b.net(name), b.uuid()))
    return b


def track_half_turn():
    """The mid of an arc opposite an end. KiCad adds the turns from the start to the mid and from
    the mid to the end, each from -180 (not included) to 180 degrees. The last bit of the two
    directions decides if half a turn is 180 or -179.99999999999997, and so the length: one
    quarter or three quarters of the circle, or 0 or all of it when the start is also the end.
    No direction here is near a rounding tie, so each correct atan2 gives the same bit."""
    b = Board("track_half_turn", dru='''(version 1)
(rule len (constraint track_segment_length (max 8mm)))
''')
    b.outline(0, 0, 48, 60)
    for row, (dx, dy) in enumerate([(2.4, -1.7), (2.25, -2), (2.9, -0.4), (2.8, -1), (2.775, 1.275), (-2.4, 1.7)]):
        for column in range(4):
            x, y = 6 + 12 * column, 5 + 10 * row
            p, opposite, side, other = (x + dx, y + dy), (x - dx, y - dy), (x - dy, y + dx), (x + dy, y - dx)
            start, mid, end = [(p, opposite, side), (p, opposite, other), (side, p, opposite), (p, opposite, p)][column]
            b.raw('\t(arc (start %.6f %.6f) (mid %.6f %.6f) (end %.6f %.6f) (width 0.2) (layer "F.Cu") '
                  '(net %d) (uuid "%s"))' % (*start, *mid, *end, b.net("HALF"), b.uuid()))
    return b


def track_shape():
    """Item 53: the angle between two tracks that connect, and the length of each track and arc.

    The angle nets (ANG...) must not go under 90 degrees, the MAX nets not over 150, and the length
    nets (LEN...) must be 0.5 to 4 mm. Each net is one case; the comments give KiCad's answer."""
    b = Board("track_shape", dru='''(version 1)
(rule sharp (condition "A.NetName == 'ANG*' && B.NetName == 'ANG*'") (constraint track_angle (min 45*2)))
(rule straight (condition "A.NetName == 'MAX*'") (constraint track_angle (max 150)))
(rule soft (severity warning) (condition "A.NetName == 'ANG_WARN'") (constraint track_angle (min 90)))
(rule quiet (severity ignore) (condition "A.NetName == 'ANG_IGNORE'") (constraint track_angle (min 90)))
(rule back (layer "B.Cu") (condition "A.NetName == 'ANG_BACK'") (constraint track_angle (min 30)))
(rule len (condition "A.NetName == 'LEN*'") (constraint track_segment_length (min 0.5mm) (max 4mm)))
(rule pi (condition "A.NetName == 'LEN_PI*'") (constraint track_segment_length (max 3.141592mm)))
''')
    b.outline(-5, -5, 75, 65)

    def t(net, x0, y0, x1, y1, layer="F.Cu", w=0.2):
        # Every digit to the nanometre (Board.track keeps six).
        b.raw('\t(segment (start %.6f %.6f) (end %.6f %.6f) (width %g) (layer "%s") (net %d) (uuid "%s"))' % (
            x0, y0, x1, y1, w, layer, b.net(net), b.uuid()))

    def v(net, x, y, layer="F.Cu"):
        """Two tracks that leave (x, y) at 45 degrees to each other."""
        t(net, x, y, x + 3, y, layer)
        t(net, x + 3, y + 3, x, y, layer)

    def pad(net, x, y, shape, body, angle=0, kind="smd", at=(0, 0)):
        b.footprint(net, x - at[0], y - at[1], angle, [("1", kind, shape, at, 0, body + (
            ' (net %d "%s")' % (b.net(net), net) if kind != "np_thru_hole" else ""))])

    # Angles. Row 1: ends that meet.
    v("ANG_V", 0, 0)                                                   # 45: yes
    t("ANG_90", 6, 0, 9, 0), t("ANG_90", 9, 0, 9, 3)                   # 90: no
    t("ANG_89", 12, 0, 15, 0), t("ANG_89", 15, 0, 14.999999, 3)        # 89.99998: yes
    t("ANG_FOLD", 18, 0, 21, 0), t("ANG_FOLD", 19, 0, 24, 0)           # one on the other, 0: yes
    t("ANG_ON", 27, 0, 30, 0), t("ANG_ON", 30, 0, 33, 0)               # straight on, 180: no
    t("ANG_ZERO", 36, 0, 36, 0), t("ANG_ZERO", 36, 0, 39, 0)           # a track of no length, 90: no
    t("ANG_N1", 42, 0, 45, 0), t("ANG_N2", 45, 0, 42, 2)               # two nets: yes (and no short, see arc_touch)
    # Row 2: a track that meets another along its length, where KiCad's angle is its own.
    t("ANG_T", 0, 6, 6, 6), t("ANG_T", 3, 6, 5, 8)                     # 45: yes
    t("ANG_X", 9, 8, 15, 8), t("ANG_X", 11, 6, 13, 10)                 # 63.4: yes
    t("ANG_XO", 18, 8, 24, 8), t("ANG_XO", 22, 6, 20, 10)              # 116.6 less 90, 26.6: yes
    t("ANG_X90", 27, 8, 33, 8), t("ANG_X90", 30, 6, 30, 10)            # 90: no
    t("ANG_SIDE", 36, 8, 39, 8), t("ANG_SIDE", 39.05, 8, 38, 10)       # copper meets, centre lines don't: no
    t("ANG_LAYER", 42, 8, 45, 8), t("ANG_LAYER", 45, 8, 42, 10, "B.Cu")  # two layers: no
    # Row 3: arcs, a via and the other rules.
    b.arc((0, 14), (1, 13), (2, 14), 0.2, "F.Cu", "ANG_ARC"), t("ANG_ARC", 2, 14, 0, 16)  # an arc: no
    b.arc((6, 14), (8, 14), (9, 14), 0.2, "F.Cu", "ANG_FLAT"), t("ANG_FLAT", 9, 14, 7, 16)  # a straight one: yes
    b.arc((12, 14), (15, 14.0001), (18, 14), 0.2, "F.Cu", "ANG_NEAR")   # and one KiCad takes for straight
    t("ANG_NEAR", 18, 14, 16, 16)                                      # (its centre is 45 m away): yes
    b.via(21, 14, 0.6, 0.3, "ANG_VIA"), v("ANG_VIA", 21, 14)           # in a via: yes
    v("ANG_WARN", 27, 14), v("ANG_IGNORE", 33, 14)                     # a warning; not reported
    v("ANG_BACK", 39, 14), v("ANG_BACK", 45, 14, "B.Cu")               # F.Cu: yes; B.Cu has its own rule: no
    t("MAX_ON", 51, 14, 54, 14), t("MAX_ON", 54, 14, 57, 14)           # 180 > 150: yes
    t("MAX_V", 60, 14, 63, 14), t("MAX_V", 63, 14, 63, 17)             # 90: no
    # Rows 4 and 5: joints in pads, as KiCad's pad polygons have them.
    sq = '(size 1 1) (layers "F.Cu")'
    pad("ANG_PAD", 0, 22, "rect", sq), v("ANG_PAD", 0, 22)             # in the pad: no
    pad("ANG_PADB", 6, 22, "rect", '(size 1 1) (layers "B.Cu")'), v("ANG_PADB", 6, 22)  # the pad is on B.Cu: yes
    pad("ANG_OFF", 12, 22, "rect", '(size 1 1) (drill (offset 1 0)) (layers "F.Cu")')
    v("ANG_OFF", 12, 22)                                               # at the pad's position, off its copper: no
    pad("ANG_LEFT", 18.5, 22, "rect", sq), v("ANG_LEFT", 18, 22)       # on the left edge: no
    pad("ANG_RIGHT", 23.5, 22, "rect", sq), v("ANG_RIGHT", 24, 22)     # on the right edge: yes
    pad("ANG_TOP", 30, 22.5, "rect", sq), v("ANG_TOP", 30, 22)         # on the top edge: yes
    pad("ANG_BOTTOM", 36, 21.5, "rect", sq), v("ANG_BOTTOM", 36, 22)   # on the bottom edge: no
    pad("ANG_ROUND", 42, 22, "circle", sq), v("ANG_ROUND", 42.499, 22)  # in the circle, not in its polygon: yes
    pad("ANG_ROUND2", 48, 22, "circle", sq), v("ANG_ROUND2", 48.49, 22)  # in both: no
    pad("ANG_NPTH", 54, 22, "circle", '(size 1 1) (drill 1) (layers "*.Cu" "*.Mask")', kind="np_thru_hole")
    v("ANG_NPTH", 54, 22)                                              # in an unplated hole: no
    pad("ANG_TURN", 0, 30, "rect", '(size 2 1) (layers "F.Cu")', angle=30)
    v("ANG_TURN", 0.7, 30 - 0.4)                                       # in a turned pad: no
    pad("ANG_OVAL", 6, 30, "oval", '(size 2 1) (layers "F.Cu")', angle=20), v("ANG_OVAL", 6.9, 30 - 0.2)  # no
    pad("ANG_OVAL2", 13, 30, "oval", '(size 2 1) (layers "F.Cu")'), v("ANG_OVAL2", 13.999, 30)  # past its polygon: yes
    pad("ANG_RR", 19, 30, "roundrect", '(size 1 1) (layers "F.Cu") (roundrect_rratio 0.25)')
    v("ANG_RR", 19.45, 30.45)                                          # in the cut corner: yes
    pad("ANG_RR2", 25, 30, "roundrect", '(size 1 1) (layers "F.Cu") (roundrect_rratio 0.25)')
    v("ANG_RR2", 25.4, 30.4)                                           # inside it: no
    pad("ANG_CH", 31, 30, "roundrect", '(size 1 1) (layers "F.Cu") (roundrect_rratio 0) (chamfer_ratio 0.4) '
        '(chamfer bottom_right)'), v("ANG_CH", 31.35, 30.35)            # cut off by the chamfer: yes
    pad("ANG_TRAP", 37, 30, "trapezoid", '(size 1 1) (rect_delta 0 0.4) (layers "F.Cu")')
    v("ANG_TRAP", 37.45, 30.45)                                        # at the long side: no
    pad("ANG_TRAP2", 56, 30, "trapezoid", '(size 1 1) (rect_delta 0 0.4) (layers "F.Cu")')
    v("ANG_TRAP2", 56.45, 29.6)                                        # at the short side: yes
    custom = ('(size 0.6 0.6) (layers "F.Cu") (options (clearance outline) (anchor rect)) (primitives '
              '(gr_poly (pts (xy 0 0) (xy 2 0) (xy 2 1) (xy 0 1)) (width 0) (fill yes)))')
    pad("ANG_CUST", 44, 30, "custom", custom), v("ANG_CUST", 45.5, 30.5)  # in the primitive: no
    pad("ANG_CUST2", 50, 30, "custom", custom), v("ANG_CUST2", 51.5, 29.8)  # beside it: yes

    # Lengths. Row 6: at the limits, to the nanometre.
    t("LEN_MIN", 0, 40, 0.5, 40), t("LEN_MIN1", 3, 40, 3.499999, 40)   # no; yes
    t("LEN_MAX", 6, 40, 10, 40), t("LEN_MAX1", 12, 40, 16.000001, 40)  # no; yes
    t("LEN_DIAG", 20, 40, 22.4, 43.2), t("LEN_DIAG1", 25, 40, 27.4, 43.200001)  # 4: no; 4.0000008, truncated: no
    t("LEN_DIAG2", 30, 40, 32.4, 43.200002)                            # 4.0000016, 4.000001: yes
    t("LEN_ZERO", 36, 40, 36, 40)                                      # 0: yes
    # Row 7: arcs. The length is of the arc, dropped to whole nanometres.
    b.arc((0, 50), (1, 49), (2, 50), 0.2, "F.Cu", "LEN_PI")            # 3141592 nm, the maximum: no
    b.arc((6, 50), (7, 48.99), (8, 50), 0.2, "F.Cu", "LEN_PI1")        # 3.162 mm: yes
    b.arc((12, 50), (14, 50), (17, 50), 0.2, "F.Cu", "LEN_ARC1")       # straight, 5 mm: yes
    b.arc((20, 50), (21.6, 50.0001), (23.2, 50), 0.2, "F.Cu", "LEN_ARC2")  # nearly so, 3.2 mm: no
    # Three quarters of a turn, 11.78 mm. KiCad adds the turn from the start to the mid and that from
    # the mid to the end, each at most half a turn: with the mid near the end, it gets 3.927 mm.
    b.arc((30.5, 50), (26, 51.5), (28, 47.5), 0.2, "F.Cu", "LEN_ARC3")  # yes
    b.arc((38.5, 50), (34, 48.5), (36, 47.5), 0.2, "F.Cu", "LEN_ARC4")  # no
    t("FREE", 45, 50, 60, 50), v("FREE", 65, 50)                       # no rule: no
    return b


def parity_footprint(b, ref, x, y, pads, value="1k", lib_id="hyperdrc:R", fields=None, attr=""):
    """A footprint with a value and fields. pads: (number, net), 3 mm apart, or a whole pad after
    its (at ...) as a third element: (number, "kind shape", body)."""
    out = ['\t(footprint %s (layer "F.Cu") (uuid "%s") (at %g %g 0)' % (quote(lib_id), b.uuid(), x, y)]
    texts = {"Reference": ref, "Value": value, "Datasheet": "", "Description": ""}
    texts.update(fields or {})
    out += ['\t\t(property %s %s (at 0 -3 0) (layer "F.Fab") (hide yes) (uuid "%s") (effects (font (size 1 1))))' % (
        quote(k), quote(v), b.uuid()) for k, v in texts.items()]
    if attr:
        out.append("\t\t(attr %s)" % attr)
    for i, (number, net, *more) in enumerate(pads):
        shape, body = (net, more[0]) if more else ("smd rect", '(size 1 1) (layers "F.Cu" "F.Mask")%s' % (
            ' (net %d %s)' % (b.net(net), quote(net)) if net else ""))
        out.append('\t\t(pad %s %s (at %g 0 0) %s (uuid "%s"))' % (quote(number), shape, 3 * i, body, b.uuid()))
    b.items.append("\n".join(out + ["\t)"]))


def schematic_parity():
    """The board against its schematic (item 60): every finding of KiCad's schematic parity test,
    and next to each a case that must not be one."""
    b = Board("schematic_parity", severities={"footprint_filters_mismatch": "warning", "missing_footprint": "error"})
    b.outline(0, 0, 80, 80)
    ab = [("1", "A"), ("2", "B")]

    def part(ref, x, y, pads=ab, symbol=None, **kw):
        parity_footprint(b, ref, x, y, pads, **kw)
        if symbol is not None:
            sym = {"reference": ref, "value": "1k", "footprint": "hyperdrc:R", "pins": ab}
            sym.update(symbol)
            b.symbols.append(sym)
    b.symbols = []
    # Agrees: the same fields, and a datasheet "~", which KiCad takes for an empty one.
    part("R1", 5, 5, fields={"MPN": 'a "b" \\c', "Datasheet": "~"}, symbol={"fields": {"MPN": 'a "b" \\c'}})
    # One reference three times, in upper and lower case; a board-only one is no duplicate.
    part("R2", 5, 10, symbol={})
    part("R2", 15, 10)
    part("r2", 25, 10)
    part("R2", 35, 10, attr="board_only")
    # A symbol without a footprint; footprints without a symbol; a symbol that is not for the board.
    b.symbols.append({"reference": "R3", "value": "3k3", "footprint": "hyperdrc:R", "pins": ab})
    b.symbols.append({"reference": "R4", "value": "no footprint", "pins": ab})
    part("H1", 5, 15)
    part("H2", 15, 15, attr="exclude_from_bom board_only")
    part("H3", 25, 15, symbol={"on_board": False})
    # Value, footprint and both attributes; then attributes that agree.
    part("R5", 5, 20, value="2k2", lib_id="other:R", attr="smd dnp", symbol={"in_bom": False})
    part("R6", 15, 20, attr="exclude_from_bom dnp", symbol={"in_bom": False, "dnp": True})
    # A library name in other upper and lower case is another one.
    part("R7", 25, 20, lib_id="Hyperdrc:R", symbol={})
    # Footprint filters: none fits; one fits in other case; the library's name counts only for a
    # filter with a colon.
    part("R8", 5, 25, symbol={"filters": "C_* hyperdrc?R other:*"})
    part("R9", 15, 25, symbol={"filters": "C_* r"})
    part("R10", 25, 25, symbol={"filters": "HYPER*:?"})
    part("R11", 35, 25, symbol={"filters": "hyperdrc*"})
    # Fields: one missing; two that differ (KiCad reports the first); one only on the board.
    part("R12", 5, 30, symbol={"fields": {"MPN": "x"}})
    part("R13", 15, 30, fields={"MPN": "x", "Rating": "1 W"}, symbol={"fields": {"MPN": "y (z)", "Rating": "2 W"}})
    part("R14", 25, 30, fields={"Note": "board"}, symbol={})
    part("R15", 35, 30, fields={"Description": "x"}, symbol={"fields": {"Datasheet": "http://x"}})
    # Texts with variables: the netlist has them replaced, the board's own texts do not.
    part("R16", 45, 30, value="${REFERENCE} 1", fields={"MPN": "${VALUE}"},
         symbol={"value": "${REFERENCE} 1", "fields": {"MPN": "${VALUE}"}})
    # Nets: another net, no net, no such pin, no such pad (with a net, and without one).
    part("U1", 5, 40, [("1", "B"), ("2", ""), ("9", "A"), ("", "A"), ("8", "")],
         symbol={"pins": [("1", "A"), ("2", "B"), ("3", "C"), ("4", None)]})
    # Two pads of an unconnected pin; a pad of a no-connect pin with a net of its own name.
    part("U2", 25, 40, [("1", "unconnected-(U2-Pad1)"), ("1", "unconnected-(U2-Pad1)_1"), ("2", "unconnected-(U2-Pad2)")],
         symbol={"pins": [("1", NO_CONNECT), ("2", None)]})
    nc = '(size 1 1) (layers "F.Cu" "F.Mask") (net %d %s) (pintype "passive+no_connect")'
    part("U3", 45, 40, [("1", "smd rect", nc % (b.net("D_1"), quote("D_1"))), ("2", "D_1")],
         symbol={"pins": [("1", "D"), ("2", "D")]})
    # Stacked pins: each number has the pin's net, and the pin itself has no pad.
    part("U4", 5, 50, [("1", "A"), ("2", "A"), ("3", "B"), ("7", "C"), ("4", "C")],
         symbol={"pins": [("[1-3]", "A"), ("[5,7]", "C")]})
    # An unplated hole and a pad without copper have no number.
    hole = '(size 1 1) (drill 1) (layers "*.Cu" "*.Mask")'
    part("U5", 25, 50, [("1", "A"), ("2", "np_thru_hole circle", hole), ("3", "smd rect", '(size 1 1) (layers "F.Paste")')],
         symbol={"pins": [("1", "A"), ("3", "C")]})
    # Net names with an overbar and with a slash.
    part("U6", 45, 50, [("1", "~{RST}"), ("2", "A{slash}B")], symbol={"pins": [("1", "~{RST}"), ("2", "A{slash}B")]})
    return b


def schematic_parity_old():
    """A board file from before KiCad 6 (its last format that has every item's uuid): texts
    instead of fields, %R for the reference, overbars as ~RST~, "virtual" for a footprint that is
    not in the bill of materials. R1 agrees, R2 differs in that attribute only, and R3 has its
    nets the other way round."""
    b = Board("schematic_parity_old")

    def footprint(ref, x, value, attr, pads):
        lines = ['  (footprint "hyperdrc:R" (layer "F.Cu") (tedit 0) (tstamp "%s") (at %g 10)' % (b.uuid(), x)]
        lines += ['    (fp_text %s "%s" (at 0 %g) (layer "F.Fab") (effects (font (size 1 1))) (tstamp "%s"))' % (
            kind, text, y, b.uuid()) for kind, text, y in (("reference", ref, -3), ("value", value, 3), ("user", "%R", 5))]
        if attr:
            lines.append("    (attr %s)" % attr)
        lines += ['    (pad "%d" smd rect (at %g 0) (size 1 1) (layers "F.Cu" "F.Mask") (net %d "%s") (tstamp "%s"))' % (
            i + 1, 3 * i, b.net(net), net, b.uuid()) for i, net in enumerate(pads)]
        return "\n".join(lines + ["  )\n"])
    footprints = (footprint("R1", 5, "1k", "", ["~RST~", "GND"]) + footprint("R2", 15, "~V~1", "virtual", ["~RST~A", "GND"]) +
                  footprint("R3", 25, "%R x", "", ["GND", "~RST~"]))
    nets = "".join('  (net %d "%s")\n' % (i, n) for i, n in enumerate(b.nets))
    b.text = ('(kicad_pcb (version 20210108) (generator pcbnew)\n  (general (thickness 1.6))\n  (paper "A4")\n'
              '  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (39 "F.Mask" user) (44 "Edge.Cuts" user) (49 "F.Fab" user))\n'
              '  (setup (pad_to_mask_clearance 0))\n%s%s'
              '  (gr_rect (start 0 0) (end 40 20) (layer "Edge.Cuts") (width 0.05) (fill none) (tstamp "%s"))\n)\n') % (
                  nets, footprints, b.uuid())
    sym = {"value": "1k", "footprint": "hyperdrc:R"}
    b.symbols = [dict(sym, reference="R1", pins=[("1", "~{RST}"), ("2", "GND")]),
                 dict(sym, reference="R2", value="~{V}1", pins=[("1", "~{RST}A"), ("2", "GND")]),
                 dict(sym, reference="R3", value="${REFERENCE} x", pins=[("1", "~{RST}"), ("2", "GND")])]
    return b


REVIEW_CREEPAGE_BOARDS = [creep_panel, creep_round, creep_max_only, creep_back_rule, creep_hole_track, creep_kicad_arcs,
                          creep_renet, creep_target, creep_target_alone, creep_edge_copper, creep_edge_track, creep_round_rects,
                          creep_round_walls, creep_fine_walls, creep_coarse_slot, creep_slot_limits,
                          creep_slot_sides, creep_small_cutouts, creep_track_ends, creep_zero_tracks]

CREEPAGE_BOARDS = [creep_gap, creep_conditional, creep_slot, creep_round_slot, creep_npth, creep_npth_slot, creep_notch, creep_arcs,
                   creep_pads, creep_layers, creep_vias, creep_block, creep_severity, creep_arc_tracks,
                   creep_no_net] + REVIEW_CREEPAGE_BOARDS

def edge(b, shape, body, kind="gr"):
    """A graphic on Edge.Cuts; with kind "fp", returned for a footprint's `extra`."""
    text = '(%s_%s %s (stroke (width 0.05) (type solid)) (layer "Edge.Cuts") (uuid "%s"))' % (kind, shape, body, b.uuid())
    return text if kind == "fp" else b.raw("\t" + text)


def loop(b, pts, close=True):
    """Lines on Edge.Cuts through the points."""
    for (x0, y0), (x1, y1) in zip(pts, pts[1:] + (pts[:1] if close else [])):
        edge(b, "line", "(start %.6f %.6f) (end %.6f %.6f)" % (x0, y0, x1, y1))


def edge_texts(b):
    """Every kind of text KiCad looks for on Edge.Cuts, at x 65 to 95: on the board, and in a
    footprint turned by 30 degrees."""
    on = '(layer "Edge.Cuts") (uuid "%s")'
    font = "(effects (font (size 1 1) (thickness 0.15)))"
    b.raw('\t(gr_text "t" (at 65 5 45) %s %s)' % (on % b.uuid(), font))
    b.raw('\t(gr_text_box "b" (start 70 5) (end 76 9) (margins 1 1 1 1) %s %s (border yes) (stroke (width 0.1) (type solid)))' % (
        on % b.uuid(), font))
    b.raw('\t(dimension (type aligned) %s (pts (xy 65 15) (xy 75 15)) (height 2)'
          ' (gr_text "10" (at 70 16) (layer "Edge.Cuts") (uuid "%s") %s)'
          ' (format (prefix "") (suffix "") (units 3) (units_format 1) (precision 4))'
          ' (style (thickness 0.1) (arrow_length 1.27) (text_position_mode 0) (extension_height 0.58) (extension_offset 0.5)))' % (
              on % b.uuid(), b.uuid(), font))
    line = "(stroke (width 0.1) (type solid))"
    cells = " ".join('(table_cell "c" (start %g 20) (end %g 23) (margins 1 1 1 1) (span 1 1) (layer "Edge.Cuts") (uuid "%s") %s)' % (
        x, x + 5, b.uuid(), font) for x in (65, 70))
    b.raw('\t(table (column_count 2) %s (border (external yes) (header yes) %s) (separators (rows yes) (cols yes) %s)'
          ' (column_widths 5 5) (row_heights 3) (cells %s))' % (on % b.uuid(), line, line, cells))
    b.raw('\t(barcode (at 88 8 0) (layer "Edge.Cuts") (size 3 3) (text "b") (text_height 1) (type qr) (ecc_level L)'
          ' (hide no) (knockout no) (margins 0 0) (uuid "%s"))' % b.uuid())
    fields = " ".join('(property "%s" "v" (at %g %g 0) (layer "Edge.Cuts")%s (uuid "%s") %s)' % (
        name, x, y, hide, b.uuid(), font) for name, x, y, hide in (("Value", 1, 3, ""), ("Mine", 1, 4, " (hide yes)")))
    b.footprint("T1", 80, 30, 30, [], extra=" ".join([
        fields,
        '(fp_text user "u" (at 0 5 0) %s %s)' % (on % b.uuid(), font),
        '(fp_text_box "b" (start 1 6) (end 6 9) (margins 1 1 1 1) %s %s (border no) (stroke (width 0.1) (type solid)))' % (
            on % b.uuid(), font)]))


def outline_faults():
    """Item 54: a closed outline whose corner has a 5 um gap (joined, no finding), and in it loops
    with one fault each: open by 1 mm and by 11 um, crossing themselves, doubled, too small; two
    rectangles and a rectangle and a circle that cross; a footprint's own open outline and one
    that is closed; a lone arc. And text on Edge.Cuts."""
    b = Board("outline_faults")
    loop(b, [(0, 0), (100, 0), (100, 60), (0, 60), (0, 0.005)], close=False)
    loop(b, [(5, 5), (15, 5), (15, 12), (5, 12), (5, 6)], close=False)
    loop(b, [(20, 5), (30, 5), (30, 12), (20, 12), (20, 5.011)], close=False)
    loop(b, [(35, 5), (45, 12), (45, 5), (35, 12)])
    loop(b, [(50, 5), (60, 5), (60, 12), (50, 12)])
    edge(b, "line", "(start 50 5) (end 60 5)")
    edge(b, "rect", "(start 5 20) (end 15 30) (fill no)")
    edge(b, "rect", "(start 10 25) (end 20 35) (fill no)")
    edge(b, "rect", "(start 25 20) (end 35 30) (fill no) (radius 2)")
    edge(b, "circle", "(center 35 25) (end 37 25) (fill no)")
    edge(b, "circle", "(center 45 25) (end 45.0005 25) (fill no)")
    edge(b, "arc", "(start 50 25) (mid 55 20) (end 60 25)")
    edge(b, "poly", "(pts (xy 5 40) (xy 15 50) (xy 15 40) (xy 5 50)) (fill no)")
    edge(b, "curve", "(pts (xy 22 40) (xy 22 50) (xy 32 50) (xy 32 40))")
    edge(b, "line", "(start 32 40) (end 22 40)")
    b.footprint("J1", 42, 45, 30, [], extra=" ".join(
        edge(b, "line", "(start %g %g) (end %g %g)" % line, "fp") for line in ((0, 0, 5, 0), (5, 0, 5, 5))))
    b.footprint("J2", 56, 45, 45, [], extra=edge(b, "rect", "(start -2 -1) (end 2 1) (fill no)", "fp"))
    edge_texts(b)
    return b


def outline_cross():
    """Item 54: contours that cross themselves, on a board where every loop is closed: KiCad looks
    for this only then. A loop of lines, a polygon, and a curve closed by a line in a footprint;
    and beside them a ring in a slot in the board, which is no fault."""
    b = Board("outline_cross")
    b.outline(0, 0, 60, 40)
    loop(b, [(5, 5), (15, 12), (15, 5), (5, 12)])
    edge(b, "poly", "(pts (xy 20 5) (xy 30 12) (xy 30 5) (xy 20 12)) (fill no)")
    edge(b, "rect", "(start 35 5) (end 55 15) (fill no) (radius 3)")
    edge(b, "circle", "(center 45 10) (end 48 10) (fill no)")
    b.footprint("J1", 20, 30, 45, [], extra=" ".join([
        edge(b, "curve", "(pts (xy 0 0) (xy 12 8) (xy -6 8) (xy 6 0))", "fp"), edge(b, "line", "(start 0 0) (end 6 0)", "fp")]))
    return b


def edge_areas():
    """Copper well inside graphics on Edge.Cuts: KiCad measures the edge clearance to a solid one's
    whole area (a polygon, circle or rectangle, with a pad, track, via and zone fill in them, and
    a footprint's own), and to the lines of one that is hatched or not filled. And a rectangle's
    rounded corner."""
    b = Board("edge_areas")
    b.outline(0, 0, 60, 40)
    edge(b, "poly", "(pts (xy 5 5) (xy 15 5) (xy 15 15) (xy 5 15)) (fill yes)")
    smd_pad(b, "U1", 10, 10, 1, 1, "A")
    edge(b, "poly", "(pts (xy 20 5) (xy 30 5) (xy 30 15) (xy 20 15)) (fill no)")
    b.via(25, 10, 0.8, 0.4, "A")
    edge(b, "circle", "(center 40 10) (end 45 10) (fill yes)")
    b.track(38, 10, 42, 10, 0.25, "F.Cu", "A")
    edge(b, "rect", "(start 5 20) (end 15 30) (fill yes)")
    b.via(10, 25, 0.8, 0.4, "A")
    edge(b, "rect", "(start 20 20) (end 30 30) (fill hatch)")
    b.track(24, 25, 26, 25, 0.25, "F.Cu", "A")
    edge(b, "circle", "(center 40 25) (end 45 25) (fill yes)")
    pts = "(pts (xy 38 23) (xy 42 23) (xy 42 27) (xy 38 27))"
    b.raw('\t(zone (net %d) (net_name "A") (layer "B.Cu") (uuid "%s") (hatch edge 0.5) (connect_pads (clearance 0.2))'
          ' (min_thickness 0.25) (filled_areas_thickness no) (fill yes) (polygon %s) (filled_polygon (layer "B.Cu") %s))' % (
              b.net("A"), b.uuid(), pts, pts))
    edge(b, "rect", "(start 45 28) (end 57 38) (fill no) (radius 4)")
    b.via(46.3, 29.3, 0.8, 0.4, "A")          # on a corner's arc, 0.9 mm from the sides
    b.footprint("J1", 53, 20, 30, [("1", "smd", "rect", (0, 0), 0, '(size 0.4 0.4) (layers "F.Cu") (net %d "A")' % b.net("A"))],
                extra=edge(b, "poly", "(pts (xy -3 -2) (xy 3 -2) (xy 0 4)) (fill yes)", "fp"))
    return b


def outline_none():
    """Item 54: a board without an outline is one finding about the board; text on the layer is
    not an outline."""
    b = Board("outline_none")
    b.track(10, 10, 30, 10, 0.25, "F.Cu", "A")
    b.raw('\t(gr_text "t" (at 20 20) (layer "Edge.Cuts") (uuid "%s") (effects (font (size 1 1) (thickness 0.15))))' % b.uuid())
    return b


BOARDS = [kicad_limits, via_over_via, arc_touch, colocated, custom_rules, pad_shapes, padstacks, footprint_faults,
          pad_rules, pad_holes, via_types, uvia_default_unset, uvia_no_classes,
          codex_pins, cw_arcs, touching, short_severity, short_ignored, layer_severity, crossing_no_shorts, crossing_no_holes,
          fuzz_found, no_hole_to_hole, hole_spacing_limit,
          arc_centres, turned_pads, net_of_group, track_shape, track_directed, track_precision, track_half_turn,
          rule_members, group_number, group_property, group_literal, schematic_parity, schematic_parity_old,
          outline_faults, outline_cross, outline_none, edge_areas] + CREEPAGE_BOARDS


def stable_uuids(text, given, name):
    """KiCad's saved board with the uuids KiCad made up itself (for footprint properties the
    input lacks, new on every save) replaced by ones derived from the board name and their
    order, so the file is the same every time it is written. Uuids in `given`, the text KiCad
    was given, are kept."""
    import re
    keep = set(re.findall(r'\(uuid "([^"]+)"\)', given))
    made = {}

    def stable(m):
        u = m.group(1)
        if u in keep:
            return m.group(0)
        if u not in made:
            made[u] = str(uuid.uuid5(NAMESPACE, "%s/kicad/%d" % (name, len(made) + 1)))
        return '(uuid "%s")' % made[u]
    return re.sub(r'\(uuid "([^"]+)"\)', stable, text)


def zone(b, net, layer, pts, priority=0, clearance=0.2, name=None, teardrop=False):
    """A copper pour (unfilled: zones_board has KiCad fill it), on one layer or a list of them."""
    on = '(layer "%s")' % layer if isinstance(layer, str) else "(layers %s)" % " ".join('"%s"' % l for l in layer)
    extra = (' (name "%s")' % name if name else "") + (" (attr (teardrop (type padvia)))" if teardrop else "")
    body = " ".join("(xy %g %g)" % p for p in pts)
    b.items.append('\t(zone (net %d) (net_name "%s") %s (uuid "%s")%s (hatch edge 0.5) (priority %d)'
                   ' (connect_pads (clearance %g)) (min_thickness 0.25) (filled_areas_thickness no)'
                   ' (fill (thermal_gap 0.5) (thermal_bridge_width 0.5)) (polygon (pts %s)))' % (
                       b.net(net), net, on, b.uuid(), extra, priority, clearance, body))


def zones_board():
    """Item 7: zone fills. KiCad fills the pours (kicad-cli --refill-zones --save-board), then
    items are added on top of the fills without refilling, and the edge clearance is raised:
    a track and a via over a pour (clearance and hole clearance), a track 0.1 mm from a fill,
    a no-net track over a no-net pour (checked), a track of the pour's net (not), a copy of a
    fill on another net overlapping the first (edges close: clearance), another wholly inside a
    pour of another net (no edges near: KiCad doesn't report it), and every fill 0.5 mm from the
    outline against a 0.8 mm edge clearance (one finding per zone)."""
    import shutil
    import subprocess
    import tempfile
    kicad = shutil.which("kicad-cli")
    out = os.path.join(HERE, "zones.kicad_pcb")
    if not kicad:
        print("kicad-cli not found: zones.kicad_pcb left as it is")
        return
    b = Board("zones", inner=2, rules={"min_copper_edge_clearance": 0.5, "min_hole_clearance": 0.25})
    b.outline(0, 0, 60, 40)
    zone(b, "GND", "F.Cu", [(0, 0), (30, 0), (30, 40), (0, 40)])
    zone(b, "", "B.Cu", [(0, 0), (30, 0), (30, 40), (0, 40)])
    zone(b, "VCC", "In1.Cu", [(32, 2), (58, 2), (58, 38), (32, 38)], clearance=0.5)
    zone(b, "GND", "In2.Cu", [(32, 2), (44, 2), (44, 38), (32, 38)])
    b.track(5, 5, 15, 5, 0.2, "F.Cu", "GND")          # the pour's own net
    with tempfile.TemporaryDirectory() as tmp:
        b.write(tmp)
        subprocess.run([kicad, "pcb", "drc", "--refill-zones", "--save-board", "-o", os.path.join(tmp, "r.json"),
                        os.path.join(tmp, "zones.kicad_pcb")], check=True, capture_output=True)
        with open(os.path.join(tmp, "zones.kicad_pcb"), encoding="utf-8") as f:
            text = stable_uuids(f.read(), b.pcb(), "zones")
    import re
    extra = []
    def track(x0, y0, x1, y1, layer, n, uid):
        extra.append('\t(segment (start %g %g) (end %g %g) (width 0.2) (layer "%s") (net "%s") (uuid "%s"))' % (x0, y0, x1, y1, layer, n, uid))
    track(10, 20, 20, 20, "F.Cu", "SIG", "00000000-0000-4000-8000-0000000000a1")      # over the GND pour
    extra.append('\t(via (at 20 20) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net "SIG") (uuid "00000000-0000-4000-8000-0000000000a2"))')
    track(10, 10, 20, 10, "B.Cu", "", "00000000-0000-4000-8000-0000000000a3")         # no net over the no-net pour
    track(31.1, 5, 31.1, 35, "In1.Cu", "SIG", "00000000-0000-4000-8000-0000000000a4")  # beside the VCC fill
    # A copy of the In2.Cu GND fill on another net, shifted 6 mm: the fills overlap.
    m = re.search(r'\t\(zone\n\t\t\(net "GND"\)\n\t\t\(layer "In2.Cu"\).*?\n\t\)\n', text, re.S)
    copy = m.group(0).replace('(net "GND")', '(net "AUX")', 1)
    copy = re.sub(r'\(uuid "[^"]+"\)', '(uuid "00000000-0000-4000-8000-0000000000a5")', copy, count=1)
    copy = re.sub(r'\(xy ([-\d.]+) ([-\d.]+)\)', lambda q: "(xy %s %s)" % (round(float(q.group(1)) + 6, 6), q.group(2)), copy)
    extra.append(copy.rstrip("\n"))
    # A small pour of another net inside the VCC fill, far from its edges.
    extra.append('\t(zone (net "AUX2") (layer "In1.Cu") (uuid "00000000-0000-4000-8000-0000000000a6") (hatch edge 0.5) '
                 '(priority 5) (connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no) (fill yes) '
                 '(polygon (pts (xy 50 15) (xy 52 15) (xy 52 17) (xy 50 17))) '
                 '(filled_polygon (layer "In1.Cu") (pts (xy 50 15) (xy 52 15) (xy 52 17) (xy 50 17))))')
    text = text.rstrip().rstrip(")") + "\n" + "\n".join(extra) + "\n)\n"
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    b.rules["min_copper_edge_clearance"] = 0.8
    with open(os.path.join(HERE, "zones.kicad_pro"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(b.project(), f, indent=2)
        f.write("\n")


def rule_area(b, name, layers, pts, tracks=True, vias=True, pads=True, pours=True, footprints=True, keepout=True):
    """A rule area; with keepout, the items it bars (True: not allowed)."""
    body = " ".join("(xy %g %g)" % p for p in pts)
    flag = lambda bar: "not_allowed" if (bar and keepout) else "allowed"
    b.items.append('\t(zone (net 0) (net_name "") (layers %s) (uuid "%s") (name "%s") (hatch edge 0.5)'
                   ' (connect_pads (clearance 0)) (min_thickness 0.25) (filled_areas_thickness no)'
                   ' (keepout (tracks %s) (vias %s) (pads %s) (copperpour %s) (footprints %s))'
                   ' (placement (enabled no) (sheetname "")) (fill (thermal_gap 0.5) (thermal_bridge_width 0.5))'
                   ' (polygon (pts %s)))' % (" ".join('"%s"' % l for l in layers), b.uuid(), name, flag(tracks), flag(vias),
                                             flag(pads), flag(pours), flag(footprints), body))


def courtyard(b, x0, y0, x1, y1, side="F"):
    """A courtyard rectangle (footprint coordinates), for Board.footprint's extra."""
    return '(fp_rect (start %g %g) (end %g %g) (stroke (width 0.05) (type default)) (fill no) (layer "%s.CrtYd") (uuid "%s"))' % (
        x0, y0, x1, y1, side, b.uuid())


SMD = "(size 1 1) (layers \"$S.Cu\" \"$S.Mask\")"


def keepouts_board():
    """Item 8: rule areas that bar items (keepouts). KiCad fills the pours first (the In1.Cu
    pour avoids the keepout that bars pours), then a stale fill reaching into it is added.
    Tracks: one crossing a track keepout (barred), one whose copper ends exactly on its outline
    and one on another layer (not). Vias: through and blind vias in a via keepout on In1.Cu
    (barred), one beside it whose copper just touches it (not). Pads: an SMD pad in a pad
    keepout (barred), one touching it (not). Footprints: a footprint whose courtyard reaches into
    a footprint keepout (barred), one on the back (the keepout is on F.Cu only: not), and a
    footprint's own keepout, which bars other footprints but never its own."""
    import shutil
    import subprocess
    import tempfile
    kicad = shutil.which("kicad-cli")
    out = os.path.join(HERE, "keepouts.kicad_pcb")
    if not kicad:
        print("kicad-cli not found: keepouts.kicad_pcb left as it is")
        return
    b = Board("keepouts", inner=2)
    b.outline(0, 0, 100, 60)
    rule_area(b, "no_tracks", ["F.Cu"], [(5, 5), (15, 5), (15, 15), (5, 15)], vias=False, pads=False, pours=False, footprints=False)
    b.track(2, 10, 18, 10, 0.2, "F.Cu", "A")      # crosses it
    b.track(2, 4.9, 18, 4.9, 0.2, "F.Cu", "B")    # its copper ends on the outline
    b.track(2, 12, 18, 12, 0.2, "B.Cu", "C")      # another layer
    rule_area(b, "no_vias", ["In1.Cu"], [(25, 5), (35, 5), (35, 15), (25, 15)], tracks=False, pads=False, pours=False, footprints=False)
    b.via(28, 8, 0.6, 0.3, "D")                                       # through: reaches In1.Cu
    b.via(32, 12, 0.6, 0.3, "E", layers=("F.Cu", "In1.Cu"), extra=" blind")
    b.via(35.3, 10, 0.6, 0.3, "F")                                    # copper touches the outline
    rule_area(b, "no_pads", ["F.Cu"], [(45, 5), (55, 5), (55, 15), (45, 15)], tracks=False, vias=False, pours=False, footprints=False)
    b.footprint("R1", 50, 10, 0, [("1", "smd", "rect", (0, 0), 0, SMD + ' (net "G")'),
                                  ("2", "smd", "rect", (5.5, 0), 0, SMD + ' (net "H")')])   # pad 2 touches it
    rule_area(b, "no_fp", ["F.Cu"], [(65, 5), (75, 5), (75, 15), (65, 15)], tracks=False, vias=False, pads=False, pours=False)
    b.footprint("U1", 64, 10, 0, [("1", "smd", "rect", (-3, 0), 0, SMD)], extra=courtyard(b, -4, -1, 2, 1))
    b.footprint("U2", 70, 18, 0, [("1", "smd", "rect", (0, 0), 0, SMD)], back=True, extra=courtyard(b, -2, -4, 2, 0, "B"))
    # A footprint with a keepout of its own that bars footprints, and another reaching into it.
    own = ('(zone (net 0) (net_name "") (layers "F.Cu") (uuid "%s") (hatch edge 0.5) (connect_pads (clearance 0))'
           ' (min_thickness 0.25) (filled_areas_thickness no)'
           ' (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints not_allowed))'
           ' (placement (enabled no) (sheetname "")) (fill (thermal_gap 0.5) (thermal_bridge_width 0.5))'
           ' (polygon (pts (xy 82 8) (xy 88 8) (xy 88 12) (xy 82 12))))' % b.uuid())
    b.footprint("U3", 85, 10, 0, [("1", "smd", "rect", (0, 0), 0, SMD)], extra=courtyard(b, -3, -2, 3, 2) + " " + own)
    b.footprint("U4", 85, 15, 0, [("1", "smd", "rect", (0, 0), 0, SMD)], extra=courtyard(b, -2, -4, 2, 1))
    # Pours: In1.Cu around a keepout that bars them; KiCad's fill leaves it out.
    rule_area(b, "no_pour", ["In2.Cu"], [(20, 30), (40, 30), (40, 50), (20, 50)], tracks=False, vias=False, pads=False, footprints=False)
    zone(b, "GND", "In2.Cu", [(10, 25), (50, 25), (50, 55), (10, 55)])
    zone(b, "GND", "B.Cu", [(60, 25), (90, 25), (90, 55), (60, 55)])
    with tempfile.TemporaryDirectory() as tmp:
        b.write(tmp)
        subprocess.run([kicad, "pcb", "drc", "--refill-zones", "--save-board", "-o", os.path.join(tmp, "r.json"),
                        os.path.join(tmp, "keepouts.kicad_pcb")], check=True, capture_output=True)
        with open(os.path.join(tmp, "keepouts.kicad_pcb"), encoding="utf-8") as f:
            text = stable_uuids(f.read(), b.pcb(), "keepouts")
    # A pour filled before the keepout was drawn: its fill runs into it.
    extra = ['\t(zone (net "GND") (layer "In2.Cu") (uuid "00000000-0000-4000-8000-0000000000b1") (hatch edge 0.5) '
             '(connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no) (fill yes) '
             '(polygon (pts (xy 15 45) (xy 25 45) (xy 25 52) (xy 15 52))) '
             '(filled_polygon (layer "In2.Cu") (pts (xy 15 45) (xy 25 45) (xy 25 52) (xy 15 52))))']
    text = text.rstrip().rstrip(")") + "\n" + "\n".join(extra) + "\n)\n"
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    with open(os.path.join(HERE, "keepouts.kicad_pro"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(b.project(), f, indent=2)
        f.write("\n")


def area_rules():
    """Item 10: custom rules whose conditions ask about areas and courtyards. Pairs of tracks
    0.15 mm apart: inside the 'fast' area (relaxed to 0.1 mm: fine) and outside it (0.2 mm:
    too close); a track wholly inside 'fast' (enclosedByArea: 0.3 mm minimum width) and one
    crossing its outline (not enclosed); two tracks 0.3 mm apart in U1's courtyard (0.5 mm
    there); a via in the 'novia' area and a footprint whose courtyard reaches into 'nofp'
    (disallow rules); a via's hole in 'nohole'."""
    dru = """(version 1)
(rule fast (condition "A.intersectsArea('fast') && B.intersectsArea('fast')") (constraint clearance (min 0.1mm)))
(rule thick (condition "A.enclosedByArea('fast')") (constraint track_width (min 0.3mm)))
(rule under_u1 (condition "A.intersectsCourtyard('U1')") (constraint clearance (min 0.5mm)))
(rule no_via (condition "A.intersectsArea('novia')") (constraint disallow via))
(rule no_fp (condition "A.intersectsArea('nofp')") (constraint disallow footprint))
(rule no_hole (condition "A.intersectsArea('nohole')") (constraint disallow hole))
"""
    b = Board("area_rules", inner=2, dru=dru)
    b.outline(0, 0, 100, 50)
    rule_area(b, "fast", ["F.Cu", "B.Cu"], [(5, 5), (25, 5), (25, 25), (5, 25)], keepout=False)
    b.track(8, 10, 20, 10, 0.2, "F.Cu", "A1").track(8, 10.35, 20, 10.35, 0.2, "F.Cu", "A2")   # inside: ok
    b.track(8, 30, 20, 30, 0.2, "F.Cu", "A3").track(8, 30.35, 20, 30.35, 0.2, "F.Cu", "A4")   # outside: too close
    b.track(10, 20, 30, 20, 0.25, "F.Cu", "A5")                                                # crosses the outline
    b.footprint("U1", 50, 15, 0, [("1", "smd", "rect", (-4, 0), 0, SMD)], extra=courtyard(b, -5, -3, 5, 3))
    b.track(48, 14, 54, 14, 0.2, "F.Cu", "B1").track(48, 14.5, 54, 14.5, 0.2, "F.Cu", "B2")   # 0.3 < 0.5 there
    rule_area(b, "novia", ["F.Cu", "B.Cu"], [(65, 5), (75, 5), (75, 15), (65, 15)], keepout=False)
    b.via(70, 10, 0.6, 0.3, "C1")
    b.via(70, 20, 0.6, 0.3, "C2")                                                               # outside
    rule_area(b, "nofp", ["F.Cu"], [(80, 5), (90, 5), (90, 15), (80, 15)], keepout=False)
    b.footprint("U2", 79, 10, 0, [("1", "smd", "rect", (-2, 0), 0, SMD)], extra=courtyard(b, -3, -2, 2, 2))
    rule_area(b, "nohole", ["F.Cu", "B.Cu"], [(65, 30), (75, 30), (75, 40), (65, 40)], keepout=False)
    b.via(70, 35, 0.6, 0.3, "C3")
    return b


EDGE = "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts'"
# The assertions board's rules: (name, condition, expression, the rest of the rule). A condition
# keeps each rule to items HyperDRC reads (the footprints' Reference fields are text).
ASSERTIONS = [
    ("holds", "A.Type == 'Via'", "A.Hole >= 0.3mm", ""),
    ("via_size", "A.Type == 'Via'", "A.Diameter >= 0.6mm", ""),
    ("via_width", "A.Type == 'Via'", "A.Width > 0mm", ""),                        # a via has no Width
    ("blank", "A.Type == 'Via'", "", ""),                                         # holds
    ("width", "A.Type == 'Track'", "A.Width >= 0.25mm", ""),
    ("any_width", "A.Type == 'Track'", "A.Width != null", ""),
    ("layer_ignored", "A.Type == 'Track'", "A.NetName == 'N1'", '(layer "In2.Cu") '),  # (layer) limits nothing
    ("warn", "A.Type == 'Track'", "A.NetClass == 'HV'", "(severity warning) "),
    ("excluded", "A.Type == 'Via' && A.Via_Type == 'Micro'", "A.NetName == 'X'", "(severity exclusion) "),
    ("ignored", "A.Type == 'Via'", "1 == 2", "(severity ignore) "),
    ("no_type", "A.NetClass == 'HV'", "A.Type == 'Track'", ""),                   # items of any type
    ("pad_layer", "A.Type == 'Pad'", "A.Layer == 'F.Cu'", ""),                    # the footprint's side
    ("pad_own_layer", "A.Type == 'Pad'", "L.Layer == 'F.Cu'", ""),                # F.Cu for every pad
    ("pad_number", "A.Type == 'Pad'", "A.Pad_Number == '1'", ""),
    ("pad_type", "A.Type == 'Pad'", "A.Pad_Type == 'SMD' || A.Pad_Shape == 'Circle'", ""),
    ("via_own_layer", "A.Type == 'Via'", "L.Layer == 'In*.Cu'", ""),              # its first layer
    ("via_layer", "A.Type == 'Via'", "A.Layer != 'F.Cu'", ""),                    # a via has no Layer
    ("on_layer", "A.Type == 'Via'", "A.existsOnLayer('B.Cu')", ""),
    ("absent_layer", "A.Type == 'Pad' || A.Type == 'Zone'", "A.existsOnLayer('In7.Cu')", ""),  # a pad on "*.Cu" is
    ("zone_layer", "A.Type == 'Zone'", "A.Layer == 'F.Cu'", ""),
    ("zone_not_layer", "A.Type == 'Zone'", "A.Layer != 'F.Cu'", ""),
    ("zone_silk", "A.Type == 'Zone' && A.Layer == 'F.Silkscreen'", "A.NetName == 'N1'", ""),
    ("zone_own_layer", "A.Type == 'Zone'", "L.Layer != 'F.Cu'", ""),
    ("zone_net", "A.Type == 'Zone'", "A.NetName == 'N1'", ""),
    ("edge_net", EDGE, "A.NetName == '' && A.Net == 0", ""),
    ("edge_class", EDGE, "A.NetClass != 'Default'", ""),
    ("edge_area", EDGE, "A.intersectsArea('af')", ""),
    ("edge_parent", EDGE, "A.memberOfFootprint('RF')", ""),
    ("fp_side", "A.Type == 'Footprint'", "A.Layer == 'F.Cu'", ""),
    ("fp_reference", "A.Type == 'Footprint'", "A.Reference == 'RF'", ""),
    ("fp_member", "A.Type == 'Footprint'", "A.memberOfFootprint('RF')", ""),      # not of itself
    ("fp_net", "A.Type == 'Footprint'", "A.NetName == ''", ""),                   # a footprint has no net
    ("fp_area", "A.Type == 'Footprint'", "A.intersectsArea('af')", ""),
    ("pad_member", "A.Type == 'Pad'", "A.memberOfFootprint('R*')", ""),
    ("pad_front", "A.Type == 'Pad'", "A.intersectsArea('af')", ""),
    ("pad_back", "A.Type == 'Pad'", "A.intersectsArea('ab')", ""),                # asked on F.Cu
    ("pad_both", "A.Type == 'Pad'", "A.intersectsArea('afb')", ""),
    ("pad_inside", "A.Type == 'Pad'", "A.enclosedByArea('ab')", ""),
    ("via_area", "A.Type == 'Via'", "A.intersectsArea('af')", ""),
    ("via_inside", "A.Type == 'Via'", "A.enclosedByArea('afb')", ""),
    ("track_area", "A.Type == 'Track'", "A.intersectsArea('af')", ""),
    ("track_inside", "A.Type == 'Track'", "A.enclosedByArea('af')", ""),
    ("courtyard", "A.Type == 'Pad'", "A.intersectsCourtyard('RB')", ""),
    ("front_courtyard", "A.Type == 'Pad'", "A.intersectsFrontCourtyard('RB')", ""),   # on RB's own side
    ("back_courtyard", "A.Type == 'Pad'", "A.intersectsBackCourtyard('RB')", ""),
    ("track_courtyard", "A.Type == 'Track'", "!A.intersectsCourtyard('R*')", ""),
    ("item_b", "A.Type == 'Via'", "B.Type != 'Via'", ""),                         # there is no item B
    ("pair", "A.Type == 'Track'", "A.inDiffPair('*')", ""),
    ("undefined", "A.Type == 'Track'", "A.Via_Type != 'Through'", ""),
    ("precedence", "A.Type == 'Via'", "A.NetName == 'X' && A.NetName == 'Y' || A.NetName == 'N1'", ""),
    ("string", "A.Type == 'Via' && A.Via_Type == 'Buried'", "'x'", ""),
    ("number", "A.Type == 'Via'", "-1", ""),
    ("same", "A.Type == 'Via'", "A.Via_Type != 'Buried'", ""),                   # two rules of one name
    ("same", "A.Type == 'Via'", "A.Diameter > 0.55mm", ""),
]


def assertions():
    """Item 57: assertion rules, each asked of every item that its condition selects: tracks, an
    arc, vias of each type, pads, footprints on both sides, zones on one layer, on two and on
    silkscreen, a teardrop, rule areas and board outline graphics."""
    dru = "(version 1)\n" + "".join('(rule %s %s(condition "%s") (constraint assertion "%s"))\n' % (n, rest, cond, test)
                                   for n, cond, test, rest in ASSERTIONS)
    b = Board("assertions", inner=2, dru=dru, classes=[{"name": "HV", "clearance": 0.3, "priority": 0}])
    b.project_patterns = [{"netclass": "HV", "pattern": "HV*"}]
    b.outline(0, 0, 70, 45)
    b.raw('\t(gr_circle (center 60 38) (end 62 38) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))'
          % b.uuid())
    b.track(20, 20, 25, 20, 0.2, "F.Cu", "N1").track(20, 22, 25, 22, 0.3, "B.Cu", "HV1").track(20, 24, 25, 24, 0.2, "In1.Cu", "")
    b.track(28, 26, 34, 26, 0.25, "F.Cu", "D_P").track(28, 27, 34, 27, 0.25, "F.Cu", "D_N")      # half in the areas
    b.track(10, 12.5, 14, 12.5, 0.2, "F.Cu", "N1")                                                # in RF's courtyard
    b.arc((36, 10), (37, 9), (38, 10), 0.2, "F.Cu", "HV1")
    b.via(20, 5, 0.6, 0.3, "N1").via(24, 5, 0.5, 0.3, "HV1", ("In1.Cu", "In2.Cu"), " buried")
    b.via(28, 5, 0.6, 0.3, "N1", ("B.Cu", "In2.Cu"), " micro").via(32, 5, 0.6, 0.3, "N1", ("F.Cu", "In1.Cu"), " blind")
    pads = [("1", "smd", "rect", (0, 0), 0, SMD),
            ("2", "thru_hole", "circle", (3, 0), 0, '(size 1.6 1.6) (drill 0.8) (layers "*.Cu" "*.Mask") (net %d "N1")' % b.net("N1"))]
    cutout = ' (fp_rect (start 0 4) (end 1 5) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % b.uuid()
    b.footprint("RF", 10, 11, 0, pads, extra=courtyard(b, -2, -2, 5, 2) + cutout)
    b.footprint("RB", 10, 22, 0, pads, back=True, extra=courtyard(b, -2, -2, 5, 2, side="B"))
    back = ("3", "smd", "rect", (0, 3), 0, SMD.replace("$S", "B"))                                 # not on X1's side
    b.footprint("X1", 45, 35, 30, pads + [back])                                                  # outside, no courtyard
    square = lambda x, y, h=3: [(x, y), (x + h, y), (x + h, y + h), (x, y + h)]
    zone(b, "N1", "F.Cu", square(42, 5))
    zone(b, "N1", ["F.Cu", "In1.Cu"], square(48, 5))
    zone(b, "N1", "F.SilkS", square(54, 5))
    zone(b, "HV2", "B.Cu", square(60, 5))
    zone(b, "N1", "F.Cu", square(60, 12, 1), teardrop=True)
    for name, layers in (("af", ["F.Cu"]), ("ab", ["B.Cu"]), ("afb", ["F.Cu", "B.Cu"])):
        rule_area(b, name, layers, [(1, 1), (31, 1), (31, 31), (1, 31)], keepout=False)
    rule_area(b, "all", ["*.Cu"], square(48, 12, 2), keepout=False)
    return b


def disabled_layer():
    """Item 55: every kind of item on In5.Cu, which this four-layer board does not use, and what
    such tracks, vias, zones and rule areas do in the other checks. KiCad gives no finding for a
    pad, a zone, a through via, or a footprint's table or barcode there."""
    off = "In5.Cu"
    font = "(effects (font (size 1 1) (thickness 0.15)))"
    line = "(stroke (width 0.2) (type default))"
    dru = """(version 1)
# (layer inner) and a pattern take In5.Cu with them; a rule for In5.Cu alone names no enabled layer
(rule inner (layer inner) (condition "A.NetName == 'RI'") (constraint track_width (min 0.5mm)))
(rule pattern (layer "In*.Cu") (condition "A.NetName == 'RP'") (constraint disallow track via))
(rule alone (layer "In5.Cu") (condition "A.NetName == 'RA'") (constraint disallow track via))
(rule by_layer (condition "A.Layer == 'In5.Cu' && A.NetName == 'RL'") (constraint track_width (min 0.5mm)))
(rule exists (condition "A.existsOnLayer('In5.Cu') && A.NetName == 'RE'") (constraint disallow track via pad))
(rule area (condition "A.intersectsArea('named') && A.NetName == 'RN'") (constraint disallow track via))
(rule creep (condition "A.NetName == 'CV*' && B.NetName == 'CT*'") (constraint creepage (min 0.8mm)))
"""
    b = Board("disabled_layer", inner=2, dru=dru,
              rules={"min_track_width": 0.15, "min_hole_to_hole": 0.25, "min_hole_clearance": 0.25,
                     "min_copper_edge_clearance": 0.5})
    b.outline(0, 0, 110, 90)
    # Tracks: too thin, one across the other (no finding between them), and near the edge.
    b.track(5, 5, 10, 5, 0.1, off, "A").track(7, 4, 7, 6, 0.2, off, "B").track(5, 0.2, 10, 0.2, 0.2, off, "A")
    b.arc((15, 5), (17, 7), (19, 5), 0.2, off, "A")
    b.raw('\t(segment (start 22 5) (end 25 5) (width 0.2) (layers "%s") (net %d) (uuid "%s"))' % (off, b.net("A"), b.uuid()))
    # Vias with one end or both there, and a through via, which goes through every layer. Beside
    # each, a track of another net on every layer, near its pad and farther from its hole.
    pairs = [("F.Cu", off, " blind"), (off, "B.Cu", " blind"), (off, "In7.Cu", " buried"), ("In2.Cu", off, " buried"),
             ("F.Cu", off, " micro"), ("F.Cu", off, "")]
    for i, (top, bottom, kind) in enumerate(pairs):
        for j, layer in enumerate(b.copper()):
            x, y = 5 + 5 * i, 10 + 3 * j
            b.via(x, y, 0.6, 0.3, "A", (top, bottom), kind)
            b.track(x - 1, y + 0.45, x + 1, y + 0.45, 0.2, layer, "B")
    # Holes 0.2 mm apart: KiCad tests two vias whose layer sets meet, on a disabled layer too.
    for i, (p, q) in enumerate([(("F.Cu", off), (off, "B.Cu")), ((off, "B.Cu"), (off, "B.Cu")),
                                ((off, "In7.Cu"), (off, "B.Cu")), ((off, "In7.Cu"), ("F.Cu", "B.Cu"))]):
        b.via(40 + 4 * i, 10, 0.4, 0.3, "A", p, " blind")
        b.via(40.5 + 4 * i, 10, 0.4, 0.3, "A", q, "" if q == ("F.Cu", "B.Cu") else " blind")
    # Connections: such a via joins its layers between the ends, and not B.Cu.
    for i, layer in enumerate(b.copper()):
        b.via(60 + 5 * i, 10, 0.6, 0.3, "", ("F.Cu", off), " blind")
        b.footprint("J%d" % i, 60 + 5 * i, 15, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                                                  '(size 1 1) (drill 0.5) (layers "*.Cu") (net %d "C")' % b.net("C"))])
        b.track(60 + 5 * i, 10, 60 + 5 * i, 15, 0.2, layer, "")
    # Rule layers.
    for i, net in enumerate(["RI", "RP", "RA", "RL", "RE"]):
        b.track(5 + 8 * i, 25, 8 + 8 * i, 25, 0.2, off, net)
        b.via(10 + 8 * i, 25, 0.6, 0.3, net, ("F.Cu", off), " blind")
    # Rule areas: on every copper layer (for a board's own area, only those in use), on two
    # disabled layers alone, and a named one.
    square = lambda x: [(x, 30), (x + 8, 30), (x + 8, 38), (x, 38)]
    for x, layers, name in ((5, ["*.Cu"], "all"), (17, [off, "In7.Cu"], "off"), (29, [off], "named")):
        rule_area(b, name, layers, square(x), keepout=name != "named")
        b.track(x + 1, 32, x + 4, 32, 0.2, off, "RN").via(x + 3, 35, 0.6, 0.3, "RN", (off, "B.Cu"), " blind")
    b.track(19, 37, 22, 37, 0.2, "In7.Cu", "RN")
    # Creepage: a via counts on the layers between its ends, with its pad also where that is removed
    # as unused.
    for i, (top, bottom, kind, more) in enumerate([("F.Cu", off, " blind", ""), (off, "B.Cu", " blind", ""),
                                                   ("F.Cu", "B.Cu", "", " (remove_unused_layers yes)")]):
        for j, layer in enumerate(("F.Cu", "B.Cu")):
            n, x, y = 2 * i + j, 45 + 8 * i, 30 + 6 * j
            b.raw('\t(via%s (at %g %g) (size 0.6) (drill 0.3) (layers "%s" "%s")%s (net %d) (uuid "%s"))' % (
                kind, x, y, top, bottom, more, b.net("CV%d" % n), b.uuid()))
            b.track(x - 1, y + 0.9, x + 1, y + 0.9, 0.2, layer, "CT%d" % n)
    # Copper zones there: on the disabled layer alone, near the edge.
    fill = ('\t(zone (net %d) (net_name "A") (layer "%s") (uuid "%s") (hatch edge 0.5) (connect_pads (clearance 0.2))'
            ' (min_thickness 0.25) (filled_areas_thickness no) (fill yes) (polygon (pts %s)) (filled_polygon (layer "%s") (pts %s)))')
    pts = "(xy 30 0.2) (xy 35 0.2) (xy 35 5) (xy 30 5)"
    b.raw(fill % (b.net("A"), off, b.uuid(), pts, off, pts))
    b.via(32.5, 3, 0.6, 0.3, "B", (off, "B.Cu"), " blind")      # in its fill: no finding between them
    # Graphics and text of the board.
    for i, (head, body) in enumerate([
            ("gr_line", "(start 5 45) (end 8 45) %s"), ("gr_arc", "(start 10 45) (mid 11 46) (end 12 45) %s"),
            ("gr_circle", "(center 15 45) (end 16 45) %s (fill no)"), ("gr_rect", "(start 18 45) (end 20 47) %s (fill no)"),
            ("gr_poly", "(pts (xy 22 45) (xy 24 45) (xy 23 47)) %s (fill yes)"),
            ("gr_curve", "(pts (xy 26 45) (xy 27 47) (xy 28 43) (xy 29 45)) %s")]):
        b.raw('\t(%s %s (layer "%s") (uuid "%s"))' % (head, body % line, off, b.uuid()))
    b.raw('\t(gr_line (start 32 45) (end 35 45) %s (layers "%s" "F.Mask") (uuid "%s"))' % (line, off, b.uuid()))
    b.raw('\t(gr_text "T" (at 5 52 0) (layer "%s") (uuid "%s") %s)' % (off, b.uuid(), font))
    b.raw('\t(gr_text "K" (at 8 52 0) (layer "%s" knockout) (uuid "%s") (effects (font (size 1 1) (thickness 0.15)) (hide yes)))' % (
        off, b.uuid()))
    b.raw('\t(gr_text_box "TB" (start 11 51) (end 15 54) (layer "%s") (uuid "%s") %s (border yes) (stroke (width 0.1) (type solid)))' % (
        off, b.uuid(), font))
    dimension = ('(dimension (type aligned) (layer "%s") (uuid "%s") (pts (xy %g 52) (xy %g 52)) (height 2)%s'
                 ' (format (prefix "") (suffix "") (units 3) (units_format 1) (precision 4))'
                 ' (style (thickness 0.1) (arrow_length 1.27) (text_position_mode 0) (extension_height 0.58)'
                 ' (extension_offset 0.5) keep_text_aligned))')
    for x, own, text in ((20, off, off), (30, "F.Fab", off), (40, off, "F.Fab")):   # the text's layer decides
        uid = b.uuid()
        b.raw("\t" + dimension % (own, uid, x, x + 5, ' (gr_text "5" (at %g 53 0) (layer "%s") (uuid "%s") %s)' % (
            x + 2, text, b.uuid(), font)))
    b.raw('\t(target plus (at 50 52) (size 3) (width 0.1) (layer "%s") (uuid "%s"))' % (off, b.uuid()))
    b.raw('\t(barcode (at 60 52 0) (layer "%s") (size 5 5) (text "abc") (text_height 1) (type qr) (ecc_level L) (uuid "%s"))' % (
        off, b.uuid()))
    table = ('(table (column_count 2) (uuid "%s") (layer "%s") (border (external yes) (header yes) (stroke (width 0.1) (type solid)))'
             ' (separators (rows yes) (cols yes) (stroke (width 0.1) (type solid))) (column_widths 4 4) (row_heights 3) (cells %s))')

    def cells(x, layer):
        return " ".join('(table_cell "c" (start %g 60) (end %g 63) (margins 0.1 0.1 0.1 0.1) (span 1 1) (layer "%s") (uuid "%s") %s)' % (
            x + 4 * k, x + 4 * k + 4, layer, b.uuid(), font) for k in range(2))
    b.raw("\t" + table % (b.uuid(), off, cells(5, off)))
    b.raw("\t" + table % (b.uuid(), "F.Fab", cells(20, off)))      # KiCad: the cells are on the table's layer
    # A footprint: fields, text and graphics, and pads, a keepout, a table and a barcode.
    u = b.uuid
    parts = ['(property "Value" "V" (at 0 3 0) (layer "%s") (uuid "%s") %s)' % (off, u(), font),
             '(property "Datasheet" "" (at 0 4 0) (layer "%s") (hide yes) (uuid "%s") %s)' % (off, u(), font),
             '(property "ki_fp_filters" "R_*" (at 0 4 0) (layer "%s") (hide yes) (uuid "%s") %s)' % (off, u(), font),
             '(fp_text user "FT" (at 3 3 0) (layer "%s") (uuid "%s") %s)' % (off, u(), font),
             '(fp_text user "FH" (at 3 4 0) (layer "%s") (hide yes) (uuid "%s") %s)' % (off, u(), font),
             '(fp_text_box "FB" (start 5 0) (end 8 3) (layer "%s") (uuid "%s") %s (border yes) (stroke (width 0.1) (type solid)))' % (
                 off, u(), font)]
    for head, body in (("fp_line", "(start -3 -2) (end -2 -2) %s"), ("fp_arc", "(start -3 -3) (mid -2 -4) (end -1 -3) %s"),
                       ("fp_circle", "(center -3 2) (end -2.5 2) %s (fill no)"), ("fp_rect", "(start -3 4) (end -2 5) %s (fill no)"),
                       ("fp_poly", "(pts (xy -5 4) (xy -4 5) (xy -5 5)) %s (fill yes)"),
                       ("fp_curve", "(pts (xy -5 6) (xy -4 7) (xy -3 5) (xy -2 6)) %s")):
        parts.append('(%s %s (layer "%s") (uuid "%s"))' % (head, body % line, off, u()))
    parts.append(dimension % (off, u(), 80, 85, ""))
    parts.append('(barcode (at 3 8 0) (layer "%s") (size 3 3) (text "abc") (text_height 1) (type qr) (ecc_level L) (uuid "%s"))' % (off, u()))
    parts.append(table % (u(), off, cells(0, off)))
    parts.append('(zone (net 0) (net_name "") (layers "*.Cu") (uuid "%s") (name "fp") (hatch edge 0.5) (connect_pads (clearance 0))'
                 ' (min_thickness 0.25) (filled_areas_thickness no) (keepout (tracks not_allowed) (vias not_allowed) (pads allowed)'
                 ' (copperpour allowed) (footprints allowed)) (fill (thermal_gap 0.5) (thermal_bridge_width 0.5))'
                 ' (polygon (pts (xy 85 60) (xy 95 60) (xy 95 80) (xy 85 80))))' % u())
    b.footprint("U1", 75, 70, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "%s")' % off),
                                  ("2", "thru_hole", "circle", (3, 0), 0, '(size 1 1) (drill 0.5) (layers "*.Cu") (net %d "RE")' % b.net("RE")),
                                  ("3", "np_thru_hole", "circle", (6, 0), 0, '(size 1 1) (drill 1) (layers "%s")' % off)],
                extra="\n\t\t".join(parts))
    b.track(87, 65, 90, 65, 0.2, off, "A")      # a footprint's keepout keeps the disabled layers
    return b


BOARDS += [assertions, disabled_layer]


def creep_zones_board(folder=HERE):
    """Creepage from zone fills (KiCad fills the pours first, as in zones_board): an HV pour on
    F.Cu against an LV track, and an LV pour on B.Cu against an HV track."""
    import shutil
    import subprocess
    import tempfile
    kicad = shutil.which("kicad-cli")
    if not kicad:
        print("kicad-cli not found: creep_zones.kicad_pcb left as it is")
        return
    b = creep_board("creep_zones", HV_RULE)
    zone(b, "HV", "F.Cu", [(5, 5), (15, 5), (15, 12), (5, 12)])
    b.track(5, 16, 15, 16, 0.2, "F.Cu", "LV")
    zone(b, "LV2", "B.Cu", [(25, 5), (35, 5), (35, 12), (25, 12)])
    b.track(25, 15, 35, 15, 0.2, "B.Cu", "HV2")
    with tempfile.TemporaryDirectory() as tmp:
        b.write(tmp)
        subprocess.run([kicad, "pcb", "drc", "--refill-zones", "--save-board", "-o", os.path.join(tmp, "r.json"),
                        os.path.join(tmp, "creep_zones.kicad_pcb")], check=True, capture_output=True)
        with open(os.path.join(tmp, "creep_zones.kicad_pcb"), encoding="utf-8") as f:
            text = stable_uuids(f.read(), b.pcb(), "creep_zones")
    b.write(folder)
    with open(os.path.join(folder, "creep_zones.kicad_pcb"), "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def main():
    for make in BOARDS:
        make().write()
    creep_zones_board()
    area_rules().write()
    zones_board()
    keepouts_board()


if __name__ == "__main__":
    main()
