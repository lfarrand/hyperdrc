# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Build the net length probe. The length rule belongs to item 73."""
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "kicad"))
from make_boards import Board


def probe():
    b = Board("length_probe", inner=2, dru='(version 1)\n(rule probe (constraint length (min 100mm)))\n')
    b.outline(0, 0, 40, 60)
    for y, net, via, layers in [(5, "Through", "", ("F.Cu", "B.Cu")),
                                (10, "Blind", " blind", ("In2.Cu", "B.Cu")),
                                (15, "Micro", " micro", ("F.Cu", "In1.Cu"))]:
        b.track(5, y, 10, y, 0.2, layers[0], net)
        b.via(10, y, 0.6, 0.3, net, layers=layers, extra=via)
        b.track(10, y, 15, y, 0.2, layers[1], net)
    b.track(5, 20, 10, 20, 0.2, "F.Cu", "Branch")
    b.track(10, 20, 14, 20, 0.2, "F.Cu", "Branch")
    b.track(10, 20, 10, 22, 0.2, "F.Cu", "Branch")
    b.arc((5, 27), (8, 24), (11, 27), 0.2, "F.Cu", "Arc")
    b.track(5, 32, 5.5, 32, 0.2, "F.Cu", "Die")
    b.track(5.5, 32, 5.5, 37, 0.2, "F.Cu", "Die")
    b.footprint("U1", 5, 32, 0, [("1", "smd", "rect", (0, 0), 0,
                                 '(size 2 2) (layers "F.Cu") (die_length 0.75) (net %d "Die")' % b.net("Die"))])
    b.arc((5, 42), (8, 39), (11, 42), 0.2, "F.Cu", "ArcPad")
    b.footprint("U2", 5, 42, 0, [("1", "smd", "rect", (0, 0), 0,
                                 '(size 2 2) (layers "F.Cu") (net %d "ArcPad")' % b.net("ArcPad"))])
    b.track(5, 48, 10.1, 48, 0.2, "F.Cu", "Offset")
    b.via(10, 48, 0.8, 0.3, "Offset")
    b.track(10, 48, 11, 49, 0.2, "In2.Cu", "Offset")
    b.track(5, 54, 10, 54, 0.2, "F.Cu", "Bridge")
    b.track(13, 54, 20, 54, 0.2, "F.Cu", "Bridge")
    b.raw('\t(zone (net %d) (net_name "Bridge") (layer "F.Cu") (uuid "%s") (hatch edge 0.5) '
          '(connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no) '
          '(fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5)) '
          '(polygon (pts (xy 9 53) (xy 14 53) (xy 14 55) (xy 9 55))) '
          '(filled_polygon (layer "F.Cu") (pts (xy 9 53) (xy 14 53) (xy 14 55) (xy 9 55))))'
          % (b.net("Bridge"), b.uuid()))
    return b


if __name__ == "__main__":
    probe().write(HERE)
