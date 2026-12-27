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
import uuid

HERE = os.path.dirname(os.path.abspath(__file__))
NAMESPACE = uuid.UUID("6f0c6d3e-1c39-4a3c-9a49-6d1f0c2a7e11")


class Board:
    def __init__(self, name, inner=0, rules=None, severities=None, classes=None, dru=None, default_class=None,
                 write_project=True):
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
        self.write_project = write_project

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
        cu = self.copper()
        ids = [0] + [4 + 2 * (i - 1) for i in range(1, self.inner + 1)] + [2]
        layers = "\n".join('\t\t(%d "%s" signal)' % (i, n) for i, n in zip(ids, cu))
        layers += ('\n\t\t(5 "F.SilkS" user "F.Silkscreen")\n\t\t(7 "B.SilkS" user "B.Silkscreen")'
                   '\n\t\t(1 "F.Mask" user)\n\t\t(3 "B.Mask" user)\n\t\t(25 "Edge.Cuts" user)'
                   '\n\t\t(31 "F.CrtYd" user "F.Courtyard")\n\t\t(29 "B.CrtYd" user "B.Courtyard")'
                   '\n\t\t(35 "F.Fab" user)\n\t\t(33 "B.Fab" user)')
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
        return {"board": {"design_settings": ds}, "meta": {"filename": self.name + ".kicad_pro", "version": 3},
                "net_settings": ns}

    def write(self, folder=HERE):
        with open(os.path.join(folder, self.name + ".kicad_pcb"), "w", encoding="utf-8", newline="\n") as f:
            f.write(self.pcb())
        pro = os.path.join(folder, self.name + ".kicad_pro")
        if self.write_project:
            with open(pro, "w", encoding="utf-8", newline="\n") as f:
                json.dump(self.project(), f, indent=2)
                f.write("\n")
        elif os.path.exists(pro):
            os.remove(pro)
        dru = os.path.join(folder, self.name + ".kicad_dru")
        if self.dru:
            with open(dru, "w", encoding="utf-8", newline="\n") as f:
                f.write(self.dru)
        elif os.path.exists(dru):
            os.remove(dru)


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


def polygon_arc():
    """The polygon chord is closer to the track than the exact arc."""
    edge = Board("polygon_arc", rules={"min_copper_edge_clearance": 0.2})
    edge.outline(0, 0, 100, 20)
    # Keep all six decimal places. Rounding to six significant digits moves the track.
    edge.raw('(gr_poly (pts (arc (start 80.019902 6.009745) (mid 83.087887 2.941761) (end 86.155871 6.009745))) '
             '(stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % edge.uuid())
    edge.raw('(segment (start 81.918927 2.851193) (end 82.013215 2.817880) (width 0.2) (layer "F.Cu") '
             '(net %d) (uuid "%s"))' % (edge.net("A"), edge.uuid()))
    return edge


def large_arc():
    """KiCad measures the two chords of an arc with a radius of 2 m."""
    large = Board("large_arc")
    large.outline(0, 0, 60, 20)
    large.arc((10, 10), (30, 10.1), (50, 10), 0.2, "F.Cu", "A")
    large.track(19.99, 9.66, 20.01, 9.66, 0.2, "F.Cu", "B")
    return large


def large_arc_search():
    """The two R-tree searches for a 2 m arc use different boxes."""
    b = Board("large_arc_search")
    b.outline(0, 0, 60, 20)
    b.arc((10, 10), (30, 10.1), (50, 10), 0.2, "F.Cu", "A", uid="80000000-1111-4222-8333-444444444444")
    b.footprint("P1", 10, 10, 0, [("1", "smd", "circle", (0, 0), 0,
                                 '(size 0.08 0.08) (layers "F.Cu") (net %d "A")' % b.net("A"))])
    # Each pair differs by 1 nm. A lower UUID makes the segment the query item.
    # The two tracks at the connectivity limits take the net of P1.
    cases = [(20, "9.30", False),
             (14, "7.699999", False), (16, "7.699998", False),
             (18, "7.799998", True), (22, "7.799997", True),
             (24, "12.400002", False), (26, "12.400003", False),
             (28, "12.300001", True), (30, "12.300002", True),
             (32, "9.699998", False), (34, "9.699997", False),
             (36, "10.400002", True), (38, "10.400003", True)]
    for x, y, first in cases:
        uid = ("%08x" % (x if first else 0x90000000 + x)) + "-1111-4222-8333-444444444444"
        b.raw('\t(segment (start %.2f %s) (end %.2f %s) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (x - 0.01, y, x + 0.01, y, b.net("B"), uid))
    return b


def outline_curve():
    """The control points of this Bezier edge are on one line."""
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


def full_polygon():
    return full_circle_arc("polygon")


def full_graphic():
    return full_circle_arc("graphic")


def full_track():
    return full_circle_arc("track")


def full_pad():
    return full_circle_arc("pad")


def full_circle():
    return full_circle_arc("circle")


def roundrect_ties():
    """Seed 104070890. The inner rectangle has zero height or zero width."""
    b = Board("roundrect_ties", default_class={"clearance": 0.3})
    b.outline(0, 0, 40, 60)
    for i, delta in enumerate((-1, 0, 1)):
        d = (799500 + delta) / 1e6
        # The 60 degree case needs the zero-length stroke at the first corner.
        for row, (vertical, angle) in enumerate(((False, 30), (True, 30), (False, 60))):
            rounded = ('(size %s) (layers "F.Cu" "F.Mask") (roundrect_rratio 0.5) (net %d "A")'
                       % ("0.5 0.8" if vertical else "0.8 0.5", b.net("A")))
            rect = ('(size %s) (layers "F.Cu" "F.Mask") (net %d "B")'
                    % ("0.5 1" if vertical else "1 0.5", b.net("B")))
            b.footprint("Q%d" % (13 + i + 3 * row), 5 + 10 * i, 55 - 10 * row, angle,
                        [("1", "smd", "roundrect", (0, 0), 0, rounded),
                         ("2", "smd", "rect", (d, 0) if vertical else (0, d), 0, rect)])
    return b


def polygon_ties():
    """The lower edge of a 30 degree pad goes from (-616025,933013) to (1116025,-66987) nm."""
    b = Board("polygon_ties")
    b.outline(0, 0, 40, 50)
    a = '(size 2 1) (layers "F.Cu") (net %d "A")' % b.net("A")
    other = '(size 0.2 0.2) (layers "F.Cu") (net %d "B")' % b.net("B")
    custom = ('(size 0.2 0.2) (layers "F.Cu") (net %d "A") (options (clearance outline) (anchor circle))'
              ' (primitives (gr_poly (pts (xy -1 0.5) (xy 1 0.5) (xy 0 -0.5)) (width 0) (fill yes)))' % b.net("A"))
    for i, delta in enumerate((-1, 0, 1)):
        x = 8 + 12 * i
        # The middle point is 299499.987 nm from the line, but 299500.339 nm
        # from its rounded projection. A track and a round pad use the projection.
        y = (749976 + delta) / 1e6
        b.footprint("C%d" % i, x, 5, 0, [("1", "smd", "rect", (0, 0), 30, a),
                                         ("2", "smd", "circle", (0.300004, y), 0, other)])
        for row, (shape, body) in enumerate([("rect", a), ("custom", custom),
                                             ("rect", a + " (chamfer_ratio 0.2) (chamfer top_left)")]):
            cy = 10 + 5 * row
            b.footprint("T%d%d" % (i, row), x, cy, 0, [("1", "smd", shape, (0, 0), 30, body)])
            b.raw('(segment (start %.6f %.6f) (end %d %d) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
                  % (x + 0.300004, cy + y, x + 1, cy + 2, b.net("B"), b.uuid()))
        # The top left corner of the axis rectangle projects to a distance
        # of 199499.941 nm. The next pad keeps KiCad's default corner radius.
        # With an explicit zero the two simple polygons use squared distances.
        y = (634508 + delta) / 1e6
        b.footprint("R%d" % i, x, 25, 0, [("1", "smd", "rect", (0, 0), 30, a),
                                          ("2", "smd", "rect", (0.400001, y + 0.1), 0, other)])
        b.footprint("S%d" % i, x, 30, 0, [("1", "smd", "rect", (0, 0), 30, a),
                                          ("2", "smd", "rect", (0.400001, y + 0.1), 0,
                                           other + " (chamfer_ratio 0.2) (chamfer bottom_right)")])
        b.footprint("Z%d" % i, x, 45, 0, [("1", "smd", "rect", (0, 0), 30, a),
                                          ("2", "smd", "rect", (0.400001, y + 0.1), 0,
                                           other + " (roundrect_rratio 0) (chamfer_ratio 0.2) (chamfer bottom_right)")])
        # The radius of a round rectangle is the half width of four segments.
        b.footprint("U%d" % i, x, 35, 0, [("1", "smd", "roundrect", (0, 0), 30,
                                           a + " (roundrect_rratio 0.1)"),
                                          ("2", "smd", "circle", (0.300004, (749976 + delta) / 1e6), 0, other)])
        # KiCad checks the distance from the arc to the tip of the square again.
        b.footprint("A%d" % i, x, 40, 0, [("1", "smd", "rect", (0, 0), 45, a.replace("size 2", "size 1"))])
        cy = 40 + (707107 + 299500 + delta) / 1e6
        b.raw('(arc (start %d %.6f) (mid %d %.6f) (end %d %.6f) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (x - 1, cy + 1, x, cy, x + 1, cy + 1, b.net("B"), b.uuid()))
    return b


def zone_ties():
    """A track and a second pour against a saved triangular fill."""
    b = Board("zone_ties")
    b.outline(0, 0, 40, 20)

    def pour(net, pts):
        b.raw('(zone (net %d) (net_name "%s") (layer "F.Cu") (uuid "%s") (hatch edge 0.5) (connect_pads (clearance 0.2))'
              ' (min_thickness 0.25) (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))'
              ' (polygon %s) (filled_polygon (layer "F.Cu") %s))' % (b.net(net), net, b.uuid(), pts, pts))

    for i, delta in enumerate((-1, 0, 1)):
        x = 8 + 12 * i
        pts = "(pts (xy %.6f 5.933013) (xy %.6f 4.933013) (xy %d 4))" % (x - 0.616025, x + 1.116025, x)
        pour("A", pts)
        # The two pours use the full clearance. The middle pair has a
        # distance of 199999.930 nm between projections. KiCad rounds it up.
        pour("A", "(pts (xy %.6f 15.933013) (xy %.6f 14.933013) (xy %d 14))" % (x - 0.616025, x + 1.116025, x))
        pour("B", "(pts (xy %.6f %.6f) (xy %d 16) (xy %d 17))" % (x + 0.300001, 15 + (635085 + delta) / 1e6, x + 1, x))
        b.raw('(segment (start %.6f %.6f) (end %d 7) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (x + 0.300004, 5 + (749976 + delta) / 1e6, x + 1, b.net("B"), b.uuid()))
    return b


def arc_ties():
    """Test the effective 199500 nm limit and the two adjacent distances."""
    b = Board("arc_ties", rules={"min_copper_edge_clearance": 0.2})
    b.outline(0, 0, 40, 50)
    for i, delta in enumerate((-1, 0, 1)):
        x = 8 + 12 * i
        # A segment against an arc. The middle segment is at the limit.
        b.arc((x - 2, 5), (x, 3), (x + 2, 5), 0.2, "F.Cu", "A")
        y = 3 - (399500 + delta) / 1e6
        b.raw('(segment (start %d %.6f) (end %d %.6f) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (x - 1, y, x + 1, y, b.net("B"), b.uuid()))
        # Arc against arc. KiCad compares the squared distance after it adjusts the widths.
        b.arc((x - 2, 15), (x, 17), (x + 2, 15), 0.2, "F.Cu", "A")
        r = 2 + (399500 + delta) / 1e6
        b.raw('(arc (start %.6f 15) (mid %d %.6f) (end %.6f 15) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (x + r, x, 15 + r, x - r, b.net("B"), b.uuid()))
        # A round via against an outline circle and a track against a graphic arc.
        stroke = '(stroke (width 0.05) (type default)) (layer "Edge.Cuts")'
        b.raw('(gr_circle (center %d 25) (end %d 25) (fill no) %s (uuid "%s"))' % (x, x + 2, stroke, b.uuid()))
        b.raw('(via (at %d %.6f) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net %d) (uuid "%s"))'
              % (x, 27 + (499500 + delta) / 1e6, b.net("A"), b.uuid()))
        b.raw('(gr_arc (start %d 35) (mid %d 33) (end %d 35) %s (uuid "%s"))' % (x - 2, x, x + 2, stroke, b.uuid()))
        b.raw('(gr_line (start %d 35) (end %d 35) %s (uuid "%s"))' % (x - 2, x + 2, stroke, b.uuid()))
        y = 33 - (299500 + delta) / 1e6
        b.raw('(segment (start %d %.6f) (end %d %.6f) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (x - 1, y, x + 1, y, b.net("A"), b.uuid()))
    return b


def round_edge_via():
    """Seed 104064934. Keep the buried via and the circular cutout at their original coordinates."""
    b = Board("round_edge_via", inner=4, rules={"min_copper_edge_clearance": 0.3})
    # The generator now sets the gap at the track ends. Keep the old track as well.
    stroke = '(stroke (width 0.05) (type default)) (layer "Edge.Cuts")'
    b.raw('(gr_arc (start 0 2) (mid 0.585786 0.585786) (end 2 0) %s (uuid "%s"))' % (stroke, b.uuid()))
    for start, end in (("2 0", "80 0"), ("80 0", "80 60"), ("80 60", "0 60"), ("0 60", "0 2")):
        b.raw('(gr_line (start %s) (end %s) %s (uuid "%s"))' % (start, end, stroke, b.uuid()))
    b.raw('(segment (start 0.513711 1.514918) (end 0.685441 1.153658) (width 0.3) '
          '(layer "F.Cu") (net %d) (uuid "%s"))' % (b.net("D_P"), b.uuid()))
    # Move the second via 1 nm along Y towards its cutout. Keep all six decimal places.
    for x, y in ((75, "43.189806"), (65, "43.189807")):
        b.raw('(gr_circle (center %d 45) (end %d.5 45) (stroke (width 0.05) (type default)) '
              '(fill no) (layer "Edge.Cuts") (uuid "%s"))' % (x, x + 1, b.uuid()))
        b.raw('(via buried (at %d.575584 %s) (size 0.8) (drill 0.2) (layers "In3.Cu" "In4.Cu") '
              '(net 0) (uuid "%s"))' % (x, y, b.uuid()))
    return b


def bezier_edge():
    """The project tolerance changes which tracks meet the chords at the top of the curve."""
    b = Board("bezier_edge", rules={"min_copper_edge_clearance": 0.2, "max_error": 0.05})
    b.outline(0, 0, 60, 30)
    for x in (10, 30, 50):
        pts = "(xy %d 10) (xy %d 18) (xy %d 18) (xy %d 10)" % (x - 5, x - 5, x + 5, x + 5)
        b.raw('(gr_curve (pts %s) (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "%s"))' % (pts, b.uuid()))
        b.raw('(gr_line (start %d 10) (end %d 10) (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "%s"))'
              % (x - 5, x + 5, b.uuid()))
        y = {10: 16.25, 30: 16.29, 50: 16.31}[x]
        b.track(x - 1, y, x + 1, y, 0.2, "F.Cu", "A")
    return b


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


def rule_operators():
    """Item 113: each operator of a rule's condition (CodeGen::gen and eval in src/dru.cpp). For
    each one, a net with three tracks, 0.2, 0.3 and 0.4 mm wide: below, at and above the value
    in the condition. A rule asks 1 mm of the tracks for which its condition is true, so KiCad's
    findings are the operator's answers. L.Layer has a fourth track, on B.Cu."""
    conditions = [
        ("LT", "A.Width < 0.3mm"), ("LE", "A.Width <= 0.3mm"),             # 0.2; 0.2 and 0.3
        ("GT", "A.Width > 0.3mm"), ("GE", "A.Width >= 0.3mm"),             # 0.4; 0.3 and 0.4
        ("ADD", "A.Width + 0.1mm > 0.4mm"), ("SUB", "A.Width - 0.1mm < 0.2mm"),   # 0.4; 0.2
        ("MUL", "A.Width * 2 > 0.6mm"), ("DIV", "A.Width / 2 < 0.15mm"),   # 0.4; 0.2
        ("NOT", "!(A.Width < 0.3mm)"),                                      # 0.3 and 0.4
        ("NEG", "-A.Width < -0.3mm"),                                       # 0.4
        ("NULL", "null == null"),                                           # all three
        ("NONULL", "A.Width == null"),                                      # none
        ("LAYER", "L.Layer == 'B.Cu'"),                                     # only the one on B.Cu
    ]
    dru = "(version 1)\n" + "".join(
        '(rule %s (condition "A.NetName == \'%s\' && %s") (constraint track_width (min 1mm)))\n' % (net.lower(), net, c)
        for net, c in conditions)
    b = Board("rule_operators", dru=dru)
    b.outline(-5, -5, 135, 15)
    for i, (net, _) in enumerate(conditions):
        for j, width in enumerate((0.2, 0.3, 0.4)):
            b.track(10 * i, 4 * j, 10 * i + 5, 4 * j, width, "F.Cu", net)
    b.track(120, 12, 125, 12, 0.2, "B.Cu", "LAYER")
    return b


def rule_functions():
    """Item 113: the functions of a rule's condition that take no area (call in src/dru.cpp).
    Vias: for each function a net with a through, a blind, a buried and a micro via; the rule
    asks a diameter of 2 mm where the function is true. Net classes: 'Fast' sets each parameter
    and 'Wide' only its priority, so KiCad adds Default to the classes of a net in 'Wide' alone;
    for each function a net in 'Fast', in both, in 'Wide' and in none, and a rule on the track
    width. Pads: a track 0.3 mm from a plated and from an unplated pad and from the pads of two
    footprints, and a clearance rule of 0.5 mm."""
    vias = [("MICRO", "isMicroVia()"), ("BLIND", "isBlindVia()"), ("BURIED", "isBuriedVia()"),
            ("BB", "isBlindBuriedVia()"), ("PLATED", "isPlated()"), ("ON", "existsOnLayer('In2.Cu')")]
    classes = [("HAS", "hasNetclass('F*t')"),                    # Fast, both: each class, with wildcards
               ("JOINED", "hasNetclass('Fast,Wide')"),           # none: not the joined name
               ("EXACT", "hasExactNetclass('Fast')"),            # Fast
               ("BOTH", "hasExactNetclass('Fast,Wide')"),        # both
               ("PLUS", "hasExactNetclass('Wide,Default')"),     # Wide
               ("DEF", "hasNetclass('Default')"),                # Wide, none
               ("IS", "NetClass == 'Default'")]                  # Wide, none
    dru = "(version 1)\n" + "".join(
        '(rule via_%s (condition "A.NetName == \'%s\' && A.%s") (constraint via_diameter (min 2mm)))\n' % (n.lower(), n, f)
        for n, f in vias)
    dru += "".join(
        '(rule class_%s (condition "A.NetName == \'%s_*\' && A.%s") (constraint track_width (min 1mm)))\n' % (n.lower(), n, f)
        for n, f in classes)
    dru += '(rule layer (condition "A.NetName == \'TL\' && A.existsOnLayer(\'B.Cu\')") (constraint track_width (min 1mm)))\n'
    dru += '(rule plated (condition "A.Type == \'Pad\' && A.NetName == \'P?\' && A.isPlated()") (constraint clearance (min 0.5mm)))\n'
    dru += '(rule member (condition "A.memberOfFootprint(\'U1\')") (constraint clearance (min 0.5mm)))\n'
    b = Board("rule_functions", inner=4, dru=dru,
              classes=[{"name": "Fast", "priority": 0, "clearance": 0.2, "track_width": 0.2, "via_diameter": 0.6,
                        "via_drill": 0.3, "microvia_diameter": 0.3, "microvia_drill": 0.1, "diff_pair_width": 0.2,
                        "diff_pair_gap": 0.25, "wire_width": 6, "bus_width": 12},
                       {"name": "Wide", "priority": 1}])
    b.project_patterns = [{"netclass": "Fast", "pattern": "*_FAST*"}, {"netclass": "Wide", "pattern": "*WIDE"}]
    b.outline(-5, -5, 75, 45)
    for i, (net, _) in enumerate(vias):
        b.via(10 * i, 0, 0.6, 0.3, net)
        b.via(10 * i, 4, 0.6, 0.3, net, ("F.Cu", "In1.Cu"), extra=" blind")
        b.via(10 * i, 8, 0.6, 0.3, net, ("In1.Cu", "In3.Cu"), extra=" buried")
        b.via(10 * i, 12, 0.6, 0.3, net, ("F.Cu", "In1.Cu"), extra=" micro")
    for i, (net, _) in enumerate(classes):
        for j, end in enumerate(("FAST", "FASTWIDE", "WIDE", "NONE")):
            b.track(10 * i, 18 + 2 * j, 10 * i + 5, 18 + 2 * j, 0.2, "F.Cu", "%s_%s" % (net, end))
    b.track(60, 0, 65, 0, 0.2, "F.Cu", "TL").track(60, 4, 65, 4, 0.2, "B.Cu", "TL")
    through = '(size 1.2 1.2) (drill 0.8) (layers "*.Cu" "*.Mask")'
    for i, (ref, kind, net) in enumerate((("J1", "thru_hole", "P1"), ("J2", "smd", "P2"))):
        body = through if kind == "thru_hole" else '(size 1.2 1.2) (layers "F.Cu" "F.Mask")'
        b.footprint(ref, 5 + 15 * i, 35, 0, [("1", kind, "circle", (0, 0), 0, '%s (net %d "%s")' % (body, b.net(net), net))])
        b.track(3 + 15 * i, 36, 7 + 15 * i, 36, 0.2, "F.Cu", "T%d" % (i + 1))
    for i, ref in enumerate(("U1", "U2")):
        b.footprint(ref, 35 + 15 * i, 35, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1.2 1.2) (layers "F.Cu" "F.Mask") '
                                              '(net %d "M%d")' % (b.net("M%d" % (i + 1)), i + 1))])
        b.track(33 + 15 * i, 36, 37 + 15 * i, 36, 0.2, "F.Cu", "T%d" % (i + 3))
    return b


def class_pairs():
    """Item 113: the diff pair gap of a net with an incomplete class or with two classes. KiCad
    takes the gap and the clearance each from the highest-priority class that sets it, and from
    Default when none does. A gap smaller than the clearance applies between the two nets of a
    pair. Of two classes with the same priority, the first by name comes first: TieA, although
    the pattern of TieB is first."""
    b = Board("class_pairs", classes=[{"name": "GapOnly", "priority": 0, "diff_pair_gap": 0.1},
                                      {"name": "Both", "priority": 1, "clearance": 0.3, "diff_pair_gap": 0.1},
                                      {"name": "ClearOnly", "priority": 2, "clearance": 0.3},
                                      {"name": "Empty", "priority": 3},
                                      {"name": "TieB", "priority": 4, "clearance": 0.15, "diff_pair_gap": 0.2},
                                      {"name": "TieA", "priority": 4, "clearance": 0.3, "diff_pair_gap": 0.1}])
    b.project_patterns = [{"netclass": "GapOnly", "pattern": "G?_*"}, {"netclass": "Both", "pattern": "B?_*"},
                          {"netclass": "Empty", "pattern": "BE_*"}, {"netclass": "ClearOnly", "pattern": "C?_*"},
                          {"netclass": "TieB", "pattern": "T?_*"}, {"netclass": "TieA", "pattern": "T?_*"}]
    b.outline(-5, -5, 65, 10)
    pairs = [("G1", 0.15), ("G2", 0.05),    # its own gap 0.1, Default's clearance 0.2: fine; too close
             ("B1", 0.15), ("BE", 0.15),    # gap 0.1 of Both, also with Empty: fine
             ("C1", 0.27), ("C2", 0.22),    # clearance 0.3, Default's gap 0.25: fine; too close
             ("D1", 0.15),                  # Default: the gap 0.25 is not smaller than 0.2: too close
             ("T1", 0.12)]                  # TieA's gap 0.1: fine (TieB's clearance is 0.15)
    for i, (net, gap) in enumerate(pairs):
        b.track(8 * i, 0, 8 * i + 5, 0, 0.2, "F.Cu", net + "_P")
        b.track(8 * i, 0.2 + gap, 8 * i + 5, 0.2 + gap, 0.2, "F.Cu", net + "_N")
    b.track(0, 5, 5, 5, 0.2, "F.Cu", "T2_A").track(0, 5.4, 5, 5.4, 0.2, "F.Cu", "T3_A")  # not a pair: TieA's 0.3: too close
    return b


def class_priorities():
    """KiCad 10.0.9 net_settings schema version 4: omitted priority defaults to -1 (not list
    order), explicit -1 beats 0, and equal priorities break ties alphabetically by class name."""
    b = Board("class_priorities", classes=[
        {"name": "Zero", "priority": 0, "clearance": 0.15},
        {"name": "Neg1", "priority": -1, "clearance": 0.35},
        {"name": "OmitB", "clearance": 0.15},
        {"name": "OmitA", "clearance": 0.30},
    ])
    b.project_patterns = [
        {"netclass": "Zero", "pattern": "Z_*"},
        {"netclass": "Neg1", "pattern": "Z_*"},
        {"netclass": "OmitB", "pattern": "O_*"},
        {"netclass": "OmitA", "pattern": "O_*"},
    ]
    b.outline(-5, -5, 35, 15)
    # Z_1 and Z_2 are in Zero (0, 0.15 mm) and Neg1 (-1, 0.35 mm): Neg1 wins (0.25 mm < 0.35 mm -> violation).
    b.track(0, 0, 10, 0, 0.2, "F.Cu", "Z_1").track(0, 0.45, 10, 0.45, 0.2, "F.Cu", "Z_2")
    # O_1 and O_2 are in OmitB (omitted -> -1, 0.15 mm) and OmitA (omitted -> -1, 0.30 mm):
    # OmitA wins alphabetically even though OmitB is listed first (0.20 mm < 0.30 mm -> violation).
    b.track(15, 0, 25, 0, 0.2, "F.Cu", "O_1").track(15, 0.40, 25, 0.40, 0.2, "F.Cu", "O_2")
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


def pad_rules():
    """Item 5: pads against tracks, vias, pads and the outline, and KiCad's pad exemptions: pads
    without a net, one logical pad on two nets, net ties, clearance overrides, free pads,
    connector and castellated pads at the edge, a non-plated slot as outline, and vias and pads
    without their pad on unconnected layers. Free pads take a net only from copper overlapping
    them: a second track of that net touching (gap 0) or 0.6 nm off is a short. One case per
    footprint, 10 mm apart."""
    b = Board("pad_rules", inner=2, rules={"min_copper_edge_clearance": 0.5, "min_hole_clearance": 0.25},
              dru="""(version 1)
(rule annular_slow (condition "A.Type == 'Pad' && (A.memberOfFootprint('P17') || A.memberOfFootprint('P18') || A.memberOfFootprint('P19') || A.memberOfFootprint('P21'))") (constraint annular_width (min 0.25mm)))
(rule annular_protrude (condition "A.Type == 'Pad' && A.memberOfFootprint('P20')") (constraint annular_width (min 0.05mm)))
""")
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
    # slow-path annular width ties (seed 104061373): rotated trapezoid (0.249999 mm vs 0.250000 mm
    # at 0 deg), rotated offset slot, and offset rect with protruding hole (0.10 mm: passes 0.05, fails 0.25)
    trap = '(size 1 0.7) (drill 0.2) (rect_delta 0 0.2) (layers "*.Cu" "*.Mask")'
    b.footprint("P17", 10, 30, 103.2, [pad("1", "thru_hole", "trapezoid", (0, 0), trap, "A")])
    b.footprint("P18", 20, 30, 0, [pad("1", "thru_hole", "trapezoid", (0, 0), trap, "A")])
    b.footprint("P19", 30, 30, 37.5, [pad("1", "thru_hole", "rect", (0, 0),
                '(size 1.0 0.8) (drill oval 0.6 0.3 (offset 0.05 0.02)) (layers "*.Cu" "*.Mask")', "A")])
    protrude = '(size 0.5 1.0) (drill 0.4 (offset 0.15 0)) (layers "*.Cu" "*.Mask")'
    b.footprint("P20", 40, 30, 0, [pad("1", "thru_hole", "rect", (0, 0), protrude, "A")])
    b.footprint("P21", 50, 30, 0, [pad("1", "thru_hole", "rect", (0, 0), protrude, "A")])
    return b


def annular_sides():
    """Only the centred holes with a B.Cu cover use their own dimensions."""
    b = Board("annular_sides", dru="""(version 1)
(rule limit (constraint annular_width (max 0.5mm)))
""")
    b.outline(0, 0, 75, 45)
    for i in range(8):
        side = "B" if i >= 4 else "F"
        drill = "0.8 (offset 0.3 0)" if i % 2 else "0.8"
        body = ('(size 1.6 1.6) (drill %s) (layers "*.Cu" "*.Mask") (net %d "A")' % (drill, b.net("A")))
        cover = ('(size 2.4 2.4) (layers "%s.Cu" "%s.Mask") (net %d "A")' % (side, side, b.net("A")))
        b.footprint("J%d" % i, 10 + 15 * (i % 4), 10 + 15 * (i // 4), 0, [
            ("1", "thru_hole", "rect" if i % 4 >= 2 else "circle", (0, 0), 0, body),
            ("1", "smd", "rect", (0, 0), 0, cover)])
    return b


def annular_odd():
    """The first column exceeds the maximum by 1 nm. The second is at the limit."""
    b = Board("annular_odd", dru="""(version 1)
(rule low (condition "A.NetName == 'L*'") (constraint annular_width (max 0.328886mm)))
(rule middle (condition "A.NetName == 'M*'") (constraint annular_width (max 0.328887mm)))
(rule high (condition "A.NetName == 'H*'") (constraint annular_width (max 0.328888mm)))
""")
    b.outline(0, 0, 20, 40)
    rounded = "(roundrect_rratio 0.25)"
    shapes = [("rect", ""), ("trapezoid", "(rect_delta 0.04 0)"),
              ("roundrect", rounded), ("roundrect", rounded + " (chamfer_ratio 0.35) (chamfer top_left bottom_right)")]
    for i, (shape, extra) in enumerate(shapes):
        for j, prefix in enumerate("LM" if i < 2 else "MH"):
            net = prefix + str(i)
            body = ('(size 1.600001 1.899999) (drill 0.531735 (offset -0.205246 -0.021692))'
                    ' (layers "*.Cu" "*.Mask") %s (net %d "%s")' % (extra, b.net(net), net))
            b.footprint("J%d" % (2 * i + j + 1), 5 + 10 * j, 5 + 10 * i, 0,
                        [("1", "thru_hole", shape, (0, 0), 43, body)])
    return b


def annular_ovals():
    """Only the second ring in each pair exceeds 0.18 mm."""
    b = Board("annular_ovals", dru="""(version 1)
(rule limit (constraint annular_width (max 0.18mm)))
""")
    b.outline(0, 0, 25, 20)
    for i, slot in enumerate((False, True)):
        pads = []
        for x in (0, 1.2):
            oval = slot or x != 0
            body = ('(size 1.6 %s) (drill %s (offset 0.3 0)) (layers "*.Cu" "*.Mask")'
                    ' (net %d "A")' % ("2" if oval else "1.6", "oval 0.8 1" if slot else "0.8", b.net("A")))
            pads.append(("4", "thru_hole", "oval" if oval else "circle", (x, 0), 0, body))
        b.footprint("J%d" % (i + 1), 9, 5 + 10 * i, 0, pads)
    return b


def annular_max():
    """The board minimum is zero. A separate offset pad has a ring of 0.096148 mm.
    Overlapping pads change the ring. J6 and J7 also have an explicit minimum.
    J8 to J15 test minimums, slots, different pad shapes and odd drills."""
    b = Board("annular_max", severities={"holes_co_located": "error"}, dru="""(version 1)
(rule maximum (condition "A.NetName == 'A'") (constraint annular_width (max 0.05mm)))
(rule minimum (condition "A.NetName == 'C'") (constraint annular_width (min 0.401mm)))
(rule equality (condition "A.NetName == 'D'") (constraint annular_width (min 0.4mm)))
(rule mixed (condition "A.NetName == 'E'") (constraint annular_width (max 0.098mm)))
(rule rounding (condition "A.NetName == 'F'") (constraint annular_width (max 0.096147mm)))
(rule overlap (condition "A.memberOfFootprint('J5') || A.memberOfFootprint('J18')") (constraint annular_width (max 0.18mm)))
(rule both (condition "A.NetName == 'B'") (constraint annular_width (min 0.02mm) (max 0.05mm)))
""")
    b.outline(-5, -5, 75, 18)
    for i, (net, second, distance) in enumerate([("A", "1", 4), ("A", "2", 4), ("A", None, 0),
                                                  ("A", "1", 0), ("A", "1", 1.2),
                                                  ("B", "1", 4), ("B", "1", 0)]):
        body = ('(size 1.6 1.6) (drill 0.8 (offset 0.3 0)) (layers "*.Cu" "*.Mask")'
                ' (net %d "%s")' % (b.net(net), net))
        pads = [(num, "thru_hole", "circle", (x, 0), 0, body) for num, x in [("1", 0), (second, distance)] if num]
        b.footprint("J%d" % (i + 1), 10 * i, 0, 0, pads)
    # J8 and J9 have 0.4 mm rings. The fast path must still test the minimum.
    # J10 and J11 use a rectangle and slots. Only the second ring exceeds 0.098 mm.
    # J12 to J15 differ by 1 nm in drill diameter, alone and in a pair.
    cases = [("C", "0.8", "circle"), ("D", "0.8", "circle"),
             ("E", "0.8", "rect"), ("E", "oval 0.8 0.6", "circle"),
             ("F", "0.8", None), ("F", "0.800001", None),
             ("F", "0.8", "circle"), ("F", "0.800001", "circle")]
    for i, (net, drill, second) in enumerate(cases):
        centred = net in ("C", "D")
        if not centred:
            drill += " (offset 0.3 0)"
        body = ('(size 1.6 1.6) (drill %s) (layers "*.Cu" "*.Mask")'
                ' (net %d "%s")' % (drill, b.net(net), net))
        pads = [("1", "thru_hole", "circle", (0, 0), 0, body)]
        if second:
            pads.append(("1", "thru_hole", second, (1.4 if centred else 1.2, 0), 0, body))
        b.footprint("J%d" % (i + 8), 10 * i, 6, 0, pads)
    # Check both directions of the offset at maxima of 0.098 and 0.18 mm.
    for i, offset in enumerate([0.3, -0.3, -0.3]):
        body = ('(size 1.6 1.6) (drill 0.8 (offset %g 0)) (layers "*.Cu" "*.Mask")'
                ' (net %d "E")' % (offset, b.net("E")))
        b.footprint("J%d" % (i + 16), 10 * i, 12, 0, [
            ("1", "thru_hole", "circle", (x, 0), 0, body) for x in (0, 1.2)])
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


def via_types():
    """Item 2 (plan): micro, blind and buried vias, which KiCad checks against their own
    minimums. KiCad 10.0.8 applies min_microvia_diameter and min_microvia_drill to microvias
    (an implicit rule "A.Via_Type == 'Micro'") and the through-via minimums to blind and buried
    vias; the old "allow microvias / blind and buried vias" settings are read and ignored. The
    Default class's microvia sizes equal the board's, so its netclass rule for microvias (whose
    minimum is the class's microvia diameter) gives the same answer. Hole to hole: two vias are
    tested only when they share a copper layer (blind and buried holes are drilled before
    lamination), and two microvias never. Every pair is on one net, so only holes are tested."""
    b = Board("via_types", inner=4,
              rules={"min_via_diameter": 0.5, "min_through_hole_diameter": 0.3, "min_microvia_diameter": 0.2,
                     "min_microvia_drill": 0.1, "min_via_annular_width": 0.1, "min_hole_to_hole": 0.25},
              default_class={"microvia_diameter": 0.2, "microvia_drill": 0.1})
    b.outline(-5, -5, 55, 25)
    micro = ("F.Cu", "In1.Cu")
    # Sizes, one via each.
    b.via(0, 0, 0.15, 0.1, "M1", micro, extra=" micro")      # diameter < 0.2; ring 0.025 < 0.1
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


def hole_ties():
    """Each round drill has a diameter of 300001 nm and a radius of 150000 nm."""
    b = Board("hole_ties", rules={"min_hole_to_hole": 0.3}, default_class={"clearance": 0})
    b.outline(0, 0, 20, 32)
    b.net("A")

    def via(x, y):
        b.raw('(via (at %.6f %.6f) (size 0.4) (drill 0.300001) (layers "F.Cu" "B.Cu") (net 1) (uuid "%s"))'
              % (x, y, b.uuid()))

    def pad(plated, dx=0, dy=0, slot=False):
        size, drill = ("0.6 0.300001", "oval 0.6 0.300001") if slot else ("0.300001 0.300001", "0.300001")
        if plated:
            size = "0.8 0.4" if slot else "0.4 0.4"
        body = '(size %s) (drill %s) (layers "*.Cu" "*.Mask")' % (size, drill)
        return ("1" if plated else "", "thru_hole" if plated else "np_thru_hole", "oval" if slot else "circle",
                (dx, dy), 0, body + (' (net 1 "A")' if plated else ""))

    for i, delta in enumerate((-1, 0, 1)):
        x = 5 + 5 * i
        # The middle column has a distance of 599499.676 nm. It rounds up to the limit.
        dx, dy = (599499 + delta) / 1e6, 0.0009
        via(x, 3)
        via(x + dx, 3 + dy)
        b.footprint("P%d" % i, x, 7, 0, [pad(True)])
        via(x + dx, 7 + dy)
        b.footprint("H%d" % i, x, 11, 0, [pad(False), pad(True, dx, dy)])
        b.footprint("N%d" % i, x, 15, 0, [pad(False), pad(False, dx, dy)])
        # KiCad excludes both kinds of slot. A round drill would fail in the first column.
        for j, plated in enumerate((False, True)):
            b.footprint("S%d%d" % (i, j), x, 19 + 4 * j, 0, [pad(plated, slot=True), pad(True, dx, dy)])
        via(x, 27)
        via(x + (500 + delta) / 1e6, 27)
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


def zone_islands():
    """A saved zone without a net has two islands. Each has a track too close to it."""
    b = Board("zone_islands")
    b.outline(0, 0, 30, 20)
    b.raw('\t(zone (net 0) (net_name "") (layer "F.Cu") (uuid "%s") (hatch edge 0.5) '
          '(connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no) '
          '(fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5)) '
          '(polygon (pts (xy 5 5) (xy 25 5) (xy 25 15) (xy 5 15))) '
          '(filled_polygon (layer "F.Cu") (pts (xy 5 5) (xy 14 5) (xy 14 15) (xy 5 15))) '
          '(filled_polygon (layer "F.Cu") (pts (xy 16 5) (xy 25 5) (xy 25 15) (xy 16 15))))' % b.uuid())
    b.track(6, 4.8, 10, 4.8, 0.2, "F.Cu", "Left")
    b.track(20, 4.8, 24, 4.8, 0.2, "F.Cu", "Right")
    return b


def straight_graphics():
    """KiCad loads these arcs as segments. Their centres are outside the coordinate range."""
    b = Board("straight_graphics", rules={"min_copper_edge_clearance": 0.2})
    b.raw('\t(gr_arc (start 0 0) (mid 10 -0.01) (end 20 0) (stroke (width 0.05) (type default)) '
          '(layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    for start, end in [("20 0", "20 20"), ("20 20", "0 20"), ("0 20", "0 0")]:
        b.raw('\t(gr_line (start %s) (end %s) (stroke (width 0.05) (type default)) '
              '(layer "Edge.Cuts") (uuid "%s"))' % (start, end, b.uuid()))
    b.track(9, 0.295, 11, 0.295, 0.2, "F.Cu", "A")
    body = ('(size 0.2 0.2) (layers "F.Cu") (options (clearance outline) (anchor circle)) '
            '(primitives (gr_arc (start 0 0) (mid 5 -0.004) (end 10 0) (width 0.2))) (net %d "B")' % b.net("B"))
    b.footprint("P1", 5, 10, 0, [("1", "smd", "custom", (0, 0), 0, body)])
    b.track(9, 10.398, 11, 10.398, 0.2, "F.Cu", "C")
    return b


def literal_classes():
    """Two classes match CLK by name. A wildcard also matches CLK and CLK1."""
    b = Board("literal_classes", classes=[{"name": "Alpha", "clearance": 0.5, "priority": 0},
                                          {"name": "Bus", "clearance": 0.3, "priority": 1},
                                          {"name": "Narrow", "clearance": 0.1, "priority": 0}])
    b.project_patterns = [{"netclass": "Narrow", "pattern": "CLK"}, {"netclass": "Bus", "pattern": "CLK*"},
                          {"netclass": "Alpha", "pattern": "CLK"}]
    b.outline(0, 0, 40, 20)
    for x, name, gap in [(5, "CLK", 0.4), (12, "CLK1", 0.4), (19, "CLK2", 0.25), (26, "clk", 0.25)]:
        b.track(x, 5, x + 3, 5, 0.2, "F.Cu", name)
        b.track(x, 5.2 + gap, x + 3, 5.2 + gap, 0.2, "F.Cu", "GND")
    return b


def rule_stack():
    """KiCad rejects the file when one call has more than 100 arguments."""
    args = ",".join(["'G'"] * 101)
    b = Board("rule_stack", dru='(version 1)\n(rule first (constraint track_width (min 0.5mm)))\n'
              '(rule overflow (condition "A.memberOfGroup(%s)") (constraint track_width (min 1mm)))\n' % args)
    b.outline(0, 0, 20, 20)
    b.track(1, 1, 5, 1, 0.2, "F.Cu", "X")
    return b


def numeric_pad_net():
    """An unquoted legacy pad net name starts with a plus sign."""
    b = Board("numeric_pad_net", dru='(version 1)\n(rule supply (condition "A.NetName == \'+12\'") '
                                      '(constraint clearance (min 0.5mm)))\n')
    b.outline(0, 0, 20, 20)
    body = '(size 1 1) (layers "F.Cu") (net %d +12)' % b.net("+12")
    b.footprint("P1", 5, 5, 0, [("1", "smd", "circle", (0, 0), 0, body)])
    b.track(4, 6, 6, 6, 0.2, "F.Cu", "GND")
    return b


def creep_arc_ends():
    """The nearest point on the circle is outside the arc. Both arc ends are in range."""
    b = creep_board("creep_arc_ends", "(rule ends (constraint creepage (min 10mm)))\n")
    b.track(2, 12, 5, 12, 0.2, "F.Cu", "A")
    b.arc((10.96, 12), (12.96, 14), (10.96, 16), 0.2, "F.Cu", "B")
    return b


def creep_backdrill():
    """Use a second track on the opposite face to check that the bore stops at its last layer."""
    b = creep_board("creep_backdrill", "(rule bore (constraint creepage (min 2mm)))\n", inner=2)
    b.via(5, 10, 1, 0.4, "V", extra=' (backdrill (size 1) (layers "F.Cu" "In1.Cu"))')
    body = ('(size 1 1) (drill 0.4) (layers "*.Cu") (tertiary_drill (size 1.2) (layers "B.Cu" "In2.Cu")) '
            '(net %d "P")' % b.net("P"))
    b.footprint("P1", 20, 10, 0, [("1", "thru_hole", "circle", (0, 0), 0, body)])
    for x in (5, 20):
        b.track(x - 1, 11.5, x + 1, 11.5, 0.2, "F.Cu", "F%d" % x)
        b.track(x - 1, 11.5, x + 1, 11.5, 0.2, "B.Cu", "B%d" % x)
    return b


def creep_ties():
    """Test all six pairs of copper shapes near the 400000 nm limit in steps of 1 nm."""
    b = creep_board("creep_ties", '(rule all (constraint creepage (min 0.4mm)))\n'
                    '(rule far (condition "A.NetName == \'UNUSED\'") (constraint creepage (min 1mm)))\n',
                    outline=(0, 0, 32, 40))

    def via(x, y, net):
        b.raw('(via (at %.6f %.6f) (size 0.2) (drill 0.1) (layers "F.Cu" "B.Cu") (net %d) (uuid "%s"))'
              % (x, y, b.net(net), b.uuid()))

    for i, delta in enumerate((-1, 0, 1)):
        x = 6 + 10 * i
        # The middle column has a distance of 599999.675 nm between centres.
        # KiCad rounds it for two circles and for a segment end against a circle.
        dx, dy = (599999 + delta) / 1e6, 0.0009
        via(x, 4, "A%d" % i)
        via(x + dx, 4 + dy, "B%d" % i)
        b.track(x - 1, 10, x, 10, 0.2, "F.Cu", "C%d" % i)
        via(x + dx, 10 + dy, "D%d" % i)
        # Two segments keep the square root in double precision.
        b.track(x - 1, 16, x, 16, 0.2, "F.Cu", "E%d" % i)
        b.raw('(segment (start %.6f %.6f) (end %d 16) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (x + dx, 16 + dy, x + 2, b.net("F%d" % i), b.uuid()))
        # A circle inside an arc. KiCad subtracts the rounded centre distance.
        b.arc((x + 1, 22), (x, 23), (x - 1, 22), 0.2, "F.Cu", "G%d" % i)
        via(x + 0.0006, 22 + (500000 - delta) / 1e6, "H%d" % i)
        # The larger search limit lets KiCad test the outer edge of the arc.
        b.arc((x + 1, 28), (x, 29), (x - 1, 28), 0.2, "F.Cu", "I%d" % i)
        y = 29 + (600000 + delta) / 1e6
        b.raw('(segment (start %d %.6f) (end %d %.6f) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (x - 1, y, x + 1, y, b.net("J%d" % i), b.uuid()))
        b.arc((x + 1, 34), (x, 35), (x - 1, 34), 0.2, "F.Cu", "K%d" % i)
        r = (1600000 + delta) / 1e6
        b.raw('(arc (start %.6f 34) (mid %d %.6f) (end %.6f 34) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (x + r, x, 34 + r, x - r, b.net("L%d" % i), b.uuid()))
    return b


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


def track_collinear():
    """Coincident, collinear, overlapping, reversed and zero-length track joints where both
    x86-64 and ARM64 builds of KiCad 10.0.9 agree. Pins unclamped acos (45 deg and (1, 5) give
    NaN and no finding; (3, 2) gives 0 deg and (1, 2) gives 8.538e-7 deg), reversed overlap
    (90 deg), end-to-end (180 deg), different nets/widths/layers, 1 nm separation, and
    zero-length tracks (including SEG::intersects asymmetry when off a diagonal)."""
    b = Board("track_collinear", dru='''(version 1)
(rule ang (constraint track_angle (min 95) (max 175)))
''')
    b.outline(-10, -10, 120, 90)
    # (name, (x0, y0, x1, y1, w, net_suffix, layer), (x0, y0, x1, y1, w, net_suffix, layer))
    cases = [
        ("AX_SAME",    (0, 0, 3, 0, 0.25, "A", "F.Cu"),        (0, 0, 3, 0, 0.30, "A", "F.Cu")),         # 0 deg: 2
        ("AX_REV",     (0, 0, 3, 0, 0.25, "A", "F.Cu"),        (3, 0, 0, 0, 0.30, "A", "F.Cu")),         # 90 deg: 2
        ("AX_END",     (0, 0, 3, 0, 0.25, "A", "F.Cu"),        (3, 0, 6, 0, 0.30, "A", "F.Cu")),         # 180 deg: 2
        ("DIFF_NET",   (0, 0, 3, 0, 0.20, "A", "F.Cu"),        (0, 0, 3, 0, 0.20, "B", "F.Cu")),         # 0 deg: 2
        ("DIFF_WIDTH", (0, 0, 3, 0, 0.10, "A", "F.Cu"),        (0, 0, 3, 0, 0.50, "A", "F.Cu")),         # 0 deg: 2
        ("DIFF_LAYER", (0, 0, 3, 0, 0.20, "A", "F.Cu"),        (0, 0, 3, 0, 0.20, "A", "B.Cu")),         # none: 0
        ("PART_REV",   (0, 0, 4, 0, 0.20, "A", "F.Cu"),        (5, 0, 1, 0, 0.20, "A", "F.Cu")),         # 90 deg: 2
        ("SUB_SAME",   (0, 0, 4, 0, 0.20, "A", "F.Cu"),        (0, 0, 2, 0, 0.20, "A", "F.Cu")),         # 0 deg: 2
        ("SUB_REV",    (0, 0, 4, 0, 0.20, "A", "F.Cu"),        (2, 0, 0, 0, 0.20, "A", "F.Cu")),         # 90 deg: 2
        ("GAP_1NM",    (0, 0, 3, 0, 0.20, "A", "F.Cu"),        (3.000001, 0, 6, 0, 0.20, "A", "F.Cu")),  # none: 0
        ("OFF_1NM",    (0, 0, 3, 0, 0.20, "A", "F.Cu"),        (0, 0.000001, 3, 0.000001, 0.20, "A", "F.Cu")),  # none: 0
        ("DIAG45",     (0, 0, 3, 3, 0.20, "A", "F.Cu"),        (0, 0, 3, 3, 0.20, "A", "F.Cu")),         # NaN: 0
        ("C1_5",       (0, 0, 1, 5, 0.20, "A", "F.Cu"),        (0, 0, 1, 5, 0.20, "A", "F.Cu")),         # NaN: 0
        ("C3_2_SAME",  (0, 0, 3, 2, 0.20, "A", "F.Cu"),        (0, 0, 3, 2, 0.20, "A", "F.Cu")),         # 0 deg: 2
        ("C3_2_END",   (0, 0, 3, 2, 0.20, "A", "F.Cu"),        (6, 4, 3, 2, 0.20, "A", "F.Cu")),         # 180 deg: 2
        ("C1_2_SAME",  (0, 0, 1, 2, 0.20, "A", "F.Cu"),        (0, 0, 1, 2, 0.20, "A", "F.Cu")),         # 8.538e-7 deg: 2
        ("ZERO_ZERO",  (0, 0, 0, 0, 0.20, "A", "F.Cu"),        (0, 0, 0, 0, 0.20, "A", "F.Cu")),         # 90 deg: 2
        ("ZERO_MID",   (1.5, 0, 1.5, 0, 0.20, "A", "F.Cu"),    (0, 0, 3, 0, 0.20, "A", "F.Cu")),         # 90 deg: 2
        ("ZERO_DIAG",  (0, 0, 0, 0, 0.20, "A", "F.Cu"),        (0, 0, 3, 3, 0.20, "A", "F.Cu")),         # 90 deg: 2
        ("ZERO_OFF",   (0.05, 0.06, 0.05, 0.06, 0.20, "A", "F.Cu"), (0, 0, 3, 3, 0.20, "A", "F.Cu")),    # 90 deg: 1
    ]
    for idx, (name, a, c) in enumerate(cases):
        ox, oy = 5 + (idx % 5) * 22, 5 + (idx // 5) * 20
        for s in (a, c):
            net = "%s_%s" % (name, s[5])
            b.raw('\t(segment (start %.6f %.6f) (end %.6f %.6f) (width %g) (layer "%s") (net %d) (uuid "%s"))' % (
                ox + s[0], oy + s[1], ox + s[2], oy + s[3], s[4], s[6], b.net(net), b.uuid()))
        if name == "DIFF_NET":
            # Anchor each net with a pad away from the midpoint joint (ox + 1.5, oy) so KiCad's
            # net propagation is deterministic.
            smd_pad(b, "P_DN1", ox, oy, 0.3, 0.3, "DIFF_NET_A")
            smd_pad(b, "P_DN2", ox + 3, oy, 0.3, 0.3, "DIFF_NET_B")
    return b


def corpus_parity_1():
    """Real-world open-hardware corpus parity fixes (batch 1):
    - Single-sided PTH pad (F.Cu only) expands onto B.Cu via FixUpPadsForBoard and breaks a
      B.Cu zone's clearance (bus-pirate-5-plank).
    - Net-tie pad vs unrelated footprint pad: lower-UUID roundrect pad whose SHAPE::Collide point
      lies outside the companion tie pad (moteus-x1 R16/NT6, shrunk), and lower-UUID net-tie pad
      touching an unrelated pad (moteus-x1 NT5/R15).
    - Copper pad local clearance override vs non-copper NPTH hole is ignored while the NPTH pad's
      own override applies; against an NPTH pad with an annular ring the copper override applies
      (olimex-rp2350-pico2-xxl).
    - NPTH pad listing F&B.Cu with no annular ring is skipped for copper_edge_clearance, while an
      NPTH pad with an annular ring is checked (crkbd-corne-chocolate, inkplate-10).
    - Zero-length straight track inside a diagonal track's bounding box reports tracks_crossing
      only when the zero-length track has the lower UUID (zynq-som)."""
    b = Board("corpus_parity_1", rules={"min_copper_edge_clearance": 0.5, "min_hole_clearance": 0.25})
    b.outline(0, 0, 60, 40)
    # 1. Single-sided PTH pad vs opposite-side B.Cu zone fill (0.05 mm < 0.2 mm).
    b.footprint("P1", 10, 10, 0, [
        ("1", "thru_hole", "circle", (0, 0), 0,
         '(size 1.4 1.4) (drill 0.8) (layers "F.Cu" "F.Mask") (remove_unused_layers no) (net %d "A")' % b.net("A")),
    ])
    b.raw('\t(zone (net %d) (net_name "GND") (layer "B.Cu") (uuid "%s") (hatch edge 0.5)'
          ' (connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no) (fill yes)'
          ' (polygon (pts (xy 10.75 8) (xy 13 8) (xy 13 12) (xy 10.75 12)))'
          ' (filled_polygon (layer "B.Cu") (pts (xy 10.75 8) (xy 13 8) (xy 13 12) (xy 10.75 12))))'
          % (b.net("GND"), b.uuid()))
    # 2a. Shrunk moteus-x1 R16/NT6: roundrect pad (lower UUID) vs net-tie circle pad -> clearance.
    b.raw('\t(footprint "T:R16" (layer "F.Cu") (at 25 10 180) (uuid "%s") (property "Reference" "R16" (at 0 0) (layer "F.SilkS"))'
          ' (pad "1" smd roundrect (at -2.9625 0 180) (size 1.225 3.35) (layers "F.Cu" "F.Mask") (roundrect_rratio 0.204082)'
          ' (net %d "SPX_Q") (uuid "00000000-0000-4000-8000-000000000101")))' % (b.uuid(), b.net("SPX_Q")))
    b.raw('\t(footprint "T:NT6" (layer "F.Cu") (at 27.3375 10.425) (uuid "%s") (property "Reference" "NT6" (at 0 0) (layer "F.SilkS"))'
          ' (net_tie_pad_groups "1, 2")'
          ' (pad "1" smd circle (at -0.127 0) (size 0.254 0.254) (layers "F.Cu") (net %d "SXX_P") (uuid "00000000-0000-4000-8000-000000000102"))'
          ' (pad "2" smd circle (at 0.127 0) (size 0.254 0.254) (layers "F.Cu") (net %d "SPX_Q") (uuid "00000000-0000-4000-8000-000000000103")))'
          % (b.uuid(), b.net("SXX_P"), b.net("SPX_Q")))
    # 2b. Shrunk moteus-x1 NT5/R15: net-tie circle pad (lower UUID) touching unrelated roundrect -> short.
    b.raw('\t(footprint "T:NT5" (layer "F.Cu") (at 42.35 10.3) (uuid "%s") (property "Reference" "NT5" (at 0 0) (layer "F.SilkS"))'
          ' (net_tie_pad_groups "1, 2")'
          ' (pad "1" smd circle (at -0.127 0) (size 0.254 0.254) (layers "F.Cu") (net %d "SXX_N") (uuid "00000000-0000-4000-8000-000000000201"))'
          ' (pad "2" smd circle (at 0.127 0) (size 0.254 0.254) (layers "F.Cu") (net %d "GNDPWR") (uuid "00000000-0000-4000-8000-000000000202")))'
          % (b.uuid(), b.net("SXX_N"), b.net("GNDPWR")))
    b.raw('\t(footprint "T:R15" (layer "F.Cu") (at 40 10) (uuid "%s") (property "Reference" "R15" (at 0 0) (layer "F.SilkS"))'
          ' (pad "2" smd roundrect (at 2.9625 0) (size 1.225 3.35) (layers "F.Cu" "F.Mask") (roundrect_rratio 0.204082)'
          ' (net %d "GNDPWR") (uuid "00000000-0000-4000-8000-000000000203")))' % (b.uuid(), b.net("GNDPWR")))
    # 3. Pad clearance override vs NPTH hole_clearance.
    b.footprint("MH1", 15, 25, 0, [
        ("", "np_thru_hole", "circle", (0, 0), 0, '(size 2.1 2.1) (drill 2.1) (layers "*.Cu" "*.Mask") (clearance 0.95)'),
    ])
    b.footprint("FID1", 17.52, 25, 0, [
        ("1", "connect", "circle", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (clearance 1.016) (net %d "F1")' % b.net("F1")),
    ])  # gap 0.97 >= 0.95: ok
    b.footprint("FID2", 15, 22.9, 0, [
        ("1", "connect", "circle", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (clearance 1.016) (net %d "F2")' % b.net("F2")),
    ])  # gap 0.55 < 0.95: hole_clearance
    b.footprint("MH2", 28, 25, 0, [
        ("", "np_thru_hole", "circle", (0, 0), 0, '(size 2.6 2.6) (drill 2.1) (layers "*.Cu" "*.Mask")'),
    ])  # has annular ring -> copper
    b.footprint("FID3", 30.52, 25, 0, [
        ("1", "connect", "circle", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (clearance 1.016) (net %d "F3")' % b.net("F3")),
    ])  # copper gap 0.72 < 1.016: clearance
    # 4. NPTH pad on F&B.Cu near Edge.Cuts: no annular ring skipped, with annular ring checked.
    b.footprint("NP1", 5, 0.3, 0, [
        ("", "np_thru_hole", "circle", (0, 0), 0, '(size 0.5 0.5) (drill 0.5) (layers "F&B.Cu" "*.Mask")'),
    ])
    b.footprint("NP2", 12, 0.6, 0, [
        ("", "np_thru_hole", "circle", (0, 0), 0, '(size 0.9 0.9) (drill 0.5) (layers "F&B.Cu" "*.Mask")'),
    ])
    # 5. Zero-length straight track inside a diagonal track's bounding box in both UUID orders,
    #    plus a distant zero-length track beyond m_DRCMaxClearance (no crossing even with lower UUID).
    b.raw('\t(segment (start 45 25) (end 45 25) (width 0.11) (layer "F.Cu") (net %d) (uuid "00000000-0000-4000-8000-000000000301"))'
          % b.net("Z1"))
    b.raw('\t(segment (start 45.8 25) (end 45 24.2) (width 0.3) (layer "F.Cu") (net %d) (uuid "00000000-0000-4000-8000-000000000302"))'
          % b.net("Z2"))
    b.raw('\t(segment (start 52 25) (end 52 25) (width 0.11) (layer "F.Cu") (net %d) (uuid "00000000-0000-4000-8000-000000000402"))'
          % b.net("Z3"))
    b.raw('\t(segment (start 52.8 25) (end 52 24.2) (width 0.3) (layer "F.Cu") (net %d) (uuid "00000000-0000-4000-8000-000000000401"))'
          % b.net("Z4"))
    b.raw('\t(segment (start 45 38) (end 45 38) (width 0.25) (layer "F.Cu") (net %d) (uuid "00000000-0000-4000-8000-000000000501"))'
          % b.net("Z5"))
    b.raw('\t(segment (start 45 28) (end 55 38) (width 0.25) (layer "F.Cu") (net %d) (uuid "00000000-0000-4000-8000-000000000502"))'
          % b.net("Z6"))
    return b


REVIEW_CREEPAGE_BOARDS = [creep_panel, creep_round, creep_max_only, creep_back_rule, creep_hole_track, creep_kicad_arcs,
                          creep_renet, creep_target, creep_target_alone, creep_edge_copper, creep_edge_track, creep_round_rects,
                          creep_round_walls, creep_fine_walls, creep_coarse_slot, creep_slot_limits,
                          creep_slot_sides, creep_small_cutouts, creep_track_ends, creep_zero_tracks]

CREEPAGE_BOARDS = [creep_ties, creep_gap, creep_conditional, creep_slot, creep_npth, creep_npth_slot, creep_notch, creep_arcs,
                   creep_pads, creep_layers, creep_vias, creep_block, creep_severity, creep_arc_tracks,
                   creep_no_net, creep_arc_ends, creep_backdrill] + REVIEW_CREEPAGE_BOARDS

def edge_npth_and_multi():
    """Corpus root cause #5 (sensor-watch, inkplate-6): copperless NPTH pads (size <= drill on
    F&B.Cu) are not on copper in KiCad (PAD::IsOnCopperLayer) and get no copper_edge_clearance,
    while an NPTH pad with an annular ring does; a PTH pad near a multi-segment Edge.Cuts corner
    gets one finding (KiCad stops at the first R-tree hit); a track near two Edge.Cuts segments
    gets both under --all-track-errors."""
    b = Board("edge_npth_and_multi", rules={"min_copper_edge_clearance": 0.6})
    segs = [(0, 2, 0, 20), (0, 20, 20, 20), (20, 20, 20, 0), (20, 0, 2, 0),
            (2, 0, 1, 0.4), (1, 0.4, 0.4, 1), (0.4, 1, 0, 2)]
    for x0, y0, x1, y1 in segs:
        b.raw('\t(gr_line (start %g %g) (end %g %g) (stroke (width 0.1) (type default)) '
              '(layer "Edge.Cuts") (uuid "%s"))' % (x0, y0, x1, y1, b.uuid()))
    # PTH pad near the multi-segment corner: violates multiple Edge.Cuts segments.
    b.footprint("H1", 1.2, 1.2, 0, [
        ("1", "thru_hole", "circle", (0, 0), 0, '(size 1.2 1.2) (drill 0.6) (layers "*.Cu" "*.Mask")')])
    # Copperless NPTH pads near edge (PAD::IsOnCopperLayer is false regardless of drill shape):
    # circle + round drill, oval + round drill, circle + oblong drill -> no copper_edge_clearance.
    b.footprint("H2", 0.7, 6, 0, [
        ("", "np_thru_hole", "circle", (0, 0), 0, '(size 0.9 0.9) (drill 0.9) (layers "F&B.Cu" "*.Mask")')])
    b.footprint("OV1", 0.7, 9, 0, [
        ("", "np_thru_hole", "oval", (0, 0), 0, '(size 1.0 1.0) (drill 1.0) (layers "F&B.Cu" "*.Mask")')])
    b.footprint("CI1", 0.7, 12, 0, [
        ("", "np_thru_hole", "circle", (0, 0), 0, '(size 1.0 1.0) (drill oval 1.2 1.2) (layers "F&B.Cu" "*.Mask")')])
    # NPTH pad WITH annular ring near edge: gets copper_edge_clearance.
    b.footprint("H3", 1.0, 16, 0, [
        ("", "np_thru_hole", "circle", (0, 0), 0, '(size 1.5 1.5) (drill 0.9) (layers "F&B.Cu" "*.Mask")')])
    # Track near two Edge.Cuts segments (bottom and right): gets both edge findings.
    b.track(19.0, 19.7, 19.7, 19.7, 0.2, "F.Cu", "A")
    return b


def no_project_defaults():
    """Corpus root cause #6 (ulx3s): a board with no sibling .kicad_pro file uses KiCad's
    BOARD_DESIGN_SETTINGS defaults (0.2 mm track width, 0.5 mm via diameter, 0.3 mm via drill,
    0.1 mm annular width, 0.1 mm microvia drill, 0.2 mm microvia diameter, 0.2 mm clearance,
    0.25 mm hole to hole, 0.5 mm edge clearance)."""
    b = Board("no_project_defaults", inner=2, write_project=False)
    b.outline(0, 0, 40, 40)
    b.track(5, 5, 10, 5, 0.19, "F.Cu", "A")                         # track_width (< 0.2)
    b.track(5, 7, 10, 7, 0.20, "F.Cu", "A")                         # ok
    b.via(15, 5, 0.49, 0.29, "A")                                   # via_diameter (< 0.5) + drill (< 0.3)
    b.via(18, 5, 0.50, 0.30, "A")                                   # ok
    b.via(21, 5, 0.50, 0.32, "A")                                   # annular_width (0.09 < 0.1)
    b.via(24, 5, 0.19, 0.09, "A", ("F.Cu", "In1.Cu"), " micro")     # microvia drill + diameter + annular
    b.via(27, 5, 0.40, 0.10, "A", ("F.Cu", "In1.Cu"), " micro")     # ok
    b.via(15, 10, 0.50, 0.30, "A").via(15.54, 10, 0.50, 0.30, "A")  # hole_to_hole (0.24 < 0.25)
    b.track(5, 15, 10, 15, 0.20, "F.Cu", "A").track(5, 15.39, 10, 15.39, 0.20, "F.Cu", "B")  # clearance (0.19 < 0.2)
    b.track(0.4, 25, 4, 25, 0.20, "F.Cu", "A")                      # copper_edge_clearance (0.3 < 0.5)
    return b


def noncopper_keepout():
    """Corpus root cause #7 (openesc-20x20): filled non-copper zones (B.SilkS, B.Mask, F.SilkS)
    inside rule areas that disallow zone fills (copperpour not_allowed) report items_not_allowed;
    unfilled zones, zones on a different layer, and zones merely touching the deflated outline
    do not."""
    b = Board("noncopper_keepout")
    b.outline(0, 0, 50, 40)

    def ko(name, layer_expr, pts):
        poly = " ".join("(xy %g %g)" % p for p in pts)
        b.raw('\t(zone (net 0) (net_name "") %s (uuid "%s") (name "%s") (hatch edge 0.5) '
              '(connect_pads (clearance 0)) (min_thickness 0.25) (filled_areas_thickness no) '
              '(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour not_allowed) (footprints allowed)) '
              '(fill (thermal_gap 0.5) (thermal_bridge_width 0.5)) (polygon (pts %s)))' % (
                  layer_expr, b.uuid(), name, poly))

    def noncu_zone(layer, pts, fill_pts=None):
        poly = " ".join("(xy %g %g)" % p for p in pts)
        fill = "(fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))" if fill_pts else "(fill (thermal_gap 0.5) (thermal_bridge_width 0.5))"
        fp = ""
        if fill_pts:
            fpoly = " ".join("(xy %g %g)" % p for p in fill_pts)
            fp = ' (filled_polygon (layer "%s") (pts %s))' % (layer, fpoly)
        b.raw('\t(zone (net 0) (net_name "") (layer "%s") (uuid "%s") (hatch edge 0.5) '
              '(connect_pads (clearance 0)) (min_thickness 0.25) (filled_areas_thickness no) '
              '%s (polygon (pts %s))%s)' % (layer, b.uuid(), fill, poly, fp))

    ko("ko_bsilk", '(layer "B.SilkS")', [(5, 5), (15, 5), (15, 15), (5, 15)])
    noncu_zone("B.SilkS", [(6, 6), (14, 6), (14, 14), (6, 14)], [(7, 7), (13, 7), (13, 13), (7, 13)])     # hit
    noncu_zone("B.SilkS", [(6, 6), (14, 6), (14, 14), (6, 14)], None)                                     # unfilled: ok
    noncu_zone("F.SilkS", [(6, 6), (14, 6), (14, 14), (6, 14)], [(7, 7), (13, 7), (13, 13), (7, 13)])     # other layer: ok
    noncu_zone("B.SilkS", [(15, 5), (20, 5), (20, 15), (15, 15)], [(15, 5), (20, 5), (20, 15), (15, 15)]) # touching only: ok

    ko("ko_bmask", '(layer "B.Mask")', [(25, 5), (35, 5), (35, 15), (25, 15)])
    noncu_zone("B.Mask", [(26, 6), (34, 6), (34, 14), (26, 14)], [(27, 7), (33, 7), (33, 13), (27, 13)])  # hit

    ko("ko_wild", '(layers "*.SilkS")', [(5, 22), (15, 22), (15, 32), (5, 32)])
    noncu_zone("F.SilkS", [(6, 23), (14, 23), (14, 31), (6, 31)], [(7, 24), (13, 24), (13, 30), (7, 30)]) # wildcard hit
    return b


def circle_in_rect():
    """KiCad 10.0.9 SHAPE_RECT vs SHAPE_CIRCLE collision parity: a circle (flashed or bare-hole
    via, round pad, square oval, near-circle roundrect) strictly inside an axis-aligned SHAPE_RECT
    pad reports clearance (with actual = dist_to_nearest_side - r_circle) instead of
    shorting_items, even when actual exceeds the required clearance. Rotated rect pads,
    non-zero-delta trapezoids, chamfered rects, elongated ovals, and unflashed PTH bare holes
    (SHAPE_SEGMENT) report shorting_items. A mixed-layer via that overlaps a through-hole rect
    pad edge on outer layers while its bare hole is strictly inside on inner layers reports both
    shorting_items and clearance."""
    dru = """(version 1)
(rule small_warn (severity warning) (condition "A.Reference == 'R_WARN' || B.Reference == 'R_WARN'") (constraint clearance (min 0.05mm)))
(rule rr_big (condition "A.Reference == 'RR_BIG' || B.Reference == 'RR_BIG'") (constraint clearance (min 1.2mm)))
(rule rr_tan0 (condition "A.Reference == 'RR_TAN0' || B.Reference == 'RR_TAN0'") (constraint clearance (min 0.0005mm)))
"""
    b = Board("circle_in_rect", inner=2, dru=dru)
    b.outline(-10, -10, 130, 80)

    def via_at(idx, vx, vy, rm=True, size=0.8, drill=0.4):
        net = "VB%d" % idx
        b.footprint("AB%d" % idx, vx, vy + 8, 0, [
            ("1", "smd", "circle", (0, 0), 0, '(size 1 1) (layers "B.Cu") (net %d "%s")' % (b.net(net), net))])
        b.track(vx, vy, vx, vy + 8, 0.2, "B.Cu", net)
        rm_s = " (remove_unused_layers yes)" if rm else ""
        b.raw('\t(via (at %.6f %.6f) (size %.6f) (drill %.6f) (layers "F.Cu" "B.Cu")%s (net %d) (uuid "%s"))' % (
            vx, vy, size, drill, rm_s, b.net(net), b.uuid()))

    def pad_fp(ref, x, y, shape, spec, ang=0, attr="smd", net="A"):
        ns = ' (net %d "%s")' % (b.net(net), net) if net else ""
        b.footprint(ref, x, y, ang, [("1", attr, shape, (0, 0), ang, spec + ns)])

    # Row 1 (y=10): unflashed via against rect pads (strictly inside, 1 nm inside, touching, 90 deg, 30 deg, small warning rule, no-net pad).
    pad_fp("R0", 10, 10, "rect", '(size 4 4) (layers "In1.Cu")', net="A1")
    via_at(0, 10, 10)
    pad_fp("R1NM", 25, 10, "rect", '(size 4 4) (layers "In1.Cu")', net="A2")
    via_at(1, 26.799999, 10)
    pad_fp("RTOUCH", 40, 10, "rect", '(size 4 4) (layers "In1.Cu")', net="A3")
    via_at(2, 41.8, 10)
    pad_fp("R90", 55, 10, "rect", '(size 4 3) (layers "In1.Cu")', ang=90, net="A4")
    via_at(3, 55, 10)
    pad_fp("R30", 70, 10, "rect", '(size 4 4) (layers "In1.Cu")', ang=30, net="A5")
    via_at(4, 70, 10)
    pad_fp("R_WARN", 85, 10, "rect", '(size 4 4) (layers "In1.Cu")', net="A6")
    via_at(5, 85, 10)
    pad_fp("RNONET", 100, 10, "rect", '(size 4 4) (layers "In1.Cu")', net=None)
    via_at(6, 100, 10)

    # Row 2 (y=30): flashed via, mixed-layer via+PTH rect, roundrect (center, big clearance, touching border, 30 deg), trapezoid (delta!=0, delta==0).
    pad_fp("RFLASH", 10, 30, "rect", '(size 4 4) (layers "F.Cu")', net="A7")
    via_at(7, 10, 30, rm=False)
    pad_fp("RMIX", 25, 30, "rect", '(size 4 4) (drill 0.4) (layers "*.Cu")', attr="thru_hole", net="A8")
    via_at(8, 26.7, 30, rm=True)
    pad_fp("RR0", 40, 30, "roundrect", '(size 4 4) (roundrect_rratio 0.1) (layers "In1.Cu")', net="A9")
    via_at(9, 40, 30)
    pad_fp("RR_BIG", 55, 30, "roundrect", '(size 4 4) (roundrect_rratio 0.1) (layers "In1.Cu")', net="A10")
    via_at(10, 55, 30)
    pad_fp("RR_SEG", 70, 30, "roundrect", '(size 4 4) (roundrect_rratio 0.1) (layers "In1.Cu")', net="A11")
    via_at(11, 71.0, 30)
    pad_fp("RR30", 85, 30, "roundrect", '(size 4 4) (roundrect_rratio 0.1) (layers "In1.Cu")', ang=30, net="A12")
    via_at(12, 85, 30)
    pad_fp("TRAP1", 100, 30, "trapezoid", '(size 4 4) (rect_delta 0 0.4) (layers "In1.Cu")', net="A13")
    via_at(13, 100, 30)
    pad_fp("TRAP0", 115, 30, "trapezoid", '(size 4 4) (rect_delta 0 0) (layers "In1.Cu")', net="A14")
    via_at(14, 115, 30)

    # Row 3 (y=50): custom pads (anchor rect + distant line -> clearance; anchor rect + filled gr_rect -> short),
    # pad-to-pad (round pad, square oval, elongated oval, unflashed PTH bare hole inside axis-aligned rect pad).
    pad_fp("CDIST", 10, 50, "custom",
           '(size 4 4) (layers "In1.Cu") (options (clearance outline) (anchor rect)) '
           '(primitives (gr_line (start 3 0) (end 4 0) (width 0.2)))', net="A15")
    via_at(15, 10, 50)
    pad_fp("COVER", 25, 50, "custom",
           '(size 4 4) (layers "In1.Cu") (options (clearance outline) (anchor rect)) '
           '(primitives (gr_rect (start -2 -2) (end 2 2) (fill yes)))', net="A16")
    via_at(16, 25, 50)

    pad_fp("PR1", 40, 50, "rect", '(size 4 4) (layers "F.Cu")', net="P1")
    pad_fp("PC1", 40, 50, "circle", '(size 0.8 0.8) (layers "F.Cu")', net="P2")
    pad_fp("PR2", 55, 50, "rect", '(size 4 4) (layers "F.Cu")', net="P3")
    pad_fp("PO_SQ", 55, 50, "oval", '(size 0.8 0.8) (layers "F.Cu")', net="P4")
    pad_fp("PR3", 70, 50, "rect", '(size 4 4) (layers "F.Cu")', net="P5")
    pad_fp("PO_EL", 70, 50, "oval", '(size 1.2 0.8) (layers "F.Cu")', net="P6")
    pad_fp("PR4", 85, 50, "rect", '(size 4 4) (layers "In1.Cu")', net="P7")
    pad_fp("PPTH", 85, 50, "circle", '(size 0.8 0.8) (drill 0.4) (layers "*.Cu") (remove_unused_layers yes)',
           attr="thru_hole", net="P8")
    pad_fp("RR_TAN0", 105, 50, "roundrect", '(size 6 6) (roundrect_rratio 0.1) (layers "F.Cu")', net="A17")
    via_at(17, 106.5, 50, rm=False, size=0.6, drill=0.3)
    return b


ARC_BOARDS = [arc_ties, round_edge_via, polygon_arc, large_arc, large_arc_search, large_circle, outline_curve, bezier_edge,
              full_polygon, full_graphic, full_track, full_pad, full_circle]

BOARDS = ARC_BOARDS + [roundrect_ties, polygon_ties, zone_ties, kicad_limits, via_over_via, arc_touch, colocated, custom_rules, pad_shapes, pad_rules, pad_holes, annular_max, annular_odd, annular_ovals, annular_sides, via_types,
          codex_pins, cw_arcs, touching, short_severity, short_ignored, layer_severity, crossing_no_shorts, crossing_no_holes,
          fuzz_found, no_hole_to_hole, hole_spacing_limit, hole_ties,
          zone_islands, straight_graphics, literal_classes, numeric_pad_net, rule_stack,
          arc_centres, turned_pads, net_of_group, track_shape, track_collinear, track_directed, track_precision, track_half_turn,
          rule_members, group_number, group_property, group_literal, rule_operators, rule_functions,
          class_pairs, class_priorities, circle_in_rect, edge_npth_and_multi, no_project_defaults, noncopper_keepout, corpus_parity_1] + CREEPAGE_BOARDS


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


def zone(b, net, layer, pts, priority=0, clearance=0.2, name=None):
    """A copper pour (unfilled: zones_board has KiCad fill it)."""
    body = " ".join("(xy %g %g)" % p for p in pts)
    b.items.append('\t(zone (net %d) (net_name "%s") (layer "%s") (uuid "%s")%s (hatch edge 0.5) (priority %d)'
                   ' (connect_pads (clearance %g)) (min_thickness 0.25) (filled_areas_thickness no)'
                   ' (fill (thermal_gap 0.5) (thermal_bridge_width 0.5)) (polygon (pts %s)))' % (
                       b.net(net), net, layer, b.uuid(), ' (name "%s")' % name if name else "", priority, clearance, body))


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
