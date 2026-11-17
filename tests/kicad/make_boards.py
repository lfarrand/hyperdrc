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
    def __init__(self, name, inner=0, rules=None, severities=None, classes=None, dru=None):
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
        classes = [{"name": "Default", "clearance": 0.2, "track_width": 0.2, "via_diameter": 0.6, "via_drill": 0.3,
                    "diff_pair_gap": 0.25, "diff_pair_width": 0.2, "priority": 2147483647}] + self.classes
        return {"board": {"design_settings": ds}, "meta": {"filename": self.name + ".kicad_pro", "version": 3},
                "net_settings": {"classes": classes, "meta": {"version": 4}}}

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


BOARDS = [kicad_limits, via_over_via, arc_touch, colocated]


def main():
    for make in BOARDS:
        make().write()


if __name__ == "__main__":
    main()
