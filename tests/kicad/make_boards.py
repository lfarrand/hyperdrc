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
    def __init__(self, name, inner=0, rules=None, severities=None, classes=None, dru=None, default_class=None,
                 write_project=True, extra_layers=()):
        self.name = name
        self.version = 20241229
        self.inner = inner
        self.user_layers = []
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
        self.project_assignments = {}
        self.net_settings_version = 4
        self.net_settings = True      # False: a project file without net_settings
        self.exclusions = []  # drc_exclusions of the project, as KiCad writes them
        self.version = 20241229
        self.class_assignments = []
        self.symbols = None   # tools/schematic.py: a schematic beside the board
        self.text = None      # the whole board file, instead of the items
        self.paste = False     # list the paste layers (KiCad then reads the pads' paste layers)
        self.profiles = []
        self.stackup = ""
        self.text_variables = {}
        self.drawing_sheet = ""
        self.extra_layers = tuple(extra_layers)
        self.mask_setup = "(pad_to_mask_clearance 0)"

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

    def via(self, x, y, size, drill, net, layers=("F.Cu", "B.Cu"), extra="", uid=None, machining=""):
        self.items.append('\t(via%s (at %g %g) (size %g) (drill %g)%s (layers "%s" "%s") (net %d) (uuid "%s"))' % (
            extra, x, y, size, drill, " " + machining if machining else "", layers[0], layers[1], self.net(net),
            self.uuid(uid)))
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
        # KiCad numbers User.1 to User.45 with the odd integers from 39 to 127.
        for i in self.user_layers:
            layers += f'\n\t\t({37 + 2 * i} "User.{i}" user)'
        if self.paste:
            layers += '\n\t\t(13 "F.Paste" user)\n\t\t(15 "B.Paste" user)'
        for layer in self.extra_layers:
            layers += "\n\t\t" + layer
        nets = "\n".join('\t(net %d "%s")' % (i, n) for i, n in enumerate(self.nets))
        return (f'(kicad_pcb\n\t(version {self.version})\n\t(generator "hyperdrc-tests")\n\t(generator_version "9.0")\n'
                '\t(general\n\t\t(thickness 1.6)\n\t\t(legacy_teardrops no)\n\t)\n\t(paper "A4")\n'
                '\t(layers\n%s\n\t)\n\t(setup\n%s\t\t%s\n\t)\n%s\n%s\n)\n') % (
                    layers, self.stackup, self.mask_setup, nets, "\n".join(self.items))

    def project(self):
        ds = {"rules": self.rules}
        if self.severities is not None:
            ds["rule_severities"] = self.severities
        if self.exclusions:
            ds["drc_exclusions"] = self.exclusions
        default = {"name": "Default", "clearance": 0.2, "track_width": 0.2, "via_diameter": 0.6, "via_drill": 0.3,
                   "diff_pair_gap": 0.25, "diff_pair_width": 0.2, "priority": 2147483647}
        for k, v in self.default_class.items():
            if v is None:
                default.pop(k, None)
            else:
                default[k] = v
        classes = [default] + self.classes
        ns = {"classes": classes, "meta": {"version": self.net_settings_version}}
        if self.project_assignments:
            ns["netclass_assignments"] = self.project_assignments
        if self.project_patterns:
            ns["netclass_patterns"] = self.project_patterns
        project = {"board": {"design_settings": ds}, "meta": {"filename": self.name + ".kicad_pro", "version": 3}}
        if self.net_settings:
            project["net_settings"] = ns
        if self.class_assignments:
            project["component_class_settings"] = {"assignments": self.class_assignments, "meta": {"version": 0},
                                                   "sheet_component_classes": {"enabled": False}}
        if self.profiles:
            ns["meta"]["version"] = 5
            project["tuning_profiles"] = {"meta": {"version": 0}, "tuning_profiles_impedance_geometric": self.profiles}
        if self.text_variables:
            project["text_variables"] = self.text_variables
        if self.drawing_sheet:
            project["pcbnew"] = {"page_layout_descr_file": self.drawing_sheet}
        return project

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
        if self.symbols is not None:
            with open(os.path.join(folder, self.name + ".kicad_sch"), "w", encoding="utf-8", newline="\n") as f:
                f.write(schematic.schematic(self.name, self.symbols, self.uuid))


def lengths():
    """Item 73. Each rule measures the items it selects on each net."""
    dru = """(version 1)
(rule range (condition "A.NetClass == 'Bus'") (constraint length (min 4mm) (opt 5mm) (max 6mm)))
(rule target (condition "A.NetName == 'D_OPT'") (constraint length (opt 3mm)))
(rule skip (severity ignore) (condition "A.NetName == 'D_SKIP'") (constraint length (max 1mm)))
(rule top (layer "F.Cu") (condition "A.NetName == 'Sides'") (constraint length (min 4.000001mm)))
(rule bottom (layer "B.Cu") (condition "A.NetName == 'Sides'") (constraint length (max 4.999999mm)))
(rule path (severity warning) (condition "A.fromTo('u1-*','U2')") (constraint length (max 9mm)))
(rule both_names (condition "A.fromTo('U1*','U2')") (constraint length (min 20mm)))
(rule arc (condition "A.NetName == 'Arc'") (constraint length (max 6mm)))
(rule die (layer "F.Cu") (condition "A.NetName == 'Pad'") (constraint length (min 1mm)))
(rule via (condition "A.NetName == 'Via'") (constraint length (max 8mm)))
"""
    b = Board("lengths", dru=dru, classes=[{"name": "Bus", "priority": 0}])
    b.project_patterns = [{"netclass": "Bus", "pattern": "D_*"}]
    b.outline(0, 0, 30, 50)
    for i, (name, length) in enumerate([("LOW", 3), ("MIN", 4), ("MAX", 6), ("HIGH", 7), ("OPT", 8), ("SKIP", 9)]):
        y = 3 + 3 * i
        b.track(3, y, 3 + length, y, 0.2, "F.Cu", "D_" + name)
    b.track(3, 21, 7, 21, 0.2, "F.Cu", "Sides").track(7, 21, 12, 21, 0.2, "B.Cu", "Sides")
    b.via(7, 21, 0.6, 0.3, "Sides")
    for x, ref in [(3, "U1"), (13, "U2")]:
        body = '(size 1 1) (layers "F.Cu") (net %d "Path")' % b.net("Path")
        b.footprint(ref, x, 26, 0, [("1", "smd", "circle", (0, 0), 0, body)])
    b.track(3, 26, 8, 26, 0.2, "F.Cu", "Path").track(8, 26, 13, 26, 0.2, "F.Cu", "Path")
    b.track(8, 26, 8, 29, 0.2, "F.Cu", "Path")
    arc = b.uuid()
    b.arc((3, 35), (5, 33), (7, 35), 0.2, "F.Cu", "Arc", uid=arc)
    b.exclusions.append([f"length_out_of_range|5000000|35000000|{arc}|00000000-0000-0000-0000-000000000000", "arc centre"])
    body = '(size 1 1) (layers "B.Cu") (die_length 0.75) (net %d "Pad")' % b.net("Pad")
    b.footprint("U3", 3, 39, 0, [("1", "smd", "rect", (0, 0), 0, body)], back=True)
    b.track(3, 44, 7, 44, 0.2, "F.Cu", "Via").via(7, 44, 0.6, 0.3, "Via")
    b.track(7, 44, 11, 44, 0.2, "B.Cu", "Via")
    return b


def skews():
    """Item 74. Group skew, within_diff_pairs, reference ties, 1 nm exponent skew,
    negative max, opt-only, severities, combined length+skew, layer filter, fromTo, vias and die length."""
    dru = """(version 1)
(rule grp (condition "A.NetName == 'G_*'") (constraint skew (min 0.5mm) (opt 0.75mm) (max 1mm)))
(rule tiny (condition "A.NetName == 'TINY_*'") (constraint skew (max 0mm)))
(rule neg (condition "A.NetName == 'NEG_*'") (constraint skew (max -0.1mm)))
(rule opt_only (condition "A.NetName == 'OPT_*'") (constraint skew (opt 0.5mm)))
(rule warn (severity warning) (condition "A.NetName == 'W_*'") (constraint skew (max 0.5mm)))
(rule skip (severity ignore) (condition "A.NetName == 'W_SKIP'") (constraint skew (max 0.5mm)))
(rule dp (condition "A.NetName == 'DP*' || A.NetName == 'U_*' || A.NetName == 'SOLO'") (constraint skew (min 0.5mm) (max 1mm) (within_diff_pairs)))
(rule both (condition "A.inDiffPair('C')") (constraint length (min 8mm)) (constraint skew (max 1mm) (within_diff_pairs)))
(rule both_over (condition "A.NetName == 'C-' || A.NetName == 'Q'") (constraint skew (max 0.5mm)))
(rule top (layer "F.Cu") (condition "A.NetName == 'L_*'") (constraint skew (max 0.5mm)))
(rule path (condition "A.fromTo('U1-*','U2-*')") (constraint skew (max 1mm)))
(rule die_via (condition "A.NetName == 'DV_*'") (constraint skew (max 1mm)))
"""
    b = Board("skews", dru=dru)
    b.outline(0, 0, 50, 80)
    # Group: G_A=10 (ref), G_B=8 (fail max -2), G_C=10 (tied ref -> fail min 0), G_D=9.5 (ok).
    for i, (name, length) in enumerate([("G_A", 10), ("G_B", 8), ("G_C", 10), ("G_D", 9.5)]):
        b.track(3, 3 + 2 * i, 3 + length, 3 + 2 * i, 0.2, "F.Cu", name)
    # 1 nm skew (exponent form in KiCad: -1.000e-06 mm). Use raw segment to keep 6 decimals.
    b.raw('\t(segment (start 3 13) (end 11.000001 13) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
          % (b.net("TINY_A"), b.uuid()))
    b.track(3, 15, 11, 15, 0.2, "F.Cu", "TINY_B")
    # Negative max: even reference fails.
    b.track(3, 18, 11, 18, 0.2, "F.Cu", "NEG_A").track(3, 20, 11, 20, 0.2, "F.Cu", "NEG_B")
    # Opt only: no findings.
    b.track(3, 23, 10, 23, 0.2, "F.Cu", "OPT_A").track(3, 25, 5, 25, 0.2, "F.Cu", "OPT_B")
    # Warning and ignore override: W_A=10, W_B=8 (warning), W_SKIP=4 (ignored by rule skip).
    b.track(3, 28, 13, 28, 0.2, "F.Cu", "W_A").track(3, 30, 11, 30, 0.2, "F.Cu", "W_B").track(3, 32, 7, 32, 0.2, "F.Cu", "W_SKIP")
    # within_diff_pairs: DP- (lower netcode)=8, DP+=8 (DP+ fails min); U_P=10, U_N=7 (U_N fails max); SOLO=1 (unpaired).
    b.track(3, 36, 11, 36, 0.2, "F.Cu", "DP-").track(3, 38, 11, 38, 0.2, "F.Cu", "DP+")
    b.track(3, 40, 13, 40, 0.2, "F.Cu", "U_P").track(3, 42, 10, 42, 0.2, "F.Cu", "U_N")
    b.track(3, 44, 4, 44, 0.2, "F.Cu", "SOLO")
    # Combined length + skew and second rule overriding skew on C- and Q.
    b.track(3, 48, 13, 48, 0.2, "F.Cu", "C+").track(3, 50, 9, 50, 0.2, "F.Cu", "C-").track(3, 52, 8, 52, 0.2, "F.Cu", "Q")
    # Layer filter: L_A has 6mm on F.Cu + 5mm on B.Cu; L_B has 6mm on F.Cu -> 0mm skew on F.Cu.
    b.track(3, 56, 9, 56, 0.2, "F.Cu", "L_A").track(9, 56, 14, 56, 0.2, "B.Cu", "L_A")
    b.track(3, 58, 9, 58, 0.2, "F.Cu", "L_B")
    # fromTo skew: P_A has 10mm path + 2mm stub (excluded); P_B has 8mm path -> -2mm skew.
    b.footprint("U1", 3, 62, 0, [
        ("1", "smd", "circle", (0, 0), 0, '(size 1 1) (layers "F.Cu") (net %d "P_A")' % b.net("P_A")),
        ("2", "smd", "circle", (0, 4), 0, '(size 1 1) (layers "F.Cu") (net %d "P_B")' % b.net("P_B")),
    ])
    b.footprint("U2", 13, 62, 0, [
        ("1", "smd", "circle", (0, 0), 0, '(size 1 1) (layers "F.Cu") (net %d "P_A")' % b.net("P_A")),
        ("2", "smd", "circle", (-2, 4), 0, '(size 1 1) (layers "F.Cu") (net %d "P_B")' % b.net("P_B")),
    ])
    b.track(3, 62, 8, 62, 0.2, "F.Cu", "P_A").track(8, 62, 13, 62, 0.2, "F.Cu", "P_A").track(8, 62, 8, 64, 0.2, "F.Cu", "P_A")
    b.track(3, 66, 11, 66, 0.2, "F.Cu", "P_B")
    # Via height + pad-to-die: DV_A has 8mm + 1.6mm via height = 9.6mm; DV_B has 7mm + 0.5mm die = 7.5mm -> -2.1mm skew.
    b.track(3, 72, 7, 72, 0.2, "F.Cu", "DV_A").via(7, 72, 0.6, 0.3, "DV_A").track(7, 72, 11, 72, 0.2, "B.Cu", "DV_A")
    body = '(size 1 1) (layers "F.Cu") (die_length 0.5) (net %d "DV_B")' % b.net("DV_B")
    b.footprint("U3", 3, 76, 0, [("1", "smd", "rect", (0, 0), 0, body)])
    b.track(3, 76, 10, 76, 0.2, "F.Cu", "DV_B")
    return b


def sliver_pad_arcs():
    """KiCad exchanges the ends of the two custom pad arcs before it draws the strokes."""
    b = Board("sliver_pad_arcs", inner=2, severities={"copper_sliver": "error"}).outline(0, 0, 80, 60)
    b.paste = True
    # 104090601
    b.footprint("D64", 5, 45, 45, [("1", "connect", "custom", (0, 0), 0,
        '(size 0.3 0.46) (layers "*In.Cu") (options (clearance outline) (anchor rect)) '
        '(primitives (gr_arc (start 0.1 1) (mid -0.89 0.2) (end -0.7 0.8) (width 0.23)) '
        '(gr_line (start 0.26612 -0.321885) (end 0 1.4) (width 0.3)) '
        '(gr_poly (pts (xy -0.47 0.747758) (xy -0.7 -0.144303) (xy 1.5 -1.45) (xy -0.764236 -0.6)) '
        '(width 0) (fill yes)))')])
    # 104093212. The pads have the same position on different layers.
    b.footprint("D47", 5, 45, 45, [("1", "smd", "custom", (0, 0), 0,
        '(size 0.188469 0.5) (layers "B.Cu" "F.Paste") (options (clearance outline) (anchor rect)) '
        '(primitives (gr_arc (start 0.4 -1.199783) (mid -1.3 -1.4) (end 1.4 1.191629) (width 0.2)) '
        '(gr_poly (pts (xy 0.6 -0.509574) (xy -1.3 0.769447) (xy -0.52 0.45) (xy -0.3 0.17) '
        '(xy 1.1 -0.07) (xy -1.3 -1.286165) (xy 1.4 -0.35)) (width 0.1) (fill yes)) '
        '(gr_poly (pts (xy -0.5 0.6) (xy 1.234579 1.022686) (xy 0.42 0.99) (xy 1.4 -0.8)) '
        '(width 0.2) (fill yes)))')], back=True)
    return b


def sliver_pad_holes():
    """Join each hole to the pad outline before rotation. Only D101 has a sliver."""
    b = Board("sliver_pad_holes", inner=4, severities={"copper_sliver": "error"}).outline(0, 0, 80, 60)
    b.paste = True
    # 104093687
    b.footprint("D58", 75, 35, 332, [("1", "thru_hole", "custom", (0, 0), 0,
        '(size 1.41 0.65) (drill oval 1.37 0.05) (layers "F.Cu" "F.Mask" "F.Paste") '
        '(options (clearance outline) (anchor rect)) (primitives '
        '(gr_poly (pts (xy 0.45 -0.2) (xy 0.8 -1.2) (xy 1.02 -0.5) (xy 1 -0.9) (xy -0.75 1.25)) '
        '(width 0.2) (fill no)) (gr_poly (pts (xy 0.7 -0.8) (xy -0.5 -1) (xy 0.75 -0.71) '
        '(xy -1.276915 -0.145735)) (width 0) (fill yes)))')])
    # 104094224
    b.footprint("D101", 55, 45, 45, [("1", "smd", "custom", (0, 0), 0,
        '(size 1.4 0.2) (layers "F.Cu" "B.Mask") (options (clearance outline) (anchor rect)) '
        '(primitives (gr_poly (pts (xy 1 0.4) (xy 0.2 -0.49867) (xy 0.252804 0.85) (xy -1.131217 0.8)) '
        '(width 0.1) (fill no)) (gr_poly (pts (xy 0.25 -0.1) (xy -1.4 -0.85) (xy 0.521314 0) '
        '(xy -0.91 0.2)) (width 0) (fill yes)) (gr_line (start 0.9 -0.6) (end -0.5 -0.56) (width 0.2)))')], back=True)
    return b


def annular_pad_holes():
    """104090875. The horizontal cut divides the left edge of the rectangle."""
    b = Board("annular_pad_holes", inner=4, rules={"min_via_annular_width": 0.13}).outline(0, 0, 80, 60)
    return b.footprint("D80", 75, 15, 0, [("1", "thru_hole", "custom", (0, 0), 0,
        '(size 0.5 0.3) (drill oval 1.083317 0.8) (layers "*.Cu" "*.Mask") (options (clearance outline) (anchor rect)) '
        '(primitives (gr_rect (start -0.25 -0.149126) (end 0.940278 -1.046154) (width 0.2) (fill no)))')], back=True)


def annular_pad_rotation():
    """104090983. The annular width is exactly 100000 nm after rotation."""
    b = Board("annular_pad_rotation", inner=2, rules={"min_via_annular_width": 0.1}).outline(0, 0, 80, 60)
    return b.footprint("D60", 45, 25, 45, [("1", "thru_hole", "custom", (0, 0), 0,
        '(size 0.7 1.3) (drill 0.5) (layers "*In.Cu") (options (clearance outline) (anchor rect)) '
        '(primitives (gr_line (start 0.65 -1.1) (end -0.6 -0.45) (width 0.35)) '
        '(gr_line (start -1.41 1) (end 0.87 0.4) (width 0.05)))')])


def arc_roundrect_tie(thick=False):
    """104093220. The gap between the arc ends is less than the clearance plus the corner radius."""
    if thick:
        # After the 500 nm allowance, the disc test starts by 1 nm.
        b = Board("arc_roundrect_core", default_class={"clearance": 0.064649})
    else:
        b = Board("arc_roundrect_tie", rules={"min_clearance": 0.15})
    b.outline(0, 0, 80, 60)
    # Keep all six decimal places and the UUID order of the drawing and the pads.
    net = b.net("N2")
    return b.raw(f'''\t(footprint "hyperdrc:T70" (layer "B.Cu") (uuid "{b.uuid()}") (at 25 15 0)
\t\t(property "Reference" "T70" (at 0 -3 0) (layer "B.SilkS") (uuid "{b.uuid()}") (effects (font (size 1 1))))
\t\t(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1" "2" "X,X")
\t\t(fp_arc (start -0.1 1) (mid 0.05 -1.5) (end -0.354663 1) (stroke (width {0.5 if thick else 0.1}) (type solid)) (layer "B.Cu") (uuid "7bd24872-e37d-5e11-b9eb-9999d96ee485"))
\t\t(pad "3" smd circle (at -1.653379 -0.0883 0) (size 0.892425 0.785377) (layers "F.Cu" "F.Mask") (net {net} "N2") (uuid "b8c46256-6fa6-5ca6-9389-f34a488bde12"))
\t\t(pad "3" thru_hole roundrect (at 0.13733 0.237164 0) (size 0.762061 1.046116) (drill 0.250001) (layers "*.Cu" "*.Mask") (roundrect_rratio 0.25) (uuid "c9896b4b-63a4-5ff8-9754-57d9bb2443de"))
\t)''')


def arc_roundrect_core():
    """Only the inner rectangle is within the clearance of the thick arc."""
    return arc_roundrect_tie(thick=True)


def sliver_hole_tip():
    """A narrow tip in a hole disappears before the union with the island."""
    b = Board("sliver_hole_tip", severities={"copper_sliver": "error"}).outline(0, 0, 95, 20)
    # Keep enough vertices for the plane cache. Dimensions are in nm.
    plane = [(i * 25000, 0) for i in range(64)]
    plane.extend([(1600000, 0), (1600000, 1600000), (0, 1600000), (0, 800000),
                  (400000, 800000), (400000, 1200000), (799998, 1200000), (799641, 1198571),
                  (799645, 1198572), (800002, 1200000), (1200000, 1200000), (1200000, 400000),
                  (400000, 400000), (400000, 800000), (0, 800000)])
    island = [(600000, 850000), (650000, 800000), (1000000, 800000), (1000000, 900000),
              (850000, 900000), (799675, 1198700), (750000, 900000), (600000, 900000)]
    b.raw(f'\t(zone (net 0) (net_name "") (layer "B.Cu") (uuid "{b.uuid()}") '
          '(hatch edge 0.5) (min_thickness 0.1) (filled_areas_thickness no) '
          '(fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))'
          ' (polygon (pts (xy 4 4) (xy 5.6 4) (xy 5.6 5.6) (xy 4 5.6)))')
    for ring in (plane, island):
        pts = " ".join(f"(xy {4 + x / 1e6:.6f} {4 + y / 1e6:.6f})" for x, y in ring)
        b.raw(f'\t\t(filled_polygon (layer "B.Cu") (pts {pts}))')
    return b.raw('\t)')


def sliver_scanline():
    """The last triangle adds a scan line through the two other triangles."""
    b = Board("sliver_scanline", severities={"copper_sliver": "error"}).outline(85, 150, 185, 160)
    for points in (
        ((91693685, 154912971), (90686569, 154725471), (90666124, 154649170)),
        ((90666125, 154649171), (90686569, 154725471), (90726065, 154793880)),
        ((178291125, 154457679), (178270681, 154381379), (177751065, 154681380)),
    ):
        pts = " ".join(f"(xy {x / 1e6:.6f} {y / 1e6:.6f})" for x, y in points)
        b.raw(f'\t(gr_poly (pts {pts}) (stroke (width 0) (type default)) (fill yes) (layer "F.Cu") (uuid "{b.uuid()}"))')
    return b


def zone_arc_rounding():
    """Check the rounded top of the arc and a gap of 1 nm."""
    b = Board("zone_arc_rounding").outline(0, 0, 10, 10)
    for layer, y in (("F.Cu", "6.001505"), ("B.Cu", "6.001506")):
        for pts in ("(xy 3.999 3) (arc (start 3.999 5) (mid 5 6.001) (end 6.001 5)) (xy 6.001 3)",
                    f"(xy 4 {y}) (xy 6 {y}) (xy 6 8) (xy 4 8)"):
            b.raw(f'\t(zone (net {b.net("GND")}) (net_name "GND") (layer "{layer}") (uuid "{b.uuid()}") '
                  f'(hatch edge 0.5) (min_thickness 0.1) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5)) '
                  f'(polygon (pts {pts})))')
    return b


def connection_odd_pads():
    """Check the connection width after KiCad rounds the pad half sizes."""
    b = Board("connection_odd_pads", rules={"min_connection": 0.2, "max_error": 0.005}).outline(0, 0, 25, 23)
    for i, width in enumerate(("0.187998", "0.187999", "0.188000", "0.188001")):
        for j, shape in enumerate(("rect", "roundrect")):
            name = f"P{i}{j}"
            common = f'(layers "F.Cu") (net {b.net(name)} "{name}")'
            body = f"(size 2 2) {common}"
            bridge = f"(size 4 {width}) {common}" + (" (roundrect_rratio 0.25)" if j else "")
            b.footprint(name, 6 + j * 12, 4 + i * 5, 0, [
                ("1", "smd", "rect", (-2.5, 0), 0, body),
                ("2", "smd", "rect", (2.5, 0), 0, body),
                ("3", "smd", shape, (0, 0), 0, bridge)])
    return b


def connection_witnesses():
    """KiCad omits footprint zones and keeps half a nanometre for an arc."""
    b = Board("connection_witnesses", rules={"min_connection": 0.2}).outline(0, 0, 36, 18)
    for i, x in enumerate((9, 19, 29)):
        pts = [(x-4, 10), (x-2, 10), (x-2, 11), (x, 11), (x, 10), (x+2, 10),
               (x+2, 13), (x, 13), (x, 11.15), (x-2, 11.15), (x-2, 13), (x-4, 13)]
        poured(b, f"N{i}", "F.Cu", pts, pts)
        if not i:
            b.footprint("U1", 0, 0, 0, [], extra=b.items.pop())
        else:
            y = "11.075" if i == 1 else "11.0754"
            b.raw(f'\t(arc (start {x}.220 {y}) (mid {x+1}.220 12.075) (end {x+2}.220 {y}) '
                  f'(width 0.040001) (layer "F.Cu") (net {b.net(f"N{i}")}) (uuid "{b.uuid()}"))')
    return b


def connection_zone_order():
    """Three zones share each neck. KiCad chooses two before it omits footprint zones."""
    b = Board("connection_zone_order", rules={"min_connection": 0.2}).outline(0, 0, 22, 14)
    for i, x in enumerate((3, 13)):
        pts = [(x+dx, 7+dy) for dx, dy in
               [(0, 0), (2, 0), (2, 1), (4, 1), (4, 0), (6, 0), (6, 3),
                (4, 3), (4, 1.15), (2, 1.15), (2, 3), (0, 3)]]
        for j in range(3):
            poured(b, f"N{i}", "F.Cu", pts, pts, priority=j)
            if j > i:
                b.footprint(f"Z{i}{j}", 0, 0, 0, [], extra=b.items.pop())
    return b


def neck_graphics():
    """KiCad tests each graphic at the narrow end of a saved zone fill."""
    b = Board("neck_graphics", rules={"min_connection": 0.1}, dru="""(version 1)
(rule drawn (condition "A.Type == 'Graphic' || B.Type == 'Graphic'") (constraint connection_width (min 0.2mm)))
""").outline(0, 0, 120, 22)
    for i in range(14):
        x = 6 + 8*i
        pts = [(x-4, 10), (x-2, 10), (x-2, 11), (x, 11), (x, 10), (x+2, 10),
               (x+2, 13), (x, 13), (x, 11.15), (x-2, 11.15), (x-2, 13), (x-4, 13)]
        poured(b, "N", "F.Cu", pts, pts)
        if i == 0:
            shape = f'gr_line (start {x-1} 11.09) (end {x+1} 11.09)'
        elif i in (1, 2):
            shape = f'gr_circle (center {x} 11.09) (end {x+0.1} 11.09)'
        elif i in (3, 4):
            shape = f'gr_rect (start {x-0.2} 11) (end {x+0.2} 11.2)'
        elif i in (5, 6, 7):
            left = x + (0.220001 if i == 6 else 0.22)
            shape = f'gr_poly (pts (xy {left:.6f} 10) (xy {x+1} 10) (xy {x+1} 12) (xy {left:.6f} 12))'
        elif i == 8:
            shape = f'gr_curve (pts (xy {x-0.5} 11.09) (xy {x-0.2} 11.05) (xy {x+0.2} 11.12) (xy {x+0.5} 11.09))'
        elif i == 9:
            shape = f'gr_rect (start {x-0.2} 11) (end {x+0.2} 11.2) (radius 0.04)'
        else:
            delta = 0.000006 if i < 12 else -0.000006
            y1, y2 = 10.075 + delta, 12.075 + delta
            if i % 2:
                y1, y2 = y2, y1
            shape = f'gr_arc (start {x+1.22} {y1:.6f}) (mid {x+0.22} 11.075) (end {x+1.22} {y2:.6f})'
        fill = "(fill yes)" if i in (2, 4, 7) else ""
        b.raw(f'\t({shape} (stroke (width 0.04) (type default)) {fill} (layer "F.Cu") (net {b.net("N")}) (uuid "{b.uuid()}"))')
    return b


def curved_slivers():
    """Test a tip on each side, a curved polygon and curves with two inflections."""
    b = Board("curved_slivers").outline(0, 0, 50, 28)
    for layer in ("F.Cu", "B.Cu"):
        b.raw(f'\t(gr_poly (pts (xy 4 6.5) (xy 6 6.5) (xy 6 7.5) (xy 10 8) (xy 6 8.5) (xy 6 9.5) '
              f'(xy 4 9.5)) (stroke (width 0) (type default)) (fill yes) (layer "{layer}") (uuid "{b.uuid()}"))')
    b.exclusions.append(["copper_sliver|10000000|8000000|00000000-0000-0000-0000-000000000000|F.Cu", "Front tip"])
    b.raw(f'\t(gr_poly (pts (xy 20 5) (arc (start 20 8) (mid 22 10) (end 24 8)) (xy 24 5) '
          f'(arc (start 24 5) (mid 22 3) (end 20 5))) (stroke (width 0.1) (type default)) '
          f'(fill yes) (layer "F.Cu") (uuid "{b.uuid()}"))')
    for points in (((5, 18), (11, 24), (6, 22), (25, 18)), ((25, 18), (31, 24), (38, 13), (45, 18))):
        pts = " ".join(f"(xy {x} {y})" for x, y in points)
        b.raw(f'\t(gr_curve (pts {pts}) (stroke (width 0.1) (type default)) (layer "F.Cu") (uuid "{b.uuid()}"))')
    return b


def slivers():
    """Two front tips and one back tip survive the union. Cover the other tips with copper."""
    b = Board("slivers", severities={"copper_sliver": "error"}).outline(0, 0, 95, 20)
    for i in range(8):
        x = 10 + 11 * i
        # The tip starts 4 mm from its base. The last point is over the angle limit.
        reach = 2 if i == 7 else 4
        points = [(-6, -1.5), (-4, -1.5), (-4, -0.5), (reach - 4, 0), (-4, 0.5), (-4, 1.5), (-6, 1.5)]
        pts = " ".join("(xy %g %g)" % (x + dx, 8 + dy) for dx, dy in points)
        if i == 1:
            b.raw(f'\t(zone (net 0) (net_name "") (layer "B.Cu") (uuid "{b.uuid()}") (hatch edge 0.5) '
                  f'(min_thickness 0.1) (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5)) '
                  f'(polygon (pts {pts})) (filled_polygon (layer "B.Cu") (pts {pts})))')
        elif i == 2:
            local = " ".join("(xy %g %g)" % (5 + dx, dy) for dx, dy in points)
            b.footprint("P1", x - 5, 8, 0, [("1", "smd", "custom", (0, 0), 0,
                        f'(size 1 1) (layers "F.Cu") (options (clearance outline) (anchor rect)) '
                        f'(primitives (gr_poly (pts {local}) (width 0) (fill yes)))')])
        else:
            b.raw(f'\t(gr_poly (pts {pts}) (stroke (width 0) (type default)) (fill yes) (layer "F.Cu") (uuid "{b.uuid()}"))')
        if i == 3:
            b.track(x, 7, x, 9, 0.5, "F.Cu", "T")
        if i == 4:
            b.via(x, 8, 1, 0.3, "V")
        if i == 5:
            b.footprint("P2", x, 8, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu")')])
        if i == 6:
            b.arc((x + 1, 7), (x, 8), (x + 1, 9), 0.5, "F.Cu", "A")
    return b


def sliver_text():
    """Only the rear layer has an exposed tip. Both layers have the same pad."""
    b = Board("sliver_text", rules={"min_connection": 0.1}).outline(0, 0, 25, 16)
    b.footprint("U1", 5, 8, 0, [("1", "thru_hole", "custom", (0, 0), 0,
        '(size 1 1) (drill 0.3) (layers "*.Cu") (options (clearance outline) (anchor rect)) '
        '(primitives (gr_poly (pts (xy -1 -1.5) (xy 1 -1.5) (xy 1 -0.5) (xy 5 0) '
        '(xy 1 0.5) (xy 1 1.5) (xy -1 1.5)) (width 0) (fill yes)))')])
    b.raw(f'\t(gr_text "O" (at 10 8 30) (layer "F.Cu") (uuid "{b.uuid()}") '
          '(effects (font (size 2 2) (thickness 0.2) (italic yes))))')
    return b


def sliver_limits():
    """Move one vertex by 1 nm across each limit. A triangle needs more vertices to count."""
    b = Board("sliver_limits").outline(0, 0, 48, 12)
    for i, (width, reach) in enumerate([(w, 500000) for w in (79999, 80000, 80001)]
                                       + [(400000, x) for x in (1134255, 1134256, 1134257)]):
        x = 4 + 6 * i
        lo = 5 - (width // 2) / 1e6
        hi = lo + width / 1e6
        pts = [(x - 1, 4), (x, 4), (x, lo), (x + reach / 1e6, 5), (x, hi), (x, 6), (x - 1, 6)]
        text = " ".join("(xy %.6f %.6f)" % pt for pt in pts)
        b.raw(f'\t(gr_poly (pts {text}) (stroke (width 0) (type default)) (fill yes) (layer "F.Cu") (uuid "{b.uuid()}"))')
    for x in (37, 43):
        b.raw(f'\t(gr_poly (pts (xy {x} 4.8) (xy {x + 2} 5) (xy {x} 5.2)) (stroke (width 0) (type default)) '
              f'(fill yes) (layer "B.Cu") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_rect (start 42 4) (end 43.5 6) (stroke (width 0) (type default)) '
          f'(fill yes) (layer "B.Cu") (uuid "{b.uuid()}"))')
    return b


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
    # Keep both clearance findings active. The first radius exceeds 1 m.
    # The second is below the clearance plus half the track width.
    arc_id, line_id = large.uuid(), large.uuid()
    large.arc((20, 15), (30, 15.048), (40, 15), 0.2, "F.Cu", "F", arc_id)
    large.track(30, 15.4, 30, 15.8, 0.2, "F.Cu", "C", line_id)
    first, second = sorted((arc_id, line_id))
    large.exclusions.append([f"clearance|30000000|15400000|{first}|{second}", "Old marker near a large arc"])
    arc_id, line_id = large.uuid(), large.uuid()
    large.arc((10.24, 5.07), (9.75, 5), (10.24, 4.93), 0.1, "F.Cu", "D", arc_id)
    large.track(8.95, 5, 9.5, 5, 0.2, "F.Cu", "E", line_id)
    first, second = sorted((arc_id, line_id))
    large.exclusions.append([f"clearance|9500001|5000000|{first}|{second}", "Marker 1 nm from the track end"])
    return large


def large_arc_links():
    """A 2 m arc and a segment on the same net, with both UUID orders at the box limit."""
    b = Board("large_arc_links")
    b.outline(0, 0, 60, 90)
    for i, (net, gap) in enumerate(zip("ABCD", (0.14, 0.16, 0.12, 0.70))):
        y = 10 + 10 * i
        b.arc((10, y), (30, y + 0.1), (50, y), 0.2, "F.Cu", net)
        b.track(19.99, y - gap, 20.01, y - gap, 0.2, "F.Cu", net)
        smd_pad(b, net + "1", 10, y, 0.08, 0.08, net, shape="circle")
        smd_pad(b, net + "2", 20, y - gap, 0.08, 0.08, net, shape="circle")
    # At 300002 nm the boxes share one edge. At 300003 nm they are apart.
    for i, net in enumerate("EFGH"):
        y = 50 + 10 * i
        ids = sorted((b.uuid(), b.uuid()), reverse=bool(i % 2))
        b.arc((10, y), (30, y + 0.1), (50, y), 0.2, "F.Cu", net, uid=ids[0])
        height = "%.6f" % (y - (0.300002 if i < 2 else 0.300003))
        b.raw('(segment (start 19.99 %s) (end 20.01 %s) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (height, height, b.net(net), ids[1]))
    return b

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


def legacy_arc_copper():
    """KiCad measures a legacy arc from its rounded ends, including equal ends."""
    b = Board("legacy_arc_copper").outline(0, 0, 90, 40)
    b.version = 20210925
    # Probe below the centre, then to its left, then to its right.
    # Every track has a gap of 0.1 mm if the arc reaches the probe.
    rows = [(0, 1, (90, 450, -90, -450, 180, 540, -180, -540)),
            (-1, 0, (450, -450, 540, -540)),
            (1, 0, (360, -360, 720, -720, 0, "0.000001", "-0.000001", "0.01", "-0.01"))]
    for row, (dx, dy, angles) in enumerate(rows):
        for i, angle in enumerate(angles):
            x, y = 5 + 10 * i, 5 + 10 * row
            net = b.net(f"arc{row}_{i}")
            b.raw(f'\t(gr_arc (start {x} {y}) (end {x + 2} {y}) (angle {angle}) '
                  f'(layer "F.Cu") (width 0.2) (net {net}) (uuid "{b.uuid()}"))')
            b.track(x + 2.5 * dx, y + 2.5 * dy, x + 2.3 * dx, y + 2.3 * dy, 0.2, "F.Cu", f"probe{row}_{i}")
    # These rounded points give a signed sweep of -270 degrees on a 1 nm circle.
    # The six radial probes check the stroke. The two transverse probes have pads
    # on separate nets. A false full turn would short the track and its pad to the arc.
    for i, angle in enumerate(("0.000030", "-0.000030", "0.000050", "-0.000050",
                               "360.000030", "-360.000030", "360.000030", "-360.000030")):
        x = 5 + 10 * i
        arc, probe = f"arc3_{i}", f"probe3_{i}"
        b.raw(f'\t(gr_arc (start {x} 35) (end {x + 1.2} 36.6) (angle {angle}) '
              f'(layer "F.Cu") (width 0.2) (net {b.net(arc)}) (uuid "{b.uuid()}"))')
        if i < 6:
            b.track(x + 1.5, 37, x + 1.38, 36.84, 0.2, "F.Cu", probe)
        else:
            b.track(x - 2, 36.5, x - 1.84, 36.38, 0.2, "F.Cu", probe)
            for px, py, name in ((x - 2, 36.5, probe), (x + 1.2, 36.6, arc)):
                pad = f'(size 0.2 0.2) (layers "F.Cu") (net {b.net(name)} "{name}")'
                b.footprint(name, px, py, 0, [(1, "smd", "circle", (0, 0), 0, pad)])
    return b


def full_graphic():
    return full_circle_arc("graphic")


def full_track():
    return full_circle_arc("track")


def full_pad():
    return full_circle_arc("pad")


def full_circle():
    return full_circle_arc("circle")


def graphic_chain_limits():
    """A line against a turned polygon, a rounded rectangle and a circle at the board edge."""
    b = Board("graphic_chain_limits", inner=4, default_class={"clearance": 0.6}, dru="""(version 1)
(rule pads (layer outer) (condition "A.Pad_Type == 'Through-hole'") (constraint edge_clearance (min 0.05mm)))
""")
    b.outline(0, 0, 80, 60)
    for i, x in enumerate((15, 35)):
        # 104075687. Move the second line inward so both the arc and its chords fail.
        b.footprint(f"P{i}", x, 10, 45, [], extra=f'''(fp_poly (pts
            (arc (start -1.26232 -0.155418) (mid 0 -1.417738) (end 1.26232 -0.155418))
            (arc (start 1.26232 0.155418) (mid 0 1.417738) (end -1.26232 0.155418)))
            (stroke (width 0) (type solid)) (fill yes) (layer "In1.Cu") (uuid "{b.uuid()}"))''')
        b.raw(f'\t(gr_line (start {x+1.266811-i*0.001:.6f} {11.728123-i*0.001:.6f}) '
              f'(end {x+1.728123-i*0.001:.6f} {11.266811-i*0.001:.6f}) (stroke (width 0.2) (type solid)) '
              f'(layer "In1.Cu") (net {b.net(f"A{i}")}) (uuid "{b.uuid()}"))')

        # 104076049. Only the second circle reaches the 0.05 mm search with its disc.
        y = ("1.07426", "1.02426")[i]
        b.footprint(f"C{i}", x, 0, 180, [], extra=f'''(fp_circle (center 0 -{y}) (end 0.974261 -{y})
            (stroke (width 0.2) (type solid)) (fill yes) (layer "B.Cu") (uuid "{b.uuid()}"))''')

        # The same ring on a custom pad. M1's larger anchor admits the whole pad.
        anchor = (0.2, 2.12)[i]
        body = (f'(size {anchor} {anchor}) (layers "F.Cu") (options (clearance outline) (anchor circle)) '
                '(primitives (gr_circle (center 0 0) (end 1.01 0) (width 0.2) (fill yes)))')
        b.footprint(f"M{i}", x + 5, 1.1, 0, [("1", "smd", "custom", (0, 0), 0, body)])

        # 104076777. Tangent to the ends of two semicircles, then 1 nm farther away.
        net = b.net(f"N{i}")
        b.raw(f'\t(gr_rect (start {x-2}.964667 23.962282) (end {x+1}.035333 26.037718) '
              f'(radius 1.035333) (stroke (width 0) (type solid)) (fill yes) (layer "In4.Cu") '
              f'(net {net}) (uuid "{b.uuid()}"))')
        xx = f"{x+1}.{135333+i}"
        b.raw(f'\t(gr_line (start {xx} 25.145602) (end {xx} 24.854398) (stroke (width 0.2) (type solid)) '
              f'(layer "In4.Cu") (net {net}) (uuid "{b.uuid()}"))')
    return b


def npth_via_clearance():
    """104078831. The pad test uses the unflashed pad against the via drill on every shared layer."""
    b = Board("npth_via_clearance", inner=4, rules={"min_hole_clearance": 0.25})
    b.outline(0, 0, 40, 20)
    for i, size in enumerate((0.8, 0.6, 0.4, 0.8)):
        x = 5 + 10 * i
        machining = '(front_post_machining counterbore (size 1.4) (depth 0.19))' if not i else ''
        body = f'(size {size} {size}) (drill 0.8) {machining} (layers "*.Cu" "*.Mask")'
        b.footprint(f"B{i}", x, 10, 0, [("", "np_thru_hole", "circle", (0, 0), 0, body)])
        # At B3 the odd drill diameter truncates to the same radius. The gap
        # equals the 0.2495 mm effective limit, so there is no violation.
        b.via(x + (0.8495 if i == 3 else 0.7), 10, 0.6, 0.400001 if i == 3 else 0.4,
              "", ("In1.Cu", "B.Cu"), extra=" blind",
              machining='(front_post_machining counterbore (size 0.6) (depth 0.907))' if not i else '')
    return b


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


def zone_vertex():
    """A pad connects two pours through a vertex 0.298 nm outside a sloped edge."""
    b = Board("zone_vertex", write_project=False)
    b.outline(0, 0, 20, 20)
    smd_pad(b, "P1", 10, 12, 1, 1, "A", shape="circle")
    for priority, points in enumerate(("(xy 5 5) (xy 15 8.125) (xy 15 15) (xy 5 15)",
                                       "(xy 9 3) (xy 11 3) (xy 10.000001 6.5625)")):
        b.raw(f'\t(zone (net {b.net("A")}) (net_name "A") (layer "F.Cu") (uuid "{b.uuid()}")'
              f' (hatch edge 0.5) (priority {priority}) (connect_pads yes (clearance 0.2)) (min_thickness 0.25)'
              ' (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))'
              f' (polygon (pts {points})) (filled_polygon (layer "F.Cu") (pts {points})))')
    return b


def arc_ties():
    """Test the effective 199500 nm limit and the two adjacent distances."""
    b = Board("arc_ties", rules={"min_copper_edge_clearance": 0.2, "min_hole_clearance": 0.2})
    b.outline(0, 0, 88, 50)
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
    # A 0.2 mm segment or drill adds 100000 nm to the effective clearance.
    # At a chord below 299500 nm only a positive sweep uses the disc test.
    # Routed arcs keep their direction. KiCad orders the ends of both graphics.
    for col in range(6):
        x = 44 + 8 * col
        chord = 299499 + col // 2
        lo, hi = -0.14975, (chord - 149750) / 1e6
        if col % 2:
            lo, hi = hi, lo
        for row, kind in enumerate(("arc", "gr_arc", "fp_arc", "hole", "via")):
            y = 5 + 10 * row
            net, probe = f"{kind}{col}", f"probe{row}_{col}"
            arc_id = b.uuid()
            if kind == "fp_arc":
                arc = (f'(fp_arc (start 2 {lo:.6f}) (mid -2 0) (end 2 {hi:.6f}) '
                       f'(layer "F.Cu") (width 0.2) (uuid "{arc_id}"))')
                b.footprint(f"F{col}", x, y, 0, [], extra=arc)
            else:
                shape = "gr_arc" if kind == "gr_arc" else "arc"
                b.raw(f'\t({shape} (start {x+2} {y+lo:.6f}) (mid {x-2} {y}) (end {x+2} {y+hi:.6f}) '
                      f'(layer "F.Cu") (width 0.2) (net {b.net(net)}) (uuid "{arc_id}"))')
            if kind == "hole":
                pad = '(size 0.2 0.2) (drill 0.2) (layers "*.Cu" "*.Mask")'
                b.footprint(f"H{col}", x - 2.35, y, 0, [("", "np_thru_hole", "circle", (0, 0), 0, pad)])
            elif kind == "via":
                # Anchor both nets at contact. The via copper is a circle.
                # Its drill is a segment of zero length.
                b.via(x - 2.3, y, 0.4, 0.2, probe)
                for ref, px, py, name in (("A", x + 2, y + lo, net), ("V", x - 2.3, y, probe)):
                    pad = f'(size 0.1 0.1) (layers "F.Cu") (net {b.net(name)} "{name}")'
                    b.footprint(f"{ref}{col}", px, py, 0, [(1, "smd", "circle", (0, 0), 0, pad)])
            else:
                line_id = b.uuid()
                b.track(x - 2.75, y, x - 2.35, y, 0.2, "F.Cu", probe, line_id)
                if col == 2:
                    # KiCad puts the marker 6 nm beyond the midpoint.
                    # Move only the footprint marker by 1 nm.
                    first, second = sorted((arc_id, line_id))
                    mx = x * 1000000 - 2000006 + (kind == "fp_arc")
                    b.exclusions.append([f"clearance|{mx}|{y * 1000000}|{first}|{second}", "Arc at the chord limit"])
    # Below the chord limit the disc marker is on the track. Above it
    # the marker is on the arc. Reverse the segment and turn the footprint.
    for x, end, gap, my in ((8, "0.149749", 2.25, 46250000), (20, "0.149751", 2.35, 45999999)):
        arc_id, line_id = b.uuid(), b.uuid()
        arc = (f'(fp_arc (start 2 -0.14975) (mid -2 0) (end 2 {end}) '
               f'(layer "F.Cu") (width 0.2) (uuid "{arc_id}"))')
        b.footprint(f"R{x}", x, 44, 90, [], extra=arc)
        b.track(x, 44 + gap, x, 46.75, 0.2, "F.Cu", f"rotated{x}", line_id)
        first, second = sorted((arc_id, line_id))
        b.exclusions.append([f"clearance|{x * 1000000}|{my}|{first}|{second}", "Rotated footprint arc"])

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


def flex_edges():
    """Tracks on each face end near the middle of the two curved edges."""
    b = Board("flex_edges", rules={"min_copper_edge_clearance": 0.2, "max_error": 0.005})
    # The first cubic has two inflections. The next has one.
    for points in (((0, 5), (6, 11), (1, 9), (20, 5)), ((20, 5), (26, 11), (33, 0), (40, 5))):
        pts = " ".join(f"(xy {x} {y})" for x, y in points)
        b.raw(f'\t(gr_curve (pts {pts}) (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    for start, end in (("40 5", "40 20"), ("40 20", "0 20"), ("0 20", "0 5")):
        b.raw(f'\t(gr_line (start {start}) (end {end}) (stroke (width 0.05) (type default)) '
              f'(layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    for i, (x, y) in enumerate(((5.125, 8.75), (29.625, 5.375))):
        b.track(x, y + 0.25, x, 16, 0.2, "F.Cu", f"Front{i}")
        b.track(x, y + 0.35, x, 16, 0.2, "B.Cu", f"Back{i}")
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


def netclass_patterns():
    """KiCad adds regex anchors without a group and matches Unicode characters."""
    b = Board("netclass_patterns", severities={"via_dangling": "ignore"},
              classes=[{"name": "Strong", "priority": 1, "clearance": 0.39}])
    b.project_patterns = [{"netclass": "Strong", "pattern": p}
                          for p in ("A|B", "(C|D)", "E?", "F??", "G.", "H..", "J?", "K.",
                                    r"L\xE9", r"M\u00e9", r"N\xE4\xE9", r"P\u0100", r"Q[^\xE9]", "(Ré)+",
                                    r"S\101", r"T\041", r"U[\300-\377]", r"V\056", r"(W)\1", "X+")]
    b.outline(-5, -5, 115, 10)
    for i, net in enumerate(("AXX", "XXB", "CXX", "Eé", "Fé", "Gé", "Hé", "J中", "K中",
                             "Lé", "Mé", "Näé", "Pé", "Qé", "Ré" * 90,
                             "SA", "T!", "Ué", "V.", "Va", "WW", "X" * 256)):
        b.via(5 * i, 0, 0.6, 0.3, net)
        b.via(5 * i + 0.91, 0, 0.6, 0.3, "Z%d" % i)
    return b


def netclass_regex_flavor():
    """Supported regex character classes and escapes match Linux KiCad 10.0.9 (ASCII-only \\w/\\d/\\s, \\xHH, octal)."""
    b = Board("netclass_regex_flavor", severities={"via_dangling": "ignore"},
              classes=[{"name": "Strong", "priority": 1, "clearance": 0.39}])
    b.project_patterns = [{"netclass": "Strong", "pattern": p}
                          for p in (r"G\w+", r"J\d", r"K\s", r"N\x41", r"P\141")]
    b.outline(-5, -5, 45, 10)
    for i, net in enumerate(("Gé", "G1", "J٢", "J2", "K\u00a0", "K ", "NA", "Pa")):
        b.via(5 * i, 0, 0.6, 0.3, net)
        b.via(5 * i + 0.91, 0, 0.6, 0.3, "Z%d" % i)
    return b


def netclass_priority_schema4():
    """Schema 4 net-class priorities: omitted defaults to -1, INT_MAX and negative values sort numerically with name tie-break."""
    b = Board("netclass_priority_schema4",
              rules={"min_through_hole_diameter": 0.2},
              severities={"via_dangling": "ignore"},
              classes=[
                  {"name": "ZWeak", "clearance": 0.20},
                  {"name": "AStrong", "clearance": 0.39},
                  {"name": "ZMax", "priority": 2147483647, "clearance": 0.20},
                  {"name": "AMax", "priority": 2147483647, "clearance": 0.39},
                  {"name": "ZZero", "priority": 0, "clearance": 0.20},
                  {"name": "ANeg", "priority": -1, "clearance": 0.39},
                  {"name": "ZNeg", "priority": -2, "clearance": 0.39},
                  {"name": "AHigher", "priority": -1, "clearance": 0.20},
                  {"name": "ZDrill", "via_drill": 0.30},
                  {"name": "ADrill", "via_drill": 0.15},
              ])
    b.project_assignments = {
        "Omit": ["ZWeak", "AStrong"],
        "Max": ["ZMax", "AMax"],
        "Neg": ["ZZero", "ANeg"],
        "NegOrder": ["ZNeg", "AHigher"],
        "Drill": ["ZDrill", "ADrill"],
    }
    b.outline(-5, -5, 30, 10)
    for i, net in enumerate(("Omit", "Max", "Neg", "NegOrder")):
        b.via(5 * i, 0, 0.6, 0.3, net)
        b.via(5 * i + 0.91, 0, 0.6, 0.3, "R%d" % i)
    b.via(20, 0, 0.6, 0.0, "Drill")
    return b


def netclass_priority_schema3():
    """Schema 3 migration replaces explicit priorities with list order (ZWeak=0 < AStrong=1, ZStrong=2 < AWeak=3)."""
    b = Board("netclass_priority_schema3",
              severities={"via_dangling": "ignore"},
              classes=[
                  {"name": "ZWeak", "priority": 1, "clearance": 0.20},
                  {"name": "AStrong", "priority": 0, "clearance": 0.39},
                  {"name": "ZStrong", "priority": 5, "clearance": 0.39},
                  {"name": "AWeak", "priority": 0, "clearance": 0.20},
              ])
    b.net_settings_version = 3
    b.project_assignments = {"SigA": "ZWeak", "SigB": "AWeak"}
    b.project_patterns = [
        {"pattern": "SigA*", "netclass": "AStrong"},
        {"pattern": "SigB*", "netclass": "ZStrong"},
    ]
    b.outline(-5, -5, 15, 10)
    b.via(0, 0, 0.6, 0.3, "SigA")
    b.via(0.91, 0, 0.6, 0.3, "RefA")
    b.via(5, 0, 0.6, 0.3, "SigB")
    b.via(5.91, 0, 0.6, 0.3, "RefB")
    return b


def bus_clearances():
    """A bus inherits a class only if all members have that class."""
    b = Board("bus_clearances", severities={"via_dangling": "ignore"},
              classes=[{"name": "Sense", "priority": 1, "clearance": 0.4},
                       {"name": "Drive", "priority": 2, "clearance": 0.4}])
    b.project_patterns = [
        {"netclass": "Sense", "pattern": 'IN{"Data Port"[2..1]P,~{RD[0..1]},CH_{[2..3]}}'},
        {"netclass": "Drive", "pattern": r"D(\\|µ)"},
        {"netclass": "Sense", "pattern": "R(Ω"},
    ]
    # The two PORT groups test class identity. Only the first inherits Sense.
    # R(Ω matches literally even though the regular expression is invalid.
    nets = ("Data Port1P", "Data Port1N", "~{RD1}", "RD1", "CH[3..2]", "CH[2..4]",
            "PORT{CH2,~{RD0}}", "PORT{CH2,Dµ}", "Dµ", "R(Ω", "RΩ")
    b.outline(-3, -3, 5 * len(nets), 4)
    for i, net in enumerate(nets):
        b.via(5 * i, 0, 0.6, 0.3, net)
        b.via(5 * i + 0.9, 0, 0.6, 0.3, f"Ref{i}")
    return b
def long_net_patterns():
    """Check long names and patterns at the clearance limit for two explicit drills."""
    b = Board("long_net_patterns", severities={"via_dangling": "ignore"},
              classes=[{"name": "Strong", "priority": 1, "clearance": 0.39}])
    b.project_patterns = [{"netclass": "Strong", "pattern": p}
                          for p in ("A|B", "C中+", "^D" + "é" * 510 + "$", "E(éF)+",
                                    "H+[12]", "G{" + "J" * 256 + "$ K}", "M+")]
    names = ("A" + "X" * 256, "X" * 256 + "B", "C" + "中" * 256, "C" + "中" * 255 + "X",
             "D" + "é" * 510, "D" + "é" * 509 + "X", "E" + "éF" * 128, "E" + "éF" * 128 + "é",
             "E" + "éF" * 127 + "éX", "H" * 256 + "[1..2]", "H" * 256 + "[1..3]",
             "J" * 256, "J" * 255 + "X", "M" * 257, "M" * 256 + "X")
    b.outline(-5, -5, 5 * len(names), 10)
    for i, net in enumerate(names):
        b.via(5 * i, 0, 0.6, 0.3, net)
        b.via(5 * i + 0.91, 0, 0.6, 0.3, "Z%d" % i)
    return b


def via_over_via():
    """Item 2: two through vias of different nets overlapping, and two 0.1 mm short of the
    clearance, on a four-layer board. Does KiCad report one finding per pair or one per layer?"""
    b = Board("via_over_via", inner=2)
    b.outline(-5, -5, 25, 25)
    b.via(0, 0, 0.6, 0.3, "A").via(0.4, 0, 0.6, 0.3, "B")       # copper overlaps on every layer
    b.via(10, 0, 0.6, 0.3, "A").via(10.7, 0, 0.6, 0.3, "B")     # gap 0.1 on every layer
    b.via(10, 10, 0.6, 0.3, "A", ("F.Cu", "In1.Cu")).via(10.7, 10, 0.6, 0.3, "B", ("In1.Cu", "B.Cu"))  # one layer
    # Set the net of the overlapping vias. Without a pad it depends on KiCad's heap.
    smd_pad(b, "P1", 0, 0, 0.1, 0.1, "A", shape="circle")
    return b


def arc_touch():
    """Item 2: tracks_crossing is for two straight tracks only; an arc crossing or touching a
    straight track takes the net of the pad in its group."""
    b = Board("arc_touch")
    b.outline(-5, -5, 25, 25)
    b.arc((0, 0), (2, 2), (4, 0), 0.2, "F.Cu", "A").track(2, -1, 2, 4, 0.2, "F.Cu", "B")      # crossing
    b.arc((10, 0), (12, 2), (14, 0), 0.2, "F.Cu", "A").track(14, 0, 18, 0, 0.2, "F.Cu", "B")  # end to end
    b.track(0, 10, 4, 10, 0.2, "F.Cu", "A").track(2, 10, 2, 14, 0.2, "F.Cu", "B")             # straight T
    # Each group needs a pad to select the same net on every run.
    for i, (x, y) in enumerate(((2, 2), (12, 2), (1, 10))):
        smd_pad(b, "P%d" % i, x, y, 0.1, 0.1, "A", shape="circle")
    return b


def colocated():
    """Item 2: holes at the same place. The project lists no severity for holes_co_located or
    hole_to_hole, so KiCad's defaults (warning) apply."""
    b = Board("colocated", rules={"min_hole_to_hole": 0.25}, severities={"clearance": "error"})
    b.outline(-5, -5, 25, 25)
    b.via(0, 0, 0.6, 0.3, "A").via(0, 0, 0.6, 0.3, "A")          # same net, same place
    b.via(10, 0, 0.6, 0.3, "A").via(10.0002, 0, 0.6, 0.3, "B")   # other nets, 0.2 um apart
    b.via(0, 10, 0.6, 0.3, "A").via(0.5, 10, 0.6, 0.3, "A")      # holes 0.2 mm apart: hole_to_hole
    # Fix the net of the vias that are 0.2 um apart.
    smd_pad(b, "P1", 10, 0, 0.1, 0.1, "A", shape="circle")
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
# neither endpoint exists on this board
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


def padstack_front_radius():
    """The front corner radius decides whether a slot removes all the copper."""
    b = Board("padstack_front_radius", inner=2).outline(0, 0, 40, 20)
    for i, ratio in enumerate(("(roundrect_rratio 0.0725)", "(roundrect_rratio 0)", "")):
        body = ('(size 1 1) (drill oval 1.2 1.3) (layers "F&B.Cu" "*.Mask") '
                '(padstack (mode front_inner_back) '
                f'(layer "F.Cu" (shape roundrect) (size 0.7 1.2) {ratio} '
                '(chamfer_ratio 0.2785) (chamfer top_right bottom_left)) '
                '(layer "Inner" (shape roundrect) (size 1.4 1) (roundrect_rratio 0.0158)) '
                '(layer "B.Cu" (shape oval) (size 1.54 1.2)))')
        b.footprint(f"D{i}", 10 + 10 * i, 10, 45, [("1", "thru_hole", "rect", (0, 0), 45, body)])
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
        # 104080182 / 104082474: KiCad swaps the arc ends before computing its bbox for negative mask margin.
        ("maskarc1", smd("custom", (custom % "(gr_arc (start 1.3 0.661799) (mid 0.59 1.15) (end 0.92 -0.66) (width 0.05))")
                         + " (solder_mask_margin -1.1)", size="0.828717 1.057743")),
        ("maskarc2", smd("custom", (custom % "(gr_arc (start -0.4 -1.1) (mid 0.559948 1.4) (end -1.05 -1.3) (width 0.2))")
                         + " (solder_mask_margin -0.58)", size="0.710231 0.49")),
        ("maskcircle", smd("custom", (custom % "(gr_circle (center 0 0) (end 0.2 0) (width 0.1) (fill yes))")
                           + " (solder_mask_margin -0.3)", size="0.4 0.4")),
        ("maskpoly", smd("custom", (custom % "(gr_poly (pts (xy 0 0) (xy 0.3 0) (xy 0.15 0.3)) (width 0.1) (fill yes))")
                         + " (solder_mask_margin -0.3)", size="0.4 0.4")),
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
    # 104080755: rotated chamfered round-rect copper within 1 nm of an oval hole boundary (Clipper2 fallback).
    x, y = next(place)
    b.footprint("holeedge", x, y, 45, [("1", "thru_hole", "rect", (0, 0), 0,
                                        '(size 0.75 0.7) (drill oval 0.89 0.8 (offset 0.22 -0.383853))'
                                        ' (layers "*In.Cu") (padstack (mode front_inner_back)'
                                        ' (layer "F.Cu" (shape roundrect) (size 0.18 0.8)'
                                        ' (roundrect_rratio 0.3698) (chamfer_ratio 0.2989)'
                                        ' (chamfer top_right top_left bottom_left bottom_right)))')])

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
    # Set the net of each track on a free pad and of the via on the inner track.
    for i, (x, y) in enumerate(((2, 15), (82, 30), (92, 30), (20, 15))):
        smd_pad(b, "N%d" % i, x, y, 0.1, 0.1, "A", shape="circle")
    return b


def annular_disabled_layer():
    """An inner-layer rule applies to a custom padstack entry even on disabled In7.Cu."""
    b = Board("annular_disabled_layer", inner=2, dru="""(version 1)
(rule ring (severity warning) (layer inner) (constraint annular_width (min 0.3mm)))
""").outline(0, 0, 30, 20)
    for i, layer in enumerate(("In7.Cu", "In1.Cu", "B.Cu")):
        b.footprint(f"P{i}", 5 + 10 * i, 10, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                    '(size 1 1) (drill 0.6) (layers "*.Cu" "*.Mask") '
                    f'(padstack (mode custom) (layer "{layer}" (shape rect) (size 1 1)))')])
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


def annular_disabled():
    """Seed 2027029756. An inner rule applies to In7.Cu when the board has other inner layers."""
    b = Board("annular_disabled", inner=2, dru="""(version 1)
(rule ring (layer inner) (constraint annular_width (min 0.35mm)))
(rule unused (layer "In7.Cu") (constraint annular_width (min 0.5mm)))
""").outline(0, 0, 30, 15)
    for i, layer in enumerate(("In7.Cu", "In1.Cu", "B.Cu")):
        body = ('(size 1.22 1.278574) (drill 1.194476) (layers "*.Cu" "*.Mask") '
                f'(padstack (mode custom) (layer "{layer}" (shape trapezoid) '
                '(size 0.334897 1.1) (rect_delta 0.099195 0)))')
        b.footprint(f"J{i + 1}", 5 + 10 * i, 8, 0, [("1", "thru_hole", "rect", (0, 0), 90, body)])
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
    # The effective drill and the trapezoid size use VECTOR2I / 2. The first
    # ring is 149,999 nm. One more nm of pad height brings it to the limit.
    b.footprint("A2", 20, 15, 0, [
        pad(num, "thru_hole", "trapezoid", (x, 0), pth % ("1 " + height, "0.400001") + " (rect_delta 0 0.2)", "A")
        for num, x, height in [("1", 0, "0.7"), ("2", 3, "0.700001")]])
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


def arc_rect_overlap():
    """KiCad remeasures the adjusted points when a circular stroke overlaps a pad."""
    b = Board("arc_rect_overlap", rules={"min_clearance": 0.25}).outline(0, 0, 55, 15)
    for i, (gap, fill) in enumerate([(0.158837, "yes"), (0.158837, "no"), (0.2, "no"),
                                     (0.200001, "no"), (0, "no"), (-0.1, "no")]):
        # KiCad can report a short only if the footprint graphic has the lower UUID.
        uid = "00000000" + b.uuid()[8:]
        drawing = (f'(fp_circle (center 0 0) (end 0.2 0) (stroke (width 0.4) (type solid)) '
                   f'(fill {fill}) (layer "F.Cu") (uuid "{uid}"))')
        body = f'(size 1 1) (layers "F.Cu") (net {b.net("A")} "A")'
        b.footprint(f"C{i}", 5 + 8 * i, 8, 90 if i % 2 else 0,
                    [("1", "smd", "rect", (0.7 + gap, 0), 0, body)], extra=drawing)
    return b


def arc_circle_ends():
    """Seed 2027026818. Place a round pad at the same gap past each end of a drawn arc."""
    b = Board("arc_circle_ends").outline(0, 0, 30, 15)
    for x, y, ref in [(8, 0.33853, "P1"), (22, -1.83853, "P2")]:
        arc = ('(fp_arc (start -0.4 0.1) (mid -0.29 -1) (end -0.4 -1.6) '
               f'(stroke (width 0.09) (type solid)) (layer "F.Cu") (uuid "{b.uuid()}"))')
        body = f'(size 0.930828 0.930828) (layers "F.Cu") (net {b.net(ref)} "{ref}")'
        b.footprint(ref, x, 8, 0, [("1", "smd", "circle", (0.166989, y), 0, body)], extra=arc)
    return b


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


def pad_circles():
    """Item 10 (plan): filled circles with a stroke in custom pads. KiCad makes a disc and a ring of
    each (EDA_SHAPE::makeEffectiveShapes), and SHAPE_ARC::Collide measures straight copper and
    drilled holes from the ring's centre line: a track 0.05 mm from the copper is found at
    0.15 mm, one 0.15 mm from it is not found, and a hole 0.2 mm from it is not too near. Round
    copper and upright rectangles are measured from the stroke. Without a stroke all are found.
    On the right, the ring about a hole goes to the outer edge of the stroke: 0.7 mm and 0.64 mm of
    the 0.65 mm asked."""
    b = Board("pad_circles", rules={"min_hole_clearance": 0.25, "min_via_annular_width": 0.65})
    b.outline(0, 0, 60, 30)
    for row, width in enumerate((0.2, 0)):
        y, r = 8 + 14 * row, 1 + width / 2
        for i in range(5):
            x = 8 + 10 * i
            net = "P%d%d" % (row, i)
            circle = '(primitives (gr_circle (center 0 0) (end 1 0) (width %g) (fill yes)))' % width
            b.footprint("Q%d%d" % (row, i), x, y, 30 if i == 1 else 0, [
                ("1", "smd", "custom", (0, 0), 0, '(size 0.3 0.3) (layers "F.Cu" "F.Mask") (options (clearance outline)'
                 ' (anchor circle)) %s (net %d "%s")' % (circle, b.net(net), net))])
        b.track(7.5, y + r + 0.15, 8.5, y + r + 0.15, 0.2, "F.Cu", "T")      # 0.05 from the copper
        b.track(17.5, y + r + 0.25, 18.5, y + r + 0.25, 0.2, "F.Cu", "T")    # 0.15
        b.via(28, y + r + 0.35, 0.6, 0.3, "T")                               # 0.05; its hole 0.2
        b.footprint("R%d" % row, 38, y + r + 0.35, 0, [("1", "smd", "rect", (0, 0), 0,
                    '(size 0.8 0.4) (layers "F.Cu" "F.Mask") (net %d "T")' % b.net("T"))])   # 0.15
        b.track(47.5, y + r + 0.31, 48.5, y + r + 0.31, 0.2, "F.Cu", "T")    # 0.21: clear
    for y, width in ((8, 0.2), (22, 0.08)):
        circle = '(primitives (gr_circle (center 0 0) (end 1 0) (width %g) (fill yes)))' % width
        b.footprint("H%d" % y, 55, y, 0, [("1", "thru_hole", "custom", (0, 0), 0, '(size 0.9 0.9) (drill 0.8)'
                    ' (layers "*.Cu" "*.Mask") (options (clearance outline) (anchor circle)) %s (net %d "H")' % (circle, b.net("H")))])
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


def rule_file_accept():
    """Item 70 (plan): KiCad 10.0.9 rule-file acceptance and rule selection quirks.
    Decimal version, missing closing single quote at EOF, repeated condition where the first
    has a codegen error, repeated layer after '*', severity exclusion fallback, track_width
    max overriding min when both fail, arithmetic unit domains, and unchecked syntax rules."""
    dru = """(version 1.5)
  # comment (with unclosed paren
(rule syntax1 (layer In2.Cu) (condition "A.existsOnLayer('')") (constraint length (min 'text') (max 1mm)))
(rule syntax2 (layer Rescue) (condition "A.fromTo('', '')") (constraint disallow))
(rule base (layer F.Cu) (constraint track_width (min 0.35mm)))
(rule "width #1" (layer "*") (layer outer) (severity exclusion) (condition "A.NetName == 'N1") (constraint track_width (max 0.15mm)))
(rule "123" (layer F.Cu) (severity warning) (condition "A.Bad") (condition "A.NetName == 'N2'") (constraint track_width (min 1fs + 0.3mm)))
(rule control (condition "A.NetName == 'CHECK'") (constraint track_width (min 0.5mm)))
"""
    b = Board("rule_file_accept", dru=dru)
    b.outline(0, 0, 40, 30)
    b.track(4, 5, 14, 5, 0.2, "F.Cu", "N1")
    b.track(4, 10, 14, 10, 0.2, "F.Cu", "N2")
    b.track(4, 15, 14, 15, 0.2, "B.Cu", "CHECK")
    return b


def rule_file_reject():
    """Item 70 (plan): KiCad 10.0.9 rejects a rule file with a literal newline in a quoted string,
    so the independent width rule does not apply."""
    dru = '(version 1)\n(rule "a\nb" (constraint track_width (min 0.5mm)))\n(rule good (constraint track_width (min 0.4mm)))\n'
    b = Board("rule_file_reject", dru=dru)
    b.outline(0, 0, 40, 30)
    b.track(4, 5, 14, 5, 0.2, "F.Cu", "N1")
    return b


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


def graphic_members():
    """Items 10 and 65 (plan): copper graphics in groups, footprints and sheets. Each graphic is
    0.3 mm from a track of net T, with 0.2 mm asked by the net class and 0.5 mm by the rule that
    the graphic must meet, or not. A footprint's graphic is in its own group, else in the
    footprint's; it is on the footprint's sheet."""
    b = Board("graphic_members", dru="""(version 1)
(rule art (condition "A.memberOfGroup('art')") (constraint clearance (min 0.5mm)))
(rule parts (condition "A.memberOfGroup('parts')") (constraint clearance (min 0.5mm)))
(rule sheet (condition "A.memberOfSheet('/io/')") (constraint clearance (min 0.5mm)))
(rule below (layer outer) (condition "A.memberOfSheetOrChildren('/power')") (constraint disallow graphic))
(rule owner (condition "A.memberOfFootprint('G7')") (constraint clearance (min 0.5mm)))
(rule pins (layer outer) (condition "A.memberOfGroup('pins')") (constraint disallow graphic))
(rule meander (condition "A.memberOfGroup('Tuning Pattern')") (constraint clearance (min 0.5mm)))
""")
    b.outline(-5, -5, 60, 25)

    def line(prefix, x, y, uid):
        return '(%s_line (start %g %g) (end %g %g) (stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid "%s"))' % (
            prefix, x, y, x + 2, y, uid)

    def bar(prefix, x, y, uid):
        return ('(%s_poly (pts (xy %g %g) (xy %g %g) (xy %g %g) (xy %g %g)) (stroke (width 0) (type solid)) (fill yes)'
                ' (layer "F.Cu") (uuid "%s"))' % (prefix, x, y - 0.1, x + 2, y - 0.1, x + 2, y + 0.1, x, y + 0.1, uid))
    ids = [b.uuid() for _ in range(4)]
    for i, uid in enumerate(ids):                # in a group, in a group inside it, in none, in a tuning pattern
        b.raw("\t" + (bar if i == 1 else line)("gr", 6 * i, 0, uid))
        b.track(6 * i, 0.5, 6 * i + 2, 0.5, 0.2, "F.Cu", "T")
    inner = group(b, "inner", ids[1:2])
    group(b, "art", [ids[0], inner])
    b.raw('\t(generated (uuid "%s") (type tuning_pattern) (name "x") (layer "F.Cu") (members "%s"))' % (b.uuid(), ids[3]))
    # (reference, sheet, own group of the graphic)
    cases = [("G0", None, None), ("G1", None, None), ("G2", None, "pins"), ("G3", "/io/", None), ("G4", "/io/adc/", None),
             ("G5", "/power/", None), ("G6", "/power/buck/", None), ("G7", None, None)]
    parts = []
    for i, (ref, sheet, own) in enumerate(cases):
        uid, fp = b.uuid(), b.uuid()
        extra = ['(sheetname "%s")' % sheet] if sheet else []
        extra.append((bar if i % 2 else line)("fp", 0, 0, uid))
        if own:
            extra.append('(group "%s" (uuid "%s") (members "%s"))' % (own, b.uuid(), uid))
        b.footprint(ref, 6 * i, 10, 0, [], extra="\n\t\t".join(extra), uid=fp)
        b.track(6 * i, 10.5, 6 * i + 2, 10.5, 0.2, "F.Cu", "T")
        if ref in ("G1", "G2"):
            parts.append(fp)
        if ref in ("G2", "G5", "G6"):
            # KiCad marks the first vertex of the polygon. Move the G6 marker 1 nm.
            x, y = 6000000 * i + int(ref == "G6"), 9900000 if ref == "G5" else 10000000
            b.exclusions.append([f"items_not_allowed|{x}|{y}|{uid}|00000000-0000-0000-0000-000000000000",
                                 "footprint graphic"])
    group(b, "parts", parts)
    return b


def fill_layers():
    """Each fill gives a clearance finding on F.Cu. The comment names the wrong layer."""
    b = Board("fill_layers").outline(0, 0, 45, 12)
    fields = [' (layer "F.Cu")', ' (layer\n\tF.Cu\n)', ' (layer F.Cu   )', r' (layer "\x46.Cu")',
              '\n\t# (layer "B.Cu")\n\t(layer "F.Cu")']
    for i, field in enumerate(fields):
        x = 2 + 8 * i
        zone = filled_zone(b, f"A{i}", "F.Cu", [(x, 2, x + 5, 5)])
        b.raw(zone.replace('(filled_polygon (layer "F.Cu")', '(filled_polygon' + field))
        b.track(x, 5.2, x + 5, 5.2, 0.2, "F.Cu", f"B{i}")
    return b


def tie_compounds():
    """Remove the two exemptions only after checking all the parts (seed 81)."""
    b = Board("tie_compounds", default_class={"clearance": 0.1}, rules={"min_hole_clearance": 0.2}).outline(0, 0, 80, 60)
    drawing = ('(fp_poly (pts (xy 1.5 -1) (xy 0.6 -0.5) (xy -1.5 0.2) (xy -0.1 -1.62) (xy -1.9 0)) '
               f'(stroke (width 0) (type solid)) (fill yes) (layer "F.Cu") (uuid "ffffffff{b.uuid()[8:]}")) '
               '(fp_poly (pts (xy 0.29 -0.2) (xy 1.4 -1.1) (xy 0.493191 1.2)) '
               f'(stroke (width 0.2) (type solid)) (fill no) (layer "F.Cu") (uuid "ffffffff{b.uuid()[8:]}"))')
    b.footprint("T1", 75, 25, 0, [
        ("1", "thru_hole", "roundrect", (-1.589567, 0.210239), 0,
         '(size 0.66767 0.696438) (drill 0.250001) (layers "*.Cu" "*.Mask") (roundrect_rratio 0.25)'),
        ("2", "smd", "circle", (0.134225, 0.38106), 0,
         f'(size 0.943318 0.943318) (layers "F.Cu") (net {b.net("A")} "A")')],
        extra='(net_tie_pad_groups "1" "2") ' + drawing)
    return b


def drawn_net_ties():
    """CheckNetTies uses the outer contour even when both pads lie inside a hollow drawing."""
    b = Board("drawn_net_ties", rules={"min_via_annular_width": 0.1}).outline(0, 0, 55, 20)
    box = 'rect (start -2 -1) (end 2 1)'
    # The notch makes an inside corner in the stroked, filled polygon.
    notch = 'poly (pts (xy -2 -1) (xy -2 1) (xy 2 1) (xy 2 -1) (xy 0 -0.4))'
    cases = [(box, "no"), (box, "yes"), (notch, "yes"), ('circle (center 0 0) (end 2 0)', "no")]
    for i, (shape, fill) in enumerate(cases):
        for row, groups in enumerate(('"1" "2"', '"1,2"')):
            pads = [(n, "smd", "circle", (x, 0), 0, '(size 0.5 0.5) (layers "F.Cu" "F.Mask")')
                    for n, x in (("1", -1), ("2", 1))]
            drawing = f'(fp_{shape} (stroke (width 0.2) (type solid)) (fill {fill}) (layer "F.Cu") (uuid "{b.uuid()}"))'
            b.footprint(f"T{row * len(cases) + i + 1}", 7 + 10 * i, 5 + 10 * row, 0, pads,
                        extra=f'(net_tie_pad_groups {groups}) ' + drawing)
    # The bridge meets the far side of the pad's hollow extension. The drill
    # stays in the anchor, clear of both the cut in the polygon and the bridge.
    custom = ('(size 1 1) (drill 0.4) (layers "*.Cu" "*.Mask") (options (clearance outline) (anchor rect)) '
              '(primitives (gr_rect (start 0 -0.4) (end 1.5 0.4) (width 0.2) (fill no)))')
    for ref, y, groups in (("T9", 5, '"1" "2"'), ("T10", 15, '"1,2"')):
        drawing = ('(fp_rect (start -0.2 -0.2) (end 1.5 0.2) (stroke (width 0) (type solid)) '
                   f'(fill yes) (layer "F.Cu") (uuid "{b.uuid()}"))')
        b.footprint(ref, 47, y, 30, [("1", "thru_hole", "custom", (-1.5, 0), 0, custom),
                                     ("2", "smd", "circle", (1.5, 0), 0, '(size 0.5 0.5) (layers "F.Cu" "F.Mask")')],
                    extra=f'(net_tie_pad_groups {groups}) ' + drawing)
    return b


def graphic_tie_edges():
    """Check the copper that KiCad keeps after an offset, the collision point and the search box."""
    b = Board("graphic_tie_edges", rules={"min_copper_edge_clearance": 0.3}).outline(0, 0, 50, 20)
    # Seed 502. Only the upper lobe of the crossed polygon has positive winding.
    for i, y in enumerate((0.34, -1)):
        drawing = ('(fp_poly (pts (xy -1.421437 0) (xy 1.85 -0.6) (xy -1.8 -1.3) (xy 1.8 1.33)) '
                   f'(stroke (width 0.05) (type solid)) (fill yes) (layer "B.Cu") (uuid "{b.uuid()}"))')
        pads = [("1", "smd", "circle", (-1.55, y), 0, '(size 0.82 0.82) (layers "F.Cu" "F.Mask")'),
                ("2", "smd", "circle", (0.02, -0.08), 0, '(size 0.72 0.72) (layers "F.Cu" "F.Mask")')]
        b.footprint(f"P{i}", 10 + 10*i, 10, 30, pads, extra='(net_tie_pad_groups "1" "2") ' + drawing)
    # Seed 1884. The arc stroke goes past the first side that it touches.
    arc = ('(fp_arc (start -1.171651 1.6) (mid -0.6 -1) (end -1.5 0.75) '
           f'(stroke (width 0.1) (type solid)) (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.footprint("A1", 35, 10, 0, [("1", "smd", "rect", (-1.618, 0.065578), 0,
                                  '(size 0.794386 1.000742) (layers "F.Cu" "F.Mask")')],
                extra='(net_tie_pad_groups "1") ' + arc)
    # Seed 2470. The arc reaches the edge limit before the chords do.
    for i, gap in enumerate(("0.299499", "0.299500", "0.299501")):
        b.raw(f'\t(gr_rect (start {11 + 5*i}.869779 {gap}) (end {12 + 5*i}.988443 2.848701) '
              f'(radius 0.559332) (stroke (width 0) (type solid)) (fill yes) (layer "F.Cu") (uuid "{b.uuid()}"))')
    # Check a via and a routed arc against a net-tie arc. Neither
    # collision point is on the pad, so both clearances apply.
    drawing = ('(fp_arc (start -1 0) (mid 0 -1) (end 1 0) '
               f'(stroke (width 0.1) (type solid)) (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.footprint("A2", 45, 10, 0, [("1", "smd", "rect", (-2, 0), 0,
                                  '(size 0.5 0.5) (layers "F.Cu" "F.Mask")')],
                extra='(net_tie_pad_groups "1") ' + drawing)
    b.via(45, 8.55, 0.6, 0.3, "V")
    b.arc((46.25, 10), (47.25, 9), (48.25, 10), 0.2, "F.Cu", "R")
    return b


def ring_pad_search():
    """Ring collision, the net-tie cache and the independent shapes in the copper tree."""
    dru = """(version 1)
(rule filled (condition "A.NetName == 'N*'") (constraint clearance (min 0.5mm)))
"""
    b = Board("ring_pad_search", rules={"min_hole_clearance": 0.2}, dru=dru).outline(0, 0, 50, 20)

    def ring(x, y, radius, width):
        return (f'(fp_circle (center {x} {y}) (end {x + radius:g} {y}) (stroke (width {width}) '
                f'(type solid)) (fill no) (layer "F.Cu") (uuid "{b.uuid()}"))')

    # 5319. The stroke overlaps the rectangle, but KiCad's
    # integer rectangle test leaves a gap. Do not cache the graphic as tied.
    b.footprint("T1", 5, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, '(size 0.53 1) (layers "F.Cu")'),
        ("2", "smd", "rect", (3, 0), 0, '(size 0.5 0.5) (layers "F.Cu") (net %d "A")' % b.net("A"))],
        extra='(net_tie_pad_groups "1,2") ' + ring(-0.745, -0.06, 0.5, 0.4))
    # 104085579. Two pads with net code zero in separate groups.
    pad = '(size 1 1) (layers "F.Cu")'
    b.footprint("T2", 15, 10, 0, [("1", "smd", "rect", (0, 0), 0, pad),
                                  ("2", "smd", "rect", (1.1, 0), 0, pad)],
                extra='(net_tie_pad_groups "1" "2")')
    # 104086574 and 104087897. The oval fails the tree test at 1 mm.
    # Only the first pad has a separate drill that admits the pair.
    b.footprint("D1", 25, 10, 0, [("1", "thru_hole", "oval", (0, 0), 0,
                                  '(size 0.84 0.85) (drill 0.25) (layers "*.Cu" "*.Mask")')],
                extra=ring(0, -0.84, 0.5, 0.1))
    b.footprint("D2", 35, 10, 0, [("1", "smd", "oval", (0, 0), 0,
                                  '(size 0.84 0.85) (layers "F.Cu")')],
                extra=ring(0, -0.84, 0.5, 0.1))
    # 104089145. The inner rectangle passes the tree test. The strokes
    # and drill fail it. The tie removes only the copper finding.
    b.footprint("R1", 45, 10, 0, [
        ("1", "thru_hole", "roundrect", (0, 0), 0,
         '(size 0.5 1.08) (drill 0.25) (layers "*.Cu" "*.Mask") (roundrect_rratio 0.5)'),
        ("2", "smd", "rect", (3, 0), 0, '(size 0.5 0.5) (layers "F.Cu") (net %d "B")' % b.net("B"))],
        extra='(net_tie_pad_groups "1,2") ' + ring(0.44, -0.185, 0.4, 0.1))
    # 104085100, T132. The filled circle misses pad 2 in the net-tie
    # cache, so the 0.5 mm clearance to pad 1 still applies.
    circle = ('(fp_circle (center 0.55 -0.7) (end 1.05 -0.7) '
              f'(stroke (width 0.2) (type solid)) (fill yes) (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.footprint("T132", 25, 5, 0, [
        ("1", "thru_hole", "rect", (-0.877619, -0.2789), 0,
         '(size 0.736438 0.574029) (drill 0.250001) (layers "*.Cu" "*.Mask") (net %d "N1")' % b.net("N1")),
        ("2", "smd", "rect", (0.788868, 0.278836), 0,
         '(size 0.521699 0.887624) (layers "F.Cu" "F.Mask") (net %d "N2")' % b.net("N2"))],
        extra='(net_tie_pad_groups "1,2") ' + circle)
    return b


def net_zero_ties():
    """Net code zero can exempt a copper collision, but the drill still needs clearance."""
    b = Board("net_zero_ties", rules={"min_hole_clearance": 0.25}).outline(0, 0, 45, 20)
    # The tracks have opposite UUID orders relative to pad 2. The point
    # on each track and the midpoint between the two circles lie in pad 1.
    for i, x in enumerate((5, 15, 25)):
        b.footprint(f"T{i+1}", x, 10, 0, [
            ("1", "smd", "rect", (0, 0), 0, '(size 1.2 1) (layers "F.Cu")'),
            ("2", "smd", "circle", (1.1, 0), 0, '(size 1 1) (layers "F.Cu") (net %d "A")' % b.net("A"))],
            extra='(net_tie_pad_groups "1,2")')
        if i < 2:
            uid = ("00000000" if i == 0 else "ffffffff") + b.uuid()[8:]
            b.track(x-2, 10, x+0.4, 10, 0.2, "F.Cu", "", uid)
        else:
            b.via(x+0.05, 10, 0.8, 0.3, "")
    # Separate groups force KiCad to test the copper before the hole.
    b.footprint("T4", 35, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu")'),
        ("2", "thru_hole", "rect", (1.1, 0), 0, '(size 1 1) (drill 0.8) (layers "*.Cu" "*.Mask")')],
        extra='(net_tie_pad_groups "1" "2")')
    b.exclusions.append(["hole_clearance|35500000|10000000|e6ab6300-fb79-58f2-928c-b2124f45171d|"
                         "8a7f9588-fca3-5ac8-a144-841bf9d041c7", "T4 drill clearance"])
    return b


def pad_arc_paste():
    """Seed 2027029362. A stroked arc adds 1 nm to the height above the anchor."""
    b = Board("pad_arc_paste").outline(0, 0, 30, 15)
    for i, margin in enumerate(("0.65", "0.650001", "0.650002")):
        body = ('(size 0.4 0.4) (layers "F.Cu" "F.Paste" "F.Mask") '
                f'(solder_paste_margin -{margin}) (options (clearance outline) (anchor circle)) '
                '(primitives (gr_arc (start 0 0) (mid 0.4 0.4) (end 0.8 0) (width 0.1)))')
        b.footprint(f"P{i + 1}", 5 + 10 * i, 8, 0, [("1", "smd", "custom", (0, 0), 0, body)])
    return b


def pad_chords():
    """An odd slot, a chamfered corner and a graphic arc with a radius above one metre."""
    b = Board("pad_chords").outline(0, 0, 60, 30)
    # 104086718. VECTOR2I rounds the half width of the slot up.
    b.footprint("S1", 5, 5, 0, [("1", "thru_hole", "roundrect", (0, 0), 0,
                '(size 0.864403 1.1) (drill oval 0.864403 1.1) (layers "*.Cu" "*.Mask") '
                '(roundrect_rratio 0.3544) (chamfer_ratio 0.5136) (chamfer bottom_right bottom_left top_right top_left)')])
    # 104088922. The track starts just outside the chords of the rounded corner.
    b.footprint("C1", 15, 5, 0, [("1", "smd", "roundrect", (-0.258563, -0.447129), 45,
                '(size 1.5 1) (layers "F.Cu") (roundrect_rratio 0.2) (chamfer_ratio 0.2) '
                '(chamfer top_left bottom_right) (net %d "C")' % b.net("C"))])
    b.track(14.6, 5.4, 15.2, 4.8, 0.1, "F.Cu", "C")
    # 104087252. The arc tests projections onto its two chords against a
    # turned rectangle and a drill. Only P2's copper reaches the search box.
    # This admits the drill too. P3 is outside both search margins.
    arc = ('(fp_arc (start -0.2 0.7) (mid 1.015039 0.039304) (end -1.29 1.293657) '
           f'(stroke (width 0.1) (type solid)) (layer "B.Cu") (uuid "{b.uuid()}"))')
    b.footprint("P1", 15, 20, 30, [("1", "thru_hole", "rect", (0.190111, 0.190076), 0,
                '(size 1.08443 0.792493) (drill 0.25) (layers "*.Cu" "*.Mask")')],
                extra='(net_tie_pad_groups "1") ' + arc)
    for i, x in enumerate((17.5, 20)):
        b.footprint(f"P{i+2}", x, 20, 30, [("1", "thru_hole", "rect", (0, 0), 0,
                    '(size 0.6 0.6) (drill 0.25) (layers "*.Cu" "*.Mask")')])
    return b


def graphic_tie_positions():
    """Net-tie clearance exemptions at KiCad's collision point (Group L nightly boards)."""
    b = Board("graphic_tie_positions").outline(0, 0, 180, 50)

    def pair(ref, x, angle, shape, at, size, drawing, *, y=10, tied=True, first=True, no_net=False):
        # The lower UUID is the first operand. Make the order explicit for the
        # two segments, including the segment that represents an oval pad.
        uid = ("00000000" if first else "ffffffff") + b.uuid()[8:]
        groups = '(net_tie_pad_groups "1") ' if tied else ''
        extra = groups + '(fp_' + drawing + ' (layer "F.Cu") (uuid "' + uid + '"))'
        body = size + ' (layers "F.Cu" "F.Mask")'
        if not no_net:
            body += ' (net %d "%s")' % (b.net(ref), ref)
        b.footprint(ref, x, y, angle, [("1", "smd", shape, at, 0, body)], extra=extra)

    for i in range(2):
        # 104060704. KiCad exchanges the arc ends. The stroke crosses the pad.
        pair("A%d" % i, 10 + 10*i, 189.9, "rect", (0.097529, 0.009583), "(size 0.98409 1.032385)",
             "arc (start -0.21 0.8) (mid -0.6 1.6) (end -1.6 -1.2) (stroke (width 0.4) (type solid))", tied=not i)
        # 104062984. Only the point on the oval gives the exemption.
        pair("L%d" % i, 40 + 10*i, 64.3, "oval", (0.065054, 0.135284), "(size 0.997986 1.098659)",
             "line (start 0.8 -0.78) (end 0.7 1.3) (stroke (width 0.2) (type solid))", first=not i)
        # 104063258. The ring projects its centre on the pad, even on net zero.
        pair("R%d" % i, 70 + 10*i, 30, "roundrect", (-1.503983, -0.301128), "(size 1.011692 1.029643) (roundrect_rratio 0.1)",
             "circle (center -0.5 -0.1) (end -0.13 -0.1) (stroke (width 0.041075) (type solid)) (fill no)",
             tied=not i, no_net=True)
    for i in range(2):
        # 103913726. The nearest part of the round rectangle is a stroke.
        pair("P%d" % i, 30 + 30*i, 0, "roundrect", (0, 0), "(size 0.6 0.75) (roundrect_rratio 0.5)",
             "poly (pts (xy -1 -0.43) (xy 1 -0.43) (xy 0 -1)) (stroke (width 0.05) (type solid)) (fill yes)",
             first=not i)
    for i, width in enumerate((0, 0.01)):
        # Seeds 129 and 138. The file width of zero means 0.1 mm. KiCad
        # tests the point on the arc against the pad, including its ends.
        pair("D%d" % i, 125 + 10*i, 252.8, "rect", (0.126812, -0.006822), "(size 0.687696 0.596217)",
             f"arc (start 1.089464 0.4) (mid 0.034027 -0.9) (end 1.75 -1.12) (stroke (width {width}) (type solid))")
        pair("O%d" % i, 155 + 10*i, 90, "oval", (-1.546429, -0.108871), "(size 0.822478 0.559355)",
             f"arc (start 1.8 1.14) (mid -0.4 -1.48) (end 1.85 -1.502864) (stroke (width {width}) (type solid))",
             first=False, no_net=True)
    # 104080082..104084465: compound round-rect / filled-stroked graphic collision positions.
    pair("N1", 10, 30, "roundrect", (0.197088, -0.056624), "(size 0.584917 0.656731) (roundrect_rratio 0.5)",
         "poly (pts (xy -0.65 -0.7) (xy -0.285105 1.18) (xy 0.5 1.2)) (stroke (width 0) (type solid)) (fill yes)",
         y=25, first=False)
    pair("N2", 25, 207.8, "rect", (0.070366, -0.140863), "(size 0.500575 0.85921)",
         "poly (pts (xy 1.3 -1.83) (xy 0.366896 1.4) (xy 0.7 -1.5)) (stroke (width 0.2) (type solid)) (fill yes)",
         y=25, first=False, no_net=True)
    pair("N3", 40, 30, "rect", (0.146943, -0.310969), "(size 1.076818 0.639961)",
         "line (start -1.79 -1.2) (end -0.5 -0.36) (stroke (width 0) (type solid))", y=25, first=False)
    pair("N4", 55, 88.3, "circle", (0.146921, 0.261367), "(size 1.077578 0.911773)",
         "poly (pts (xy -0.79 -0.454804) (xy 0.206986 -0.95) (xy 1.14 -1.56) (xy 0.1 1.5)) (stroke (width 0.1) (type solid)) (fill yes)",
         y=25, first=False)
    pair("N5", 70, 90, "roundrect", (-1.514694, -0.153331), "(size 0.604347 1.092513) (roundrect_rratio 0.5)",
         "arc (start -1.447477 -1.7) (mid -1.670632 0.6) (end 1.096395 -0.2) (stroke (width 0.1) (type solid))",
         y=25, first=False)
    pair("N6", 85, 0, "roundrect", (0.184301, -0.04945), "(size 0.766723 0.812648) (roundrect_rratio 0.5)",
         "rect (start 0.6 0.2) (end 1.1 0.6) (stroke (width 0) (type solid)) (fill yes)", y=25, first=False)
    pair("N7", 100, 90, "rect", (-1.526636, -0.059893), "(size 0.96476 0.78593)",
         "arc (start -0.1 1.6) (mid -0.76774 1.75) (end -1.73 -0.8) (stroke (width 0) (type solid))", y=25, first=False)
    pair("N8", 115, 90, "roundrect", (0.05511, -0.058016), "(size 0.592673 0.91602) (roundrect_rratio 0.1)",
         "circle (center 1.1 0.4) (end 1.49 0.4) (stroke (width 0.1) (type solid)) (fill no)", y=25, first=False, no_net=True)
    pair("N9", 130, 0, "circle", (0, 0), "(size 0.8 0.8)",
         "arc (start 0.5 -0.3) (mid 0.6 0) (end 0.5 0.3) (stroke (width 0.1) (type solid))", y=25, first=False)
    pair("N10", 145, 0, "circle", (0, 0), "(size 0.8 0.8)",
         "circle (center 0.7 0) (end 0.95 0) (stroke (width 0) (type solid)) (fill yes)", y=25, first=False)
    pair("N11", 160, 0, "rect", (0, 0), "(size 0.8 0.8)",
         "poly (pts (xy -0.2 -0.2) (xy 0.2 -0.2) (xy 0.2 0.2) (xy -0.2 0.2)) (stroke (width 0) (type solid)) (fill yes)",
         y=25, first=True)
    # 104084135: the empty rotated rectangle leaves the copper check complete.
    pair("N12", 10, 30, "circle", (0, 0), "(size 0.5 0.5)",
         "rect (start 1.15 -1.2) (end -1.8 -1.2) (stroke (width 0.1) (type solid)) (fill no)", y=40, first=False)
    pair("N13", 30, 0, "circle", (0, 0), "(size 1.6 1.6)",
         "arc (start -0.2 -0.1) (mid 0 0.1) (end 0.2 -0.1) (stroke (width 0.1) (type solid))", y=40, first=False)
    pair("N14", 50, 30, "rect", (0, 0), "(size 1.6 1.6)",
         "poly (pts (xy -0.2 -0.2) (xy 0.2 -0.2) (xy 0 0.2)) (stroke (width 0) (type solid)) (fill yes)", y=40, first=False)
    # 104083274: SHAPE_ARC::NearestPoints(SEG) swaps aPtA/aPtB when the rect edge interior wins.
    pair("N15", 70, 90, "rect", (-1.540861, -0.012529), "(size 1.064228 0.914798)",
         "arc (start 1.8 -0.85) (mid -0.7 -1.05) (end -0.5 0.7) (stroke (width 0.2) (type solid))", y=40, first=True)
    return b
def fill_points():
    """The track is near only the lower right corner. Missing that vertex loses the clearance."""
    b = Board("fill_points").outline(0, 0, 45, 12)
    for i in range(5):
        x = 2 + 8 * i
        zone = filled_zone(b, f"A{i}", "F.Cu", [(x, 2, x + 5, 5)])
        prefix, fill = zone.split("(filled_polygon")
        if i == 0:
            fill = fill.replace("(pts", "( pts")
        elif i == 1:
            fill = fill.replace("(xy", "(\txy")
        elif i == 2:
            fill = fill.replace(f"(xy {x + 5} 5)", f"(\n xy {x + 5} 5)")
        elif i == 3:
            fill = fill.replace(f"(xy {x + 5} 5) (xy {x} 5)", f"( xy {x + 5} 5) ( xy {x} 5)")
        else:
            fill = fill.replace("(pts", "(\n # (pts (xy 0 0))\n pts").replace("(xy", "( xy")
        b.raw(prefix + "(filled_polygon" + fill)
        b.track(x + 4, 5.2, x + 5, 5.2, 0.2, "F.Cu", f"B{i}")
    return b


def escaped_layers():
    """Item 10 (plan): KiCad decodes the escapes of a string before it looks up a layer, so
    "B\\x2eCu" and "B\\056Cu" are B.Cu. Each kind of copper with its layer in several spellings, each
    0.1 mm from a track of another net on B.Cu. The last zone fill has no layer, as in files of
    KiCad 5: it is on the zone's layer. A zone of a footprint is not here: KiCad's report leaves
    out its id, and bench.py refuses such a report (tests/test_item_kinds.cpp has that case)."""
    b = Board("escaped_layers")
    b.outline(-5, -5, 40, 40)
    names = ["B.Cu", r"B\x2eCu", r"B\056Cu", r"\x42.Cu", r"B.C\165"]
    stroke = "(stroke (width 0.2) (type solid))"

    def ring(x, y):
        return "(pts (xy %g %g) (xy %g %g) (xy %g %g) (xy %g %g))" % (x, y - 0.1, x + 2, y - 0.1, x + 2, y + 0.1, x, y + 0.1)

    def pour(x, y, layer):
        return ('(zone (net %d) (net_name "P") (layer "B.Cu") (uuid "%s") (hatch edge 0.5) (connect_pads (clearance 0.1))'
                ' (min_thickness 0.1) (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))'
                ' (polygon %s) (filled_polygon %s%s))' % (b.net("P"), b.uuid(), ring(x, y), layer, ring(x, y)))
    for i, name in enumerate(names):
        x = 6 * i
        b.track(x, 0, x + 2, 0, 0.2, name, "A")
        b.raw('\t(gr_line (start %g 4) (end %g 4) %s (layer "%s") (net %d) (uuid "%s"))' % (x, x + 2, stroke, name, b.net("A"), b.uuid()))
        b.raw('\t(gr_line (start %g 8) (end %g 8) %s (layers "%s" "B.Mask") (net %d) (uuid "%s"))' % (
            x, x + 2, stroke, name, b.net("A"), b.uuid()))
        b.footprint("L%d" % i, x, 12, 0, [], extra='(fp_line (start 0 0) (end 2 0) %s (layer "%s") (uuid "%s"))' % (stroke, name, b.uuid()))
        b.footprint("P%d" % i, x + 1, 16, 0, [("1", "smd", "rect", (0, 0), 0, '(size 2 0.2) (layers "%s" "B.Mask") (net %d "A")' % (
            name, b.net("A")))])
        b.raw("\t" + pour(x, 20, '(layer "%s") ' % name))
    b.raw("\t" + pour(0, 24, ""))
    for y in range(0, 21, 4):
        for i in range(len(names)):
            b.track(6 * i, y + 0.3, 6 * i + 2, y + 0.3, 0.2, "B.Cu", "T")
    b.track(0, 24.3, 2, 24.3, 0.2, "B.Cu", "T")
    return b


# ---------------------------------------------------------------------------------------------
# Creepage (docs/PLAN.md, item 15). Each board is small, its paths chosen so KiCad's graph finds
# the true shortest one; the distances in the comments are those paths.

HV_RULE = "(rule hv (condition \"A.NetName == 'HV*' || B.NetName == 'HV*'\") (constraint creepage (min 6mm)))\n"


def via_stack_centre():
    """A wide via pad can connect an off-centre track on one layer and miss it on another."""
    b = Board("via_stack_centre", inner=2, severities={"track_not_centered_on_via": "error"})
    b.outline(-5, -5, 95, 10)
    cases = [
        ("front_inner_back", "Inner", "0.800001", 400000, "F.Cu"),
        ("front_inner_back", "Inner", "0.800001", 400001, "F.Cu"),
        ("custom", "B.Cu", "0.9", 450000, "B.Cu"),
        ("custom", "In2.Cu", "0.4", 300000, "In2.Cu"),
        ("custom", "B.Cu", "0.4", 250000, "B.Cu"),
        ("custom", "B.Cu", "0.4", 250000, "F.Cu"),
        ("custom", "In2.Cu", "0.9", 1, "B.Cu"),
        ("custom", "In2.Cu", "0.9", 0, "In2.Cu"),
        ("custom", "In1.Cu", "0.9", 410000, "In2.Cu"),
        ("custom", "In1.Cu", "0.9", 410000, "In1.Cu"),
    ]
    for i, (mode, layer, diameter, offset, copper) in enumerate(cases):
        x, net = i * 10, f"V{i}"
        stack = f'(padstack (mode {mode}) (layer "{layer}" (size {diameter})))'
        b.via(x, 0, 0.6, 0.3, net, machining=stack)
        b.raw(f'\t(segment (start {x + offset / 1e6:.6f} 0) (end {x + 3} 0) (width 0.2) (layer "{copper}") '
              f'(net {b.net(net)}) (uuid "{b.uuid()}"))')
    return b


def via_stack_layers():
    """Test connections, clearance and size rules on the layers of one via."""
    b = Board("via_stack_layers", inner=2, rules={"min_via_diameter": 0.55, "min_via_annular_width": 0.125},
              severities={"track_not_centered_on_via": "error"})
    b.outline(-5, -5, 75, 25)
    for i in range(8):
        x, net = i * 10, f"N{i}"
        mode = "front_inner_back" if i < 4 else "custom"
        inside = "Inner" if i < 4 else "In1.Cu"
        stack = f'(padstack (mode {mode}) (layer "{inside}" (size 0.800001)) (layer "B.Cu" (size 0.4)))'
        # On N0 the back inherits the inner diameter. Both entries break both size rules.
        narrow = '(padstack (mode front_inner_back) (layer "Inner" (size 0.4)))'
        b.via(x, 0, 0.6, 0.3, net, machining=narrow if i == 0 else stack)
        b.track(x - 2, 0.65, x + 2, 0.65, 0.2, b.copper()[i % 4], f"T{i}")
        # On a narrow layer a wide track can make contact outside that layer's pad.
        b.via(x, 10, 0.6, 0.3, net + "A", machining=stack)
        layer = b.copper()[i % 4]
        off = 0.4 if i < 4 else 0.400001
        b.raw(f'\t(segment (start {x + off:.6f} 10) (end {x + 3} 10) (width 0.5) (layer "{layer}") '
              f'(net {b.net(net + "A")}) (uuid "{b.uuid()}"))')
    # The board has no In3.Cu. Its saved padstack entry still has two size findings.
    b.via(0, 20, 0.6, 0.3, "Off", machining='(padstack (mode custom) (layer "In3.Cu" (size 0.4)))')
    return b


def via_stack_order():
    """The order of size, layer and mode fields determines the diameter on each layer."""
    b = Board("via_stack_order", inner=2, rules={"min_via_diameter": 0.55, "min_via_annular_width": 0.125},
              severities={"track_not_centered_on_via": "error"})
    b.outline(-5, -5, 65, 10)
    cases = [
        '(padstack (mode custom) (layer "F.Cu" (size 0.4))) (size 0.9)',
        '(size 0.9) (padstack (mode custom) (layer "F.Cu" (size 0.4)))',
        '(size 0.4) (padstack (layer "B.Cu" (size 0.9)) (mode custom))',
        '(size 0.4) (padstack (mode custom) (layer "B.Cu" (size 0.9)))',
        '(size 0.4) (padstack (mode custom) (layer "In1.Cu" (size 0.9))) (padstack (mode custom) (layer "B.Cu" (size 0.6)))',
        '(size 0.9) (padstack (mode front_inner_back) (layer "In1.Cu" (size 0.4))) (size 0.4)',
        '(size 0.4) (padstack (mode custom) (layer "B.Cu" (size 0.9)) (mode front_inner_back))',
    ]
    for i, fields in enumerate(cases):
        x, net = i * 10, f"C{i}"
        b.raw(f'\t(via (at {x} 0) {fields} (drill 0.3) (layers "F.Cu" "B.Cu") (net {b.net(net)}) (uuid "{b.uuid()}"))')
        b.track(x + 0.4, 0, x + 3, 0, 0.2, "In1.Cu" if i == 4 else "F.Cu", net)
    return b


def via_drill_order():
    """The last drill field wins. A through via spans both outer layers after a layer edit."""
    b = Board("via_drill_order", rules={"min_via_annular_width": 0.12},
              severities={"via_dangling": "ignore", "track_dangling": "ignore", "track_not_centered_on_via": "error"})
    b.outline(-5, -5, 95, 10)
    pair = '(layers "F.Cu" "B.Cu")'
    cases = [
        pair + ' (drill 0.5)',
        pair + ' (drill 0.5) (drill 0.3)',
        '(layers "F.Cu" "In3.Cu")',
        pair + ' (backdrill (size 1)) (backdrill (layers "B.Cu" "F.Cu"))',
        pair + ' (tertiary_drill (size 1)) (tertiary_drill (layers "B.Cu" "F.Cu"))',
        pair + ' (backdrill (size 1) (layers "B.Cu" "In1.Cu") (layers "B.Cu" "F.Cu"))',
        '(backdrill (size 1)) ' + pair + ' (backdrill (layers "B.Cu" "F.Cu"))',
        '(backdrill (size 1) (layers "B.Cu" "In3.Cu")) ' + pair + ' (backdrill (layers "B.Cu" "F.Cu"))',
        pair + ' (backdrill (size 1) (layers "B.Cu" "In3.Cu")) (backdrill (layers "B.Cu" "F.Cu"))',
        pair + ' (back_post_machining counterbore (size 0.9)) (back_post_machining counterbore (depth 0.3))',
    ]
    for i, fields in enumerate(cases):
        x, net = i * 10, f"D{i}"
        b.raw(f'\t(via (at {x} 0) (size 0.6) (drill 0.3) (padstack (mode custom) (layer "B.Cu" (size 0.6))) '
              f'{fields} (net {b.net(net)}) (uuid "{b.uuid()}"))')
        if i >= 2:
            b.track(x + (0.1 if i == 2 else 0), 0, x + 3, 0, 0.2, "B.Cu", net)
    return b


def via_class_drill():
    """A zero drill gets the size for its via type from the effective net class."""
    b = Board("via_class_drill", inner=2,
              rules={"min_via_annular_width": 0.16, "min_through_hole_diameter": 0.28,
                     "min_microvia_drill": 0.19, "min_hole_to_hole": 0.68},
              severities={"via_dangling": "ignore"}, default_class={"microvia_drill": 0.14},
              classes=[{"name": "Weak", "priority": 4, "via_drill": 0.22, "microvia_drill": 0.20},
                       {"name": "Strong", "priority": 1, "via_drill": 0.39},
                       {"name": "Alpha", "priority": 1, "via_drill": 0.36, "microvia_drill": 0.18}])
    b.project_assignments = {"E": ["Strong"], "W": ["Weak"], "MX": ["Weak"], "MT": ["Strong", "Weak"]}
    b.project_patterns = [{"pattern": "M*", "netclass": "Strong"}, {"pattern": "MT", "netclass": "Alpha"}]
    b.outline(-5, -5, 65, 10)
    stack = '(padstack (mode custom) (layer "B.Cu" (size 0.6)))'
    b.via(0, 0, 0.6, 0, "D", machining=stack)
    b.via(5, 0, 0.6, 0, "W")
    b.via(10, 0, 0.6, 0, "E", ("F.Cu", "In2.Cu"), " blind")
    b.via(15, 0, 0.6, 0, "MX", ("In1.Cu", "In2.Cu"), " buried")
    b.via(20, 0, 0.6, 0, "E", ("F.Cu", "In1.Cu"), " micro")
    b.via(25, 0, 0.6, 0, "MX", ("F.Cu", "In1.Cu"), " micro")
    b.via(30, 0, 0.6, 0, "MT", ("F.Cu", "In1.Cu"), " micro")
    b.via(35, 0, 0.6, 0.24, "E")
    b.via(40, 0, 0.6, 0, "E")
    b.footprint("P", 40, 0, 0, [("1", "smd", "circle", (0, 0), 0,
                                 f'(size 1 1) (layers "F.Cu") (net {b.net("W")} "W")')])
    b.via(45, 0, 0.6, 0, "MT")
    b.via(46, 0, 0.6, 0.3, "MT")
    b.via(50, 0, 0.6, 0, "")
    return b


def via_bus_drill():
    """Bus expansion, shared member classes and competing drill sizes."""
    b = Board("via_bus_drill", inner=2,
              rules={"min_via_annular_width": 0.16, "min_through_hole_diameter": 0.34,
                     "min_microvia_drill": 0.19},
              severities={"via_dangling": "ignore"}, default_class={"microvia_drill": 0.14},
              classes=[{"name": "Weak", "priority": 4, "via_drill": 0.22, "microvia_drill": 0.20},
                       {"name": "Strong", "priority": 1, "via_drill": 0.39},
                       {"name": "Alpha", "priority": 1, "via_drill": 0.36, "microvia_drill": 0.18}])
    b.project_assignments = {"D0": ["Strong"], "D1": ["Strong"], "D2": ["Weak"],
                             "D[0..1]": ["Weak"], "MX1": ["Weak"], "MX2": ["Weak"]}
    b.project_patterns = [{"netclass": "Strong", "pattern": p} for p in
                          ("MX[2..0]", "G{A[0..1],B ~{RST}}", r"Data\ Bus[1..2]", '"Test Bus"[1..2]',
                           "D_{[4..5]}", "~{BE[2..3]}", "/IN[3..1]-")]
    b.project_patterns.append({"netclass": "Alpha", "pattern": "G{MX2}"})
    b.outline(-5, -5, 90, 10)
    # The first via takes the common class of D0 and D1. The second takes
    # Default. A direct assignment on the third overrides member inheritance.
    for i, net in enumerate(("D[1..0]", "D[1..2]", "D[0..1]", "G{A[0..1],B}", "A0", "G.A0",
                             "MX2", "~{RST}", "Data Bus1", "Test Bus2", "D4", "~{BE2}", "/IN2-")):
        b.via(5 * i, 0, 0.6, 0, net)
    for i, net in enumerate(("MX0", "MX1", "MX2")):
        b.via(70 + 5 * i, 0, 0.6, 0, net, ("F.Cu", "In1.Cu"), " micro")
    return b


def via_drill_limits():
    """KiCad checks -1 nm for an absent field and 0 nm for an explicit zero."""
    b = Board("via_drill_limits", inner=2,
              rules={"min_via_annular_width": 0.300001, "min_through_hole_diameter": 0.0,
                     "min_microvia_drill": 0.000001},
              severities={"via_dangling": "ignore"}, default_class={"via_drill": None},
              classes=[{"name": "Zero", "via_drill": 0, "microvia_drill": 0, "priority": 0}])
    b.dru = '(version 1)\n(rule absent (condition "A.Hole < 0mm") (constraint via_diameter (min 0.7mm)))\n'
    b.project_patterns = [{"pattern": "Z*", "netclass": "Zero"}]
    b.outline(-5, -5, 25, 10)
    b.via(0, 0, 0.6, 0, "D")
    b.via(5, 0, 0.6, 0, "Z")
    b.via(10, 0, 0.6, 0, "M", ("F.Cu", "In1.Cu"), " micro")
    b.via(15, 0, 0.6, 0, "ZM", ("F.Cu", "In1.Cu"), " micro")
    return b


def via_centre():
    """Item 85: track_not_centered_on_via, which KiCad ignores unless the project gives it a
    severity. A finding is a track or arc with an end in a via, but not at the via's centre: 1 nm is
    enough. One centred track makes that layer of the via good. A track gets one finding at most.
    One case every 10 mm, all on one net."""
    b = Board("via_centre", inner=2, severities={"track_not_centered_on_via": "error"})
    b.outline(-5, -5, 75, 35)

    def seg(x0, y0, x1, y1, layer="F.Cu", w=0.2):
        # written out in full: track() writes %g, six digits, which would lose the nanometre
        b.raw('\t(segment (start %.6f %.6f) (end %.6f %.6f) (width %g) (layer "%s") (net %d) (uuid "%s"))' % (
            x0, y0, x1, y1, w, layer, b.net("A"), b.uuid()))

    def via(x, y, layers=("F.Cu", "B.Cu"), kind="", extra=""):
        b.raw('\t(via%s (at %g %g) (size 0.6) (drill 0.3) (layers "%s" "%s")%s (net %d) (uuid "%s"))' % (
            kind, x, y, layers[0], layers[1], extra, b.net("A"), b.uuid()))

    for i in range(8):
        via(10 * i, 0)
    seg(0, 0, 4, 0)                                      # at the centre: ok
    seg(10.000001, 0, 14, 0)                             # 1 nm off: finding
    seg(24, 0, 20.2, 0, "B.Cu")                          # the end, 0.2 mm off: finding
    seg(30.3, 0, 34, 0)                                  # on the edge of the via: finding
    seg(40.300001, 0, 44, 0)                             # connected, but the end is not in the via: ok
    seg(46, 0.1, 54, 0.1)                                # goes across the via: ok
    seg(60.1, 0, 59.8, 0)                                # both ends off in one via: one finding
    seg(70.1, 0, 74, 0)                                  # two tracks off on one layer: two findings
    seg(70, 0.1, 70, 4)
    for i in range(5):
        via(10 * i, 10)
    seg(0.1, 10, 4, 10)                                  # a different track is at the centre: ok
    seg(0, 10, 0, 14)
    seg(10.1, 10, 14, 10)                                # that track is on a different layer: finding
    seg(10, 10, 10, 14, "B.Cu")
    b.arc((20, 10.1), (21, 11), (20, 12), 0.2, "F.Cu", "A")   # an arc off the centre: finding
    b.arc((30, 10), (31, 11), (30, 12), 0.2, "F.Cu", "A")     # an arc at the centre: ok, and good for the track
    seg(30.1, 10, 34, 10)
    seg(40.1, 10, 44.9, 10)                              # off the centre of two vias: one finding, for one of them
    via(45, 10)
    via(0, 20, ("F.Cu", "In1.Cu"), " blind")
    seg(0.1, 20, 4, 20, "In1.Cu")                        # a layer of the blind via: finding
    via(10, 20, ("F.Cu", "In1.Cu"), " blind")
    seg(10.1, 20, 14, 20, "In2.Cu")                      # not a layer of it: ok
    for x in (20, 30):
        via(x, 20, extra=" (remove_unused_layers yes)")
    seg(20.25, 20, 24, 20, "In1.Cu", 0.1)                # over the pad only, which the via can lose there: ok
    seg(30.1, 20, 34, 20, "In1.Cu", 0.1)                 # over the hole: finding
    b.footprint("P1", 40, 20, 0, [("1", "smd", "rect", (0, 0), 0,
                                   '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "A")' % b.net("A"))])
    via(40.2, 20)
    seg(40, 20, 44, 20)                                  # at the centre of the pad, not of its via: finding
    return b

def exclusions():
    """Item 104: findings that a user excluded in KiCad (drc_exclusions in the project). KiCad keeps
    the type, the marker's position in nm and the items in its own order, and a finding is excluded
    only when all of that is the same. Findings with an exclusion that matches, with a comment or
    in the old form without one; a marker 1 nm away; two items in the other order; one of the two
    track angle findings at a joint (they differ in the order only); a pair with a clearance and a
    hole clearance finding, only the first excluded; a rule with (severity exclusion); one with
    (severity warning), where the excluded finding has the board's severity; an exclusion for via_diameter, which KiCad drops when it reads
    the project; one for a finding that is gone; and a direct creepage path between two round
    pads with its marker on the second net."""
    dru = """(version 1)
(rule bend (condition "A.NetName == 'BEND'") (constraint track_angle (min 100)))
(rule ruled (severity exclusion) (condition "A.NetName == 'RULED'") (constraint track_width (min 0.3mm)))
(rule soft (severity warning) (condition "A.NetName == 'SOFT'") (constraint track_width (min 0.3mm)))
(rule hv (condition "A.NetName == 'HV' && B.NetName == 'LV'") (constraint creepage (min 4mm)))
"""
    b = Board("exclusions", dru=dru, rules={
        "min_track_width": 0.15, "min_hole_to_hole": 0.25, "min_through_hole_diameter": 0.2, "min_via_annular_width": 0.1,
        "min_via_diameter": 0.42, "min_copper_edge_clearance": 0.5, "min_hole_clearance": 0.25})
    uid = "e1000000-0000-4000-8000-{:012d}".format
    nil = "00000000-0000-0000-0000-000000000000"
    b.raw('\t(gr_rect (start 0 0) (end 80 50) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % uid(99))

    def exclude(kind, x, y, main, aux=None, comment=""):
        ids = [nil if i is None else i if isinstance(i, str) else uid(i) for i in (main, aux)]
        text = "%s|%d|%d|%s|%s" % (kind, x, y, *ids)
        b.exclusions.append(text if comment is None else [text, comment])

    def pad(ref, x, y, net, shape):
        smd_pad(b, ref, x, y, 1, 1, net, shape=shape)
        return b.items[-1].rsplit('(uuid "', 1)[1][:36]

    for n, x in ((1, 5), (2, 20), (3, 35)):
        b.track(x, 5, x + 10, 5, 0.1, "F.Cu", "W", uid(n))
    exclude("track_width", 10000000, 5000000, 1, comment="thin on purpose | \u00b5-strip")
    exclude("track_width", 25000000, 5000000, 2, comment=None)
    exclude("track_width", 40000001, 5000000, 3, comment="1 nm away")
    b.track(50, 5, 60, 5, 0.2, "F.Cu", "RULED", uid(4))
    b.track(65, 5, 75, 5, 0.2, "F.Cu", "SOFT", uid(5)).track(65, 25, 75, 25, 0.2, "F.Cu", "SOFT", uid(6))
    exclude("track_width", 70000000, 5000000, 5, comment="soft")
    for n, x in ((11, 5), (13, 20)):
        b.track(x, 10, x + 10, 10, 0.2, "F.Cu", "A", uid(n)).track(x, 10.3, x + 10, 10.3, 0.2, "F.Cu", "B", uid(n + 1))
    exclude("clearance", 5000000, 10000000, 11, 12, comment="same signal")
    exclude("clearance", 20000000, 10000000, 14, 13, comment="the other order")
    b.track(5, 15, 10, 15, 0.2, "F.Cu", "BEND", uid(21)).track(10, 15, 10, 20, 0.2, "F.Cu", "BEND", uid(22))
    exclude("track_angle", 10000000, 15000000, 21, 22, comment="from the first track only")
    b.via(40, 10, 0.5, 0.3, "V", uid=uid(31)).via(40.5, 10, 0.5, 0.3, "V", uid=uid(32))
    exclude("hole_to_hole", 40000000, 10000000, 31, 32)
    b.via(45, 10, 0.5, 0.15, "V", uid=uid(33)).via(50, 10, 0.4, 0.25, "V", uid=uid(34))
    exclude("drill_out_of_range", 45000000, 10000000, 33)
    exclude("annular_width", 50000000, 10000000, 34)
    exclude("via_diameter", 50000000, 10000000, 34, comment="KiCad drops this one")
    b.via(0.6, 30, 0.5, 0.3, "V", uid=uid(41)).track(0.4, 40, 10, 40, 0.2, "F.Cu", "V", uid(42))
    exclude("copper_edge_clearance", 0, 30000000, 99, 41, comment="panel tab")
    exclude("copper_edge_clearance", 400000, 40000000, 99, 42)
    b.track(20, 30, 30, 30, 0.2, "F.Cu", "A", uid(51)).via(25, 30.45, 0.5, 0.3, "B", uid=uid(52))
    exclude("clearance", 25000000, 30000000, 51, 52, comment="the hole is still too near")
    rule_area(b, "no_tracks", ["F.Cu", "B.Cu"], [(60, 10), (70, 10), (70, 20), (60, 20)], vias=False, pads=False, pours=False,
              footprints=False)
    b.track(55, 15, 65, 15, 0.2, "F.Cu", "A", uid(61))
    exclude("items_not_allowed", 60000000, 15000000, 61)
    p1, p2 = pad("P1", 40, 40, "A", "rect"), pad("P2", 40.75, 40, "B", "rect")
    exclude("shorting_items", 40375000, 39500000, min(p1, p2), max(p1, p2), comment="net tie")
    hv, lv = pad("P3", 55, 35, "HV", "circle"), pad("P4", 59, 35, "LV", "circle")
    exclude("creepage", 58500000, 35000000, lv, hv, comment="coated")
    exclude("track_width", 1000000, 1000000, 98, comment="its track is gone")
    return b


def exclusion_creepage_tie():
    """Two 3 mm paths. KiCad can select either pair. Give each marker the same exclusion."""
    b = Board("exclusion_creepage_tie", dru="(version 1)\n(rule hv (constraint creepage (min 4mm)))\n")
    b.outline(0, 0, 40, 30)
    pads = []
    for ref, x, net in (("P1", 16, "HV"), ("P2", 20, "LV"), ("P3", 24, "HV")):
        smd_pad(b, ref, x, 15, 1, 1, net, shape="circle")
        pads.append(b.items[-1].rsplit('(uuid "', 1)[1][:36])
    for x, other in ((19500000, pads[0]), (20500000, pads[2])):
        b.exclusions.append(["creepage|%d|15000000|%s|%s" % (x, pads[1], other), "coated"])
    return b


def exclusion_anchors():
    """Project markers use the provider's position, including the first point of a dimension."""
    b = Board("exclusion_anchors", inner=2, rules={"min_text_height": 0.75},
              severities={"missing_courtyard": "warning", "track_not_centered_on_via": "error",
                          "track_dangling": "ignore", "via_dangling": "ignore"},
              dru='(version 1)\n(rule front (layer "F.Cu") (constraint disallow graphic))\n')
    b.outline(0, 0, 110, 70)

    def mark(kind, x, y, main, aux="00000000-0000-0000-0000-000000000000"):
        b.exclusions.append([f"{kind}|{round(x * 1e6)}|{round(y * 1e6)}|{main}|{aux}", "Exact anchor"])

    for i, shape in enumerate(("circle (center 2 1) (end 3 1)", "rect (start 2 1) (end 4 3)",
                               "curve (pts (xy 2 1) (xy 3 2) (xy 4 2) (xy 5 1))")):
        x, uid = 10 + 15 * i, b.uuid()
        extra = f'(fp_{shape} (stroke (width 0.1) (type default)) (layer "F.Cu") (uuid "{uid}"))'
        b.footprint("G%d" % i, x, 10, 90, [], extra=extra)
        mark("items_not_allowed", x + 1, 8, uid)
        mark("missing_courtyard", x, 10, last_uuid(b))
    b.footprint("GAP", 60, 10, 0, [], extra=lines(b, [(-2, -2), (2, -2), (2, 2), (-2, 2), (-2, -1.975)], closed=False))
    mark("malformed_courtyard", 58, 8.025, last_uuid(b))
    for i, kind in enumerate(("thru_hole", "np_thru_hole")):
        x = 80 + i * 15
        b.footprint(f"H{i}", x, 10, 0, [], extra=courtyard(b, -2, -2, 2, 2))
        fp = last_uuid(b)
        size = 1 if i else 2
        body = f'(size {size} {size}) (drill 1) (layers "*.Cu" "*.Mask")'
        b.footprint(f"P{i}", x, 10, 0, [("1", kind, "circle", (0, 0), 0, body)], extra="(attr allow_missing_courtyard)")
        mark(("n" if i else "") + "pth_inside_courtyard", x, 10, b.items[-1].rsplit('(uuid "', 1)[1][:36], fp)

    b.via(10, 25, 0.6, 0.3, "OFF")
    via = last_uuid(b)
    b.track(14, 25, 10.2, 25, 0.2, "F.Cu", "OFF")
    mark("track_not_centered_on_via", 10.2, 25, last_uuid(b), via)
    for x, net in ((25, "CUT"), (40, "MID")):
        b.via(x, 25, 0.6, 0.3, net, machining=BD % 0.9)
        via = last_uuid(b)
        b.track(x - 4, 25, x if net == "CUT" else x + 2, 25, 0.1, "In2.Cu", net)
        mark("track_on_post_machined_layer", x if net == "CUT" else x - 1, 25, last_uuid(b), via)
    b.raw(filled_zone(b, "PLANE", "B.Cu", [(55, 22, 60, 26)]))
    mark("isolated_copper", 55, 22, last_uuid(b))

    # The parent dimension has its own UUID. KiCad takes the nested text's.
    dim = b.uuid()
    b.raw(f'\t(dimension (type aligned) (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(pts (xy 10 42) (xy 35 42)) (height 4) (format (units 2) (precision 2)) '
          '(style (thickness 0.1) (arrow_length 1) (text_position_mode 0) (extension_height 0.5)) '
          f'(gr_text "25" (at 22.5 46) (layer "F.SilkS") (uuid "{dim}") '
          '(effects (font (size 0.5 0.5) (thickness 0.1)))))')
    mark("text_height", 10, 42, dim)
    # A two-anchor net starts at the smaller X, then Y. The IDs are ignored.
    for y in (50, 40):
        smd_pad(b, "J%d" % y, 80, y, 1, 1, "OPEN")
        mark("missing_courtyard", 80, y, last_uuid(b))
    mark("unconnected_items", 80, 40, via, dim)
    return b


def exclusion_shapes():
    """Straight copper compounds, including a track, pad, via and edge against graphics."""
    b = Board("exclusion_shapes", rules={"min_clearance": 0.2, "min_copper_edge_clearance": 0.3,
                                         "min_hole_clearance": 0.35},
              severities={"track_dangling": "ignore", "via_dangling": "ignore", "unconnected_items": "ignore"})
    b.outline(0, 0, 110, 65)
    edge = last_uuid(b)

    def draw(shape, net="A"):
        uid = b.uuid()
        b.raw(f'\t(gr_{shape} (stroke (width 0.1) (type default)) (layer "F.Cu") (net {b.net(net)}) (uuid "{uid}"))')
        return uid

    def mark(kind, x, y, first, second):
        b.exclusions.append([f"{kind}|{round(x * 1e6)}|{round(y * 1e6)}|{first}|{second}", "Collision"])

    line = draw("line (start 5 10) (end 10 10)")
    b.track(7, 10.25, 7, 13, 0.2, "F.Cu", "B")
    mark("clearance", 7, 10, *sorted((line, last_uuid(b))))
    rect = draw("rect (start 18 10) (end 24 13) (fill yes)")
    b.via(20, 9.5, 0.6, 0.3, "B")
    mark("clearance", 20, 10, *sorted((rect, last_uuid(b))))
    mark("hole_clearance", 20, 10, rect, last_uuid(b))
    curve = draw("curve (pts (xy 30 10) (xy 32 8) (xy 35 8) (xy 37 10))")
    line = draw("line (start 37.2 10) (end 40 10)", "B")
    mark("clearance", 37, 10, *sorted((line, curve)))
    shape = draw("poly (pts (xy 50 10) (xy 54 10) (xy 52 14)) (fill yes)")
    smd_pad(b, "U", 52, 9.3, 1, 1, "B")
    mark("clearance", 51.5, 9.8, *sorted((shape, b.items[-1].rsplit('(uuid "', 1)[1][:36])))
    line = draw("line (start 60 0.2) (end 60 5)")
    mark("copper_edge_clearance", 60, 0.2, edge, line)

    for i, (shape, extra) in enumerate((
            ("roundrect", "(roundrect_rratio 0.1) (chamfer_ratio 0.2) (chamfer top_left)"),
            ("custom", "(options (clearance outline) (anchor circle)) "
                       "(primitives (gr_line (start 0 0) (end 1 0) (width 0.2)))"),
            ("custom", "(options (clearance outline) (anchor rect)) "
                       "(primitives (gr_rect (start 0 0) (end 1 1) (width 0.2) (fill yes)))"))):
        x = 10 + 15 * i
        body = f'(size 1 1) (layers "F.Cu") {extra} (net {b.net("A")} "A")'
        b.footprint(f"P{i}", x, 30, 0, [("1", "smd", shape, (0, 0), 0, body)])
        pad = b.items[-1].rsplit('(uuid "', 1)[1][:36]
        b.track(x + (1.3 if i else 0.7), 30, x + 4, 30, 0.2, "F.Cu", "B")
        mark("clearance", x + (1.3 if i else 0.5), 30, *sorted((pad, last_uuid(b))))

    # A single fill sits below a via. Both clearance providers mark
    # the edge of a triangle, with the zone second in each marker.
    b.raw(filled_zone(b, "A", "F.Cu", [(55, 30, 61, 35)]))
    zone = last_uuid(b)
    b.via(58, 29.55, 0.6, 0.3, "B")
    mark("clearance", 58, 30, last_uuid(b), zone)
    mark("hole_clearance", 58, 30, last_uuid(b), zone)
    rule_area(b, "no pads", ["F.Cu"], box(70, 30, 80, 40), tracks=False, vias=False, pours=False, footprints=False)
    for x, shape in ((75, "circle"), (80, "rect")):
        smd_pad(b, f"J{x}", x, 34, 1, 1, "A", shape=shape)
        mark("items_not_allowed", x, 34 if x == 75 else 33.5, b.items[-1].rsplit('(uuid "', 1)[1][:36], "00000000-0000-0000-0000-000000000000")
    # The exact short marker follows UUID order even with a footprint graphic.
    uid = b.uuid()
    b.footprint("G", 90, 30, 90, [], extra=f'(fp_line (start 0 0) (end 3 0) (stroke (width 0.2)) (layer "F.Cu") (uuid "{uid}"))')
    b.track(89, 28, 91, 28, 0.2, "F.Cu", "B")
    mark("shorting_items", 90, 28, *sorted((uid, last_uuid(b))))
    return b


def exclusion_graphic_pad():
    """The pad comes first in UUID order. Only the copper marker is excluded."""
    b = Board("exclusion_graphic_pad", rules={"min_clearance": 0.2, "min_hole_clearance": 0.25})
    b.outline(0, 0, 20, 20)
    pad, graphic = sorted((b.uuid(), b.uuid()))
    b.raw(f'\t(footprint "t:pad" (layer "F.Cu") (uuid "{b.uuid()}") (at 10 10)\n'
          '\t\t(pad "1" thru_hole circle (at 0 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu")'
          f' (net {b.net("A")} "A") (uuid "{pad}")))')
    b.footprint("G1", 10, 10, 0, [], extra='(fp_poly (pts (xy 0.5 -1) (xy 2 -1) (xy 2 1) (xy 0.5 1))'
                f' (stroke (width 0) (type solid)) (fill yes) (layer "F.Cu") (uuid "{graphic}"))')
    b.exclusions.append([f"clearance|10500000|10000000|{pad}|{graphic}", "Copper only"])
    return b


def exclusion_pads():
    """Item 104: an exclusion for each finding of pads and holes, at KiCad's marker. Each pad shape
    that HyperDRC can place exactly, turned and not, against a track, a pad and the board edge; plated
    and unplated holes and slots; a via with no pad on an inner layer; two pads with one number;
    crossing tracks; and the two pads of a net tie, which give no finding. tests/test_exclusions.cpp
    moves each exclusion by 1 nm."""
    b = Board("exclusion_pads", inner=2, rules={
        "min_clearance": 0.2, "min_hole_clearance": 0.25, "min_hole_to_hole": 0.25, "min_copper_edge_clearance": 0.5})
    count = iter(range(101, 1000))
    a_net, b_net = b.net("A"), b.net("B")
    names = {a_net: "A", b_net: "B"}

    def uid():
        return "e1000000-0000-4000-8000-%012d" % next(count)

    def track(x0, y0, x1, y1, net="B", layer="F.Cu"):
        b.track(x0, y0, x1, y1, 0.2, layer, net, uid())

    def part(x, y, pads, extra=""):
        out = ['\t(footprint "t:f" (layer "F.Cu") (uuid "%s") (at %g %g)%s' % (uid(), x, y, extra and " " + extra)]
        for number, kind, shape, px, angle, w, h, net, more in pads:
            out.append('\t\t(pad "%s" %s %s (at %g 0 %g) (size %g %g) (layers "%s.Cu") %s %s (uuid "%s"))' % (
                number, kind, shape, px, angle, w, h, "F" if kind == "smd" else "*", more,
                '(net %d "%s")' % (net, names[net]) if net else "", uid()))
        b.raw("\n".join(out) + "\n\t)")

    def smd(x, y, shape, w, h, net=a_net, angle=0, more=""):
        part(x, y, [("1", "smd", shape, 0, angle, w, h, net, more)])

    quarter, half, wedge = "(roundrect_rratio 0.25)", "(roundrect_rratio 0.5)", "(rect_delta 0 0.4)"
    # Each shape and a track.
    smd(8, 8, "rect", 1, 1)
    track(6, 8.7, 10, 8.7)
    smd(16, 8, "oval", 1.6, 0.8, angle=30)
    track(14, 8.85, 18, 8.85)
    smd(24, 8, "trapezoid", 1, 1.2, more=wedge)
    track(22, 8.85, 26, 8.85)
    smd(32, 8, "roundrect", 1.2, 1, angle=20, more=quarter)
    track(30, 8.85, 34, 8.85)
    # Two pads; the last two overlap.
    smd(8, 14, "rect", 1, 1)
    smd(9.1, 14, "rect", 1, 1, b_net)
    smd(16, 14, "rect", 1, 1, angle=33)
    smd(17.25, 14.1, "circle", 1, 1, b_net)
    smd(24, 14, "roundrect", 1.2, 1, more=quarter)
    smd(25.3, 14.2, "oval", 1.2, 0.8, b_net)
    smd(32, 14, "trapezoid", 1, 1.2, more=wedge)
    smd(33.25, 14, "rect", 1, 1, b_net, angle=45)
    smd(40, 14, "oval", 1, 1)
    smd(41.1, 14, "roundrect", 1, 1, b_net, more=half)
    smd(48, 14, "rect", 1, 1)
    smd(48.8, 14.3, "rect", 1, 1, b_net)
    # Holes: plated, unplated, a slot, and two holes that are too near each other.
    part(8, 22, [("1", "thru_hole", "circle", 0, 0, 0.9, 0.9, a_net, "(drill 0.8)")])
    track(6, 22.62, 10, 22.62)
    part(16, 22, [("", "np_thru_hole", "circle", 0, 0, 0.8, 0.8, 0, "(drill 0.8)")])
    track(14, 22.6, 18, 22.6)
    part(24, 22, [("", "np_thru_hole", "oval", 0, 0, 1.6, 0.8, 0, "(drill oval 1.6 0.8)")])
    smd(24, 23.05, "rect", 1, 0.9, b_net)
    part(32, 22, [("1", "thru_hole", "rect", 0, 0, 1, 1, a_net, "(drill 0.9)")])
    smd(33.15, 22, "circle", 1, 1, b_net)
    part(40, 22, [("1", "thru_hole", "circle", 0, 0, 0.9, 0.9, a_net, "(drill 0.8)")])
    b.via(40.72, 22, 0.6, 0.3, "B", uid=uid())
    part(48, 22, [("1", "thru_hole", "circle", 0, 0, 1.2, 1.2, a_net, "(drill 0.8)"),
                  ("2", "thru_hole", "circle", 0.95, 0, 1.2, 1.2, a_net, "(drill 0.8)")])
    # Two pads with one number, crossing tracks, a via with no pad on In1.Cu, a net tie.
    part(8, 30, [("1", "smd", "rect", 0, 0, 1, 1, a_net, ""), ("1", "smd", "rect", 1.1, 0, 1, 1, b_net, "")])
    smd(14, 29, "circle", 0.5, 0.5)
    smd(14, 31, "circle", 0.5, 0.5, b_net)
    track(14, 29, 18, 31, "A")
    track(14, 31, 18, 29)
    b.raw('\t(via (at 24 30) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (remove_unused_layers yes) (keep_end_layers yes) '
          '(free yes) (net %d) (uuid "%s"))' % (a_net, uid()))
    track(22, 30.3, 26, 30.3, layer="In1.Cu")
    part(32, 30, [("1", "smd", "rect", 0, 0, 1, 1, a_net, ""), ("2", "smd", "rect", 0.9, 0, 1, 1, b_net, "")],
         '(net_tie_pad_groups "1, 2")')
    # The board edge, and a slot, which KiCad tests as an edge.
    smd(0.8, 20, "rect", 1, 1)
    part(0.6, 28, [("1", "thru_hole", "circle", 0, 0, 0.8, 0.8, a_net, "(drill 0.5)")])
    smd(0.9, 36, "oval", 1.4, 0.8, angle=30)
    part(40, 30, [("", "np_thru_hole", "oval", 0, 0, 1.6, 0.8, 0, "(drill oval 1.6 0.8)")])
    track(38, 30.85, 42, 30.85)
    b.raw('\t(gr_rect (start 0 0) (end 60 45) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % uid())
    for kind, x, y, main, aux in [
        ("clearance", 7500000, 8500000, 102, 103),
        ("clearance", 15653590, 8200000, 105, 106),
        ("clearance", 23300000, 8600000, 108, 109),
        ("clearance", 31756613, 8354630, 111, 112),
        ("clearance", 8500000, 13500000, 114, 116),
        ("clearance", 16691655, 14147016, 118, 120),
        ("clearance", 24350000, 14200000, 122, 124),
        ("clearance", 32504289, 14012868, 126, 128),
        ("clearance", 40550000, 14000000, 130, 132),
        ("clearance", 8000000, 22620000, 138, 139),
        ("clearance", 32500000, 22000000, 148, 150),
        ("clearance", 24000000, 30300000, 166, 167),
        ("copper_edge_clearance", 23600000, 22600000, 144, 146),
        ("copper_edge_clearance", 39600000, 30850000, 178, 179),
        ("copper_edge_clearance", 0, 28000000, 180, 174),
        ("copper_edge_clearance", 300000, 19500000, 180, 172),
        ("copper_edge_clearance", 640192, 36150000, 180, 176),
        ("hole_clearance", 8000000, 22620000, 139, 138),
        ("hole_clearance", 16000000, 22600000, 142, 141),
        ("hole_clearance", 23600000, 22600000, 146, 144),
        ("hole_clearance", 24000000, 30300000, 167, 166),
        ("hole_to_hole", 40000000, 22000000, 152, 153),
        ("hole_to_hole", 40720000, 22000000, 152, 153),
        ("hole_to_hole", 48000000, 22000000, 155, 156),
        ("shorting_items", 48300000, 13800000, 134, 136),
        ("shorting_items", 9100000, 30000000, 158, 159),
        ("tracks_crossing", 16000000, 30000000, 164, 165),
    ]:
        b.exclusions.append(["%s|%d|%d|e1000000-0000-4000-8000-%012d|e1000000-0000-4000-8000-%012d" % (kind, x, y, main, aux), ""])
    return b


# What KiCad also finds on loose tracks. Its exit code counts these, so two boards ignore them.
LOOSE_TRACKS = {"track_dangling": "ignore", "unconnected_items": "ignore"}


def severities():
    """Item 108: one finding of each severity, for kicad-cli's --severity options
    (check_severity.py). KiCad treats a finding of a rule with (severity exclusion) as excluded."""
    dru = ("(version 1)\n"
           "(rule warn (severity warning) (condition \"A.NetName == 'W*' || B.NetName == 'W*'\") (constraint clearance (min 0.2mm)))\n"
           "(rule accept (severity exclusion) (condition \"A.NetName == 'X*' || B.NetName == 'X*'\") (constraint clearance (min 0.2mm)))\n")
    b = Board("severities", dru=dru, severities=LOOSE_TRACKS)
    b.outline(0, 0, 40, 30)
    b.track(5, 5, 15, 5, 0.2, "F.Cu", "A").track(5, 5.3, 15, 5.3, 0.2, "F.Cu", "B")
    b.track(5, 10, 15, 10, 0.2, "F.Cu", "A").track(5, 10.3, 15, 10.3, 0.2, "F.Cu", "W")
    b.track(5, 15, 15, 15, 0.2, "F.Cu", "A").track(5, 15.3, 15, 15.3, 0.2, "F.Cu", "X")
    return b


def severity_exclusion():
    """Only a finding of severity exclusion: kicad-cli's exit code counts it only when asked."""
    b = Board("severity_exclusion", dru=severities().dru, severities=LOOSE_TRACKS)
    b.outline(0, 0, 40, 30)
    b.track(5, 5, 15, 5, 0.2, "F.Cu", "A").track(5, 5.3, 15, 5.3, 0.2, "F.Cu", "X")
    return b


def creep_board(name, dru, outline=(0, 0, 40, 30), **kw):
    b = Board(name, dru="(version 1)\n" + dru, **kw)
    if outline:
        b.outline(*outline)
    return b


def smd_pad(b, ref, x, y, w, h, net, shape="rect", angle=0, extra="", layer="F"):
    body = '(size %g %g) (layers "%s.Cu" "%s.Mask")%s (net %d "%s")' % (w, h, layer, layer, extra, b.net(net), net)
    b.footprint(ref, x, y, angle, [("1", "smd", shape, (0, 0), 0, body)], back=(layer == "B"))


def zone_query(name, both, track=False):
    """A track or a second pour lies in a gap in the fill. Only the outline enters the keepout."""
    condition = "A.intersectsArea('cut')"
    if both:
        condition += " || B.intersectsArea('cut')"
    b = Board(name, inner=2, dru=f'(version 1)\n(rule q (condition "{condition}") (constraint clearance (min 0.12mm)))\n')
    b.outline(0, 0, 25, 20)

    def pour(net, priority, polygon, fills):
        saved = "".join(f' (filled_polygon (layer "In1.Cu") (pts {pts}))' for pts in fills)
        b.raw(f'\t(zone (net {b.net(net)}) (net_name "{net}") (layer "In1.Cu") (uuid "{b.uuid()}")'
              f' (hatch edge 0.5) (priority {priority}) (connect_pads (clearance 0.2)) (min_thickness 0.25)'
              f' (filled_areas_thickness no) (fill yes) (polygon (pts {polygon})){saved})')

    if track:
        # The 0.1205 mm gap passes the area rule and fails the net class rule.
        b.track(14, 7.2205, 16, 7.2205, 0.2, "In1.Cu", "D")
    else:
        inner = "(xy 14 9) (xy 16 9) (xy 16 11) (xy 14 11)"
        pour("D", 1, inner, [inner])
    # KiCad uses one box around all the islands of a layer.
    if both:
        fills = ["(xy 10 4) (xy 20 4) (xy 20 7) (xy 10 7)",
                 "(xy 10 13) (xy 20 13) (xy 20 16) (xy 10 16)"]
    else:
        fills = ["(xy 10 4) (xy 20 4) (xy 20 7) (xy 12 7) (xy 12 13) (xy 20 13) (xy 20 16) (xy 10 16)"]
    pour("", 2, "(xy 9 4) (xy 20 4) (xy 20 16) (xy 9 16)", fills)
    rule_area(b, "cut", ["In1.Cu"], [(4, 3), (10, 3), (10, 17), (4, 17)])
    return b


def zone_query_assertion():
    """Seed 104063293. Only the outline crosses the keepout."""
    b = Board("zone_query_assertion", dru="""(version 1)
(rule outside (condition "A.Type == 'Zone'") (constraint assertion "!A.intersectsArea('area*')"))
""").outline(0, 0, 20, 15)
    b.raw(filled_zone(b, "N", "F.Cu", [(2, 4, 10, 10)], outline=(2, 4, 12, 10)))
    rule_area(b, "area3", ["F.Cu", "B.Cu"], box(10, 2, 16, 12))
    return b


def zone_query_mask_assertion():
    """The assertion stores the outline answer before clearance and the implicit keepout."""
    b = zone_query("zone_query_mask_assertion", False, track=True)
    b.dru = """(version 1)
(rule q (condition "A.intersectsKeepout('cut')") (constraint clearance (min 0.12mm)))
(rule a (condition "A.Type == 'Zone'") (constraint assertion "!A.intersectsArea('cut')"))
"""
    return b


def zone_query_track():
    return zone_query("zone_query_track", False, track=True)


def zone_query_both():
    return zone_query("zone_query_both", True)


def zone_query_twopours():
    return zone_query("zone_query_twopours", False)


def query_pour(b, name, x, y, net="", keepout=True):
    # The fill avoids the item and stops on the keepout boundary.
    outline = [(9, 4), (20, 4), (20, 16), (9, 16)]
    fill = [(10, 4), (20, 4), (20, 7), (12, 7), (12, 13), (20, 13), (20, 16), (10, 16)]
    pts = lambda points: " ".join(f"(xy {x + u} {y + v})" for u, v in points)
    b.raw(f'\t(zone (net {b.net(net)}) (net_name "{net}") (layer "In1.Cu") (uuid "{b.uuid()}") (hatch edge 0.5)'
          f' (priority 2) (connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no)'
          f' (fill yes) (polygon (pts {pts(outline)})) (filled_polygon (layer "In1.Cu") (pts {pts(fill)})))')
    rule_area(b, name, ["In1.Cu"], [(x + 4, y + 3), (x + 10, y + 3), (x + 10, y + 17), (x + 4, y + 17)],
              keepout=keepout)


def zone_query_tracks():
    """Either track can query the same area first, but neither needs a larger gap."""
    b = Board("zone_query_tracks", inner=2).outline(0, 0, 25, 20)
    b.track(14, 10, 16, 10, 0.2, "In1.Cu", "probe")
    b.track(14, 7.31, 16, 7.31, 0.2, "In1.Cu", "D")
    query_pour(b, "cut", 0, 0, keepout=False)
    b.dru = """(version 1)
(rule outline (condition "B.NetName == 'probe' && A.intersectsArea('cut')") (constraint clearance (min 0.12mm)))
(rule fill (condition "B.NetName == 'D' && A.intersectsKeepout('cut')") (constraint clearance (min 0.12mm)))
"""
    return b


def zone_query_paths():
    """The first query from a thermal pad or a creepage path decides the second."""
    b = Board("zone_query_paths", inner=2, rules={"min_resolved_spokes": 2}).outline(0, 0, 96, 20)
    rules = ["(version 1)"]
    for i, (first, op, second) in enumerate((("Area", "&&", "Keepout"), ("Keepout", "||", "Area"))):
        x = 24 * i
        # One spoke. A minimum of one suppresses the first error only.
        net = f"spoke{i}"
        smd_pad(b, f"T{i}", x + 8, 10, 2, 2, net)
        b.raw(filled_zone(b, net, "F.Cu", [(x + 8.7, 9.8, x + 11, 10.2)], (x + 4, 6, x + 12, 14))
              .replace("connect_pads yes", "connect_pads"))
        rule_area(b, net, ["F.Cu"], [(x + 5, 7), (x + 6, 7), (x + 6, 13), (x + 5, 13)], keepout=False)
        # Two nets. Only the first path gets a minimum of 4 mm.
        other = f"path{i}"
        # KiCad compares the nets in file order. Make the second
        # pour the first operand and the first pour the second.
        if i:
            b.net(f"pour{i}")
        body = f'(size 0.6 0.6) (drill 0.3) (layers "*.Cu" "*.Mask") (net {b.net(other)} "{other}")'
        b.footprint(f"P{i}", x + 63, 10, 0, [("1", "thru_hole", "circle", (0, 0), 0, body)])
        query_pour(b, other, x + 48, 0, f"pour{i}", keepout=False)
        for name, constraint in ((net, "min_resolved_spokes 1"), (other, "creepage (min 4mm)")):
            cond = f"A.intersects{first}('{name}') {op} A.intersects{second}('{name}')"
            rules.append(f'(rule {name} (condition "{cond}") (constraint {constraint}))')
    b.dru = "\n".join(rules) + "\n"
    return b


def zone_query_mixed():
    """Both functions reuse the first answer for the same area, pour and layer."""
    b = Board("zone_query_mixed", inner=2).outline(0, 0, 120, 20)
    rules = ["(version 1)"]
    conditions = {
        "both": "{area} && {fill}",
        "either": "{fill} || {area}",
        "different": "{area} && !{fill}",
        "reverse_both": "{fill} && {area}",
        "reverse_either": "{area} || {fill}",
    }
    for i, (name, expression) in enumerate(conditions.items()):
        x = 24 * i
        b.track(x + 14, 7.2205, x + 16, 7.2205, 0.2, "In1.Cu", name)
        # No implicit keepout rule can query the fill before the clearance rule.
        query_pour(b, name, x, 0, keepout=False)
        condition = expression.format(area=f"A.intersectsArea('{name}')", fill=f"A.intersectsKeepout('{name}')")
        rules.append(f'(rule {name} (condition "{condition}") (constraint clearance (min 0.12mm)))')
    b.dru = "\n".join(rules) + "\n"
    return b


def zone_query_providers():
    """A pad and a pour on the same net for each thermal rule, then two nets and an edge."""
    b = Board("zone_query_providers", inner=2).outline(0, 0, 116.02, 20)
    rules = ["(version 1)"]
    for i, constraint in enumerate(("zone_connection thermal_reliefs", "min_resolved_spokes 2",
                                    "thermal_relief_gap (min 0.2mm)", "creepage (min 4mm)", "edge_clearance (min 0.5mm)")):
        name = constraint.split()[0]
        x = i * 24
        rules.append(f"""(rule {name} (condition "A.intersectsArea('{name}')") (constraint {constraint}))""")
        if name != "edge_clearance":
            body = f'(size 0.6 0.6) (drill 0.3) (layers "*.Cu" "*.Mask") (net {b.net(name)} "{name}")'
            b.footprint(f"P{i + 1}", x + 15, 10, 0, [("1", "thru_hole", "circle", (0, 0), 0, body)])
        query_pour(b, name, x, 0, "other" if name == "creepage" else name)
    b.dru = "\n".join(rules) + "\n"
    return b


def zone_query_holes():
    """Each column tests one clearance rule on a track, a via and a plated pad."""
    b = Board("zone_query_holes", inner=2).outline(0, 0, 70, 60)
    rules = ["(version 1)"]
    for col, constraint in enumerate(("hole_clearance", "physical_clearance", "physical_hole_clearance")):
        x = 22 * col
        for row, kind in enumerate(("track", "via", "pad")):
            y = 20 * row
            name = f"{kind}_{constraint}"
            rules.append(f"""(rule {name} (condition "A.intersectsArea('{name}')") (constraint {constraint} (min 0.12mm)))""")
            if kind == "track":
                b.track(x + 14, y + 10, x + 16, y + 10, 0.2, "In1.Cu", name)
            elif kind == "via":
                b.via(x + 15, y + 10, 0.6, 0.3, name)
            else:
                body = f'(size 0.6 0.6) (drill 0.3) (layers "*.Cu" "*.Mask") (net {b.net(name)} "{name}")'
                b.footprint(f"P{col + 1}", x + 15, y + 10, 0, [("1", "thru_hole", "circle", (0, 0), 0, body)])

            query_pour(b, name, x, y)
    b.dru = "\n".join(rules) + "\n"
    return b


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
    # Keep the full angle. KiCad rounds the rotated X offset from 7795.5 to 7796 nm.
    b.dru = '(version 1)\n(rule deny (layer outer) (constraint disallow graphic))\n'
    for x, offset in ((4, 7796), (12, 7795)):
        uid = b.uuid()
        b.raw(f'\t(footprint "L{x}" (layer "F.Cu") (uuid "{b.uuid()}") (at {x} 14 0.22332519007586984) '
              f'(fp_line (start 0 2) (end 2 2) (layer "F.Cu") (width 0.2) (uuid "{uid}")))')
        marker = f"items_not_allowed|{x * 1000000 + offset}|15999985|{uid}|00000000-0000-0000-0000-000000000000"
        b.exclusions.append([marker, "Rotated line start"])
    # Two adjacent sine values can put the line start 1 nm apart.
    line = b.uuid()
    b.raw(f'\t(footprint "L8" (layer "F.Cu") (uuid "{b.uuid()}") (at 8 14 0.29735210652728283) '
          f'(fp_line (start 0 2) (end 2 2) (layer "F.Cu") (width 0.2) (uuid "{line}")))')
    nil = "00000000-0000-0000-0000-000000000000"
    b.exclusions.append([f"items_not_allowed|8010380|15999973|{line}|{nil}", "Line start at half a nanometre"])
    # The arc ends have a tie. The centre has none.
    arc, track = b.uuid(), b.uuid()
    b.raw(f'\t(footprint "A1" (layer "F.Cu") (uuid "{b.uuid()}") (at 14 6 30) '
          f'(fp_arc (start 0 2.000001) (mid -2.000001 0) (end 0 -2.000001) (layer "F.Cu") (width 0.2) (uuid "{arc}")))')
    b.raw(f'\t(segment (start 12.029791 7.137500) (end 11.566467 7.405000) (width 0.2) '
          f'(layer "F.Cu") (net {b.net("D")}) (uuid "{track}"))')
    b.exclusions.append([f"items_not_allowed|14000000|6000000|{arc}|{nil}", "Arc centre"])
    b.exclusions.append(["clearance|12267948|7000000|" + "|".join(sorted((arc, track))), "Arc with a turned end"])
    return b


def long_net_classes():
    """A literal and a wildcard can assign a class beyond the regular expression limit."""
    b = Board("long_net_classes", severities={"via_dangling": "ignore"},
              classes=[{"name": "Exact", "priority": 1, "clearance": 0.4},
                       {"name": "Family", "priority": 2, "clearance": 0.28}])
    b.project_patterns = [{"netclass": "Family", "pattern": "X*"},
                          {"netclass": "Exact", "pattern": "X" * 257}]
    b.outline(-3, -3, 15, 4)
    # Only the first name has both classes. The second pair needs Family
    # to fail. The last pair passes if the literal uses all 257 characters.
    for i, (net, gap) in enumerate((("X" * 257, 0.3), ("X" + "é" * 256, 0.25), ("X" * 256, 0.3))):
        b.via(5 * i, 0, 0.6, 0.3, net)
        b.via(5 * i + 0.6 + gap, 0, 0.6, 0.3, f"Ref{i}")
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
    # KiCad displays the slash and encloses the entire indexed name in brackets.
    b.track(5, 5, 15, 5, 0.2, "F.Cu", "DATA[0]{slash}EN").track(5, 10, 15, 10, 0.2, "F.Cu", "DATA[0]{slash}CLK")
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


def creep_disabled():
    """Seeds 32 and 112. A board graphic and a pad on In6.Cu extend the box of net zero."""
    b = creep_board("creep_disabled", "(rule gap (constraint creepage (min 1mm)))\n",
                    rules={"min_groove_width": 0.5})
    b.raw(f'\t(gr_circle (center 5 5) (end 6 5) (stroke (width 0.2) (type default)) '
          f'(fill yes) (layer "In6.Cu") (uuid "{b.uuid()}"))')
    b.footprint("P1", 35, 25, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "In6.Cu")')])
    b.footprint("H1", 20, 15, 0, [("", "np_thru_hole", "circle", (0, 0), 0,
                                  '(size 0.5 0.5) (drill 0.5) (layers "*.Cu" "*.Mask")')])
    b.track(20.8, 14, 20.8, 16, 0.2, "B.Cu", "HV")
    return b


def creep_wall_visibility():
    """Opposite faces, with two staggered slots blocking straight paths to the wall.
    The physical model probes the same corner from several candidate crossings."""
    b = creep_board("creep_wall_visibility", HV_RULE.replace("6mm", "15mm"), outline=(0, 0, 10, 8))
    smd_pad(b, "P1", 2, 3, 1, 1, "HV", shape="circle")
    smd_pad(b, "P2", 8, 4, 1, 1, "LV", shape="circle", layer="B")
    edge_rect(b, 4, 1.5, 5, 6.5)
    edge_rect(b, 6, 3, 7, 7)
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


def creep_nested_panel():
    """The two pads are on a separate board inside a cutout."""
    b = creep_board("creep_nested_panel", HV_RULE, outline=(0, 0, 100, 100))
    edge_rect(b, 10, 10, 90, 90)
    edge_rect(b, 20, 20, 80, 80)
    smd_pad(b, "P1", 45, 50, 1, 1, "HV")
    smd_pad(b, "P2", 50, 50, 1, 1, "LV")
    return b


def creep_floating_npth():
    """Each pad is 0.25 mm from the copper around the unplated hole on its face."""
    b = creep_board("creep_floating_npth", HV_RULE)
    smd_pad(b, "P1", 17.75, 15, 1, 1, "HV")
    smd_pad(b, "P2", 22.25, 15, 1, 1, "LV", layer="B")
    b.footprint("H1", 20, 15, 0, [("", "np_thru_hole", "circle", (0, 0), 0,
                                  '(size 3 3) (drill 1) (layers "*.Cu" "*.Mask")')])
    return b


def creep_bezier():
    """A straight edge gives two corners. A Bezier contributes only to the board polygon."""
    b = creep_board("creep_bezier", HV_RULE, outline=(0, 0, 60, 20))
    for i, x in enumerate((10, 30, 50), 1):
        for dx in (0 if i == 1 else -1, 1):
            if dx:
                edge = f'gr_curve (pts (xy {x} 9) (xy {x + dx} 9) (xy {x + dx} 11) (xy {x} 11))'
            else:
                edge = f'gr_line (start {x} 9) (end {x} 11)'
            b.raw(f'\t({edge} (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
        # The last two cutouts have no corners. Only the last direct step
        # has its midpoint outside the cutout.
        smd_pad(b, f"P{i}A", x - (4 if i == 3 else 2), 10, 1, 1, f"HV{i}", "circle")
        smd_pad(b, f"P{i}B", x + 2, 10, 1, 1, f"LV{i}", "circle")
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
    # 103964370. The full ring is within reach of a round cutout.
    # KiCad finds no connection from the ring to this wall.
    b.raw('\t(gr_circle (center 52.6 30) (end 52.75 30) (stroke (width 0.05) (type default)) (fill no)'
          ' (layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    # 104084320. A partial arc whose full circle reaches a round cutout (BE_SHAPE_CIRCLE).
    b.raw('\t(gr_circle (center 44.0 10) (end 44.2 10) (stroke (width 0.05) (type default)) (fill no)'
          ' (layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    # A round pad overlapping a turned round-rect pad of another net (parity_fuzz seed
    # 103888923). A 1 x 0.5 mm round rect of ratio 0.5 has an inner rectangle of no height, and
    # KiCad adds none of its edges, so it reports the overlap, 0.1834 mm. Of ratio 0.4 the inner
    # rectangle is 0.1 mm high and its near edge 0.05 mm from the round pad, which KiCad reports.
    for ref, x, y, ratio, off, na, nb in (("P8", 10, 36, 0.5, 0.816575, "A10", "B10"), ("P10", 40, 36, 0.4, 0.85, "A11", "B11")):
        round_pad = '(size 1.5 1.5) (layers "F.Cu" "F.Mask") (net %d "%s")' % (b.net(na), na)
        rr = '(size 1 0.5) (layers "F.Cu" "F.Mask") (roundrect_rratio %g) (net %d "%s")' % (ratio, b.net(nb), nb)
        b.footprint(ref, x, y, 106.1, [("1", "smd", "circle", (0, 0), 0, round_pad), ("2", "smd", "roundrect", (0, off), 0, rr)])
    return b


def graphic(b, kind, body, side="F"):
    """A courtyard graphic (footprint coordinates), for Board.footprint's extra."""
    fill = "" if kind in ("line", "arc") else " (fill no)"
    return '(fp_%s %s (stroke (width 0.05) (type default))%s (layer "%s.CrtYd") (uuid "%s"))' % (kind, body, fill, side, b.uuid())


def lines(b, pts, side="F", closed=True):
    """Courtyard lines from point to point."""
    ends = zip(pts, pts[1:] + (pts[:1] if closed else []))
    return " ".join(graphic(b, "line", "(start %g %g) (end %g %g)" % (p + q), side) for p, q in ends)


def courtyard_markers():
    """KiCad selects the first triangle collision after it shrinks both courtyards."""
    b = Board("courtyard_markers").outline(0, 0, 110, 55)
    for i, x in enumerate((5, 15, 25, 35, 45)):
        side = "B" if i == 1 else "F"
        a, z = sorted([b.uuid(), b.uuid()])
        # Reverse file order. The lower UUID comes first in the marker.
        b.footprint("J%d" % i, x + 3, 8.5, -90, [], uid=z,
                    extra=lines(b, [(-2, -2), (2, -2), (2, 2), (-2, 2)], side))
        b.footprint("P%d" % i, x, 5, 0, [], uid=a, extra=courtyard(b, -2, -2, 2, 2, side))
        if i == 4:
            a, z = z, a
        b.exclusions.append(["courtyards_overlap|%d|%d|%s|%s" %
                             (x * 1000000 + 1995000 + (i == 2), 6505000 - (i == 3), a, z), "Corner"])
    # Rectangle and mounting hole from the public CM5 demo.
    a, z = sorted([b.uuid(), b.uuid()])
    b.footprint("J5", 88.9, 36.15, -90, [], uid=a, extra=lines(
        b, [(-11.2, 12.903), (-11.2, -11.326), (11.2, -11.326), (11.2, 12.903)]))
    b.footprint("H5", 78.15, 23.35, 0, [], uid=z, extra=graphic(b, "circle", "(center 0 0) (end 2.95 0)"))
    b.exclusions.append(["courtyards_overlap|80604886|24955000|%s|%s" % (a, z), "Mounting hole"])
    # Fracture changes the first vertex. The first crossing moves from left to right.
    for i, dx in enumerate((0, 20)):
        a, z = sorted([b.uuid(), b.uuid()])
        b.footprint("A%d" % i, 13.52 + dx, 16.47, -90, [], uid=a, extra=courtyard(b, -2.12, -4.58, 2.12, 4.58))
        b.footprint("B%d" % i, 13.97 + dx, 16.04, 180, [], uid=z, extra=courtyard(b, -4.07, -4.59, 4.07, 4.59))
        marker = (18035000 if i == 0 else 9905000) + dx * 1000000
        b.exclusions.append(["courtyards_overlap|%d|14355000|%s|%s" % (marker, a, z), "Crossing"])
    return b


def courtyards():
    """Item 13: courtyards. Each cell of the board, 10 mm wide, holds one case. KiCad shrinks a
    courtyard by 5 um and then asks if two touch, so courtyards that share an edge are 10 um
    apart, and those that overlap by 10 um touch.
    Row 1, pairs: overlapping; sharing an edge (not); overlapping by 10 um (touching) and by 9.999 um
    (not); one on each side of the board (not); both sides of both (two findings); one inside the
    other; one inside the hole of a ring (not); a turned one against a circle.
    Row 2, bad ones: open; lines that cross (a bow tie); a line on another; none; none, but
    allowed; one that the 5 um leave nothing of (KiCad: missing); a gap of 15 um between two lines
    (joined) and of 25 um (open); an open back courtyard beside a good front one, in an area that
    bars footprints (KiCad: a malformed footprint is in no area). A bow tie and a star against
    courtyards and holes (KiCad does not shrink an outline that crosses itself).
    Row 3, holes: a plated and an unplated hole inside; a slot that only touches the shrunk
    courtyard (not) and one 1 nm inside it; a heat sink pad's hole and an SMD pad (not); a hole in a courtyard on the
    back; a hole in both of a footprint's courtyards (one finding); a via (not).
    Row 4, rules: too near for a rule, with that rule's severity; at the rule's clearance (not); a
    rule below 0 and one of severity ignore, which turn off the overlap and the holes; a rule on
    the back layer, for a pair in front (not) and one behind; a slot of lines and arcs.
    Row 5: bow ties that KiCad takes for good outlines; courtyards too thin for the triangles that
    KiCad's overlap test uses; a layer field with two spaces; lines with gaps between them."""
    b = Board("courtyards", severities={"missing_courtyard": "warning"}, dru="""(version 1)
(rule near (severity warning) (condition "A.Reference == 'N1' && B.Reference == 'N2'") (constraint courtyard_clearance (min 0.5mm)))
(rule at_limit (condition "A.Reference == 'N3'") (constraint courtyard_clearance (min 0.51mm)))
(rule below_zero (condition "A.Reference == 'N5'") (constraint courtyard_clearance (min -1mm)))
(rule ignored (severity ignore) (condition "A.Reference == 'N7'") (constraint courtyard_clearance (min 1mm)))
(rule back (layer B.Cu) (condition "A.Reference == 'N9' || A.Reference == 'N11'") (constraint courtyard_clearance (min 0.5mm)))
""")
    b.outline(-5, -5, 105, 45)
    smd = [("1", "smd", "rect", (0, 0), 0, SMD)]

    def fp(ref, x, y, extra, pads=smd, angle=0, back=False):
        b.footprint(ref, x, y, angle, pads, back=back, extra=extra)

    def rect(ref, x, y, w=2, h=2, **more):
        fp(ref, x, y, courtyard(b, -w, -h, w, h, "B" if more.get("back") else "F"), **more)

    def both(ref, x, y, **more):
        fp(ref, x, y, courtyard(b, -2, -2, 2, 2) + " " + courtyard(b, -2, -2, 2, 2, "B"), **more)

    def hole(kind="thru_hole", size="1", more=""):
        layers = '"F&B.Cu" "*.Mask"' if kind == "np_thru_hole" else '"*.Cu" "*.Mask"'
        shape = "oval" if " " in size else "circle"
        pad = "2 2" if shape == "circle" else "1.5 3"
        if kind == "np_thru_hole":
            pad = size if shape == "oval" else size + " " + size
        drill = "oval " + size if shape == "oval" else size
        return [("" if kind == "np_thru_hole" else "1", kind, shape, (0, 0), 0, "(size %s) (drill %s) (layers %s)%s" % (pad, drill, layers, more))]

    # Row 1: pairs.
    rect("A1", 0, 0), rect("A2", 3, 1)
    rect("A3", 10, 0), rect("A4", 14, 0)
    rect("A5", 20, 0), rect("A6", 23.99, 0)
    rect("A7", 30, 0), fp("A8", 33.99, 0, graphic(b, "rect", "(start -1.999999 -2) (end 2 2)"))
    rect("A9", 40, 0), rect("A10", 43, 1, back=True)
    both("A11", 50, 0), both("A12", 53, 1)
    rect("A13", 60, 0, 3, 3), rect("A14", 61, 0, 1, 1)
    fp("A15", 70, 0, courtyard(b, -3, -3, 3, 3) + " " + courtyard(b, -2, -2, 2, 2))
    rect("A16", 70, 0, 1.5, 1.5)
    fp("A17", 80, 0, courtyard(b, -2, -1, 2, 1), angle=30)
    fp("A18", 83, 2, graphic(b, "circle", "(center 0 0) (end 1.5 0)"))
    # Row 2: bad courtyards.
    box = [(-2, -2), (2, -2), (2, 2), (-2, 2)]
    fp("B1", 0, 10, lines(b, box, closed=False)), rect("B2", 3, 11)
    fp("B3", 10, 10, lines(b, [(-2, -2), (2, 2), (2, -2), (-2, 2)]))
    fp("B4", 20, 10, lines(b, box) + " " + lines(b, [(-1, -2), (1, -2)], closed=False))
    fp("B5", 30, 10, "")
    fp("B6", 40, 10, "(attr smd allow_missing_courtyard)")
    fp("B7", 50, 10, courtyard(b, -2, -0.004, 2, 0.004))
    fp("B8", 60, 10, lines(b, [(-2, -2), (2, -2), (2, 2), (-2, 2), (-2, -1.985)], closed=False)), rect("B9", 63, 11)
    fp("B10", 70, 10, lines(b, [(-2, -2), (2, -2), (2, 2), (-2, 2), (-2, -1.975)], closed=False))
    rule_area(b, "no_fp", ["F.Cu"], [(76, 6), (84, 6), (84, 14), (76, 14)], tracks=False, vias=False, pads=False, pours=False)
    fp("B11", 80, 10, courtyard(b, -2, -2, 2, 2) + " " + lines(b, box, "B", closed=False))
    # A bow tie's halves go round in opposite directions, and it is not shrunk: 7 um of overlap
    # is enough (B14). The middle of a star counts against a courtyard (B18), not a hole (B19).
    tie = lines(b, [(-3, -3), (3, 3), (3, -3), (-3, 3)])
    fp("B12", 92, 10, tie), rect("B13", 90, 10, 0.4, 0.4), rect("B14", 95.993, 10, 1, 1)
    fp("B15", 94, 10, "(attr allow_missing_courtyard)", hole())
    star = lines(b, [(0, -4), (2.351, 3.236), (-3.804, -1.236), (3.804, -1.236), (-2.351, 3.236)])
    fp("B17", 90, 20, star), rect("B18", 89.4, 20, 0.3, 0.3), fp("B19", 90.4, 20, "(attr allow_missing_courtyard)", hole(size="0.4"))
    fp("B20", 90, 17.5, "(attr allow_missing_courtyard)", hole(size="0.4"))
    # Row 3: holes.
    rect("C1", 0, 20), both("C2", 5, 20), fp("C3", 1, 20, "(attr allow_missing_courtyard)", hole())
    rect("C4", 10, 20), fp("C5", 11, 20, "(attr allow_missing_courtyard)", hole("np_thru_hole"))
    # The hole ends 0.5 mm from its axis: at the edge of the shrunk courtyard, or 1 nm inside it.
    for i, (x, edge) in enumerate(((20, "2"), (30, "2.000001"))):
        fp("C%d" % (6 + 2 * i), x, 20, graphic(b, "rect", "(start -2 -2) (end %s 2)" % edge))
        fp("C%d" % (7 + 2 * i), x + 2.495, 20, "(attr allow_missing_courtyard)", hole(size="1 2"))
    rect("C10", 40, 20), fp("C11", 41, 20, "(attr allow_missing_courtyard)", hole(more=" (property pad_prop_heatsink)"))
    rect("C12", 50, 20, back=True), fp("C13", 51, 20, "(attr allow_missing_courtyard)", hole())
    both("C14", 60, 20), fp("C15", 61, 20, "(attr allow_missing_courtyard)", hole())
    rect("C16", 70, 20), b.via(71, 21.5, 0.6, 0.3, "V")
    # Row 4: rules.
    rect("N1", 0, 30), rect("N2", 4.4, 30)
    rect("N3", 10, 30), rect("N4", 14.5, 30)
    rect("N5", 20, 30), fp("N6", 22, 30, courtyard(b, -2, -2, 2, 2), hole())
    rect("N7", 30, 30), fp("N8", 32, 30, courtyard(b, -2, -2, 2, 2), hole())
    rect("N9", 40, 30), rect("N10", 44.2, 30)
    rect("N11", 50, 30, back=True), rect("N12", 54.2, 30, back=True)
    # A slot of two lines and two arcs, the lines drawn against the way round.
    slot = (graphic(b, "line", "(start 2 -1) (end -2 -1)") + " " + graphic(b, "arc", "(start 2 -1) (mid 3 0) (end 2 1)") + " " +
            graphic(b, "arc", "(start -2 1) (mid -3 0) (end -2 -1)") + " " + graphic(b, "line", "(start -2 1) (end 2 1)"))
    fp("N13", 60, 30, slot, angle=45), rect("N14", 63.2, 28, 0.9, 0.9)
    # Row 5: KiCad does not find where the lines of these cross (it stops its search too early). As
    # their halves are equal the outline has no area, and KiCad then grows it by 5 um and drops the
    # half that goes round the wrong way: by the order of the lines, one or the other.
    tie = [(1.5, 1), (-1.5, -1), (-1.5, 1), (1.5, -1)]
    for x, pts in ((10, tie), (25, tie[::-1])):
        fp("T%d" % x, x, 40, lines(b, pts), angle=45)
        rect("R%d" % x, x + 1.1, 38.9, 0.3, 0.3), rect("L%d" % x, x - 1.1, 41.1, 0.3, 0.3)
    # Courtyards that the shrink leaves 20 to 60 nm of, each in another courtyard.
    for i, end in enumerate(("2 0.01002", "2 0.01004", "0.01004 2", "0.01006 2")):
        fp("U%d" % (i + 1), 35 + 7 * i, 40, graphic(b, "rect", "(start 0 0) (end %s)" % end)), rect("S%d" % (i + 1), 36 + 7 * i, 40.5)
    # Two spaces in the layer field; and three lines apart, with two gaps.
    fp("D1", 65, 40, courtyard(b, -2, -2, 2, 2).replace("(layer ", "(layer  ")), rect("D2", 67, 41)
    fp("G1", 75, 40, " ".join(graphic(b, "line", "(start %d 0) (end %d 1)" % (x, x + 1)) for x in (0, 3, 6)))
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


def edge_rect(b, x0, y0, x1, y1, radius=0):
    """A rectangular cutout (or outline), its corners rounded with `radius`."""
    corners = " (radius %g)" % radius if radius else ""
    b.raw('\t(gr_rect (start %g %g) (end %g %g)%s (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % (
        x0, y0, x1, y1, corners, b.uuid()))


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


def via_counts():
    """Count selected items per net, including disconnected vias and nets with no vias."""
    b = Board("via_counts", inner=4, dru="""(version 1)
(rule range (constraint via_count (min 1) (opt 1) (max 2)))
(rule quiet (condition "A.NetName == 'SKIP'") (severity ignore) (constraint via_count (max 0)))
(rule one (condition "A.NetName == 'LOW'") (severity warning) (constraint via_count (min 2)))
(rule inner (layer inner) (condition "A.NetName == 'LAYER'") (constraint via_count (max 0)))
(rule pad (layer "F.Cu") (condition "A.NetName == 'PAD'") (constraint via_count (min 2)))
(rule mixed (condition "A.NetName == 'MIX'") (constraint length (max 40mm)) (constraint via_count (max 1)))
(rule other (condition "A.NetName == 'MIX'") (constraint via_count (max 0)))
""")
    b.outline(0, 0, 46, 30)
    b.via(4, 5, 0.6, 0.3, "OVER")
    b.via(8, 5, 0.6, 0.3, "OVER", ("F.Cu", "In2.Cu"), extra=" blind")
    b.via(12, 5, 0.6, 0.3, "OVER", ("In1.Cu", "In3.Cu"), extra=" buried")
    b.via(16, 5, 0.3, 0.1, "OVER", ("F.Cu", "In1.Cu"), extra=" micro")
    b.track(4, 5, 8, 5, 0.2, "F.Cu", "OVER")
    b.via(20, 5, 0.6, 0.3, "AT").via(24, 5, 0.6, 0.3, "AT")
    b.via(28, 5, 0.6, 0.3, "LOW").via(32, 5, 0.6, 0.3, "SKIP")
    b.via(36, 5, 0.6, 0.3, "LAYER", ("In1.Cu", "In3.Cu"), extra=" buried")
    b.via(40, 5, 0.6, 0.3, "LAYER")
    b.via(5, 22, 0.6, 0.3, "MIX").via(10, 22, 0.6, 0.3, "MIX")
    b.track(4, 14, 10, 14, 0.2, "B.Cu", "LINE")
    b.arc((16, 14), (18, 16), (20, 14), 0.2, "F.Cu", "ARC")
    net = b.net("PAD")
    b.footprint("U1", 32, 16, 0, [("1", "smd", "rect", (0, 0), 0,
                                  '(size 1 1) (layers "B.Cu") (net %d "PAD")' % net)], back=True)
    return b


def via_count_limits():
    """KiCad accepts division by zero in a count. Keep another rule as a control."""
    b = Board("via_count_limits", dru="""(version 1)
(rule low (condition "A.NetName == 'LOW'") (constraint via_count (max -2 / 0)))
(rule high (condition "A.NetName == 'HIGH'") (constraint via_count (min 2147483648) (opt 2 / 0)))
(rule repeated (condition "A.NetName == 'NAN'") (constraint via_count (max 0 / 0 / 0 > 0 || 0 / 0 / 0 < 0)))
(rule overflow (condition "A.NetName == 'NEG'") (constraint via_count (opt 2 / 0 / 0) (max -99999999999)))
(rule width (constraint track_width (min 0.3mm)))
(rule route (condition "A.NetName == 'LINE'") (constraint length (max 3mm)))
(rule nanlen (condition "A.NetName == 'LOW'") (constraint length (max 0mm / 0 / 0)))
(rule inflen (condition "A.NetName == 'HIGH'") (constraint length (max 2mm / 0)))
(rule hugelen (condition "A.NetName == 'NAN'") (constraint length (min 3000mm)))
(rule infty (condition "A.NetName == 'NEG'") (constraint skew (max 1mm / 0)))
""")
    b.outline(0, 0, 28, 10)
    b.via(4, 5, 0.6, 0.3, "LOW").via(8, 5, 0.6, 0.3, "HIGH")
    b.via(12, 5, 0.6, 0.3, "NAN").via(16, 5, 0.6, 0.3, "NEG")
    b.track(20, 5, 24, 5, 0.2, "F.Cu", "LINE")
    return b


def via_counts_no_height():
    """A via contributes zero when the project disables via height."""
    b = Board("via_counts_no_height", rules={"use_height_for_length_calcs": False},
              dru="(version 1)\n(rule one (constraint via_count (min 1) (max 1)))\n")
    b.outline(0, 0, 15, 10)
    b.via(5, 5, 0.6, 0.3, "A").via(10, 5, 0.6, 0.3, "A")
    return b


def tuning(severity="warning", fast=False):
    """KiCad uses the profile severity for geometry, even for a width below the minimum."""
    name = "tuning_fast" if fast else "tuning" if severity == "warning" else "tuning_" + severity
    classes = [dict(name=n, priority=i, tuning_profile=n, clearance=0.3, diff_pair_gap=0.35 if fast else 0.27)
               for i, n in enumerate(["Pair", "Single", "Ghost", "Unused"])]
    sevs = dict(track_dangling="ignore", unconnected_items="ignore", tuning_profile_track_geometries=severity)
    if severity == "error":
        sevs["missing_tuning_profile"] = "error"
    mixed = severity == "warning" and not fast
    if mixed:
        classes.append(dict(name="Wide", priority=4, tuning_profile="Wide", clearance=0.3, diff_pair_gap=0.27))
    b = Board(name, classes=classes, severities=sevs)
    b.project_patterns = [dict(pattern=pat, netclass=nc) for pat, nc in
                          [("USB*", "Pair"), ("SIG", "Single"), ("MISSING", "Ghost")]]
    for n, kind in [("Single", 0), ("Pair", 1)]:
        layer = dict(signal_layer="F.Cu", top_reference_layer="F.Cu", bottom_reference_layer="B.Cu",
                     width=200000, diff_pair_gap=150000, delay=6000000)
        b.profiles.append(dict(profile_name=n, type=kind, target_impedance=90 if kind else 50,
                               enable_time_domain_tuning=True, via_prop_delay=7500000, via_overrides=[], layer_entries=[layer]))
    if mixed:
        b.dru = """(version 1)
(rule inactive (condition "A.inDiffPair('USB1')") (constraint diff_pair_gap (min 1mm / 0) (max 3000mm)))
(rule tails (condition "A.inDiffPair('USB0')") (constraint diff_pair_uncoupled (max 0mm / 0)))
(rule bounds (condition "A.inDiffPair('USB2')") (constraint diff_pair_uncoupled (max 3000mm)))
"""
        # The last class in name order sets the clearance for both pairs.
        # Only the first pair fails the initial gap test on its positive track.
        b.profiles.append(dict(b.profiles[-1], profile_name="Wide", layer_entries=[dict(layer, diff_pair_gap=220000)]))
        for y, net, nc in [(26, "MIX0P", "Wide"), (26.35, "MIX0N", "Pair"),
                           (28, "MIX1P", "Pair"), (28.35, "MIX1N", "Wide")]:
            b.project_patterns.append(dict(pattern=net, netclass=nc))
            b.track(4, y, 12, y, 0.2, "F.Cu", net)
    b.outline(0, 0, 30, 30)
    for j, gap in enumerate([0.12, 0.15, 0.2]):
        y = 4 + 3 * j
        b.track(4, y, 12, y, 0.2, "F.Cu", "USB%dP" % j)
        b.track(4, y + 0.2 + gap, 12, y + 0.2 + gap, 0.2, "F.Cu", "USB%dN" % j)
    for j, net in enumerate(["SIG", "SIG", "MISSING", "PLAIN", "USBX", "SIG"]):
        y = 14 + 2 * j
        b.track(4, y, 12, y, 0.1 if not j else 0.3, "B.Cu" if j == 5 else "F.Cu", net)
    return b


def tuning_error():
    return tuning("error")


def tuning_ignore():
    return tuning("ignore")


def tuning_fast():
    return tuning("warning", True)


def tuning_inherit():
    """Named and composite netclasses inherit Default diff_pair_gap and clearance."""
    classes = [
        dict(name="HV", priority=1, clearance=0.5, tuning_profile="DP100"),
        dict(name="NoClr", priority=2, diff_pair_gap=0.12),
        dict(name="C1", priority=3, clearance=0.5),
        dict(name="C2", priority=4, diff_pair_gap=0.12),
        dict(name="P1", priority=5, clearance=0.5, diff_pair_gap=0.3),
        dict(name="P2", priority=6, diff_pair_gap=0.12),
    ]
    sevs = dict(track_dangling="ignore", via_dangling="ignore", unconnected_items="ignore",
                tuning_profile_track_geometries="error")
    b = Board("tuning_inherit", rules={"min_clearance": 0.05, "min_track_width": 0.1},
              classes=classes, severities=sevs)
    b.project_patterns = [
        dict(pattern="HV*", netclass="HV"),
        dict(pattern="NC*", netclass="NoClr"),
        dict(pattern="CMP*", netclass="C1"),
        dict(pattern="CMP*", netclass="C2"),
        dict(pattern="PR*", netclass="P1"),
        dict(pattern="PR*", netclass="P2"),
    ]
    layer = dict(signal_layer="F.Cu", top_reference_layer="F.Cu", bottom_reference_layer="B.Cu",
                 width=200000, diff_pair_gap=150000, delay=0)
    b.profiles.append(dict(profile_name="DP100", type=1, target_impedance=100,
                           enable_time_domain_tuning=False, via_prop_delay=0,
                           via_overrides=[], layer_entries=[layer]))
    b.outline(0, 0, 30, 35)
    # HV inherits Default diff_pair_gap (0.25 < 0.5) so DP100 clearance (0.15) fires: 0 clearance, 1 gap.
    b.track(4, 4, 12, 4, 0.2, "F.Cu", "HV+").track(4, 4.36, 12, 4.36, 0.2, "F.Cu", "HV-")
    # NoClr inherits Default clearance (0.2): 0.12 < 0.2 gives 0 findings at 0.15, 1 clearance at 0.10.
    b.track(4, 8, 12, 8, 0.2, "F.Cu", "NC0+").track(4, 8.35, 12, 8.35, 0.2, "F.Cu", "NC0-")
    b.track(4, 12, 12, 12, 0.2, "F.Cu", "NC1+").track(4, 12.30, 12, 12.30, 0.2, "F.Cu", "NC1-")
    # Composite [C1(clr=0.5), C2(dpg=0.12)]: 0 at 0.15, 1 clearance at 0.10.
    b.track(4, 16, 12, 16, 0.2, "F.Cu", "CMP0+").track(4, 16.35, 12, 16.35, 0.2, "F.Cu", "CMP0-")
    b.track(4, 20, 12, 20, 0.2, "F.Cu", "CMP1+").track(4, 20.30, 12, 20.30, 0.2, "F.Cu", "CMP1-")
    # Composite [P1(prio 5, dpg=0.3), P2(prio 6, dpg=0.12)]: P1 wins, 1 clearance at 0.20.
    b.track(4, 24, 12, 24, 0.2, "F.Cu", "PR+").track(4, 24.40, 12, 24.40, 0.2, "F.Cu", "PR-")
    return b


def tuning_comp_override():
    """A non-pair board net on a composite class enables tuning profile clearance overrides."""
    classes = [
        dict(name="C1", priority=1, clearance=0.5),
        dict(name="C2", priority=2, diff_pair_gap=0.3),
        dict(name="C3", priority=3, clearance=0.5, diff_pair_gap=0.5, tuning_profile="DP100"),
    ]
    sevs = dict(track_dangling="ignore", via_dangling="ignore", unconnected_items="ignore",
                tuning_profile_track_geometries="error")
    b = Board("tuning_comp_override", rules={"min_clearance": 0.05, "min_track_width": 0.1},
              default_class={"clearance": 0.2, "diff_pair_gap": 0.4},
              classes=classes, severities=sevs)
    b.project_patterns = [
        dict(pattern="DP*", netclass="C3"),
        dict(pattern="OTHER", netclass="C1"),
        dict(pattern="OTHER", netclass="C2"),
    ]
    layer = dict(signal_layer="F.Cu", top_reference_layer="F.Cu", bottom_reference_layer="B.Cu",
                 width=200000, diff_pair_gap=150000, delay=0)
    b.profiles.append(dict(profile_name="DP100", type=1, target_impedance=100,
                           enable_time_domain_tuning=False, via_prop_delay=0,
                           via_overrides=[], layer_entries=[layer]))
    b.outline(0, 0, 25, 20)
    b.track(4, 4, 12, 4, 0.2, "F.Cu", "DP+").track(4, 4.36, 12, 4.36, 0.2, "F.Cu", "DP-")
    b.track(4, 12, 12, 12, 0.2, "F.Cu", "OTHER")
    return b


def tuning_order_bucket():
    """Complete single netclass Z (bucket 1) runs before composite [A, B] (bucket 2)."""
    classes = [
        dict(name="A", priority=1, clearance=0.5, tuning_profile="PZZ"),
        dict(name="B", priority=2, clearance=0.5),
        dict(name="Z", priority=3, clearance=0.5, track_width=0.2, via_diameter=0.6, via_drill=0.3,
             microvia_diameter=0.3, microvia_drill=0.1, diff_pair_width=0.2, diff_pair_gap=0.12,
             wire_width=6, bus_width=12, tuning_profile="PAA"),
    ]
    sevs = dict(track_dangling="ignore", via_dangling="ignore", unconnected_items="ignore",
                tuning_profile_track_geometries="error")
    b = Board("tuning_order_bucket", rules={"min_clearance": 0.05, "min_track_width": 0.1},
              classes=classes, severities=sevs)
    b.project_patterns = [
        dict(pattern="DP0+", netclass="A"),
        dict(pattern="DP0+", netclass="B"),
        dict(pattern="DP0-", netclass="Z"),
        dict(pattern="DP1+", netclass="Z"),
        dict(pattern="DP1-", netclass="A"),
        dict(pattern="DP1-", netclass="B"),
    ]
    for pname, gap in [("PAA", 120000), ("PZZ", 200000)]:
        layer = dict(signal_layer="F.Cu", top_reference_layer="F.Cu", bottom_reference_layer="B.Cu",
                     width=200000, diff_pair_gap=gap, delay=0)
        b.profiles.append(dict(profile_name=pname, type=1, target_impedance=100,
                               enable_time_domain_tuning=False, via_prop_delay=0,
                               via_overrides=[], layer_entries=[layer]))
    b.outline(0, 0, 25, 20)
    b.track(4, 4, 12, 4, 0.2, "F.Cu", "DP0+").track(4, 4.36, 12, 4.36, 0.2, "F.Cu", "DP0-")
    b.track(4, 12, 12, 12, 0.2, "F.Cu", "DP1+").track(4, 12.36, 12, 12.36, 0.2, "F.Cu", "DP1-")
    return b


def tuning_order_prefix():
    """Composite prefix ordering with ',Default': 'A,B,Default' < 'A,Default', so 'A,Default' wins."""
    classes = [
        dict(name="A", priority=1, clearance=0.5),
        dict(name="B", priority=2, clearance=0.5, tuning_profile="PAA"),
    ]
    sevs = dict(track_dangling="ignore", via_dangling="ignore", unconnected_items="ignore",
                tuning_profile_track_geometries="error")
    b = Board("tuning_order_prefix", rules={"min_clearance": 0.05, "min_track_width": 0.1},
              default_class={"clearance": 0.2, "diff_pair_gap": 0.25, "tuning_profile": "PZZ"},
              classes=classes, severities=sevs)
    b.project_patterns = [
        dict(pattern="DP0+", netclass="A"),
        dict(pattern="DP0-", netclass="A"),
        dict(pattern="DP0-", netclass="B"),
        dict(pattern="DP1+", netclass="A"),
        dict(pattern="DP1+", netclass="B"),
        dict(pattern="DP1-", netclass="A"),
    ]
    for pname, gap in [("PAA", 120000), ("PZZ", 200000)]:
        layer = dict(signal_layer="F.Cu", top_reference_layer="F.Cu", bottom_reference_layer="B.Cu",
                     width=200000, diff_pair_gap=gap, delay=0)
        b.profiles.append(dict(profile_name=pname, type=1, target_impedance=100,
                               enable_time_domain_tuning=False, via_prop_delay=0,
                               via_overrides=[], layer_entries=[layer]))
    b.outline(0, 0, 25, 20)
    b.track(4, 4, 12, 4, 0.2, "F.Cu", "DP0+").track(4, 4.36, 12, 4.36, 0.2, "F.Cu", "DP0-")
    b.track(4, 12, 12, 12, 0.2, "F.Cu", "DP1+").track(4, 12.36, 12, 12.36, 0.2, "F.Cu", "DP1-")
    return b


def diff_pairs():
    """Gap limits on paired tracks and arcs. A third track can block the gap."""
    b = Board("diff_pairs", rules={"min_clearance": 0.25}, dru="""(version 1)
(rule gap (condition "A.inDiffPair('D*')") (constraint diff_pair_gap (min 0.4mm) (max 0.6mm)))
(rule quiet (condition "A.inDiffPair('Dquiet')") (severity ignore) (constraint diff_pair_gap (max 0.4mm)))
(rule back (layer "B.Cu") (severity warning) (constraint diff_pair_gap (max 0.45mm)))
(rule tails (condition "A.inDiffPair('D*')") (constraint diff_pair_uncoupled (max 1.999999mm)))
""")
    b.outline(0, 0, 85, 55)
    for i, (p, n, dy) in enumerate([("D_P", "D_N", 0.5), ("D+", "D-", 1), ("DP_1", "DN_1", 0.8),
                                     ("DquietP", "DquietN", 2), ("Dblock+", "Dblock-", 2),
                                     ("CLKP", "CLKN", 0.42), ("Dp", "Dn", 1)]):
        x = 5 + 11 * i
        b.track(x, 5, x + 8, 5, 0.2, "F.Cu", p)
        b.track(x + 7, 5 + dy, x + 1, 5 + dy, 0.2, "F.Cu", n)
    b.track(48, 6, 57, 6, 0.2, "F.Cu", "STOP")
    b.track(5, 15, 12, 22, 0.2, "B.Cu", "TURN+")
    b.track(6, 15, 13, 22, 0.2, "B.Cu", "TURN-")
    b.track(20, 15, 30, 15, 0.2, "F.Cu", "Dangle+")
    b.track(20, 16, 30, 17, 0.2, "F.Cu", "Dangle-")
    b.arc((50, 35), (45, 40), (40, 35), 0.2, "F.Cu", "Darc+")
    b.arc((39, 35), (45, 41), (51, 35), 0.2, "F.Cu", "Darc-")
    return b


def diff_uncoupled():
    """The project hides gap reports. A bad gap still increases the uncoupled length."""
    b = Board("diff_uncoupled", severities={"diff_pair_gap_out_of_range": "ignore",
                                            "diff_pair_uncoupled_length_too_long": "warning"}, dru="""(version 1)
(rule gap (constraint diff_pair_gap (max 0.6mm)))
(rule length (condition "!A.inDiffPair('G*')") (constraint diff_pair_uncoupled (max 2mm)))
(rule quiet (condition "A.inDiffPair('G*')") (severity ignore) (constraint diff_pair_gap (max 0.5mm)))
(rule first (condition "A.NetName == 'G*+'") (constraint diff_pair_uncoupled (max 1mm)))
(rule second (condition "A.NetName == 'G*-'") (constraint diff_pair_uncoupled (min 0mm)))
(rule single (condition "A.inDiffPair('S*')") (severity error) (constraint diff_pair_uncoupled (max 0mm)))
""")
    b.outline(0, 0, 60, 45)
    # One tail of 2 mm passes. Two tails of 1 and 2 mm fail.
    for y, offset in [(5, 0), (10, 1)]:
        b.track(5, y, 15, y, 0.2, "F.Cu", "D+%d" % y)
        b.track(5 + offset, y + 0.7, 13, y + 0.7, 0.2, "F.Cu", "D-%d" % y)
    b.track(5, 15, 15, 15, 0.2, "F.Cu", "W+")
    b.track(5, 16, 15, 16, 0.2, "F.Cu", "W-")
    b.track(5, 20, 10, 20, 0.2, "F.Cu", "S{slash}1-")
    b.net("S{slash}1+")
    b.track(5, 25, 10, 25, 0.2, "F.Cu", "V+")
    b.via(5, 26, 0.6, 0.3, "V-")
    # Both layers contribute. The two vias add no height.
    for y, name in [(30, "L+"), (30.7, "L-")]:
        b.track(5 if name == "L+" else 7, y, 15, y, 0.2, "F.Cu", name)
        b.via(15, y, 0.5, 0.25, name)
        b.track(15, y, 25 if name == "L+" else 23, y, 0.2, "B.Cu", name)
    # With an ignored gap rule, only the first length rule sets the maximum.
    b.track(5, 35, 15, 35, 0.2, "F.Cu", "G1+")
    b.track(5, 36, 12, 36, 0.2, "F.Cu", "G1-")
    b.track(5, 40, 12, 40, 0.2, "F.Cu", "G2-")
    b.track(5, 41, 15, 41, 0.2, "F.Cu", "G2+")
    # The negative semicircle has the smaller radius.
    b.arc((46, 30), (40, 36), (34, 30), 0.2, "F.Cu", "ARC+")
    b.arc((34.7, 30), (40, 35.3), (45.3, 30), 0.2, "F.Cu", "ARC-")
    return b


def diff_uncoupled_no_gap():
    """Default omits diff_pair_gap with min_clearance 0. Also test diagonal rounding at a 1 nm tie."""
    b = Board("diff_uncoupled_no_gap",
              rules={"min_clearance": 0.0},
              default_class={"clearance": 0.0, "diff_pair_gap": None},
              classes=[{"name": "HS", "clearance": 0.2, "priority": 0}],
              dru="""(version 1)
(rule custom_gap (condition "A.inDiffPair('CG*')") (constraint diff_pair_gap (max 0.6mm)))
(rule diag_gap (condition "A.inDiffPair('DIAG*')") (constraint diff_pair_gap (max 0.6mm)))
(rule diag_pass (condition "A.inDiffPair('DIAGP*')") (constraint diff_pair_uncoupled (max 1.999999mm)))
(rule diag_fail (condition "A.inDiffPair('DIAGF*')") (constraint diff_pair_uncoupled (max 1.999998mm)))
(rule uncoupled (condition "!A.inDiffPair('DIAG*')") (constraint diff_pair_uncoupled (max 1mm)))
""")
    b.project_patterns = [{"netclass": "HS", "pattern": "HS_*"}]
    b.outline(0, 0, 50, 30)
    # Default only, no custom gap rule, min_clearance 0: uncoupled check is suppressed.
    b.track(5, 5, 10, 5, 0.2, "F.Cu", "D+").track(10, 5, 15, 5, 0.2, "F.Cu", "D+")
    b.net("D-")
    # Custom netclass HS (also omits diff_pair_gap): named netclass rule exists -> uncoupled fails.
    b.track(5, 10, 10, 10, 0.2, "F.Cu", "HS_A+").track(10, 10, 15, 10, 0.2, "F.Cu", "HS_A+")
    b.net("HS_A-")
    # Default only, custom named diff_pair_gap rule -> uncoupled fails.
    b.track(5, 15, 10, 15, 0.2, "F.Cu", "CG+").track(10, 15, 15, 15, 0.2, "F.Cu", "CG+")
    b.net("CG-")
    # Diagonal 45-degree coupled segment rounds to 1,414,214 nm -> uncoupled is 1,999,999 nm.
    b.track(30, 5, 31, 6, 0.2, "F.Cu", "DIAGP+").track(31, 6, 33, 6, 0.2, "F.Cu", "DIAGP+")
    b.track(30.5, 4.5, 31.5, 5.5, 0.2, "F.Cu", "DIAGP-")
    b.track(30, 15, 31, 16, 0.2, "F.Cu", "DIAGF+").track(31, 16, 33, 16, 0.2, "F.Cu", "DIAGF+")
    b.track(30.5, 14.5, 31.5, 15.5, 0.2, "F.Cu", "DIAGF-")
    return b


def diff_uncoupled_min_clr():
    """Default omits diff_pair_gap, but min_clearance > 0 names the gap rule 'board minimum'."""
    b = Board("diff_uncoupled_min_clr",
              rules={"min_clearance": 0.25},
              default_class={"clearance": 0.0, "diff_pair_gap": None},
              dru="""(version 1)
(rule uncoupled (constraint diff_pair_uncoupled (max 1mm)))
""")
    b.outline(0, 0, 30, 20)
    b.track(5, 5, 10, 5, 0.2, "F.Cu", "D+").track(10, 5, 15, 5, 0.2, "F.Cu", "D+")
    b.net("D-")
    b.track(5, 12, 15, 12, 0.2, "F.Cu", "MIN+").track(5, 12.3, 15, 12.3, 0.2, "F.Cu", "MIN-")
    return b


def rule_rect_properties():
    """Signed rectangle width, local corners and the first vertex of a polygon."""
    b = Board("rule_rect_properties", dru="""(version 1)
(rule narrow (layer outer) (condition "A.Type == 'Graphic' && A.Width == -0.000001mm") (constraint disallow graphic))
(rule turned (layer outer) (condition "A.Shape == 'Polygon' && A.Start_X == 1mm && A.Center_Y == 1mm && A.End_X == 3mm && A.End_Y == 3mm && A.Corner_Radius == 0.2mm && A.Position_X == 33.555635mm && A.Position_Y == 9.141421mm && A.Width == 0mm && A.Height == 0mm") (constraint disallow graphic))
(rule clamped (layer outer) (condition "A.Corner_Radius == 0.999999mm && (A.Shape != 'Polygon' || (A.Position_X == 52.121320mm && A.Position_Y == 9.707106mm))") (constraint disallow graphic))
(rule closing (layer outer) (condition "A.Shape == 'Polygon' && A.Position_Y < 3mm") (constraint disallow graphic))
""").outline(0, 0, 68, 18)
    # The last two rectangles have a shorter side of 1999999 nm, in reverse order.
    cases = [(0, "1.000001 1", "1 3", None), (180, "1 1", "1.000001 3", None),
             (0, "1.000002 1", "1 3", None), (45, "1 1", "3 3", 0.2), (0, "1 1", "3 3", 0.2),
             (45, "2.999999 1", "1 3", 1.5), (0, "1 2.999999", "3 1", 1.5)]
    for i, (angle, start, end, radius) in enumerate(cases):
        corner = f" (radius {radius})" if radius else ""
        b.footprint(f"R{i}", 5 + 9 * i, 9, angle, [],
                    extra=f'(fp_rect (start {start}) (end {end}){corner} (stroke (width 0.2) (type solid)) '
                          f'(fill no) (layer "F.Cu") (uuid "{b.uuid()}"))')
    # The closing arc moves the first vertex from y = 1 to y = 5.
    stroke = '(stroke (width 0.2) (type solid)) (fill no) (layer "F.Cu")'
    pts = '(pts (xy 10 1) (xy 14 1) (xy 14 5) (xy 10 5) (arc (start 10 5) (mid 8 3) (end 10 1)))'
    b.raw(f'\t(gr_poly {pts} {stroke} (uuid "{b.uuid()}"))')
    b.footprint("P1", 16, 0, 0, [], extra=f'(fp_poly {pts} {stroke} (uuid "{b.uuid()}"))')
    # Two arcs share the first vertex. It stays at y = 5.
    pts = '(pts (arc (start 42 5) (mid 40 3) (end 42 1)) (arc (start 42 1) (mid 44 3) (end 42 5)))'
    b.raw(f'\t(gr_poly {pts} {stroke} (uuid "{b.uuid()}"))')
    return b


def rule_arc_legacy():
    """The old arc format gives a centre, a start and a signed angle."""
    b = Board("rule_arc_legacy", dru="""(version 1)
(rule plus (layer outer) (condition "A.Type == 'Graphic' && A.Start_X == 7mm && A.End_Y == 7mm") (constraint disallow graphic))
(rule minus (layer outer) (condition "A.Type == 'Graphic' && A.Start_Y == 3mm && A.End_X == 17mm") (constraint disallow graphic))
(rule arc (layer outer) (condition "A.Type == 'Graphic' && A.Shape == 'Arc' && A.Position_X > 20mm && A.Radius == 2mm") (constraint disallow graphic))
""").outline(0, 0, 80, 10)
    return signed_arcs(b, "F.Cu")


def legacy_edge_arc_probe():
    """The same arcs on Edge.Cuts. A chord can still be an arc in an assertion."""
    b = Board("legacy_edge_arc_probe", dru="""(version 1)
(rule plus (condition "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts' && A.Start_X == 7mm && A.End_Y == 7mm") (constraint assertion "1 == 2"))
(rule minus (condition "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts' && A.Start_Y == 3mm && A.End_X == 17mm") (constraint assertion "1 == 2"))
(rule arc (condition "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts' && A.Shape == 'Arc' && A.Position_X > 20mm && A.Radius == 2mm") (constraint assertion "1 == 2"))
""").outline(0, 0, 80, 10)
    return signed_arcs(b, "Edge.Cuts")


def legacy_edge_chords(off_axis=False):
    """With no open contour, KiCad also tests the two short arcs for self-intersection."""
    b = Board("legacy_edge_off_axis" if off_axis else "legacy_edge_chords").outline(0, 0, 80, 10)
    b.version = 20210925
    for x, y, angle in ((25, 7 if off_axis else 5, "0.01"), (35, 5, "-0.01")):
        b.raw(f'\t(gr_arc (start {x} 5) (end {x + 2} {y}) (angle {angle}) (layer "Edge.Cuts") (width 0.2) (uuid "{b.uuid()}"))')
    return b


def legacy_edge_off_axis():
    """Sorting the diagonal chord reverses it, so KiCad searches for the nearest pair."""
    return legacy_edge_chords(off_axis=True)


def signed_arcs(b, layer):
    b.version = 20210925  # LEGACY_ARC_FORMATTING
    # At 0.01 degrees the rounded points lie on a line. At 0.000001 they coincide.
    for i, angle in enumerate(("90", "-90", "0.01", "-0.01", "360", "-360", "0.000001", "-0.000001")):
        x = 5 + 10 * i
        b.raw(f'\t(gr_arc (start {x} 5) (end {x + 2} 5) (angle {angle}) (layer "{layer}") (width 0.2) (uuid "{b.uuid()}"))')
    return b


def rule_arc_properties():
    """KiCad orders the ends of a graphic arc before it places a footprint."""
    b = Board("rule_arc_properties").outline(0, 0, 60, 36)
    stroke = '(stroke (width 0.2) (type solid)) (layer "F.Cu")'
    rules = ["(version 1)"]

    def rule(name, test):
        rules.append(f'(rule "{name}" (layer outer) (condition "A.Type == \'Graphic\' && {test}") '
                     '(constraint disallow graphic))')

    # Both file orders for each half circle. The lower half starts on the right.
    for i in range(4):
        x = 5 + 10 * i
        start, end = (x - 2, x + 2) if i < 2 else (x + 2, x - 2)
        mid = 3 if i % 2 else 7
        b.raw(f'\t(gr_arc (start {start} 5) (mid {x} {mid}) (end {end} 5) {stroke} (uuid "{b.uuid()}"))')
    rule("board", "A.Position_Y == 5mm && A.Position_X < 40mm && A.Start_X < A.End_X && A.Center_X == A.Start_X")
    # The distance to the other end rounds to 2.000001 mm.
    b.raw(f'\t(gr_arc (start 43 5) (mid 45 7) (end 47.000001 5) {stroke} (uuid "{b.uuid()}"))')
    rule("radius", "A.Position_X > 44mm && A.Position_X < 50mm && A.Position_Y == 5mm && A.Radius == 2mm")
    # The file midpoint is more than a radius from the calculated midpoint.
    b.raw(f'\t(gr_arc (start 57 5) (mid 56.2 6.6) (end 55 3) {stroke} (uuid "{b.uuid()}"))')
    rule("uneven", "A.Position_X == 55mm && A.Start_Y == 3mm && A.End_X == 57mm")

    def exclude(uid, x, y, comment):
        b.exclusions.append([f"items_not_allowed|{x}|{y}|{uid}|00000000-0000-0000-0000-000000000000", comment])

    for i in range(4):
        start, end = (-2, 2) if i < 2 else (2, -2)
        mid = -2 if i % 2 else 2
        uid = b.uuid()
        b.footprint(f"A{i}", 5 + 10 * i, 16, 90, [], extra=(
            f'(fp_arc (start {start} 0) (mid 0 {mid}) (end {end} 0) {stroke} (uuid "{uid}"))'))
        if i == 0:
            exclude(uid, 5000000, 16000000, "reversed arc")
        if i == 2:
            exclude(uid, 25000001, 16000000, "1 nm away")
    rule("turned", "A.Position_Y == 16mm && A.Start_Y < A.End_Y && A.Center_Y == A.Start_Y")
    # Rotating the three points and fitting a new circle gives a different centre.
    uid = b.uuid()
    b.footprint("A4", 45, 16, 30, [], extra=(
        f'(fp_arc (start -2 0) (mid 0 2) (end 2.000003 0) {stroke} (uuid "{uid}"))'))
    exclude(uid, 45000001, 15999997, "placed centre")
    rule("placed", "A.Position_X > 44mm && A.Position_Y < 16mm && A.Position_Y > 15mm && A.Radius == 2mm")

    b.raw(f'\t(gr_arc (start 7 27) (mid 5 27) (end 3 27) {stroke} (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 17 27) (end 13 27) {stroke} (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_circle (center 25 27) (end 28 27) {stroke} (fill no) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_curve (pts (xy 37 27) (xy 36 25) (xy 34 29) (xy 33 27)) {stroke} (uuid "{b.uuid()}"))')
    rule("segments", "A.Start_Y == 27mm && A.Shape == 'Segment' && A.Start_X > A.End_X")
    rule("circle", "A.Position_X == 25mm && A.Start_Y == 27mm && A.Radius == 3mm")
    rule("curve", "A.Position_X == 37mm && A.End_X == 33mm")
    b.dru = "\n".join(rules) + "\n"
    return b
def rule_edge_properties():
    """An unfilled outline rectangle gives the rule four segments of zero line width."""
    b = Board("rule_edge_properties").outline(0, 0, 100, 50)
    rules = ["(version 1)"]
    tests = ["B.Layer == 'Edge.Cuts'", "B.Shape == 'Segment'", "B.Line_Width == 0mm", "B.Width == 0mm",
             "B.Height == 0mm", "B.Start_X == 0mm", "B.End_X == 100mm", "B.End_Y == 0mm",
             "B.Shape == 'Rectangle'", "B.Line_Width == 0.05mm"]
    for i, test in enumerate(tests):
        x = 5 + i * 5
        b.track(x, 0.45, x, 1.5, 0.2, "F.Cu", "N")
        rules.append(f'(rule "edge{i}" (condition "A.Start_X == {x}mm && {test}") '
                     '(constraint edge_clearance (min 0.5mm)))')
    b.track(70, 49.55, 70, 48.5, 0.2, "F.Cu", "N")
    rules.append('(rule "bottom" (condition "A.Start_X == 70mm && B.Start_Y == 50mm && B.End_X == 100mm") '
                 '(constraint edge_clearance (min 0.5mm)))')
    # Assertions see the original graphic. The first rectangle is -1 nm
    # wide. The second is -2 nm wide. Only the first one matches.
    for i, (angle, start, end, radius) in enumerate([
            (0, "1.000001 1", "1 3", ""), (0, "1.000002 1", "1 3", ""),
            (45, "1 1", "3 3", " (radius 0.2)"), (0, "1 2.999999", "3 1", " (radius 1.5)")]):
        b.footprint(f"R{i}", 10 + 8 * i, 20, angle, [],
                    extra=f'(fp_rect (start {start}) (end {end}){radius} (stroke (width 0.2) (type solid)) '
                          f'(fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    # Both halves of this cutout have their endpoints reversed in the file.
    for start, mid, end in [(48, 27, 52), (52, 23, 48)]:
        b.raw(f'\t(gr_arc (start {start} 25) (mid 50 {mid}) (end {end} 25) (stroke (width 0.2) (type solid)) '
              f'(layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    for name, test in [
            ("narrow", "A.Width == -0.000001mm"),
            ("turned", "A.Shape == 'Polygon' && A.Start_X == 1mm && A.End_Y == 3mm && A.Corner_Radius == 0.2mm && A.Position_Y == 20.141421mm"),
            ("clamped", "A.Corner_Radius == 0.999999mm"),
            ("ends", "A.Shape == 'Arc' && A.Start_X > A.End_X")]:
        rules.append(f'(rule "{name}" (condition "{EDGE} && {test}") (constraint assertion "1 == 2"))')
    b.dru = "\n".join(rules) + "\n"
    return b


def rule_properties():
    """One target for each property. Each row has a different item type.
    The tracks have the same net and width. Only their positions select them.
    """
    b = Board("rule_properties").outline(0, 0, 240, 95)
    rules = ["(version 1)"]

    def rule(name, guard, test, constraint, layer=""):
        condition = f"{guard} && {test.replace('@', 'A.' + name)}"
        rules.append(f'(rule "{name}" {layer}(condition "{condition}") (constraint {constraint}))')

    for i, (name, test) in enumerate({
        "NetName": "@ == 'TRACE'", "NetClass": "@ == 'Default'", "Net_Class": "@ == 'Default'",
        "Type": "@ == 'Track'", "Net": "@ == A.Net",
        "Start_X": "@ == A.End_X - 2mm", "Start_Y": "@ == 10mm", "Origin_X": "@ == A.Start_X",
        "Origin_Y": "@ == A.Start_Y", "End_X": "@ == A.Start_X + 2mm", "End_Y": "@ == 11mm",
        "Width": "@ == 0.2mm", "Locked": "@", "Soldermask": "@",
    }.items()):
        x = 5 + i * 5
        b.raw(f'\t(segment (start {x} 10) (end {x+2} 11) (width 0.2) (layers "F.Cu" "F.Mask") '
              f'(locked yes) (net {b.net("TRACE")}) (uuid "{b.uuid()}"))')
        rule(name, f"A.Start_X == {x}mm", test, "track_width (min 0.3mm)")
    b.track(180, 10, 182, 11, 0.2, "F.Cu", "TRACE")  # same net and width, no matching rule

    for i, (name, test) in enumerate({
        "Via_Type": "@ == 'Through'", "Hole": "@ == 0.3mm", "Diameter": "@ == 0.6mm",
        "Layer_Top": "@ == 'F.*'", "Layer_Bottom": "@ == 'B.Cu'", "Automatically_Update_Net": "@",
        "Position_X": "@ > 0mm", "Position_Y": "@ == 20mm", "Front_tenting": "@ == 'Tented'",
        "Back_tenting": "@ == 'Not tented'", "Front_covering": "@ == 'Covered'",
        "Back_covering": "@ == 'Not covered'", "Front_plugging": "@ == 'Plugged'",
        "Back_plugging": "@ == 'Not plugged'", "Capping": "@ == 'Capped'", "Filling": "@ == 'Filled'",
    }.items()):
        x = 5 + i * 5
        extra = (" (tenting (front yes) (back no)) (covering (front yes) (back no))"
                 " (plugging (front yes) (back no)) (capping yes) (filling yes)")
        if name in ("Back_covering", "Back_plugging"):
            extra = ""  # KiCad 9 file. An absent setting is off.
            test += " && A.Capping == 'Not capped' && A.Filling == 'Not filled'"
        b.via(x, 20, 0.6, 0.3, "", extra=extra)
        rule(name, f"A.Position_X == {x}mm", test, "via_diameter (min 0.7mm)")

    for i, (name, test) in enumerate({
        "Layer": "@ == 'F.Cu'", "Pad_Type": "@ == 'Through-hole'", "Pad_Shape": "@ == 'Rounded rectangle'", "Pad_Number": "@ == '1'",
        "Reference": "@ == 'P*'", "Pin_Name": "@ == 'CLK'", "Pin_Type": "@ == 'Power input'",
        "Fabrication_Property": "@ == 'Test point pad'", "Orientation": "@ == 30deg",
        "Size_X": "@ == 2mm", "Size_Y": "@ == 1.5mm", "Corner_Radius_Ratio": "@ == 0.2",
        "Corner_Radius_Size": "@ == 0.3mm", "Hole_Shape": "@ == 'Oblong'", "Hole_Size_X": "@ == 0.6mm",
        "Hole_Size_Y": "@ == 0.4mm", "Copper_Layers": "@ == 'All copper layers'",
        "Pad_To_Die_Length": "@ == 1.2mm", "Pad_To_Die_Delay": "@ == 2mm",
        "Enable_Teardrops": "@", "Best_Length_Ratio": "@ == 0.4", "Best_Width_Ratio": "@ == 0.7",
        "Max_Length": "@ == 1.3mm", "Max_Width": "@ == 2.1mm", "Max_Width_Ratio": "@ == 0.8",
        "Curved_Teardrops": "@", "Prefer_Zone_Connections": "@", "Allow_Teardrops_To_Span_Two_Tracks": "@",
        "Clearance_Override": "@ == null", "Soldermask_Margin_Override": "@ == 0.1mm",
        "Solderpaste_Margin_Override": "@ == -0.1mm", "Solderpaste_Margin_Ratio_Override": "@ == 0.15",
        "Zone_Connection_Style": "@ == 'Solid'", "Thermal_Relief_Spoke_Width": "@ == 0.23mm",
        "Thermal_Relief_Spoke_Angle": "@ == 45deg", "Thermal_Relief_Gap": "@ == 0.33mm",
        "Library_Link": "@ == 'hyperdrc:P*'", "Library_Description": "@ == 'Socket'", "Keywords": "@ == 'part'",
        "Footprint_Type": "@ == 'Through hole'", "Not_in_Schematic": "@", "Exclude_From_Position_Files": "@",
        "Exclude_From_Bill_of_Materials": "@", "Do_not_Populate": "@", "Exempt_From_Courtyard_Requirement": "@",
    }.items()):
        x = 5 + i * 5
        pad = ('(size 2 1.5) (drill oval 0.6 0.4) (layers "*.Cu" "*.Mask") (roundrect_rratio 0.2) '
               '(pinfunction "CLK") (pintype "power_in") (property pad_prop_testpoint) (die_length 1.2) (die_delay 2) '
               '(solder_mask_margin 0.1) (solder_paste_margin -0.1) (solder_paste_margin_ratio 0.15) '
               '(teardrops (enabled yes) (allow_two_segments yes) (prefer_zone_connections yes) '
               '(best_length_ratio 0.4) (best_width_ratio 0.7) (max_length 1.3) (max_width 2.1) '
               '(filter_ratio 0.8) (curved_edges yes)) '
               '(zone_connect 2) (thermal_bridge_width 0.23) (thermal_bridge_angle 45) (thermal_gap 0.33)')
        b.footprint(f"P{i+1}", x, 35, 0, [("1", "thru_hole", "roundrect", (0, 0), 30, pad)],
                    extra='(attr through_hole board_only exclude_from_pos_files exclude_from_bom dnp allow_missing_courtyard) '
                          '(descr "Socket") (tags "part") (clearance 0.5)')
        rule(name, f"A.Type == 'Pad' && A.Position_X == {x}mm", test, "disallow pad")

    for i, (name, test) in enumerate({
        "Shape": "@ == 'Rectangle'", "Center_X": "@ == A.Start_X", "Center_Y": "@ == A.Start_Y",
        "Height": "@ == 3mm", "Radius": "@ == 1mm", "Corner_Radius": "@ == 0.25mm",
        "Line_Width": "@ == 0.15mm", "Line_Style": "@ == 'Dashed'", "Fill": "@ == 'Solid'",
        "Number_Box": "!@", "Thermal_Spoke_Template": "!@",
    }.items()):
        x = 5 + i * 5
        shape = (f'gr_circle (center {x} 45) (end {x+1} 45)' if name == "Radius" else
                 f'gr_rect (start {x} 45) (end {x+2} 48) (radius 0.25)')
        b.raw(f'\t({shape} (stroke (width 0.15) (type dash)) (fill yes) (layer "F.Cu") (uuid "{b.uuid()}"))')
        rule(name, f"A.Type == 'Graphic' && A.Position_X == {x}mm", test, "disallow graphic", "(layer outer) ")

    for i, (name, test) in enumerate({
        "Name": "@ == 'Pour'", "Keep_Out_Tracks": "@", "Keep_Out_Vias": "@", "Keep_Out_Pads": "@",
        "Keep_Out_Zone_Fills": "!@", "Keep_Out_Footprints": "!@", "Enable": "!@",
        "Source_Type": "@ == 'Sheet Name'", "Source_Name": "@ == ''", "Fill_Mode": "@ == 'Hatch pattern'",
        "Hatch_Width": "@ == 0.4mm", "Hatch_Gap": "@ == 0.7mm", "Hatch_Minimum_Hole_Ratio": "@ == 0.2",
        "Smoothing_Effort": "@ == 2", "Smoothing_Amount": "@ == 0.25", "Remove_Islands": "@ == 'Never'",
        "Minimum_Width": "@ == 0.2mm", "Pad_Connections": "@ == 'Solid'", "Clearance": "@ == 0.31mm",
    }.items()):
        x = 5 + i * 5
        b.raw(f'\t(zone (net 0) (layer "F.Cu") (uuid "{b.uuid()}") (name "Pour") (hatch edge 0.5) '
              '(connect_pads yes (clearance 0.31)) (min_thickness 0.2) '
              '(fill (mode hatch) (hatch_thickness 0.4) (hatch_gap 0.7) (hatch_min_hole_area 0.2) '
              '(hatch_smoothing_level 2) (hatch_smoothing_value 0.25) (island_removal_mode 1)) '
              f'(polygon (pts (xy {x} 55) (xy {x+3} 55) (xy {x+3} 58) (xy {x} 58))))')
        rule(name, f"A.Type == 'Zone' && A.Position_X == {x}mm", test, "disallow zone")

    for i, (name, test) in enumerate({
        "Text": "@ == 'ABC'", "Font": "@ == 'KiCad Font'", "Thickness": "@ == 0.12mm",
        "Auto_Thickness": "!@", "Italic": "@", "Bold": "@", "Mirrored": "@", "Visible": "@",
        "Horizontal_Justification": "@ == 'Left'", "Vertical_Justification": "@ == 'Top'",
        "Knockout": "@", "Keep_Upright": "!@",
    }.items()):
        x = 5 + i * 5
        b.raw(f'\t(gr_text "ABC" (at {x} 75) (layer "B.SilkS" knockout) (uuid "{b.uuid()}") '
              '(effects (font (size 1 1) (thickness 0.12) (bold yes) (italic yes)) (justify left top mirror)))')
        rule(name, f"A.Layer == 'B.SilkS' && A.Position_X == {x}mm", test, "text_height (min 1.2mm)")
    b.footprint("CLASS", 235, 35, 0, [], extra='(component_classes (class "sensor"))')
    rule("ComponentClass", "A.Reference == 'CLASS'", "@ == 'sensor'", "disallow footprint")
    b.footprint("FULL", 235, 55, 0, [], extra='(component_classes (class "sensor") (class "input"))')
    rule("Component_Class", "A.Reference == 'FULL'", "@ == 'input,sensor'", "disallow footprint")
    b.dru = "\n".join(rules) + "\n"
    return b


def silk_corner_arc(line_first=False):
    """Seed 104035599. The same reference crosses both edges at the joint."""
    b = Board("silk_corner_arc")
    edges = ["arc (start 0 3) (mid 0.87868 0.87868) (end 3 0)", "line (start 3 0) (end 15 0)",
             "line (start 15 0) (end 15 10)", "line (start 15 10) (end 0 10)", "line (start 0 10) (end 0 3)"]
    for edge in edges:
        b.raw(f'\t(gr_{edge} (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.footprint("S0", 3, 3, 0, [])
    if line_first:
        # Change only the drawing order. Keep both IDs and the label.
        b.name = "silk_corner_line"
        b.items[0], b.items[1] = b.items[1], b.items[0]
    return b


def silk_corner_line():
    return silk_corner_arc(line_first=True)


def silk_curve_order(footprint_first=False):
    """The copper search reaches a chord before the arc. The silk hits a later chord."""
    name = "silk_curve_footprint" if footprint_first else "silk_curve_order"
    b = Board(name, rules={"min_copper_edge_clearance": 0.5, "min_silk_clearance": 0.15})
    if footprint_first:
        # File order differs from the order in KiCad's edge index.
        ref, x, y, angle = "O11", 25, 5, 80.136
        edges = [
            "line (start -1.19085 -2.293039) (end 2.293039 -1.19085)",
            "line (start -1.19085 -2.293039) (end -2.293039 1.19085)",
            "arc (start -2.293039 1.19085) (mid -0.440875 1.393556) (end 1.19085 2.293039)",
            "curve (pts (xy 1.19085 2.293039) (xy 0.127951 0.806997) (xy 0.568827 -0.586559) (xy 2.293039 -1.19085))",
        ]
    else:
        ref, x, y, angle = "O2", 5, 15, 30
        b.raw(f'\t(gr_rect (start 0 0) (end 80 60) (radius 2) (stroke (width 0.05) (type default)) '
              f'(fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
        edges = [
            "arc (start 0.913898 2.26551) (mid 0.317941 0.135161) (end 2.26551 -0.913898)",
            "line (start 0.913898 2.26551) (end -2.26551 0.913898)",
            "curve (pts (xy -2.26551 0.913898) (xy -0.270322 0.635882) (xy 0.270322 -0.635882) (xy -0.913898 -2.26551))",
            "arc (start -0.913898 -2.26551) (mid 0.810967 -1.907645) (end 2.26551 -0.913898)",
        ]
    parts = "\n\t\t".join(f'(fp_{edge} (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))'
                          for edge in edges)
    b.footprint(ref, x, y, angle, [], extra=parts)
    b.items[-1] = b.items[-1].replace(f"(at 0 -3 {angle})", "(at 0 0 0)")
    if footprint_first:
        b.outline(0, 0, 80, 60)
        for edge in ("arc (start 33.782303 55.730722) (mid 33.190322 54.840634) (end 33.928753 54.067707)",
                     "curve (pts (xy 35.55563 53.693089) (xy 35.09759 54.552043) (xy 35.441196 55.124639) (xy 36.414645 55.124578))"):
            b.raw(f'\t(gr_{edge} (stroke (width 0.1) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    return b


def silk_curve_footprint():
    return silk_curve_order(footprint_first=True)


def disabled_turned_box():
    """Both unsaved and saved forms of a box on a 45 degree footprint."""
    b = Board("disabled_turned_box", rules={"min_copper_edge_clearance": 0.02}).outline(0, 0, 40, 20)
    for i, geometry in enumerate(("(start -2 -1) (end 2 1)",
                                  "(pts (xy -2 -1) (xy 2 -1) (xy 2 1) (xy -2 1))")):
        x = 10 + 20 * i
        b.footprint(f"T{i}", x, 10, 45, [], extra=(
            f'(fp_text_box "I" {geometry} (layer "In9.Cu") (uuid "{b.uuid()}") '
            '(effects (font (size 1 1) (thickness 0.15))) (border yes) (stroke (width 0.1) (type solid)))'))
        # One cutout in empty space. The other meets only the glyph
        # on T0 and only the short side of the border on T1.
        for dx, dy in ((0.7, -0.7), (1.414, -1.414) if i else (0, 0)):
            b.raw(f'\t(gr_circle (center {x+dx:g} {10+dy:g}) (end {x+dx+0.04:g} {10+dy:g}) '
                  f'(stroke (width 0.01) (type solid)) (fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    return b


def disabled_box_lines():
    """Check the second line after an explicit break on a turned footprint."""
    b = Board("disabled_box_lines", rules={"min_copper_edge_clearance": 0.02}).outline(0, 0, 20, 20)
    b.footprint("T1", 10, 10, 45, [], extra=(
        f'(fp_text_box "I I\\nI" (start -4 -3) (end 4 3) (layer "In9.Cu") (uuid "{b.uuid()}") '
        '(effects (font (size 1 1) (thickness 0.15))) (border yes) (stroke (width 0.1) (type solid)))'))
    edge_circle(b, 10.57, 10.57, 0.04)
    return b


def outline_dimension_label():
    """The outside label and the extension lines set the missing outline marker."""
    b = Board("outline_dimension_label")
    b.raw(f'\t(dimension (type aligned) (layer "Edge.Cuts") (uuid "{b.uuid()}") '
          '(pts (xy 5 5) (xy 8 5)) (height 1) (format (units 3) (units_format 1) (precision 4)) '
          '(style (thickness 0.1) (arrow_length 1) (text_position_mode 0) (extension_height 0.5) '
          '(extension_offset 0.5) (keep_text_aligned yes)) '
          '(gr_text "stale" (at 5 4) (layer "Edge.Cuts") '
          '(effects (font (size 1 1) (thickness 0.15)))))')
    return b


def outline_markup():
    """Use the width of the second line, the height of the first and the overbar offset."""
    b = Board("outline_markup")
    for text, x, y in (("~{X}\\nR_{123}", 40, 30), ("a^{2}", 5, 5)):
        b.raw(f'\t(gr_text "{text}" (at {x} {y}) (layer "F.Cu") (uuid "{b.uuid()}") '
              '(effects (font (size 1 1) (thickness 0.15)) (justify left top)))')
    return b


def arc_pad_slice():
    """A turned graphic and a circular pad at the far end of its arc."""
    b = Board("arc_pad_slice", rules={"min_clearance": 0.2}).outline(0, 0, 40, 40)
    b.footprint("T1", 15, 35, 30, [
        ("1", "smd", "circle", (0.166989, 0.338526), 0,
         f'(size 0.930828 0.930828) (layers "F.Cu" "F.Mask") (net {b.net("A")} "A")')
    ], extra=f'(fp_arc (start -0.4 0.1) (mid -0.29 -1) (end -0.4 -1.6) '
             f'(stroke (width 0.09) (type solid)) (layer "F.Cu") (uuid "{b.uuid()}"))')
    return b


def mask_bored_pad():
    """Only the near pad is in the search box of the backdrilled hole."""
    b = Board("mask_bored_pad", inner=2, rules={"min_silk_clearance": 0.05}).outline(0, 0, 30, 20)
    for i, distance in enumerate((0.7, 0.6)):
        x = 10 + i * 10
        smd_pad(b, f"P{i}", x, 10, 0.6, 0.6, f"P{i}", "circle", layer="B")
        b.footprint(f"H{i}", x + distance, 10, 0, [("", "np_thru_hole", "circle", (0, 0), 0,
                    '(size 0.5 0.5) (drill 0.5) (layers "*.Cu" "*.Mask") (backdrill (size 1.1) (layers "B.Cu" "B.Cu"))')])
    return b


def mask_both_faces():
    """KiCad deduplicates each opening and via pair across both mask layers."""
    b = Board("mask_both_faces").outline(0, 0, 32, 20)
    b.mask_setup += " (tenting (front yes) (back yes))"
    for count, x in ((2, 8), (3, 24)):
        b.footprint(f"M{count}", x, 10, 0, [("", "smd", "rect", (0, 0), 0, '(size 9 3) (layers "*.Mask")')])
        for i in range(count):
            b.via(x + 2 * i - 2, 10, 0.8, 0.4, f"V{count}_{i}")
    return b


def mask_tertiary_via():
    """Only the drill of the nearer via reaches the pad's mask opening."""
    b = Board("mask_tertiary_via", inner=2).outline(0, 0, 30, 20)
    b.mask_setup += " (tenting (front yes) (back yes))"
    for i, distance in enumerate((0.5, 0.4)):
        x = 10 + i * 10
        smd_pad(b, f"P{i}", x, 10, 0.5, 0.5, f"P{i}", "circle", extra="(solder_mask_margin 0.05)")
        b.via(x, 10 + distance, 0.8, 0.25, f"V{i}", machining='(tertiary_drill (size 0.85) (layers "F.Cu" "B.Cu"))')
    return b


def mask_disabled_via():
    """Only a via that reaches the back can bridge a back mask opening."""
    b = Board("mask_disabled_via").outline(0, 0, 40, 20)
    for i, tented in enumerate(("yes", "no")):
        x = 10 + 10 * i
        b.via(x, 10, 0.6, 0.3, f"V{i}", ("F.Cu", "In7.Cu"), " buried",
              machining=f"(tenting (front {tented}) (back {tented}))")
        smd_pad(b, f"P{i}", x + 0.9, 10, 1, 1, f"P{i}", layer="B", extra=" (solder_mask_margin 0.35)")
    b.via(30, 10, 0.6, 0.3, "V2", machining="(tenting (front no) (back no))")
    smd_pad(b, "P2", 30.9, 10, 1, 1, "P2", layer="B", extra=" (solder_mask_margin 0.35)")
    return b


def creep_groove_arc_wall(groove=True):
    """Copper arcs face a round hole and the curved ends of an unplated slot."""
    name = "creep_groove_arc_wall" if groove else "creep_arc_slot_wall"
    b = creep_board(name, "(rule gap (constraint creepage (min 9mm)))\n",
                    outline=(0, 0, 40, 40), rules={"min_groove_width": 0.2} if groove else {})
    for i, y in enumerate((10, 30)):
        b.arc((7, y - 2), (9, y), (7, y + 2), 0.2, "F.Cu", f"A{i}")
        smd_pad(b, f"P{i}", 16, y, 1, 1, f"B{i}", "circle")
    edge_circle(b, 12, 10, 1)
    b.footprint("H1", 12, 30 if groove else 26, 0, [("", "np_thru_hole", "oval", (0, 0), 0,
                                  '(size 2 4) (drill oval 2 4) (layers "*.Cu" "*.Mask")')])
    return b


def creep_arc_slot_wall():
    return creep_groove_arc_wall(False)


def disabled_knockout():
    """The left cutout fits inside the glyph. The right one cuts through its surround."""
    b = Board("disabled_knockout", rules={"min_copper_edge_clearance": 0.02}).outline(0, 0, 20, 20)
    b.raw(f'\t(gr_text "I" (at 10 10) (layer "In5.Cu" knockout) (uuid "{b.uuid()}") '
          '(effects (font (size 2.1 2.1) (thickness 0.2)) (hide yes)))')
    for x in (10, 10.2):
        b.raw(f'\t(gr_circle (center {x} 10) (end {x} 10.04) (stroke (width 0.01) (type default)) '
              f'(fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    return b


def silk_without_area(name, footprint):
    """KiCad still checks pairs when the only edge does not enclose board material."""
    b = Board(name, rules={"min_silk_clearance": 0.15})
    if footprint:
        b.footprint("H1", 5, 6, 0, [("1", "smd", "circle", (5, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask")')],
                    extra=f'(fp_circle (center 0 0) (end 1 0) (stroke (width 0.05) (type solid)) '
                          f'(fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    else:
        b.raw(f'\t(gr_arc (start 5 6) (mid 5.00015 6.00015) (end 5.0003 6) '
              f'(stroke (width 0.1) (type solid)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text "I" (at 20 6) (layer "F.SilkS") (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.1))))')
    for layer in ("F.Mask", "F.SilkS"):
        b.raw(f'\t(gr_line (start 19 6) (end 21 6) (stroke (width 0.1) (type solid)) (layer "{layer}") (uuid "{b.uuid()}"))')
    return b


def silk_footprint_hole():
    return silk_without_area("silk_footprint_hole", True)


def silk_nested_fp():
    """One footprint defines the board, a second has a cutout around the first silk pair."""
    b = Board("silk_nested_fp", rules={"min_silk_clearance": 0.15})
    b.footprint("B1", 15, 15, 0, [],
                extra=f'(fp_rect (start -14 -14) (end 14 14) (stroke (width 0.05) (type solid)) '
                      f'(fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.footprint("H1", 10, 10, 0, [("1", "smd", "circle", (5, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask")')],
                extra=f'(fp_circle (center 0 0) (end 1 0) (stroke (width 0.05) (type solid)) '
                      f'(fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    for x in (10, 20):
        b.raw(f'\t(gr_text "I" (at {x} 10) (layer "F.SilkS") (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.1))))')
        b.raw(f'\t(gr_line (start {x-0.5} 10) (end {x+0.5} 10) (stroke (width 0.1) (type solid)) (layer "F.Mask") (uuid "{b.uuid()}"))')
    return b


def silk_tiny_rect():
    """The rectangle encloses board material even below the outline join tolerance."""
    b = Board("silk_tiny_rect", rules={"min_silk_clearance": 0.15}).outline(25, 5, 25.0003, 5.0003)
    b.raw(f'(gr_text "I" (at 5 6) (layer "F.SilkS") (uuid "{b.uuid()}") (effects (font (size 1 1))))')
    for layer in ("F.Mask", "F.SilkS"):
        b.raw(f'(gr_line (start 4 6) (end 6 6) (stroke (width 0.1) (type solid)) (layer "{layer}") (uuid "{b.uuid()}"))')
    return b


def silk_external_cutout():
    """A footprint hole outside the board cannot support a silk pair."""
    b = Board("silk_external_cutout", rules={"min_silk_clearance": 0.15}).outline(15, 2, 25, 12)
    b.footprint("H1", 5, 6, 0, [("1", "smd", "circle", (5, 0), 0, '(size 1 1) (layers "F.Cu")')],
                extra=f'(fp_circle (center 0 0) (end 2 0) (stroke (width 0.05) (type solid)) '
                      f'(fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    for x in (5, 20):
        b.raw(f'(gr_text "I" (at {x} 6) (layer "F.SilkS") (uuid "{b.uuid()}") (effects (font (size 1 1))))')
        b.raw(f'(gr_line (start {x-1} 6) (end {x+1} 6) (stroke (width 0.1) (type solid)) '
              f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_tiny_arc():
    return silk_without_area("silk_tiny_arc", False)


def graphic_tie_ring():
    """The first side gives a nonzero distance and a marker outside the pad."""
    b = Board("graphic_tie_ring", inner=2, default_class={"clearance": 0.15}).outline(0, 0, 20, 20)
    b.footprint("T1", 10, 10, 0, [
        ("1", "smd", "oval", (-1.625683, -0.395479), 0, f'(size 0.75761 0.905755) (layers "F.Cu") (net {b.net("A")} "A")'),
        ("2", "thru_hole", "rect", (0.044904, 0.318751), 0, '(size 0.532449 0.994213) (drill 0.250001) (layers "*.Cu" "*.Mask")')
    ], extra=f'(net_tie_pad_groups "1,2") (fp_circle (center -0.7 0.26) (end -0.2 0.26) '
             f'(stroke (width 0.4) (type solid)) (fill no) (layer "In1.Cu") (uuid "{b.uuid()}"))')
    return b


def mask_bored_via():
    """Two tented vias have bores that overlap openings. Only one is in the mask search box."""
    b = Board("mask_bored_via", inner=2, rules={"min_silk_clearance": 0.1}).outline(0, 0, 30, 20)
    b.mask_setup += " (tenting (front yes) (back yes))"
    for i, offset in enumerate((0.8505, 0.8)):
        x = 10 + 10 * i
        pad = f'(size 0.8 0.8) (drill 0.25) (layers "*.Cu" "*.Mask") (net {b.net(f"P{i}")} "P{i}")'
        b.footprint(f"P{i}", x, 10, 0, [("1", "thru_hole", "circle", (0, 0), 0, pad)])
        b.via(x - offset, 10, 0.45, 0.4, f"V{i}", machining='(backdrill (size 1.05) (layers "F.Cu" "In1.Cu"))')
    return b


def silk_joined_outline():
    """The 5 um gap closes. Silk inside the rectangle counts, the label outside does not."""
    b = Board("silk_joined_outline")
    for edge in ("line (start 0 0) (end 20 0)", "line (start 20 0) (end 20 20)",
                 "line (start 20 20) (end 0 20)", "line (start 0 20) (end 0 0.005)",
                 "circle (center 4 4) (end 5 4)"):
        b.raw(f'\t(gr_{edge} (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    for x in (12, 25):
        b.raw(f'\t(gr_text "I" (at {x} 6) (layer "F.SilkS") (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.1))))')
        b.raw(f'\t(gr_rect (start {x-1} 5) (end {x+1} 7) (stroke (width 0.1) (type default)) (fill yes) (layer "F.Mask") (uuid "{b.uuid()}"))')
    return b


def outline_cutouts():
    """Two crossing holes, and a separate island inside a third hole."""
    b = Board("outline_cutouts").outline(0, 0, 50, 50)
    return b.outline(2, 2, 8, 8).outline(5, 5, 10, 10).outline(20, 20, 40, 40).outline(22, 22, 25, 25)


def courtyard_strip():
    """Deflating the three courtyards leaves 10, 50 and 52 nm."""
    b = Board("courtyard_strip", dru="""(version 1)
(rule strip (condition "A.insideBackCourtyard('A')") (constraint disallow footprint))
""").outline(0, 0, 40, 20)
    for i, half in enumerate((0.005005, 0.005025, 0.005026)):
        b.footprint(f"C{i}", 8 + 10*i, 10, 180, [], back=True, extra=courtyard(b, -2, -half, 2, half))
    return b


def silk_open_outline():
    """An open chain stops KiCad from clipping silk to the closed circle."""
    b = Board("silk_open_outline", rules={"min_copper_edge_clearance": 0.2})
    for edge in ("line (start 0 0) (end 20 0)", "circle (center 4 4) (end 5 4)"):
        b.raw(f'\t(gr_{edge} (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text "I" (at 12 6) (layer "F.SilkS") (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.1))))')
    b.raw(f'\t(gr_rect (start 11 5) (end 13 7) (stroke (width 0.1) (type default)) (fill yes) (layer "F.Mask") (uuid "{b.uuid()}"))')
    b.footprint("D1", 8, -1, 0, [], extra=f'(fp_text_box "T" (start 1 1) (end 5 3) (layer "In16.Cu") (uuid "{b.uuid()}") '
                '(effects (font (size 1 1) (thickness 0.15))) (border yes) (stroke (width 0.1) (type solid)))')
    return b


def silk_knockout():
    """A line entirely within the hull can cross a letter's cutout boundary."""
    b = Board("silk_knockout", rules={"min_silk_clearance": 0}).outline(0, 0, 30, 20)
    for side, angle in (("F", 0), ("B", 90)):
        for x, reach in ((8, 0.1), (22, 0.3)):
            b.raw(f'\t(gr_text "I" (at {x} 10 {angle}) (layer "{side}.SilkS" knockout) (uuid "{b.uuid()}") '
                  '(effects (font (size 2.1 2.1) (thickness 0.4))))')
            end = (x, 10 + reach) if angle else (x + reach, 10)
            b.raw(f'\t(gr_line (start {x} 10) (end {end[0]} {end[1]}) (stroke (width 0.05) (type solid)) '
                  f'(layer "{side}.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_edges():
    """KiCad tests the copper edge search radius before the silk clearance."""
    b = Board("silk_edges", rules={"min_silk_clearance": 0.1, "min_copper_edge_clearance": 0},
              dru="""(version 1)
(rule "Track gap" (layer "F.Cu") (condition "A.Type == 'Text' && B.Type == 'Track'")
  (severity error) (constraint silk_clearance (min 0.2mm)))
(rule "Ignore mask" (layer "F.Mask") (condition "B.Type == 'Pad'")
  (severity ignore) (constraint silk_clearance (min 0.5mm)))
(rule "Pad gap" (layer "F.Cu") (condition "B.Type == 'Pad'")
  (severity error) (constraint silk_clearance (min 0.3mm)))
(rule "Tented via" (layer "F.Cu") (condition "B.Type == 'Via'")
  (severity error) (constraint silk_clearance (min 0.2mm)))
""").outline(0, 0, 40, 20)
    for x, y in ((3, 0.04), (6, 0.05), (9, 0.06)):
        b.raw(f'\t(gr_line (start {x} {y}) (end {x+1} {y}) (stroke (width 0.1) (type solid)) '
              f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    for x, y, angle, label in ((15, 0, 90, "I I"), (25, 3, 0, "I\\nI\\n"), (30, 10, 0, "I")):
        b.raw(f'\t(gr_text "{label}" (at {x} {y} {angle}) (layer "F.SilkS") (uuid "{b.uuid()}") '
              '(effects (font (size 1 1) (thickness 0.1))))')
    b.track(30.25, 9, 30.25, 11, 0.1, "F.Cu", "A")
    # Only the first line touches the knockout frame. The other is in the cutout.
    b.raw(f'\t(gr_text "I" (at 10 10) (layer "F.SilkS" knockout) (uuid "{b.uuid()}") '
          '(effects (font (size 2.1 2.1) (thickness 0.4))))')
    for x, end in ((10.25, 11), (10, 10)):
        b.raw(f'\t(gr_line (start {x} 10) (end {end} 10.2) (stroke (width 0.1) (type solid)) '
              f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    # An ignored F.Mask rule suppresses silk_over_copper for the overlapping line (y=15) and
    # blocks the F.Cu Pad gap rule on it; the non-overlapping line (y=16.25, gap 0.15 < 0.3)
    # still reports silk_overlap under Pad gap.
    b.footprint("M1", 5, 15, 0, [("1", "smd", "rect", (0, 0), 0, '(size 2 2) (layers "F.Cu" "F.Mask")')])
    b.raw(f'\t(gr_line (start 4 15) (end 6 15) (stroke (width 0.2) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 4 16.25) (end 6 16.25) (stroke (width 0.2) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # A tented via uses its hole diameter under a custom outer-copper rule:
    # y=15.65 is inside copper+0.2 (0 findings); y=15.35 is inside drill+0.2 (1 finding).
    b.raw(f'\t(via (at 20 15) (size 2.0) (drill 0.4) (layers "F.Cu" "B.Cu") '
          f'(tenting (front yes) (back yes)) (net 1) (uuid "{b.uuid()}"))')
    for y in (15.65, 15.35):
        b.raw(f'\t(gr_line (start 18 {y}) (end 22 {y}) (stroke (width 0.1) (type solid)) '
              f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_mask_ignored():
    """Project-level silk_over_copper ignore skips mask collisions before collidingCompounds."""
    b = Board("silk_mask_ignored", severities={"silk_over_copper": "ignore"},
              dru="""(version 1)
(rule "Front copper silk" (layer "F.Cu") (constraint silk_clearance (min 0.3mm)))
(rule "Back copper silk" (layer "B.Cu") (constraint silk_clearance (min 0.3mm)))
""").outline(0, 0, 30, 20)
    b.net("A")
    b.footprint("P1", 15, 10, 0, [
        ("1", "thru_hole", "rect", (0, 0), 0, '(size 1 1) (drill 0.4) (layers "*.Cu" "*.Mask") (net 1 "A")')])
    for y, layer in ((10.55, "F.SilkS"), (10.70, "F.SilkS"), (10.55, "B.SilkS")):
        b.raw(f'\t(gr_line (start 15 {y}) (end 20 {y}) (stroke (width 0.15) (type solid)) '
              f'(layer "{layer}") (uuid "{b.uuid()}"))')
    return b


def silk():
    """Silkscreen geometry, parent groups, exposed mask layers, extra target layers and area rules."""
    b = Board("silk", rules={"min_silk_clearance": 0.1, "min_copper_edge_clearance": 0.5},
              dru="""(version 1)
(rule "Separate labels" (layer "F.SilkS") (condition "A.Type == 'Text' && B.Type == 'Text'")
  (severity error) (constraint silk_clearance (min 0.3mm)))
(rule "Mask gap" (layer "B.Mask") (constraint silk_clearance (min 0.15mm)))
(rule "Fab gap" (layer "F.Fab") (constraint silk_clearance (min 0.2mm)))
(rule "CrtYd gap" (layer "F.CrtYd") (constraint silk_clearance (min 0.2mm)))
(rule "Paste gap" (layer "F.Paste") (constraint silk_clearance (min 0.25mm)))
(rule "Adhes gap" (layer "F.Adhes") (constraint silk_clearance (min 0.25mm)))
(rule "Silk area mask" (layer "F.Mask") (condition "A.Type == 'Graphic' && A.intersectsArea('Z_SILK')")
  (severity error) (constraint silk_clearance (min 0.45mm)))
(rule "Courtyard mask" (layer "F.Mask") (condition "A.Type == 'Graphic' && A.intersectsCourtyard('CY')")
  (constraint silk_clearance (min 0.45mm)))
""").outline(0, 0, 100, 60)
    b.extra_layers = ('(9 "F.Adhes" user)', '(11 "B.Adhes" user)', '(13 "F.Paste" user)', '(15 "B.Paste" user)')
    stroke = '(stroke (width 0.2) (type solid))'

    def line(x, y, layer="F.SilkS"):
        b.raw(f'\t(gr_line (start {x-1} {y}) (end {x+1} {y}) {stroke} (layer "{layer}") (uuid "{b.uuid()}"))')

    def label(x, y):
        b.raw(f'\t(gr_text "I" (at {x} {y}) (layer "F.SilkS") (uuid "{b.uuid()}") '
              '(effects (font (size 2.1 2.1) (thickness 0.2))))')

    label(10, 10)
    label(10.45, 10)  # the custom text rule
    label(20, 10)
    line(20, 10)
    line(20, 10, "B.SilkS")
    line(30, 10)
    line(30, 10.25)  # two board graphics have the same parent
    for ref, x in (("A", 40), ("B", 40.5)):
        b.footprint(ref, x, 10, 0, [], extra=(
            f'(fp_circle (center 0 0) (end 1 0) {stroke} (fill no) (layer "F.SilkS") (uuid "{b.uuid()}"))\n'
            f'\t\t(fp_line (start 0 -1) (end 0 1) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))'))
    line(50, 0.17)
    line(55, 0.21)
    b.raw(f'\t(gr_circle (center 65 10) (end 67 10) {stroke} (fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    line(67, 10)
    line(78, 10)
    b.raw(f'\t(gr_line (start 78 9) (end 78 11) {stroke} (layer "Margin") (uuid "{b.uuid()}"))')
    b.footprint("Slot", 90, 10, 0, [("", "np_thru_hole", "oval", (0, 0), 0,
                 '(size 2 1) (drill oval 2 1) (layers "*.Cu" "*.Mask")')])
    line(90, 10)
    # The individual pad aperture uses its outer pad shape despite the margin.
    b.footprint("P", 10, 30, 0, [("1", "smd", "rect", (0, 0), 0,
                 '(size 1 1) (layers "F.Cu" "F.Mask") (solder_mask_margin 0.4)'),
                 ("2", "smd", "rect", (10, 0), 0, '(size 1 1) (layers "F.Cu")')])
    line(10, 30)
    line(10, 30.75)
    line(20, 30)
    b.raw(f'\t(via (at 30 30) (size 1) (drill 0.3) (layers "F.Cu" "B.Cu") (tenting (front no) (back yes)) '
          f'(net 0) (uuid "{b.uuid()}"))')
    line(30, 30)
    line(30, 30, "B.SilkS")
    b.raw(f'\t(gr_rect (start 39 29) (end 41 31) {stroke} (fill yes) (layer "F.Mask") (uuid "{b.uuid()}"))')
    label(40, 30)
    line(40, 30)
    b.raw(f'\t(segment (start 49 30) (end 51 30) (width 0.2) (layers "F.Cu" "F.Mask") '
          f'(solder_mask_margin 0.3) (net 0) (uuid "{b.uuid()}"))')
    line(50, 30.4)
    b.footprint("Q", 60, 30, 0, [("1", "smd", "circle", (0, 0), 0, '(size 1 1) (layers "B.Cu" "B.Mask")')])
    line(60, 30.7, "B.SilkS")
    b.raw(f'\t(gr_text_box "I" (start 68 28) (end 72 32) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(effects (font (size 1.2 1.2))))')
    line(68, 30)
    line(70, 30)
    # Extra target layers (F.Fab, F.CrtYd, F.Paste, F.Adhes) and area/courtyard rules.
    b.footprint("T", 10, 46, 0, [
        ("1", "smd", "rect", (14, 0), 0, '(size 1 1) (layers "F.Cu" "F.Paste") (solder_paste_margin -0.2)'),
        ("2", "smd", "rect", (22, 0), 0, '(size 1 1) (layers "F.Cu" "F.Adhes")'),
    ], extra=(
        f'(property "Value" "I" (at 0 0) (layer "F.Fab") (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.15))))\n'
        f'\t\t(property "Hid" "I" (at 0 3) (layer "F.Fab") (hide yes) (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.15))))\n'
        f'\t\t(fp_line (start 4 0) (end 6 0) (stroke (width 0.1) (type solid)) (layer "F.Fab") (uuid "{b.uuid()}"))\n'
        f'\t\t(fp_rect (start 8 -1) (end 10 1) (stroke (width 0.05) (type solid)) (fill no) (layer "F.CrtYd") (uuid "{b.uuid()}"))'))
    line(10, 46)
    line(10, 49)
    b.raw(f'\t(gr_line (start 14 46.25) (end 16 46.25) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 18 47.2) (end 20 47.2) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 24.65 45) (end 24.65 47) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 32.65 45) (end 32.65 47) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # Area condition on F.SilkS matching across to F.Mask, and courtyard condition on CY.
    b.raw(f'\t(zone (net 0) (layer "F.SilkS") (name "Z_SILK") (uuid "{b.uuid()}") (hatch edge 0.5) '
          '(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed)) '
          '(polygon (pts (xy 48 42) (xy 54 42) (xy 54 50) (xy 48 50))))')
    b.footprint("AR", 50, 46, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask")')])
    b.raw(f'\t(gr_line (start 50.85 45) (end 50.85 47) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.footprint("CY", 64, 46, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask")')], extra=(
        f'(fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05) (type solid)) (fill no) (layer "F.CrtYd") (uuid "{b.uuid()}"))'))
    b.raw(f'\t(gr_line (start 64.85 45) (end 64.85 47) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # Rule areas have no physical silk. A pair wholly outside the outline is also skipped.
    b.raw(f'\t(zone (net 0) (layer "F.SilkS") (uuid "{b.uuid()}") (hatch edge 0.5) '
          '(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed)) '
          '(polygon (pts (xy 18 8) (xy 22 8) (xy 22 12) (xy 18 12))))')
    line(110, 20)
    label(110, 20)
    return b


def silk_healed():
    """Positive minimum solder mask web width heals narrow webs before testing silkscreen."""
    b = Board("silk_healed", rules={"min_silk_clearance": 0.1, "min_copper_edge_clearance": 0.5},
              dru="""(version 1)
(rule "Custom front mask" (layer "F.Mask") (condition "A.intersectsArea('Z_HEAL')")
  (severity error) (constraint silk_clearance (min 0.25mm)))
(rule "Ignore back mask" (layer "B.Mask") (severity ignore) (constraint silk_clearance (min 0mm)))
""").outline(0, 0, 80, 40)
    b.mask_setup = "(pad_to_mask_clearance 0.05) (solder_mask_min_width 0.3)"
    stroke = '(stroke (width 0.05) (type solid))'
    # Narrow gap (0.15 mm mask web <= 0.3 mm) heals; wide gap (0.4 mm) stays open.
    b.net("A")
    b.footprint("P", 10, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A")'),
        ("2", "smd", "rect", (1.25, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A")'),
        ("3", "smd", "rect", (5, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A")'),
        ("4", "smd", "rect", (6.5, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A")'),
    ])
    b.raw(f'\t(gr_line (start 10.625 8) (end 10.625 12) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 15.75 8) (end 15.75 12) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # Untented vias heal; tented via has no front mask opening.
    b.raw(f'\t(via (at 24 10) (size 1) (drill 0.4) (layers "F.Cu" "B.Cu") (tenting (front no) (back yes)) (net 1) (uuid "{b.uuid()}"))')
    b.raw(f'\t(via (at 25.25 10) (size 1) (drill 0.4) (layers "F.Cu" "B.Cu") (tenting (front no) (back yes)) (net 1) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 24.625 8) (end 24.625 12) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(via (at 30 10) (size 1) (drill 0.4) (layers "F.Cu" "B.Cu") (tenting (front yes) (back yes)) (net 1) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 30 8) (end 30 12) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # Exposed mask tracks and mask graphics heal; negative pad margin shrinks opening.
    b.raw(f'\t(segment (start 36 9) (end 36 11) (width 0.4) (layers "F.Cu" "F.Mask") (net 1) (uuid "{b.uuid()}"))')
    b.raw(f'\t(segment (start 36.65 9) (end 36.65 11) (width 0.4) (layers "F.Cu" "F.Mask") (net 1) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 36.325 8) (end 36.325 12) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_rect (start 42 9) (end 43 11) (stroke (width 0.1)) (fill yes) (layer "F.Mask") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_rect (start 43.25 9) (end 44.25 11) (stroke (width 0.1)) (fill yes) (layer "F.Mask") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 43.125 8) (end 43.125 12) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.footprint("NEG", 52, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.3) (net 1 "A")'),
    ])
    b.raw(f'\t(gr_line (start 52.25 8) (end 52.25 12) (stroke (width 0.02)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 52.15 8) (end 52.15 12) (stroke (width 0.02)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # Hidden mask text and mask text box contribute to the healed mask polygon.
    b.raw(f'\t(gr_text "H" (at 60 10) (layer "F.Mask") (uuid "{b.uuid()}") (effects (font (size 2 2) (thickness 0.3)) (hide yes)))')
    b.raw(f'\t(gr_line (start 60 8) (end 60 12) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text_box "T" (start 66 9) (end 69 11) (layer "F.Mask") (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.2))))')
    b.raw(f'\t(gr_line (start 67 8) (end 67 12) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # Custom area rule on F.Mask produces both 1-item healed and 2-item individual findings.
    b.raw(f'\t(zone (net 0) (layer "F.SilkS") (name "Z_HEAL") (uuid "{b.uuid()}") (hatch edge 0.5) '
          '(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed)) '
          '(polygon (pts (xy 8 24) (xy 16 24) (xy 16 32) (xy 8 32))))')
    b.footprint("C", 12, 28, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A")')])
    b.raw(f'\t(gr_line (start 12.7 26) (end 12.7 30) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # Back face has an ignored B.Mask rule: no silk_over_copper despite healed openings.
    b.footprint("B", 30, 28, 0, [
        ("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "B.Cu" "B.Mask") (net 1 "A")'),
        ("2", "smd", "rect", (1.25, 0), 0, '(size 1 1) (layers "B.Cu" "B.Mask") (net 1 "A")'),
    ], back=True)
    b.raw(f'\t(gr_line (start 30.625 26) (end 30.625 30) {stroke} (layer "B.SilkS") (uuid "{b.uuid()}"))')
    # Negative pad mask margin past -min(w, h)/2 clamps before healing: pad 1 (-0.8 -> -0.5) still
    # bridges with pad 2 across the 0.3 mm web, catching the silk line between them.
    b.footprint("CLAMP", 50, 28, 0, [
        ("1", "smd", "rect", (0, 0), 0, '(size 1 2) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.8) (net 1 "A")'),
        ("2", "smd", "rect", (0.7, 0), 0, '(size 1 2) (layers "F.Cu" "F.Mask") (solder_mask_margin 0) (net 1 "A")'),
    ])
    b.raw(f'\t(gr_line (start 50.1 27.8) (end 50.1 28.2) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # Filled sharp rect/poly keep their unshrunk interior under negative mask margin (deflated
    # top edge at 27.15); filled circle and rounded rect shrink first (deflated top edge at 27.30).
    b.raw(f'\t(gr_rect (start 56 27) (end 58 29) (stroke (width 0)) (fill yes) (layer "F.Mask") (solder_mask_margin -0.3) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 56.5 27.2) (end 57.5 27.2) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_poly (pts (xy 60 27) (xy 62 27) (xy 62 29) (xy 60 29)) (stroke (width 0)) (fill yes) (layer "F.Mask") (solder_mask_margin -0.3) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 60.5 27.2) (end 61.5 27.2) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_rect (start 64 27) (end 66 29) (stroke (width 0)) (fill yes) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.3) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 64.5 27.2) (end 65.5 27.2) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_circle (center 70 28) (end 71 28) (stroke (width 0)) (fill yes) (layer "F.Mask") (solder_mask_margin -0.3) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 69.5 27.2) (end 70.5 27.2) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_rect (start 73 27) (end 75 29) (radius 0.3) (stroke (width 0)) (fill yes) (layer "F.Mask") (solder_mask_margin -0.3) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 73.5 27.2) (end 74.5 27.2) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # Hidden footprint text, property and text box on F.Mask contribute to the healed mask.
    b.footprint("HID", 20, 35, 0, [], extra="\n\t\t".join([
        f'(fp_text user "MASK" (at 0 0) (layer "F.Mask") (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.2)) (hide yes)))',
        f'(property "UserMask" "MASK" (at 10 0) (layer "F.Mask") (hide yes) (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.2))))',
        f'(fp_text_box "BOX" (start 18 -1) (end 22 1) (layer "F.Mask") (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.2)) (hide yes)))',
    ]))
    b.raw(f'\t(gr_line (start 17 35) (end 23 35) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 27 35) (end 33 35) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 37 35) (end 43 35) {stroke} (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # Filled mask circle whose shrunk radius goes negative (r + half_w = -0.4 mm):
    # KiCad's TransformCircleToPolygon rotates (-0.367 mm, 0) into a positive-area octagon
    # whose deflated flat edge sits at 0.189 mm from the centre (60.15 hits, 60.35 clears).
    b.raw(f'\t(gr_circle (center 60 35) (end 61 35) (stroke (width 0.1) (type solid)) (fill yes) (layer "F.Mask") (solder_mask_margin -1.6) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 60.15 34.95) (end 60.15 35.05) (stroke (width 0.02) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 60.35 34.95) (end 60.35 35.05) (stroke (width 0.02) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_custom_arcs():
    """Silk 1 nm inside, on and 1 nm outside a healed custom opening."""
    b = Board("silk_custom_arcs", rules={"min_silk_clearance": 0.0, "min_copper_edge_clearance": 0.5,
                                         "max_error": 0.005}).outline(0, 0, 40, 30)
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0.25)"
    # Maximum x after KiCad 10.0.9 combines the pad, applies the offset
    # and removes half the web. Use a different arc direction on each face.
    for side, y, angle, anchor, edge in [("F", 10, 0, "circle", 1278880), ("B", 20, 53.9, "rect", 1183391)]:
        start, end = ("0.3 0.3", "1.2 0.4") if side == "F" else ("1.2 0.4", "0.3 0.3")
        body = ('(size 0.4 0.4) (layers "$S.Cu" "$S.Mask") '
                f'(options (clearance outline) (anchor {anchor})) '
                '(primitives (gr_poly (pts (xy -0.5 0.4) (xy 0.5 0.4) '
                '(arc (start 0.5 -0.3) (mid 0 -0.6) (end -0.5 -0.3))) (width 0) (fill yes)) '
                f'(gr_arc (start {start}) (mid 0.8 0.7) (end {end}) (width 0.15)))')
        for i, delta in enumerate((-1, 0, 1), 1):
            x = 10 * i
            b.footprint(f"P{y + i}", x, y, 0, [("1", "smd", "custom", (0, 0), angle, body)], back=side == "B")
            line = x + (edge + 50000 + delta) / 1000000
            b.raw(f'\t(gr_line (start {line:.6f} {y - 2}) (end {line:.6f} {y + 2}) '
                  f'(stroke (width 0.1) (type solid)) (layer "{side}.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_custom_bezier():
    """A silk line crosses the control polygon but misses the cubic."""
    b = Board("silk_custom_bezier", rules={"min_silk_clearance": 0.0, "max_error": 0.005}).outline(0, 0, 40, 30)
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0.25)"
    polygon = ('(gr_poly (pts (xy -0.5 0.4) (xy 0.5 0.4) '
               '(arc (start 0.5 -0.3) (mid 0 -0.6) (end -0.5 -0.3))) (width 0) (fill yes)) ')
    for y, extra in [(10, ""), (20, polygon)]:
        body = ('(size 0.4 0.4) (layers "F.Cu" "F.Mask") (options (anchor circle)) '
                f'(primitives {extra}(gr_curve (pts (xy 0 0) (xy 1 1) (xy 1 2) (xy 2 1)) (width 0.1)))')
        for i, offset in enumerate((1.25, 1.75, 1.85), 1):
            x = 10 * i
            b.footprint(f"P{y + i}", x, y, 0, [("1", "smd", "custom", (0, 0), 0, body)])
            b.raw(f'\t(gr_line (start {x + 0.75} {y + offset}) (end {x + 1.5} {y + offset}) '
                  f'(stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_area_bounds():
    """Only one line lies entirely inside the rule area. The other line crosses its boundary."""
    b = Board("silk_area_bounds", rules={"min_silk_clearance": 0}, dru="""(version 1)
(rule "inside mask" (layer "F.Mask") (condition "A.enclosedByArea('window')")
  (constraint silk_clearance (min 0.6mm)))
""").outline(0, 0, 32, 18)
    b.raw(f'\t(zone (net 0) (layers "F.SilkS") (name "window") (uuid "{b.uuid()}") (hatch edge 0.5) '
          '(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed)) '
          '(polygon (pts (xy 4 6) (xy 28 6) (xy 28 12) (xy 4 12))))')
    for x, end in [(8, 10), (22, 13)]:
        b.footprint(f"P{x}", x, 9, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask")')])
        b.raw(f'\t(gr_line (start {x + 1} 8) (end {x + 1} {end}) (stroke (width 0.1)) '
              f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def mask_inset_shapes():
    """A negative opening margin on both pads changes the collision test for each shape pair."""
    b = Board("mask_inset_shapes", rules={"min_silk_clearance": 0.2}, default_class={"clearance": 0})
    b.outline(0, 0, 50, 30)
    for i, (first, second, angle) in enumerate([("rect", "rect", 0), ("rect", "rect", 45),
                                                ("circle", "circle", 0), ("rect", "circle", 45),
                                                ("oval", "rect", 30), ("oval", "oval", 90)]):
        pads = []
        for net, shape, dx, rotation in [("A", first, 0, angle), ("B", second, 1.4, 0)]:
            size = "2 1" if shape == "oval" else "2 2"
            body = (f'(size {size}) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.2) '
                    f'(net {b.net(net)} "{net}")')
            pads.append((str(len(pads) + 1), "smd", shape, (dx, 0.2 if dx else 0), rotation, body))
        b.footprint(f"S{i}", 8 + 15 * (i % 3), 9 + 12 * (i // 3), 0, pads)
    return b


def mask_arc_pads():
    """The arc collides with the inner rectangle and the rounded border separately."""
    b = Board("mask_arc_pads", rules={"min_silk_clearance": 0.2}, default_class={"clearance": 0.2})
    b.outline(0, 0, 50, 20)
    for i, (shape, y) in enumerate([("rect", 8.4), ("roundrect", 8.2), ("rect", 8.4), ("roundrect", 8.3)]):
        x = 10 + i * 10
        b.arc((x - 1, 10), (x, 9), (x + 1, 10), 0.3, "F.Cu", f"A{i}")
        net = f"B{i}"
        pad = f'(size 1.5 1) (layers "F.Cu" "F.Mask") (net {b.net(net)} "{net}")'
        if shape == "roundrect":
            pad += " (roundrect_rratio 0.25) (solder_mask_margin -0.4)"
        elif i == 2:
            pad += " (solder_mask_margin 0.1)"
        b.footprint(f"P{i}", x, y, 0, [("1", "smd", shape, (0, 0), 0, pad)])
    return b


def silk_circle_inside():
    """KiCad measures the distance from the disc to the nearest side of the mask opening."""
    b = Board("silk_circle_inside", dru="""(version 1)
(rule "mask" (layer "F.Mask") (constraint silk_clearance (min 0.2mm)))
""").outline(0, 0, 40, 20)
    for x, offset in [(10, 0), (20, 1), (30, 1.9)]:
        b.footprint(f"P{x}", x, 10, 0, [("1", "smd", "rect", (0, 0), 0, '(size 4 4) (layers "F.Cu" "F.Mask")')])
        b.raw(f'\t(gr_circle (center {x + offset} 10) (end {x + offset + 0.3:g} 10) '
              f'(stroke (width 0) (type solid)) (fill solid) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_cutout_link():
    """A line from the cutout to the left edge is nearest to one label."""
    b = Board("silk_cutout_link", rules={"min_silk_clearance": 0.1, "min_copper_edge_clearance": 0.5})
    b.outline(0, 0, 20, 20).outline(5, 10, 7, 14)
    for y in (13.4, 6):
        b.raw(f'\t(gr_text "P100" (at 0.95368 {y}) (layer "F.SilkS") (uuid "{b.uuid()}") '
              '(effects (font (size 1 1))))')
    return b


def silk_unjoined_cutout():
    """The crossed polygon prevents KiCad from joining the cutout to the outer edge."""
    b = Board("silk_unjoined_cutout", rules={"min_copper_edge_clearance": 0.5})
    b.outline(0, 0, 30, 20).outline(8, 5, 14, 15)
    b.raw(f'\t(gr_poly (pts (xy 20 5) (xy 24 9) (xy 20 9) (xy 24 5)) '
          f'(stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text "II" (at 8 10) (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(effects (font (size 1 1))))')
    return b


def creep_unflashed_hole():
    """An unflashed round plated hole is a segment with zero length."""
    b = creep_board("creep_unflashed_hole", "(rule gap (constraint creepage (min 2.5mm)))\n",
                    inner=4, rules={"min_groove_width": 0.02})
    b.footprint("P1", 15, 15, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                '(size 0.25 0.25) (drill 0.1) (layers "*.Cu" "*.Mask") '
                f'(net {b.net("A")} "A")')])
    b.track(15, 15, 13, 15, 0.3, "In2.Cu", "A")
    b.footprint("P2", 15.300001, 15, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                '(size 0.8 0.8) (drill 0.4) (layers "*.Cu" "*.Mask") '
                f'(remove_unused_layers yes) (keep_end_layers no) (net {b.net("B")} "B")')])
    return b


def creep_bored_box():
    """A fully backdrilled microvia still extends the bounding box of its net."""
    b = creep_board("creep_bored_box", "(rule gap (constraint creepage (min 2.5mm)))\n",
                    inner=4, rules={"min_groove_width": 0.1})
    b.footprint("H1", 10, 15, 0, [("", "np_thru_hole", "circle", (0, 0), 0,
                                  '(size 0.1 0.1) (drill 0.1) (layers "*.Cu" "*.Mask")')])
    b.track(11.35, 13.85, 11.606276, 14.85, 0.3, "F.Cu", "A")
    b.raw(f'\t(gr_line (start 29 15) (end 31 15) (stroke (width 0.25) (type solid)) '
          f'(layer "B.Cu") (uuid "{b.uuid()}"))')
    b.raw('\t(via micro (at 30 10) (size 0.25) (drill 0.12) (backdrill (size 0.3) (layers "F.Cu" "In4.Cu")) '
          f'(layers "F.Cu" "In1.Cu") (net {b.net("A")}) (uuid "{b.uuid()}"))')
    return b


def silk_cutout():
    """The space between two letters crosses the edge of a cutout."""
    b = Board("silk_cutout", rules={"min_silk_clearance": 0.1, "min_copper_edge_clearance": 0})
    b.outline(0, 0, 50, 30).outline(10, 10, 30, 20)
    b.raw(f'\t(gr_text "I I" (at 20 10 90) (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(effects (font (size 1 1) (thickness 0.1))))')
    return b


def creep_table_labels():
    """The rule name and the net name both need CSV quotes. Test a failing pair and a longer path."""
    b = Board("creep_table_labels", dru='(version 1)\n(rule "phase, gap" (constraint creepage (min 3mm)))\n')
    b.outline(0, 0, 40, 30)
    for x, net in [(10, "A,1"), (12, "B"), (16, "C")]:
        b.track(x, 5, x, 15, 0.2, "F.Cu", net)
    return b


def silk_dimensions():
    """Copper and fabrication dimensions leave the independent silk check active."""
    b = Board("silk_dimensions", rules={"min_silk_clearance": 0}, dru="""(version 1)
(rule "Fab gap" (layer "F.Fab") (constraint silk_clearance (min 0.2mm)))
""").outline(0, 0, 40, 30)
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0.1)"
    for layer, y in (("F.Cu", 4), ("F.Fab", 12)):
        b.raw(f'\t(dimension (type aligned) (layer "{layer}") (uuid "{b.uuid()}") '
              f'(pts (xy 5 {y}) (xy 30 {y})) (height 4) (format (units 2) (precision 2)) '
              '(style (thickness 0.1) (arrow_length 1) (text_position_mode 0) (extension_height 0.5)) '
              f'(gr_text "25" (at 17.5 {y + 4}) (layer "{layer}") (uuid "{b.uuid()}") '
              '(effects (font (size 1 1) (thickness 0.15)))))')
    b.raw(f'\t(gr_circle (center 20 24) (end 22 24) (stroke (width 0.2)) (fill no) '
          f'(layer "F.Mask") (uuid "{b.uuid()}"))')
    for x in (20, 22):
        b.raw(f'\t(gr_line (start {x} 23) (end {x} 25) (stroke (width 0.1)) '
              f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_mask_round_rect():
    """The corner arc, empty centre and a corner reduced to a chord."""
    b = Board("silk_mask_round_rect", rules={"min_silk_clearance": 0}).outline(0, 0, 30, 20)
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0.25)"
    for i, radius in enumerate((1, 0.0005)):
        b.footprint(f"T{i}", 10 + 10 * i, 10, 180, [], extra=(
            f'(fp_rect (start -2 -2) (end 2 2) (radius {radius}) (stroke (width 0.2) (type solid)) '
            f'(fill no) (layers "B.Cu" "B.Mask") (uuid "{b.uuid()}"))'))
    for x, y in ((8.3, 8.3), (8, 8), (10, 10), (18, 8)):
        b.raw(f'\t(gr_line (start {x} {y}) (end {x + 0.05} {y}) (stroke (width 0.05)) '
              f'(layer "B.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_mask_curves():
    """The healed mask follows curved strokes and leaves the interiors of outlines open."""
    b = Board("silk_mask_curves", rules={"min_silk_clearance": 0}).outline(0, 0, 40, 20)
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0.1)"
    for shape in ("gr_arc (start 4 10) (mid 6 8) (end 8 10)",
                  "gr_curve (pts (xy 12 10) (xy 12 6) (xy 16 6) (xy 16 10))",
                  "gr_rect (start 20 8) (end 24 12) (fill no)"):
        b.raw(f'\t({shape} (stroke (width 0.3)) (layer "F.Mask") (uuid "{b.uuid()}"))')
    b.raw(f'\t(arc (start 28 10) (mid 30 8) (end 32 10) (width 0.3) (layers "F.Cu" "F.Mask") (net 0) (uuid "{b.uuid()}"))')
    # Cross the strokes, then test only the chords, control polygon or rectangle interior.
    for x, y in ((6, 8), (14, 7), (22, 8), (30, 8), (6, 10), (14, 6), (22, 10), (30, 10)):
        b.raw(f'\t(gr_line (start {x} {y - 0.3}) (end {x} {y + 0.3}) (stroke (width 0.05)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # One line crosses the curved side. The other is above the opening.
    b.raw(f'\t(gr_poly (pts (xy 34 12) (arc (start 34 10) (mid 36 8) (end 38 10)) (xy 38 12)) '
          f'(fill yes) (stroke (width 0)) (layer "F.Mask") (uuid "{b.uuid()}"))')
    for y in (8, 7):
        b.raw(f'\t(gr_line (start 36 {y - 0.3}) (end 36 {y + 0.3}) (stroke (width 0.05)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_healed_1nm():
    """A 1 nm minimum solder mask web width still runs the healed mask check (half_web == 0,
    no deflation)."""
    b = Board("silk_healed_1nm", rules={"min_silk_clearance": 0.0, "min_copper_edge_clearance": 0.5}).outline(0, 0, 20, 20)
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0.000001)"
    b.net("A")
    b.footprint("P1", 10, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, '(size 2 2) (layers "F.Cu" "F.Mask") (net 1 "A")'),
    ])
    b.raw(f'\t(gr_line (start 9 10) (end 11 10) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_ignore_fallback():
    """Project-ignored silk_over_copper skips F.Mask without blocking a custom silk_clearance
    rule on F.Cu (emits silk_overlap on F.Cu)."""
    b = Board("silk_ignore_fallback",
              rules={"min_silk_clearance": 0.0, "min_copper_edge_clearance": 0.5},
              severities={"silk_over_copper": "ignore", "silk_overlap": "warning"},
              dru='(version 1)\n(rule "Custom silk" (severity error) (constraint silk_clearance (min 0.3mm)))\n'
              ).outline(0, 0, 25, 20)
    b.net("A")
    b.footprint("P1", 10, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A")'),
    ])
    b.raw(f'\t(gr_line (start 10.65 9.5) (end 10.65 10.5) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_mask_hidden():
    """At solder_mask_min_width = 0, KiCad's isInvisibleText skips hidden property and fp_text
    items on F.Mask, but checks hidden fp_text_box, gr_text_box and gr_text items."""
    b = Board("silk_mask_hidden",
              rules={"min_silk_clearance": 0.0, "min_copper_edge_clearance": 0.5}
              ).outline(0, 0, 50, 25)
    b.footprint("HID", 5, 10, 0, [], extra="\n\t\t".join([
        f'(property "UserProp" "P1" (at 0 0) (layer "F.Mask") (hide yes) (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.15))))',
        f'(fp_text user "T1" (at 8 0) (layer "F.Mask") hide (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.15))))',
        f'(fp_text_box "B1" (start 15 -1) (end 17 1) (layer "F.Mask") (border yes) (stroke (width 0.1) (type solid)) (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.15)) (hide yes)))',
    ]))
    b.raw(f'\t(gr_text "G1" (at 29 10) (layer "F.Mask") (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.15)) (hide yes)))')
    b.raw(f'\t(gr_text_box "GB1" (start 36 9) (end 38 11) (layer "F.Mask") (border no) (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.15)) (hide yes)))')
    for x in (5, 13, 21, 29, 37):
        b.raw(f'\t(gr_line (start {x - 1} 10) (end {x + 1} 10) (stroke (width 0.2) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def mask_hidden_text():
    """Hidden property and fp_text items on F.Mask do not form solder_mask_bridge findings at
    mw = 0.2 (DRC_RTREE::Insert skips invisible PCB_FIELD_T), while hidden fp_text_box,
    gr_text_box and gr_text items do."""
    b = Board("mask_hidden_text",
              rules={"min_clearance": 0.0, "min_silk_clearance": 0.0, "min_copper_edge_clearance": 0.5}
              ).outline(0, 0, 60, 25)
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0.2)"
    for x in (10, 20, 30, 40, 50):
        b.track(x - 2, 9.7, x + 2, 9.7, 0.2, "F.Cu", "A")
        b.track(x - 2, 10.3, x + 2, 10.3, 0.2, "F.Cu", "B")
    b.footprint("HID", 10, 10, 0, [], extra="\n\t\t".join([
        f'(property "UserProp" "I" (at 0 0) (layer "F.Mask") (hide yes) (uuid "{b.uuid()}") (effects (font (size 2 2) (thickness 0.3))))',
        f'(fp_text user "I" (at 10 0) (layer "F.Mask") hide (uuid "{b.uuid()}") (effects (font (size 2 2) (thickness 0.3))))',
        f'(fp_text_box "I" (start 19 -1) (end 21 1) (layer "F.Mask") (border yes) (stroke (width 0.2) (type solid)) (uuid "{b.uuid()}") (effects (font (size 1.5 1.5) (thickness 0.2)) (hide yes)))',
    ]))
    b.raw(f'\t(gr_text "I" (at 40 10) (layer "F.Mask") (uuid "{b.uuid()}") (effects (font (size 2 2) (thickness 0.3)) (hide yes)))')
    b.raw(f'\t(gr_text_box "I" (start 49 9) (end 51 11) (layer "F.Mask") (border no) (uuid "{b.uuid()}") (effects (font (size 1.5 1.5) (thickness 0.2)) (hide yes)))')
    return b


def silk_healed_rotbox():
    """Rotated fp_text_box and polygon (pts ...) gr_text_box on F.Mask contribute their rotated
    4-corner polygons (and borders when stroke width >= 0) to the healed solder mask polygon."""
    b = Board("silk_healed_rotbox",
              rules={"min_silk_clearance": 0.0, "min_copper_edge_clearance": 0.5}
              ).outline(0, 0, 60, 30)
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0.2)"
    b.footprint("R45", 15, 15, 45, [], extra=(
        f'(fp_text_box "R" (start -2 -1) (end 2 1) (layer "F.Mask") (border no) (uuid "{b.uuid()}") '
        '(effects (font (size 1 1) (thickness 0.15))))'))
    b.raw(f'\t(gr_line (start 15 15) (end 15.1 15) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 16.0 14.0) (end 16.1 14.0) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 16.5 16.5) (end 16.6 16.5) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text_box "P" (pts (xy 30 13) (xy 33 16) (xy 31 18) (xy 28 15)) (layer "F.Mask") '
          f'(border yes) (stroke (width 0.2) (type solid)) (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.15))))')
    b.raw(f'\t(gr_line (start 30.5 15.5) (end 30.6 15.5) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 32.0 13.0) (end 32.1 13.0) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text_box "NB" (start 45 14) (end 49 16) (layer "F.Mask") (border yes) (uuid "{b.uuid()}") '
          '(effects (font (size 1 1) (thickness 0.4))))')
    b.raw(f'\t(gr_line (start 47 13.92) (end 47.1 13.92) (stroke (width 0.02) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_mask_sme():
    """Combined cross-feature board: custom solder_mask_expansion expands all mask openings for
    healed silk_over_copper (mw = 0.2), bridged_mask ignore suppresses a pad bridge without
    removing its mask opening from silkscreen, hidden mask fields/textboxes and copper text
    coexist cleanly."""
    dru = """(version 1)
(rule "Expand mask" (constraint solder_mask_expansion (opt 0.4mm)))
(rule "Ignore bridge" (condition "A.memberOfFootprint('BR')") (severity ignore) (constraint bridged_mask))
(rule "Silk cu" (layer "F.Cu") (condition "B.Type == 'Text'") (severity error) (constraint silk_clearance (min 0.2mm)))
"""
    b = Board("silk_mask_sme", rules={"min_silk_clearance": 0.0, "min_copper_edge_clearance": 0.5},
              default_class={"clearance": 0}, dru=dru).outline(0, 0, 70, 40)
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0.2)"
    # 1. Pad, via, open track, mask graphic, copper+mask graphic expanded by +0.4 mm.
    b.net("A")
    b.net("B")
    b.footprint("P", 10, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A")')])
    b.raw(f'\t(gr_line (start 10.8 9.5) (end 10.8 10.5) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.via(20, 10, 1.0, 0.4, "A", extra=" (tenting (front no) (back yes))")
    b.raw(f'\t(gr_line (start 20.8 9.5) (end 20.8 10.5) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(segment (start 30 9.5) (end 30 10.5) (width 0.4) (layers "F.Cu" "F.Mask") (net 1) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 30.5 9.5) (end 30.5 10.5) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_rect (start 39.5 9.5) (end 40.5 10.5) (stroke (width 0.1) (type solid)) (fill yes) (layer "F.Mask") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 40.8 9.5) (end 40.8 10.5) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_rect (start 49.5 9.5) (end 50.5 10.5) (stroke (width 0.1) (type solid)) (fill yes) (layers "F.Cu" "F.Mask") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 50.8 9.5) (end 50.8 10.5) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # 2. Bridged pads suppressed by bridged_mask ignore still contribute to healed mask for silkscreen.
    b.footprint("BR", 10, 26, 0, [
        ("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A")'),
        ("2", "smd", "rect", (1.6, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net 2 "B")'),
    ])
    b.raw(f'\t(gr_line (start 10.8 25.5) (end 10.8 26.5) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    # 3. Copper text checked by custom F.Cu silk_clearance rule.
    b.raw(f'\t(gr_text "I" (at 30 26) (layer "F.Cu") (uuid "{b.uuid()}") (effects (font (size 2 2) (thickness 0.2))))')
    b.raw(f'\t(gr_line (start 30.25 25) (end 30.25 27) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def text_comb():
    """A comb of probes crosses each printable ASCII character at two sizes.
    The other probes run just outside the strokes of aligned and marked text."""
    b = Board("text_comb").outline(0, 0, 124, 108)
    for i in range(95):
        for row, size in enumerate((1, 1.6)):
            x, y = 5 + (i % 15) * 8, 5 + (i // 15) * 11 + row * 5
            angle, layer, justify = (0, "F.Cu", "") if not row else (30, "B.Cu", "(justify mirror)")
            char = json.dumps(chr(i + 32))
            b.raw(f'\t(gr_text {char} (at {x} {y} {angle}) (layer "{layer}") (uuid "{b.uuid()}") '
                  f'(effects (font (size {size} {size}) (thickness 0.12)) {justify}))')
            for dx in (0, 0.61 * size):
                b.track(x + dx, y - 1.4, x + dx, y + 1.4, 0.1, layer, "probe")
    for i, h in enumerate(("left", "", "right")):
        for j, v in enumerate(("top", "", "bottom")):
            x, y = 18 + 39 * i, 84 + 9 * j
            b.raw(f'\t(gr_text "~{{IO}}\\nAΩ" (at {x} {y} {i * 45}) (layer "F.Cu") (uuid "{b.uuid()}") '
                  f'(effects (font (size 1.4 1.1) (line_spacing 1.18) (bold yes) (italic yes)) (justify {h} {v})))')
            for dx in (-2.2, -1.1, 0, 1.1, 2.2):
                b.track(x + dx, y - 3.9, x + dx, y + 3.9, 0.12, "F.Cu", "probe")
    return b


def text_copper():
    """Different copper tests start from tracks, pads, zones or graphics."""
    b = Board("text_copper", rules={"min_copper_edge_clearance": 0.4, "min_hole_clearance": 0.5},
              dru="""(version 1)
(rule "No back labels" (layer "B.Cu") (constraint disallow text))
(rule "Label gap" (layer "F.Cu") (condition "A.Type == 'Text'") (constraint clearance (min 0.38mm)))
(rule "Label area" (layer "F.Cu") (condition "A.intersectsArea('no labels')") (constraint disallow text))
""").outline(0, 0, 94, 50)
    style = '(effects (font (size 2.1 2.1) (thickness 0.2)))'
    for x in (0.3, 10, 20, 30, 40, 50, 60, 70, 80):
        b.raw(f'\t(gr_text "I" (at {x} 10) (layer "F.Cu") (uuid "{b.uuid()}") {style})')
    b.track(9, 10, 11, 10, 0.2, "F.Cu", "A").track(20.5, 9, 20.5, 11, 0.2, "F.Cu", "A")
    b.via(30, 10, 0.8, 0.4, "B").via(40.7, 10, 0.6, 0.3, "B")
    b.footprint("P1", 50, 10, 0, [("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu") (net 1 "A")')])
    b.raw(f'\t(gr_line (start 59 10) (end 61 10) (stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid "{b.uuid()}"))')
    pts = "(pts (xy 69 9) (xy 71 9) (xy 71 11) (xy 69 11))"
    b.raw(f'\t(zone (net 1) (net_name "A") (layer "F.Cu") (uuid "{b.uuid()}") (hatch edge 0.5) (connect_pads (clearance 0.2)) '
          f'(min_thickness 0.1) (filled_areas_thickness no) (fill yes) (polygon {pts}) (filled_polygon (layer "F.Cu") {pts}))')
    b.raw(f'\t(zone (net 0) (layer "F.Cu") (name "no labels") (uuid "{b.uuid()}") (hatch edge 0.5) '
          '(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed)) '
          '(polygon (pts (xy 79 9) (xy 81 9) (xy 81 11) (xy 79 11))))')
    b.footprint("T1", 10, 30, 90, [], extra=(
        f'(property "Value" "I" (at 0 0 180) (layer "F.Cu") (uuid "{b.uuid()}") {style})\n'
        f'\t\t(fp_text user "I" (at 0 10 90) (layer "F.Cu") (uuid "{b.uuid()}") {style})\n'
        f'\t\t(fp_text user "I" (at 0 20) (layer "F.Cu") (hide yes) (uuid "{b.uuid()}") {style})'))
    for x in (10, 20, 30, 40, 50, 60):
        b.track(x - 0.4, 30, x + 0.4, 30, 0.2, "F.Cu", "A")
    for x in (40, 50):
        body = (f'"I" (start {x - 3} 28) (end {x + 3} 32) (layer "F.Cu") (uuid "{b.uuid()}") '
                f'(stroke (width 0.2) (type solid)) (margins 0.4 0.4 0.4 0.4) {style}')
        if x == 40:
            b.raw(f'\t(gr_text_box {body})')
        else:
            b.footprint("T2", 0, 0, 0, [], extra=f'(fp_text_box {body})')
        b.track(x - 3, 29, x - 3, 31, 0.2, "F.Cu", "A")
    b.raw(f'\t(gr_text "I" (at 60 30) (layer "B.Cu") (uuid "{b.uuid()}") (effects (font (size 1 1)) (justify mirror)))')
    # Hidden copper text items have no mirror check. The ban still applies.
    b.footprint("T3", 72, 30, 0, [], extra=(
        f'(property "Value" "Hidden" (at 0 0) (layer "B.Cu") (hide yes) (uuid "{b.uuid()}") {style})'))
    b.track(70, 30, 74, 30, 0.2, "B.Cu", "B")
    # An empty overbar discards its node and emits no stroke across the track.
    b.raw(f'\t(gr_text "~{{}}" (at 10 42) (layer "F.Cu") (uuid "{b.uuid()}") {style})')
    b.track(10, 39, 10, 43, 0.2, "F.Cu", "A")
    b.footprint("T4", 24, 42, 0, [], extra=(
        f'(fp_text value "HiddenFp" (at 0 0) (layer "B.Cu") hide (uuid "{b.uuid()}") {style})'))
    b.track(22, 42, 26, 42, 0.2, "B.Cu", "B")
    b.footprint("T5", 36, 42, 0, [], extra=(
        f'(fp_text_box "HiddenFpBox" (start -2 -1) (end 2 1) (layer "B.Cu") (uuid "{b.uuid()}") '
        f'(effects (font (size 1 1) (thickness 0.15)) (hide yes)))'))
    b.raw(f'\t(gr_text_box "HiddenBoardBox" (start 46 41) (end 52 43) (layer "B.Cu") (uuid "{b.uuid()}") '
          f'(effects (font (size 1 1) (thickness 0.15)) (hide yes)))')
    # Hidden text boxes still have copper geometry in KiCad (isInvisibleText checks PCB_FIELD only).
    b.footprint("T6", 62, 42, 0, [], extra=(
        f'(fp_text_box "T" (start -3 -2) (end 3 2) (layer "F.Cu") (border yes) '
        f'(stroke (width 0.2) (type solid)) (margins 0.2 0.2 0.2 0.2) (uuid "{b.uuid()}") '
        f'(effects (font (size 2 2) (thickness 0.2)) (hide yes)))'))
    b.track(60, 42, 64, 42, 0.2, "F.Cu", "A")
    # Two extra spaces each start a blank line in this narrow box.
    b.raw(f'\t(gr_text_box "I   I" (start 82.5 21) (end 85.5 41) (layer "F.Cu") (uuid "{b.uuid()}") '
          f'(stroke (width 0.2) (type solid)) (margins 0.4 0.4 0.4 0.4) {style})')
    for y in (26, 29, 33, 36):
        b.track(83.7, y, 84.3, y, 0.2, "F.Cu", "A")
    return b


def silk_mask_text_error():
    """A mask stroke grows by the project error before KiCad heals the web."""
    b = Board("silk_mask_text_error",
              rules={"min_silk_clearance": 0.0, "min_copper_edge_clearance": 0.5,
                     "max_error": 0.01}).outline(0, 0, 50, 20)
    b.mask_setup += " (solder_mask_min_width 0.2)"
    for x, gap in [(10, 0.001), (20, 0.006), (30, 0.011), (40, 0.02)]:
        b.raw(f'\t(gr_text "I" (at {x} 10) (layer "F.Mask") (uuid "{b.uuid()}") '
              '(effects (font (size 2 2) (thickness 0.2))))')
        line = x + 0.15 + gap
        b.raw(f'\t(gr_line (start {line:g} 9.7) (end {line:g} 10.3) (stroke (width 0.1) (type solid)) '
              f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def text_mixed(healed=False):
    """Keep outline thickness separate from stroke contacts and filled mask boxes."""
    b = Board("text_mixed_healed" if healed else "text_mixed",
              rules={"min_silk_clearance": 0.0, "min_copper_edge_clearance": 0.5},
              dru="""(version 1)
(rule "Box weight" (condition "A.Type == 'Text Box'") (severity warning)
 (constraint text_thickness (min 0.09mm)))
(rule "No copper labels" (layer "F.Cu") (constraint disallow text))
(rule "Label gap" (layer "F.Cu") (condition "B.Type == 'Text Box'") (severity error)
 (constraint silk_clearance (min 0.2mm)))
""").outline(0, 0, 70, 20)
    if healed:
        b.mask_setup += " (solder_mask_min_width 0.2)"
    # In each pair the first box has a thin saved glyph and the second uses strokes.
    for i, layer in enumerate(["F.SilkS", "F.Mask", "F.Cu"]):
        for outline in (True, False):
            x = 10 + i * 20 + (0 if outline else 10)
            face = '(face "FreeMono") ' if outline else ''
            cache = (f' (render_cache "I" 0 (polygon (pts (xy {x} 9) (xy {x}.04 9) '
                     f'(xy {x}.04 11) (xy {x} 11))))') if outline else ''
            b.raw(f'\t(gr_text_box "I" (start {x-2} 8) (end {x+2} 12) (layer "{layer}") '
                  f'(border no) (uuid "{b.uuid()}") (effects (font {face}(size 1 1) (thickness 0.15))){cache})')
            b.raw(f'\t(gr_line (start {x-1} 10) (end {x+1} 10) (stroke (width 0.1) (type solid)) '
                  f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
            if layer == "F.Mask":
                for y, net in [(9.7, "A"), (10.3, "B")]:
                    b.track(x - 1, y, x + 1, y, 0.2, "F.Cu", net)
                # Only the healed mask fills the box outside the glyph.
                b.raw(f'\t(gr_text "I" (at {x+1.5} 10) (layer "F.SilkS") (uuid "{b.uuid()}") '
                      '(effects (font (size 1 1) (thickness 0.15))))')
    return b


def text_mixed_healed():
    return text_mixed(True)


def mask():
    dru = """(version 1)
(rule "exp_pad" (layer "F.Mask") (condition "A.memberOfFootprint('R0')") (constraint solder_mask_expansion (opt 0.25mm)))
(rule "exp_fp" (layer "*.Mask") (condition "A.Type == 'Footprint' && A.Reference == 'R1'") (constraint solder_mask_expansion (opt 0.25mm)))
(rule "exp_fp_r2" (layer "F.Mask") (condition "A.Type == 'Footprint' && A.Reference == 'R2'") (constraint solder_mask_expansion (opt 0.25mm)))
(rule "exp_pad_r2" (layer "F.Mask") (condition "A.memberOfFootprint('R2')") (constraint solder_mask_expansion (opt 0.05mm)))
(rule "exp_r3" (layer "F.Mask") (condition "A.memberOfFootprint('R3')") (constraint solder_mask_expansion (opt 0.25mm)))
(rule "exp_r4" (layer "F.Mask") (condition "A.memberOfFootprint('R4')") (constraint solder_mask_expansion (opt 0.25mm)))
(rule "exp_cu_only" (layer "F.Cu") (condition "A.memberOfFootprint('R5')") (constraint solder_mask_expansion (opt 0.25mm)))
(rule "exp_min_only" (condition "A.memberOfFootprint('R6')") (constraint solder_mask_expansion (min 0.01mm)))
(rule "exp_via" (layer "F.Cu") (condition "A.Type == 'Via' && (A.NetName == 'VA' || A.NetName == 'VB')") (constraint solder_mask_expansion (opt 0.25mm)))
(rule "exp_via_mask" (layer "F.Mask") (condition "A.Type == 'Via' && (A.NetName == 'VC' || A.NetName == 'VD')") (constraint solder_mask_expansion (opt 0.25mm)))
(rule "exp_trk" (layer "F.Cu") (condition "A.Type == 'Track' && (A.NetName == 'TA' || A.NetName == 'TB')") (constraint solder_mask_expansion (opt 0.25mm)))
(rule "exp_mg" (layer "F.Mask") (condition "A.Type == 'Graphic' && A.Width == 0.4mm") (constraint solder_mask_expansion (opt 0.25mm)))
(rule "exp_neg" (condition "A.memberOfFootprint('R8')") (constraint solder_mask_expansion (opt -0.2mm)))
(rule "bm_both" (layer "F.Mask") (condition "A.memberOfFootprint('B0')") (severity ignore) (constraint bridged_mask))
(rule "bm_one" (layer "F.Mask") (condition "A.memberOfFootprint('B1') && A.Pad_Number == '1'") (severity ignore) (constraint bridged_mask))
(rule "bm_warn" (layer "F.Mask") (condition "A.memberOfFootprint('B2')") (severity warning) (constraint bridged_mask))
(rule "bm_front_only" (layer "F.Mask") (condition "A.memberOfFootprint('B3')") (severity ignore) (constraint bridged_mask))
(rule "bm_aperture" (layer "F.Mask") (condition "A.Type == 'Graphic' && A.Width == 0.6mm") (severity ignore) (constraint bridged_mask))
(rule "bm_zone" (condition "A.memberOfFootprint('B5')") (severity ignore) (constraint bridged_mask))
(rule "sliver_noop" (constraint solder_mask_sliver (min 1mm)))
(rule "exp_b6" (layer "B.Mask") (condition "A.memberOfFootprint('B6')") (constraint solder_mask_expansion (opt 0.8mm)))
(rule "exp_b7" (layer "B.Mask") (condition "A.memberOfFootprint('B7')") (constraint solder_mask_expansion (opt 0.8mm)))
(rule "silk_cap" (severity ignore) (constraint silk_clearance (min 0.75mm)))
"""
    b = Board("mask", rules={"solder_mask_to_copper_clearance": 0.05}, default_class={"clearance": 0}, dru=dru)
    b.mask_setup = "(pad_to_mask_clearance 0.05) (solder_mask_min_width 0.1) (tenting front back)"
    b.outline(0, 0, 42, 76)

    def pad(number, x, net, margin="", shape="circle", y=0, rot=0):
        body = f'(size 1 1) (layers "$S.Cu" "$S.Mask") (net {b.net(net)} "{net}") {margin}'
        return number, "smd", shape, (x, y), rot, body

    # At the limit, 10 nm below it, same net, and local exemptions.
    for i, gap in enumerate((1.2, 1.19999, 1.1, 1.1, 1.1)):
        b.footprint(f"P{i}", 4 + 6*i, 5, 0, [pad("1", 0, "A"), pad("2", gap, "A" if i == 2 else "B")],
                    extra=("", "", "", "(attr allow_soldermask_bridges)", '(net_tie_pad_groups "1,2")')[i])
    b.footprint("P5", 4, 11, 0, [pad("1", 0, "A"), pad("2", 1.25, "B", "(solder_mask_margin 0)")],
                back=True, extra="(solder_mask_margin 0.2)")
    b.footprint("P6", 10, 11, 0, [pad("1", 0, "A")])
    b.via(11, 11, 0.8, 0.4, "B", extra=" (tenting (front no) (back yes))")
    b.footprint("P7", 16, 11, 0, [pad("1", 0, "A")])
    b.via(17, 11, 0.8, 0.4, "B")
    b.track(21, 10, 21, 12, 0.2, "F.Cu", "B")
    b.footprint("P8", 21.69, 11, 0, [pad("1", 0, "A")])
    # The opening exposes two nets on its own face. The opposite face has no effect.
    for x, side in ((4, "F"), (12, "B")):
        b.track(x, 17, x, 19, 0.2, side + ".Cu", "A")
        b.track(x+2, 17, x+2, 19, 0.2, side + ".Cu", "B")
        b.raw(f'\t(gr_rect (start {x-1} 17) (end {x+3} 19) (stroke (width 0) (type default)) '
              f'(fill yes) (layer "F.Mask") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text "I" (at 22 18) (layer "B.Mask") (uuid "{b.uuid()}") '
          '(effects (font (size 3 3) (thickness 0.3)) (justify mirror)))')
    for y, net in ((17, "A"), (19, "B")):
        b.track(20, y, 24, y, 0.2, "B.Cu", net)

    # Negative solder-mask margins (limit < 0): rect, rotated rect, roundrect and zones.
    neg = "(solder_mask_margin -0.2)"
    # Touching rects (lim -0.3 -> 0), mixed margins (+0.1/-0.25, lim -0.05 -> 0),
    # X-aligned overlapping rects (0), vertex-0 inside overlapping rects (1).
    b.footprint("N0", 4, 24, 0, [pad("1", 0, "A", neg, "rect"), pad("2", 1, "B", neg, "rect")])
    b.footprint("N1", 10, 24, 0, [pad("1", 0, "A", "(solder_mask_margin 0.1)", "rect"),
                                  pad("2", 1, "B", "(solder_mask_margin -0.25)", "rect")])
    b.footprint("N2", 16, 24, 0, [pad("1", 0, "A", neg, "rect"), pad("2", 0.1, "B", neg, "rect")])
    b.footprint("N3", 22, 24, 0, [pad("1", 0, "A", neg, "rect"), pad("2", 0.1, "B", neg, "rect", y=0.1)])
    # 45-degree rotated rects: touching (0) and vertex-0 inside (1).
    b.footprint("N4", 28, 24, 0, [pad("1", 0, "A", neg, "rect", rot=45),
                                  pad("2", 1.414213, "B", neg, "rect", rot=45)])
    b.footprint("N5", 35, 24, 0, [pad("1", 0, "A", neg, "rect", rot=45),
                                  pad("2", 0, "B", neg, "rect", y=0.2, rot=45)])
    # Roundrect pads (r = 0.25 mm): touching (0) and overlapping past |limit| (1).
    rr = "(roundrect_rratio 0.25) " + neg
    b.footprint("N6", 4, 32, 0, [pad("1", 0, "A", rr, "roundrect"), pad("2", 1, "B", rr, "roundrect")])
    b.footprint("N7", 10, 32, 0, [pad("1", 0, "A", rr, "roundrect"), pad("2", 0.69, "B", rr, "roundrect")])
    # Rect pad (margin -0.25, mask-to-copper 0.05 -> limit -0.2, shrunk box [x-0.3, x+0.3])
    # overlapping a filled zone outside (0) and inside (1) the shrunk box.
    for ref, px, dx in (("N8", 18, 0.45), ("N9", 28, 0.25)):
        b.footprint(ref, px, 32, 0, [pad("1", 0, "A", "(solder_mask_margin -0.25)", "rect")])
        x1, x2, y1, y2 = px + dx, px + 3.5, 31, 33
        pts = f"(xy {x1} {y1}) (xy {x2} {y1}) (xy {x2} {y2}) (xy {x1} {y2})"
        b.raw(f'\t(zone (net {b.net("B")}) (net_name "B") (layer "F.Cu") (uuid "{b.uuid()}") '
              f'(connect_pads (clearance 0)) (min_thickness 0.1) (filled_areas_thickness no) (fill yes) '
              f'(polygon (pts {pts})) (filled_polygon (layer "F.Cu") (pts {pts})))')

    # Custom solder_mask_expansion rules (item 81): precedence, layers, vias, tracks, mask graphics, negative opt.
    b.footprint("R0", 4, 42, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.35, "B", shape="rect")])
    b.footprint("R1", 10, 42, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.35, "B", shape="rect")])
    b.footprint("R2", 16, 42, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.35, "B", shape="rect")])
    b.footprint("R3", 22, 42, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.35, "B", shape="rect")],
                extra="(solder_mask_margin 0.05)")
    b.footprint("R4", 28, 42, 0, [pad("1", 0, "A", "(solder_mask_margin 0)", "rect"),
                                  pad("2", 1.35, "B", "(solder_mask_margin 0)", "rect")],
                extra="(solder_mask_margin 0.25)")
    b.footprint("R5", 34, 42, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.35, "B", shape="rect")])
    b.footprint("R6", 4, 49, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.15, "B", shape="rect")])
    b.via(10, 49, 1.0, 0.5, "VA", extra=" (tenting (front no) (back yes))")
    b.via(11.35, 49, 1.0, 0.5, "VB", extra=" (tenting (front no) (back yes))")
    b.via(16, 49, 1.0, 0.5, "VC", extra=" (tenting (front no) (back yes))")
    b.via(17.35, 49, 1.0, 0.5, "VD", extra=" (tenting (front no) (back yes))")
    b.raw(f'\t(segment (start 22 48) (end 22 50) (width 0.5) (layers "F.Cu" "F.Mask") (net {b.net("TA")}) (uuid "{b.uuid()}"))')
    b.raw(f'\t(segment (start 22.85 48) (end 22.85 50) (width 0.5) (layers "F.Cu" "F.Mask") (net {b.net("TB")}) (uuid "{b.uuid()}"))')
    b.footprint("R7", 27, 49, 0, [pad("1", 0, "A", shape="rect"), pad("2", 2.0, "B", shape="rect")])
    b.raw(f'\t(gr_rect (start 27.8 48.5) (end 28.2 49.5) (stroke (width 0) (type default)) '
          f'(fill yes) (layer "F.Mask") (uuid "{b.uuid()}"))')
    b.footprint("R8", 34, 49, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.0, "B", shape="rect")])

    # Custom bridged_mask rules: both ignored (0), one ignored (1), warning (1 error),
    # wrong face (1), mask aperture ignored alone (0), pad vs zone not ignored (1).
    b.footprint("B0", 4, 58, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.1, "B", shape="rect")])
    b.footprint("B1", 10, 58, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.1, "B", shape="rect")])
    b.footprint("B2", 16, 58, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.1, "B", shape="rect")])
    b.footprint("B3", 22, 58, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.1, "B", shape="rect")], back=True)
    b.footprint("B4", 27, 58, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.5, "B", shape="rect")])
    b.raw(f'\t(gr_rect (start 27.45 57.5) (end 28.05 58.5) (stroke (width 0) (type default)) '
          f'(fill yes) (layer "F.Mask") (uuid "{b.uuid()}"))')
    b.footprint("B5", 34, 58, 0, [pad("1", 0, "A", shape="rect")])
    pts = "(xy 34.52 57) (xy 38 57) (xy 38 59) (xy 34.52 59)"
    b.raw(f'\t(zone (net {b.net("B")}) (net_name "B") (layer "F.Cu") (uuid "{b.uuid()}") '
          f'(connect_pads (clearance 0)) (min_thickness 0.1) (filled_areas_thickness no) (fill yes) '
          f'(polygon (pts {pts})) (filled_polygon (layer "F.Cu") (pts {pts})))')
    # B.Mask-only solder_mask_expansion with silk_clearance raising m_largestClearance to 0.75 mm:
    # B6 diagonal bbox gap 0.60 < 0.75 but Euclidean gap 0.8485 > 0.75 (0 findings);
    # B7 horizontal gap 0.70 > 0.60 (without silk_cap) and < 0.75 (with silk_cap) -> 1 finding.
    b.footprint("B6", 4, 66, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.6, "B", shape="rect", y=1.6)], back=True)
    b.footprint("B7", 14, 66, 0, [pad("1", 0, "A", shape="rect"), pad("2", 1.7, "B", shape="rect")], back=True)
    return b


def mask_silk_pro():
    """Project min_silk_clearance raises m_largestClearance for B.Mask-only expansion rules."""
    dru = '(version 1)\n(rule "bmask_exp" (layer "B.Mask") (constraint solder_mask_expansion (opt 0.6mm)))\n'
    b = Board("mask_silk_pro", rules={"solder_mask_to_copper_clearance": 0.0, "min_silk_clearance": 0.5},
              default_class={"clearance": 0}, dru=dru)
    b.mask_setup = "(pad_to_mask_clearance 0.05) (solder_mask_min_width 0.1)"
    b.outline(0, 0, 30, 20)

    def pad(number, x, net, y=0):
        return number, "smd", "rect", (x, y), 0, f'(size 1 1) (layers "$S.Cu" "$S.Mask") (net {b.net(net)} "{net}")'

    # S0: horizontal gap 0.40 < 0.50 (min_silk_clearance) -> 1 bridge (0 without min_silk_clearance).
    b.footprint("S0", 6, 8, 0, [pad("1", 0, "A"), pad("2", 1.4, "B")], back=True)
    # S1: diagonal bbox gap 0.40 < 0.50, Euclidean gap 0.5657 > 0.50 -> 0 bridges (QueryColliding).
    b.footprint("S1", 18, 8, 0, [pad("1", 0, "A"), pad("2", 1.4, "B", y=1.4)], back=True)
    return b


def mask_neg_and_text():
    """Negative-margin broad phase bound (m_largestClearance) and hidden mask text boxes."""
    b = Board("mask_neg_and_text", rules={"min_silk_clearance": 0.2}, default_class={"clearance": 0})
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0)"
    b.outline(0, 0, 50, 30)
    # Negative-margin rect (-0.9) vs circle (-0.2): limit -1.1 mm, |limit+r| = 0.9 mm.
    # m_largestClearance = 0.2 mm from min_silk_clearance:
    # - M0: gap 0.15 mm < 0.2 mm -> collides (1 finding).
    # - M1: diagonal bbox dx=dy=0.1 <= 0.2 mm but Euclidean gap 0.2243 mm > 0.2 mm -> 0 findings.
    b.footprint("M0", 8, 8, 0, [
        ("1", "smd", "rect", (0, 0), 0, f'(size 2 2) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.9) (net {b.net("A")} "A")'),
        ("2", "smd", "circle", (1.35, 0), 0, f'(size 0.4 0.4) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.2) (net {b.net("B")} "B")'),
    ])
    b.footprint("M1", 22, 8, 0, [
        ("1", "smd", "rect", (0, 0), 0, f'(size 2 2) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.9) (net {b.net("A")} "A")'),
        ("2", "smd", "circle", (1.3, 1.3), 0, f'(size 0.4 0.4) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.2) (net {b.net("B")} "B")'),
    ])
    # Hidden fp_text_box on F.Mask bridges two copper-only pads (1 finding).
    b.footprint("H0", 8, 20, 0, [
        ("1", "smd", "rect", (0, 0), 0, f'(size 2 2) (layers "F.Cu") (net {b.net("A")} "A")'),
        ("2", "smd", "rect", (4, 0), 0, f'(size 2 2) (layers "F.Cu") (net {b.net("B")} "B")'),
    ], extra=(f'(fp_text_box "M" (start 0 -0.5) (end 4 0.5) (layer "F.Mask") (border yes) '
              f'(stroke (width 0.3) (type solid)) (margins 0.2 0.2 0.2 0.2) (uuid "{b.uuid()}") '
              f'(effects (font (size 1 1) (thickness 0.2)) (hide yes)))'))
    # Hidden gr_text_box on F.Mask bridges two copper-only pads (1 finding).
    b.footprint("H1", 22, 20, 0, [
        ("1", "smd", "rect", (0, 0), 0, f'(size 2 2) (layers "F.Cu") (net {b.net("A")} "A")'),
        ("2", "smd", "rect", (4, 0), 0, f'(size 2 2) (layers "F.Cu") (net {b.net("B")} "B")'),
    ])
    b.raw(f'\t(gr_text_box "M" (start 22 19.5) (end 26 20.5) (layer "F.Mask") (border yes) '
          f'(stroke (width 0.3) (type solid)) (margins 0.2 0.2 0.2 0.2) (uuid "{b.uuid()}") '
          f'(effects (font (size 1 1) (thickness 0.2)) (hide yes)))')
    # Hidden property (PCB_FIELD) on F.Mask is skipped by KiCad (0 findings).
    b.footprint("H2", 36, 20, 0, [
        ("1", "smd", "rect", (0, 0), 0, f'(size 2 2) (layers "F.Cu") (net {b.net("A")} "A")'),
        ("2", "smd", "rect", (4, 0), 0, f'(size 2 2) (layers "F.Cu") (net {b.net("B")} "B")'),
    ], extra=(f'(property "Value" "MMMMM" (at 2 0 0) (layer "F.Mask") (hide yes) (uuid "{b.uuid()}") '
              f'(effects (font (size 1.5 1.5) (thickness 0.3))))'))
    return b


def mask_ignored_silk_dru():
    """An ignored custom silk_clearance rule still expands KiCad's m_largestClearance via QueryWorstConstraint."""
    dru = '(version 1)\n(rule "ign_silk" (severity ignore) (constraint silk_clearance (min 2mm)))\n'
    b = Board("mask_ignored_silk_dru", rules={"min_silk_clearance": 0}, default_class={"clearance": 0}, dru=dru)
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0)"
    b.outline(0, 0, 40, 20)
    b.footprint("M1", 15, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, f'(size 2 2) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.9) (net {b.net("A")} "A")'),
        ("2", "smd", "circle", (1.3, 1.3), 0, f'(size 0.4 0.4) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.2) (net {b.net("B")} "B")'),
    ])
    return b


def mask_noncopper_shape():
    """Non-copper gr_line/fp_line shapes fold pad_to_mask_clearance into KiCad's m_largestClearance."""
    b = Board("mask_noncopper_shape", rules={"min_silk_clearance": 0}, default_class={"clearance": 0})
    b.mask_setup = "(pad_to_mask_clearance 0.8) (solder_mask_min_width 0)"
    b.raw(f'\t(gr_line (start 0 0) (end 5 0) (stroke (width 0.15) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.footprint("M1", 15, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, f'(size 2 2) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.9) (net {b.net("A")} "A")'),
        ("2", "smd", "circle", (1.3, 1.3), 0, f'(size 0.4 0.4) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.2) (net {b.net("B")} "B")'),
    ], extra=(f'(fp_line (start -5 -5) (end 5 -5) (stroke (width 0.15) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))'))
    return b


def mask_track_margin():
    """A single-layer B.Cu track with (solder_mask_margin ...) expands KiCad's m_largestClearance on F.Mask."""
    b = Board("mask_track_margin", rules={"min_silk_clearance": 0}, default_class={"clearance": 0})
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0)"
    b.raw(f'\t(segment (start 25 10) (end 30 10) (width 0.2) (layer "B.Cu") (solder_mask_margin 1.0) (net 0) (uuid "{b.uuid()}"))')
    b.footprint("M1", 15, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, f'(size 2 2) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.9) (net {b.net("A")} "A")'),
        ("2", "smd", "circle", (1.3, 1.3), 0, f'(size 0.4 0.4) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.2) (net {b.net("B")} "B")'),
    ])
    return b


def mask_arc_margin():
    """A single-layer F.Cu arc with (solder_mask_margin ...) expands KiCad's m_largestClearance."""
    b = Board("mask_arc_margin", rules={"min_silk_clearance": 0}, default_class={"clearance": 0})
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0)"
    b.raw(f'\t(arc (start 25 10) (mid 27 12) (end 29 10) (width 0.2) (layer "F.Cu") (solder_mask_margin 1.0) (net 0) (uuid "{b.uuid()}"))')
    b.footprint("M1", 15, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, f'(size 2 2) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.9) (net {b.net("A")} "A")'),
        ("2", "smd", "circle", (1.3, 1.3), 0, f'(size 0.4 0.4) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.2) (net {b.net("B")} "B")'),
    ])
    return b


def _mask_sme_pair(b):
    b.mask_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0)"
    b.footprint("M1", 10, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, f'(size 2 2) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.9) (net {b.net("A")} "A")'),
        ("2", "smd", "circle", (1.55, 1.55), 0, f'(size 0.4 0.4) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.2) (net {b.net("B")} "B")'),
    ])


def mask_other_gr_sme():
    """A custom solder_mask_expansion rule matching a gr_line on F.Fab widens KiCad's m_largestClearance."""
    dru = '(version 1)\n(rule "big" (layer "F.Fab") (constraint solder_mask_expansion (opt 1mm)))\n'
    b = Board("mask_other_gr_sme", rules={"min_silk_clearance": 0}, default_class={"clearance": 0}, dru=dru)
    _mask_sme_pair(b)
    b.raw(f'\t(gr_line (start 20 20) (end 22 20) (stroke (width 0.1) (type solid)) (layer "F.Fab") (uuid "{b.uuid()}"))')
    return b


def mask_other_fp_sme():
    """A custom solder_mask_expansion rule matching a footprint fp_line on F.SilkS widens KiCad's m_largestClearance."""
    dru = '(version 1)\n(rule "big" (layer "F.SilkS") (constraint solder_mask_expansion (opt 1mm)))\n'
    b = Board("mask_other_fp_sme", rules={"min_silk_clearance": 0}, default_class={"clearance": 0}, dru=dru)
    _mask_sme_pair(b)
    b.footprint("S1", 20, 20, 0, [],
                extra=f'(fp_line (start 0 0) (end 2 0) (stroke (width 0.1) (type solid)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def mask_user_group():
    """Only the grouped drawing on User.1 increases the mask search distance."""
    b = Board("mask_user_group", rules={"min_silk_clearance": 0}, default_class={"clearance": 0},
              dru="""(version 1)
(rule "wide" (layer "User.1") (condition "A.memberOfGroup('wide') && A.Shape == 'Segment' && A.Width == 0mm") (constraint solder_mask_expansion (opt 1mm)))
""")
    b.extra_layers = ('(39 "User.1" user)',)
    _mask_sme_pair(b)
    first, second = b.uuid(), b.uuid()
    b.footprint("S1", 20, 20, 0, [], extra="\n\t\t".join([
        f'(fp_line (start 0 0) (end 2 0) (stroke (width 0.1) (type solid)) (layer "User.1") (uuid "{first}"))',
        f'(fp_line (start 0 1) (end 2 1) (stroke (width 0.1) (type solid)) (layer "User.1") (uuid "{second}"))',
        f'(group "wide" (uuid "{b.uuid()}") (members "{second}"))']))
    return b


def mask_user_lines():
    """Only the second placed line widens the mask search."""
    b = Board("mask_user_lines", rules={"min_silk_clearance": 0}, default_class={"clearance": 0},
              dru="""(version 1)
(rule "wide" (layer "User.1") (condition "A.Start_X > 21mm && A.Line_Width == 0.31mm") (constraint solder_mask_expansion (opt 1mm)))
""")
    b.extra_layers = ('(39 "User.1" user)',)
    _mask_sme_pair(b)
    b.footprint("S1", 20, 20, 45, [], extra="\n\t\t".join([
        f'(fp_line (start 0 0) (end 1 0) (stroke (width 0.1) (type solid)) (layer "User.1") (uuid "{b.uuid()}"))',
        f'(fp_line (start 2 0) (end 4 0) (stroke (width 0.31) (type dash)) (layer "User.1") (uuid "{b.uuid()}"))']))
    return b


def mask_user_turn():
    """A footprint rectangle at 45 degrees becomes a polygon with zero Width."""
    b = Board("mask_user_turn", rules={"min_silk_clearance": 0}, default_class={"clearance": 0},
              dru="""(version 1)
(rule "turn" (layer "User.1") (condition "A.Shape == 'Polygon' && A.Width == 0mm") (constraint solder_mask_expansion (opt 1mm)))
""")
    b.extra_layers = ('(39 "User.1" user)',)
    _mask_sme_pair(b)
    b.footprint("S1", 20, 20, 45, [],
                extra=f'(fp_rect (start 1 1) (end 3 3) (stroke (width 0.1) (type solid)) (fill no) (layer "User.1") (uuid "{b.uuid()}"))')
    return b


def mask_edge_sme():
    """A custom solder_mask_expansion rule matching an Edge.Cuts gr_line widens KiCad's m_largestClearance."""
    dru = '(version 1)\n(rule "big" (layer "Edge.Cuts") (constraint solder_mask_expansion (opt 1mm)))\n'
    b = Board("mask_edge_sme", rules={"min_silk_clearance": 0}, default_class={"clearance": 0}, dru=dru)
    _mask_sme_pair(b)
    b.raw(f'\t(gr_line (start 0 0) (end 30 0) (stroke (width 0.1) (type solid)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    return b


def mask_local_beats_sme():
    """Explicit local solder_mask_margin overrides on gr_line, track and arc beat custom solder_mask_expansion rules."""
    dru = '(version 1)\n(rule "big" (constraint solder_mask_expansion (opt 1mm)))\n'
    b = Board("mask_local_beats_sme", rules={"min_silk_clearance": 0}, default_class={"clearance": 0}, dru=dru)
    _mask_sme_pair(b)
    b.raw(f'\t(gr_line (start 20 20) (end 22 20) (stroke (width 0.1) (type solid)) (layer "F.Fab") (solder_mask_margin -0.5) (uuid "{b.uuid()}"))')
    b.raw(f'\t(segment (start 25 10) (end 30 10) (width 0.2) (layer "B.Cu") (solder_mask_margin -0.5) (net 0) (uuid "{b.uuid()}"))')
    b.raw(f'\t(arc (start 25 15) (mid 27 17) (end 29 15) (width 0.2) (layer "F.Cu") (solder_mask_margin -0.5) (net 0) (uuid "{b.uuid()}"))')
    return b


def mask_track_arc_sme():
    """A custom solder_mask_expansion rule on a single-layer B.Cu track widens KiCad's m_largestClearance."""
    dru = '(version 1)\n(rule "big" (layer "B.Cu") (condition "A.Type == \'Track\'") (constraint solder_mask_expansion (opt 1mm)))\n'
    b = Board("mask_track_arc_sme", rules={"min_silk_clearance": 0}, default_class={"clearance": 0}, dru=dru)
    _mask_sme_pair(b)
    b.raw(f'\t(segment (start 25 10) (end 30 10) (width 0.2) (layer "B.Cu") (net 0) (uuid "{b.uuid()}"))')
    return b


def text_properties():
    """Both bounds can fail. A rule that names only a disabled layer cannot apply."""
    b = Board("text_properties", dru="""(version 1)
(rule "props" (condition "A.Type == 'Text' && A.Width == 0.6mm && A.Height == 0.9mm && A.Bold && A.Knockout && !A.Mirrored && A.Thickness == 0.12mm")
  (constraint text_height (max 0.8mm)))
(rule "exists" (condition "A.existsOnLayer('B.SilkS')") (constraint text_thickness (max 0.1mm)))
(rule "both" (layer "F.Fab") (constraint text_height (min 1mm) (max 0.4mm)))
(rule "off" (layer "User.1") (constraint text_height (min 3mm)))
""")
    b.outline(0, 0, 50, 50)
    for i, layer in enumerate(["B.SilkS", "F.Fab", "User.1"]):
        b.raw(f'(gr_text "P" (at {5 + i * 5} 5) (layer "{layer}" knockout) (uuid "{b.uuid()}") '
              '(effects (font (size 0.9 0.6) (bold yes))))')
    b.raw(f'(dimension (type center) (layer "B.SilkS") (uuid "{b.uuid()}") '
          '(pts (xy 20 20) (xy 24 20)) (style (thickness 0.1) (arrow_length 1) (text_position_mode 0)))')
    b.footprint("T1", 35, 35, 0, [], extra=(
        f'(property "Value" "" (at 0 2) (layer "F.Fab") (uuid "{b.uuid()}"))\n'
        f'\t\t(property "Label" "X" (at 0 0) (layer "B.SilkS") (uuid "{b.uuid()}"))'))
    return b


def glyph_inscribed():
    """A 1 nm minimum leaves the cached outlines unshifted for the topology test."""
    b = Board("glyph_inscribed", dru="""(version 1)
(rule glyph (layer "F.Fab") (constraint text_thickness (min 0.000001mm)))
""")
    b.outline(0, 0, 24, 14)
    for x, inset in [(5, 0), (15, 0.1)]:
        outer = f"(pts (xy {x} 5) (xy {x + 4} 5) (xy {x + 4} 9) (xy {x} 9))"
        hole = f"(pts (xy {x} 9) (xy {x + 4 - inset} 5.4) (xy {x + 0.4} {5 + inset}))"
        b.raw(f'\t(gr_text_box "O" (start {x - 1} 4) (end {x + 5} 10) (layer "F.Fab") (uuid "{b.uuid()}") '
              '(effects (font (face "FreeMono") (size 1 1) (thickness 0.2))) '
              f'(render_cache "O" 0 (polygon {outer} {hole})))')
    return b


def glyph_angles():
    """KiCad compares the saved angle before it normalises the angle for drawing."""
    b = Board("glyph_angles", rules={"min_text_height": 0.75, "min_text_thickness": 0.3})
    b.outline(0, 0, 60, 65)
    for x, text in [(5, "I"), (30, "I I")]:
        for y, angle, saved in [(4, 0, 0), (17, 0, 360), (30, 360, 0), (43, 360, 360)]:
            pts = " ".join(f"(xy {x + dx} {y + dy})" for dx, dy in [(3, 3), (6, 3), (6, 6), (3, 6)])
            b.raw(f'\t(gr_text_box "{text}" (start {x} {y}) (end {x + 20} {y + 10}) (angle {angle}) '
                  f'(layer "F.SilkS") (uuid "{b.uuid()}") (effects (font (face "Arial") (size 1 1))) '
                  f'(render_cache "{text}" {saved} (polygon (pts {pts}))))')
    b.raw(f'\t(gr_text "I" (at 10 58 37) (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(effects (font (face "Arial") (size 1 1))))')
    return b


def text_pad_fields():
    """Resolve a pad reference through a footprint and through its UUID."""
    b = Board("text_pad_fields", severities={"unresolved_variable": "warning"})
    b.outline(0, 0, 100, 65)
    uid = b.uuid()
    net = b.net("/bus/CLK")
    body = f'(size 1 1) (layers "F.Cu") (net {net} "/bus/CLK") (pinfunction "Clock")'
    b.footprint("U1", 10, 20, 0, [("1", "smd", "rect", (0, 0), 0, body)], uid=uid)
    for i, value in enumerate((
            "${U1:FOOTPRINT_LIBRARY} ${U1:FOOTPRINT_NAME}",
            "${U1:NET_NAME(1)} ${U1:SHORT_NET_NAME(1)}",
            "${U1:PIN_NAME(1)} ${U1:NET_CLASS(1)}",
            f"${{{uid}:NET_NAME(1)}}",
            f"${{{uid}:NET_NAME(2)}}",
            "${KICAD10_3DMODEL_DIR} ${KICAD10_SYMBOL_DIR} ${KICAD10_FOOTPRINT_DIR}",
            "${KICAD10_UNKNOWN_DIR}",
            "${KICAD10_TEMPLATE_DIR} ${KICAD_USER_TEMPLATE_DIR} ${KICAD10_DESIGN_BLOCK_DIR}",
            "${OLD_KISYS3DMOD_DIR} ${KIPRJMOD.} ${KICAD9_SYMBOL_DIR.}")):
        b.raw(f'\t(gr_text "{value}" (at 45 {5 + i * 7}) (layer "F.Fab") (uuid "{b.uuid()}"))')
    return b


def rule_file_units():
    """An invalid unit rejects the whole file, including an earlier valid rule."""
    b = Board("rule_file_units", rules={"min_track_width": 0.25}, dru="""(version 1)
(rule good (constraint track_width (min 0.4mm)))
(rule angle (constraint track_angle (min 30mm)))
(rule count (constraint via_count (max 2mm)))
(rule time (constraint track_width (min 1fs)))
(rule large (constraint diff_pair_uncoupled (max 3000mm)))
(rule missing (constraint track_width (min ${UNKNOWN})))
(rule duplicate (constraint hole_size (min 0.5mm)) (constraint hole (min 0.6mm)))
""")
    b.outline(0, 0, 40, 30)
    b.track(4, 5, 14, 5, 0.2, "F.Cu", "N1")
    b.track(4, 10, 14, 10, 0.3, "F.Cu", "N2")
    return b


def physical_drawings():
    """Disallow objects enclosed in a user area and check curved copper graphics."""
    b = Board("physical_drawings", dru="""(version 1)
(rule mask (layer "B.Mask") (constraint physical_clearance (min 0.2mm)))
(rule body (layer F.Cu) (constraint physical_clearance (min 0.2mm)))
(rule inside (layer F.Fab) (condition "A.enclosedByArea('label')") (constraint disallow graphic))
""")
    b.stackup = "\t\t(tenting front)\n"
    b.via(45, 15, 0.6, 0.3, "MASK")
    b.raw(f'\t(gr_line (start 43 15.5) (end 47 15.5) (stroke (width 0.1) (type default)) '
          f'(layers "B.Cu" "B.Mask") (uuid "{b.uuid()}"))')
    b.outline(0, 0, 70, 40)
    b.raw(f'\t(zone (net 0) (name "label") (layer "F.Fab") (uuid "{b.uuid()}") '
          '(keepout (tracks allowed)) (polygon (pts (xy 4 4) (xy 14 4) (xy 14 14) (xy 4 14))))')
    for y in (7, 14):
        b.raw(f'\t(gr_line (start 6 {y}) (end 10 {y}) (stroke (width 0.2)) (layer "F.Fab") (uuid "{b.uuid()}"))')
    for shape in ("arc (start 20 10) (mid 25 5) (end 30 10)",
                  "curve (pts (xy 20 20) (xy 24 22) (xy 26 22) (xy 30 20))",
                  "line (start 23 4.7) (end 27 4.7)"):
        b.raw(f'\t(gr_{shape} (stroke (width 0.15) (type default)) (layer "F.Cu") (uuid "{b.uuid()}"))')
    return b


def rule_file_selectors():
    """A malformed selector prevents even an independent rule from taking effect."""
    b = Board("rule_file_selectors", dru="""(version 1)
(rule good (constraint track_width (min 0.4mm)))
(rule wrong_layer (condition "L.Type == 'Track'") (constraint track_width (min 1mm)))
(rule missing_target (condition "A.intersectsArea()") (constraint disallow track))
(rule unknown_item (condition "C.NetName == 'N1'") (constraint disallow track))
(rule unqualified (condition "hasNetclass('Default')") (constraint disallow track))
(rule invalid (condition "A.Type == 'Track'") (select F.Cu) (constraint disallow track))
""")
    b.outline(0, 0, 40, 30)
    b.track(4, 5, 14, 5, 0.2, "F.Cu", "N1")
    return b


def drawing_context():
    """A nested project name and rules that need unavailable values or geometry."""
    b = Board("drawing_context", dru="""(version 1)
(rule path (condition "A.NetName == '${FILEPATH}'") (constraint disallow track))
(rule mark (layer "F.Fab") (condition "A.Type == 'Text' && A.intersectsArea('panel')") (constraint disallow text))
(rule textgap (layer "B.Fab") (condition "A.Type == 'Text'") (constraint physical_clearance (min 0.25mm)))
""")
    b.text_variables = {"drawing_context": "panel"}
    b.outline(0, 0, 70, 40)
    b.raw(f'\t(zone (net 0) (name "panel") (layer "F.Fab") (uuid "{b.uuid()}") '
          '(keepout (tracks allowed)) (polygon (pts (xy 4 4) (xy 14 4) (xy 14 14) (xy 4 14))))')
    for i, value in enumerate(("${${PROJECTNAME}}", "${LAYER} @{1+2}")):
        b.raw(f'\t(gr_text "{value}" (at 45 {10 + i * 10}) (layer "F.Fab") (uuid "{b.uuid()}"))')
    b.track(5, 20, 15, 20, 0.2, "F.Cu", "N1")
    return b


def text_stacked_pins():
    """Check escaped text and references to pads that share one symbol pin."""
    b = Board("text_stacked_pins")
    b.outline(0, 0, 100, 50)
    b.symbols = [{"reference": "U1", "footprint": "hyperdrc:U1", "value": "Bus",
                  "pins": [("[A1-A3,B]", "BUS"), ("C", "OUT")]}]
    pads = []
    for i, number in enumerate(("A1", "A2", "A3", "B", "C")):
        net = "OUT" if number == "C" else "BUS"
        body = '(size 1 1) (layers "F.Cu") (net %d "%s")' % (b.net(net), net)
        pads.append((number, "smd", "rect", (i * 3, 0), 0, body))
    b.footprint("U1", 30, 12, 0, pads, extra=(
        f'(property "Value" "Bus" (at 0 3) (layer "F.Fab") (uuid "{b.uuid()}"))\n'
        f'\t\t(fp_text user "${{NET_NAME(A2)}} ${{NET_NAME(B)}}" (at 0 6) (layer "F.Fab") (uuid "{b.uuid()}"))'))
    b.track(30, 12, 39, 12, 0.25, "F.Cu", "BUS")
    for y, value in enumerate((
            "{dblquote}{quote}{lt}{gt}{backslash}{slash}{bar}{comma}{colon}{space}${U1:VALUE}",
            "~{A{space}B} {tab}{return}{dollar}{brace}U1:NET_NAME(A1)}",
            "${U1:NET_NAME(C)} {unknown} {open",
            "{dollar}{MISSING}")):
        b.raw(f'\t(gr_text "{value}" (at 40 {25 + 5 * y}) (layer "F.Fab") (uuid "{b.uuid()}"))')
    return b


def rule_file_incomplete():
    """An incomplete rule file disables all its rules. The project minimum still applies."""
    b = Board("rule_file_incomplete", rules={"min_track_width": 0.25}, dru="""(rule width (constraint track_width (min 0.4mm)))
(version 1)
(rule (constraint clearance (min 1mm)))
(rule gap (layer) (constraint physical_clearance (required 0.3mm)))
(rule text (condition) (severity notice) (constraint disallow other))
(rule no_type (constraint))
(rule unknown (constraint new_check (min 0.2mm)))
(rule check (constraint assertion))
(rule quote (condition "A.Layer == 'F.Cu") (constraint disallow track))
(rule extra (condition "A.Locked ; true") (constraint disallow via))
(rule bad_char (condition "A.Locked ? true") (constraint disallow graphic))
(rule selector (condition "AB.Type == 'Pad'") (constraint disallow pad))
(rule name (condition "C.Locked") (constraint disallow text))
(rule property (condition "A.Barcode_Type == 'test'") (constraint disallow graphic))
(rule function (condition "A.isStackedVia()") (constraint disallow via))
(rule invalid stray (constraint track_width (min 0.6mm)))
(unknown)
stray
""")
    b.outline(0, 0, 40, 30)
    b.track(4, 5, 14, 5, 0.2, "F.Cu", "N1")
    b.track(4, 10, 14, 10, 0.3, "F.Cu", "N2")
    return b


def text_variables():
    """One finding per marker, or one for all missing variables in a text item."""
    b = Board("text_variables", severities={"unresolved_variable": "warning"})
    b.text_variables = {"LABEL": "${COMPANY}", "KEY": "LABEL", "OPEN": "${MISSING}", "EMPTY": "", "B.Cu": "BACK_OK"}
    b.outline(0, 0, 160, 100)
    b.raw('\t(title_block (title "Test") (company "HyperDRC") (comment 1 "First"))')
    rect_uuid = b.uuid()
    b.raw(f'\t(gr_rect (start 2 2) (end 6 6) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab") (uuid "{rect_uuid}"))')
    u2_uuid = b.uuid()
    b.raw(f'\t(footprint "Test:B" (layer "B.Cu") (at 100 60) (uuid "{u2_uuid}")\n'
          f'\t\t(property "Reference" "U2" (at 0 0) (layer "F.Fab") (uuid "{b.uuid()}"))\n'
          f'\t\t(property "Value" "B" (at 0 2) (layer "F.Fab") (hide yes) (uuid "{b.uuid()}")))')
    for i, value in enumerate([
            "${TITLE} ${REVISION} ${ISSUE_DATE} ${COMMENT1} ${COMMENT9} ${LAYER} ${FILENAME} ${FILEPATH}",
            "${PROJECTNAME} ${VARIANT} ${VARIANT_DESC} ${CURRENT_DATE} ${${KEY}} ${EMPTY}",
            "${OPEN} ${MISSING}", "${U1:Part} ${U1:NotAField} ${Unknown:VALUE}",
            "Before ${DRC_WARNING first}${DRC_WARNING second} ${DRC_ERROR stop} ${MISSING}",
            r"\\${DRC_ERROR escaped}", "${DRC_ERROR}${DRC_ERROR}", "${DRC_WARNINGtext}",
            r"\\${${KEY}} ${KEY}", r"\\@{${KEY}}",
            "${${U2:LAYER}}", f"${{${{{u2_uuid}:LAYER}}}}", f"${{{rect_uuid}:FOO}}"]):
        b.raw(f'\t(gr_text "{value}" (at 64 {5 + 5 * i}) (layer "F.Fab") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text_box "${{BAD}}" (start 5 46) (end 40 52) (layer "F.Fab") (uuid "{b.uuid()}"))')
    b.footprint("U1", 50, 60, 0, [], extra=(
        f'(property "Value" "${{OPEN}}" (at 0 0) (layer "F.Fab") (hide yes) (uuid "{b.uuid()}"))\n'
        f'\t\t(property "Part" "${{LABEL}}" (at 0 4) (layer "F.Fab") (hide yes) (uuid "{b.uuid()}"))\n'
        f'\t\t(property "Hidden" "${{DRC_WARNING field}}" (at 0 8) (layer "F.Fab") (hide yes) (uuid "{b.uuid()}"))\n'
        f'\t\t(fp_text user "${{REFERENCE}} ${{Part}} ${{FOOTPRINT_NAME}}" (at 0 12) (layer "F.Fab") (uuid "{b.uuid()}"))\n'
        f'\t\t(fp_text user "${{VALUE}}" (at 0 16) (layer "F.Fab") (uuid "{b.uuid()}"))\n'
        f'\t\t(fp_text user "${{NET_NAME(1}}" (at 0 26) (layer "F.Fab") (uuid "{b.uuid()}"))\n'
        f'\t\t(fp_text_box "${{DRC_ERROR box}}" (start 0 20) (end 30 25) (layer "F.Fab") (uuid "{b.uuid()}"))'))
    b.raw(f'\t(dimension (type aligned) (layer "F.Fab") (uuid "{b.uuid()}") '
          '(pts (xy 110 42) (xy 135 42)) (height 4) (format (prefix "${DIM}") (units 2) (precision 2)) '
          '(style (thickness 0.1) (arrow_length 1) (text_position_mode 0) (extension_height 0.5)) '
          f'(gr_text "25" (at 122.5 46) (layer "F.Fab") (uuid "{b.uuid()}")))')
    # BOARD::ResolveItem finds points and targets even though neither has text fields.
    for i, kind in enumerate(("point", "target plus")):
        uid = b.uuid()
        b.raw(f'\t({kind} (at 8 {8 + i * 5}) (size 1) (layer "F.Fab") (uuid "{uid}"))')
        b.raw(f'\t(gr_text "${{{uid}:FOO}}" (at 64 {75 + i * 5}) (layer "F.Fab") (uuid "{b.uuid()}"))')
    point = b.uuid()
    b.footprint("U3", 120, 80, 0, [], extra=f'(point (at 0 0) (size 1) (layer "F.Fab") (uuid "{point}"))')
    b.raw(f'\t(gr_text "${{{point}:FOO}}" (at 64 85) (layer "F.Fab") (uuid "{b.uuid()}"))')
    return b


def text_sheet():
    """KiCad omits the item IDs of drawing sheet text and table cells from the report."""
    b = Board("text_sheet")
    b.drawing_sheet = "${SHEET_DIR}/${SHEET_FILE}"
    b.text_variables = {"KEY": "RESOLVED", "SHEET_DIR": "${KIPRJMOD}", "SHEET_FILE": "hd_missing_sheet.kicad_wks"}
    b.outline(0, 0, 90, 40)
    b.raw('\t(title_block (title "${DRC_ERROR title}") (company "{dollar}{UNKNOWN}") (rev "${MISSING}") '
          r'(comment 1 "${DRC_WARNING comment}") (comment 2 "\\${UNKNOWN}") '
          r'(comment 3 "\\${${KEY}}") (comment 5 "${UNUSED}"))')
    b.raw(f'\t(table (column_count 1) (uuid "{b.uuid()}") (layer "F.Fab") '
          '(border (external yes) (header no) (stroke (width 0.1) (type solid))) '
          '(separators (rows no) (cols no)) (column_widths 60) (row_heights 6 6 6) (cells\n' +
          "\n".join(f'\t\t(table_cell "{value}" (start 10 {y}) (end 70 {y + 6}) '
                    f'(margins 0 0 0 0) (span 1 1) (layer "F.Fab") (uuid "{b.uuid()}") '
                    '(effects (font (size 1 1) (thickness 0.15))))'
                    for y, value in [(8, "${ROW} ${COL} ${ADDR}"), (14, "${BAD}"), (20, "${DRC_WARNING cell}")]) + '))')
    return b


def text_ignore():
    """KiCad skips all three checks when the project ignores unresolved variables."""
    b = Board("text_ignore", severities={"unresolved_variable": "ignore"})
    b.outline(0, 0, 100, 40)
    b.raw(f'\t(gr_text "${{DRC_ERROR stop}} ${{DRC_WARNING wait}}" (at 50 10) (layer "F.Fab") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text "${{MISSING}}" (at 50 20) (layer "F.Fab") (uuid "{b.uuid()}"))')
    return b


def disallow_drawings():
    """The table is one witness. A dimension is not a disallow text item."""
    b = Board("disallow_drawings", dru="""(version 1)
(rule board (constraint disallow text graphic))
(rule silk (layer "*.SilkS") (severity warning) (constraint disallow text graphic))
(rule fab (layer "F.Fab") (severity ignore) (constraint disallow text))
(rule box (condition "A.Type == 'Text Box'") (severity ignore) (constraint disallow text))
(rule table (condition "A.Type == 'Table'") (severity warning) (constraint disallow text))
(rule code (condition "A.Type == 'Barcode'") (severity warning) (constraint disallow graphic))
(rule mask (layer "F.Mask") (condition "A.existsOnLayer('F.Mask')") (severity warning) (constraint disallow graphic))
(rule part (condition "A.memberOfFootprint('T1') && A.Type == 'Graphic'") (constraint disallow graphic))
""")
    b.outline(0, 0, 80, 60)
    b.raw(f'\t(gr_line (start 5 5) (end 15 5) (stroke (width 0.2) (type default)) '
          f'(layers "F.Cu" "F.Mask") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text_box "Box" (start 5 10) (end 18 18) (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(effects (font (size 1 1) (thickness 0.15))))')
    b.raw(f'\t(barcode (at 50 15 0) (size 8 8) (layer "F.Fab") (type qr) (text "ABC") (uuid "{b.uuid()}"))')
    b.raw(f'\t(table (column_count 1) (layer "F.Fab") (uuid "{b.uuid()}") (column_widths 12) (row_heights 6) '
          f'(cells (table_cell "A" (start 10 30) (end 22 36) (span 1 1) (uuid "{b.uuid()}") '
          '(effects (font (size 1 1) (thickness 0.15))))))')
    b.footprint("T1", 30, 20, 90, [], extra=(
        f'(property "Value" "V" (at 0 0) (layer "B.Fab") (uuid "{b.uuid()}") (hide yes))\n'
        f'\t\t(property "Hidden" "H" (at 0 4) (layer "B.SilkS") (hide yes) (uuid "{b.uuid()}"))\n'
        f'\t\t(fp_text user "Text" (at 0 8) (layer "F.SilkS") (uuid "{b.uuid()}") '
        '(effects (font (size 1 1) (thickness 0.15))))\n'
        f'\t\t(fp_text user "HidDirect" (at 0 10) (layer "F.SilkS") (hide yes) (uuid "{b.uuid()}") '
        '(effects (font (size 1 1) (thickness 0.15))))\n'
        f'\t\t(fp_text user "HidEffects" (at 0 12) (layer "B.SilkS") (uuid "{b.uuid()}") '
        '(effects (font (size 1 1) (thickness 0.15)) (hide yes)))\n'
        f'\t\t(fp_text user "hide" (at 0 14) (layer "F.SilkS") (uuid "{b.uuid()}") '
        '(effects (font (size 1 1) (thickness 0.15))))\n'
        f'\t\t(fp_line (start 0 2) (end 5 2) (stroke (width 0.1) (type default)) (layer "F.SilkS") (uuid "{b.uuid()}"))'))
    b.raw(f'\t(dimension (type aligned) (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(pts (xy 30 42) (xy 55 42)) (height 4) (format (units 2) (precision 2)) '
          '(style (thickness 0.1) (arrow_length 1) (text_position_mode 0) (extension_height 0.5)) '
          f'(gr_text "25" (at 42.5 46) (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(effects (font (size 1 1) (thickness 0.15)))))')
    return b


def disallow_wildcards():
    """Rule areas expand the six non-copper front-and-back wildcards, and not '*'."""
    b = Board(
        "disallow_wildcards",
        extra_layers=('(9 "F.Adhes" user)', '(11 "B.Adhes" user)', '(13 "F.Paste" user)', '(15 "B.Paste" user)'),
        dru="""(version 1)
(rule wild (condition "A.intersectsArea('wild') || A.intersectsArea('star')") (severity warning) (constraint disallow graphic))
(rule flipped (layer "F.SilkS") (condition "A.intersectsFrontCourtyard('RB') && !A.intersectsBackCourtyard('RB')") (constraint disallow graphic))
""",
    )
    b.outline(0, 0, 70, 35)
    rule_area(b, "wild", ["*.SilkS", "*.Fab", "*.Mask", "*.CrtYd", "*.Adhes", "*.Paste"],
              [(5, 5), (25, 5), (25, 25), (5, 25)], keepout=False)
    for layer in ("F.SilkS", "B.SilkS", "F.Fab", "B.Fab", "F.Mask", "B.Mask",
                  "F.CrtYd", "B.CrtYd", "F.Adhes", "B.Adhes", "F.Paste", "B.Paste", "F.Cu"):
        b.raw(f'\t(gr_line (start 10 10) (end 20 20) (stroke (width 0.2) (type default)) '
              f'(layer "{layer}") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 28 10) (end 32 10) (stroke (width 0.2) (type default)) '
          f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    rule_area(b, "star", ["*"], [(35, 5), (55, 5), (55, 25), (35, 25)], keepout=False)
    b.raw(f'\t(gr_line (start 40 10) (end 50 20) (stroke (width 0.2) (type default)) '
          f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.footprint("RB", 30, 10, 0, [], back=True, extra=courtyard(b, -3, -2, 3, 2, "B"))
    return b


def drawing_route():
    """Check the route and its via when variables supply both drawing constraints."""
    b = Board("drawing_route", dru="""(version 1)
(rule count (condition "A.NetName == 'Route'")
 (constraint via_count (max 0 / 0 / 0 > 0 || 0 / 0 / 0 < 0)))
(rule spokes (constraint min_resolved_spokes 4294967300))
(rule route (condition "A.fromTo('J1-1','J2-1')") (constraint length (max 9mm)))
(rule ring (constraint annular_width (min 0.16mm)))
(rule drawings (layer F.Fab) (constraint ${BAN} graphic))
(rule body (layer F.Fab) (constraint ${GAP} (min 0.2mm)))
""")
    b.text_variables = {"BAN": "disallow", "GAP": "physical_clearance"}
    b.outline(0, 0, 30, 20)
    for ref, x, layer in (("J1", 5, "F.Cu"), ("J2", 20, "B.Cu")):
        pad = '(size 0.5 0.5) (layers "%s") (net %d "Route")' % (layer, b.net("Route"))
        b.footprint(ref, x, 10, 0, [("1", "smd", "circle", (0, 0), 0, pad)])
    b.track(5, 10, 10, 10, 0.25, "F.Cu", "Route")
    b.raw('\t(gr_line (start 10 10) (end 15 10) (stroke (width 0.2)) (layer "F.Cu") (net %d) (uuid "%s"))'
          % (b.net("Route"), b.uuid()))
    b.via(15, 10, 0.6, 0.3, "Route")
    b.track(15, 10, 20, 10, 0.25, "B.Cu", "Route")
    # KiCad reads four as the signed 32-bit value of 4294967300.
    smd_pad(b, "T1", 25, 14, 2, 2, "Thermal")
    fills = [(25.7, 13.8, 28, 14.2), (22, 13.8, 24.3, 14.2), (24.8, 14.7, 25.2, 17)]
    b.raw(filled_zone(b, "Thermal", "F.Cu", fills, (21, 10, 29, 18)).replace("connect_pads yes", "connect_pads"))
    for y in (5, 5.2):
        b.raw('\t(gr_line (start 5 %g) (end 12 %g) (stroke (width 0.1)) (layer "F.Fab") (uuid "%s"))'
              % (y, y, b.uuid()))
    return b


def cached_rules():
    """Saved properties can supply parts of a rule when the project has no value."""
    b = Board("cached_rules", dru="""(version 1)
(rule ban (layer F.Fab) (condition "A.Type == '${KIND}' && A.Width == 0mm") (constraint dis${EMPTY}${TAIL} graphic))
(rule back (layer B.Fab) (condition "A.Type == '${STALE}'") (constraint disallow graphic))
(rule gap (layer F.Fab) (condition "A.Width == 0mm && B.Width == 0mm") (constraint ${GAP} (min 0.2mm)))
""")
    b.text_variables = {"EMPTY": "", "STALE": "Track"}
    for key, value in [("KIND", "Graphic"), ("KIND", "Track"), ("TAIL", "allow"),
                       ("EMPTY", "obsolete"), ("STALE", "Graphic"), ("GAP", "physical_clearance")]:
        b.raw(f'\t(property "{key}" "{value}")')
    b.outline(0, 0, 40, 20)
    b.footprint("R1", 10, 10, 0, [], extra=(
        f'(fp_line (start 0 1) (end 3 1) (stroke (width 0.1)) (layer "F.Fab") (uuid "{b.uuid()}"))'))
    for layer in ("F.Fab", "B.Fab"):
        b.raw(f'\t(gr_line (start 10 11.2) (end 13 11.2) (stroke (width 0.1)) (layer "{layer}") (uuid "{b.uuid()}"))')
    b.raw('\t(gr_text "${KIND}" (at 10 5) (layer "B.Fab") (uuid "%s") (effects (font (size 1 1)) (justify mirror)))' % b.uuid())
    return b


def glyph_rules():
    """One saved glyph, one hidden warning and a physical rule on the same layer."""
    b = Board("glyph_rules", dru="""(version 1)
(rule glyph (layer F.Fab) (constraint text_thickness (min 0.09mm)))
(rule ban (layer F.Fab) (constraint
 # A variable supplies part of the keyword.
 dis${TAIL} "${KIND}" "graphic"))
(rule fab (layer F.Fab) (constraint ${TITLE} (min 0.2mm)))
""")
    b.text_variables = {"TAIL": "allow", "KIND": "text"}
    b.raw('\t(title_block (title "physical_clearance"))')
    b.outline(0, 0, 60, 20)
    b.raw('\t(gr_text_box "I" (start 23 4) (end 26 7) (layer "F.Fab") (uuid "%s") '
          '(effects (font (face "FreeMono") (size 1 1))) '
          '(render_cache "I" 0 (polygon (pts (xy 24 5) (xy 24.08 5) (xy 24.08 6) (xy 24 6)))))' % b.uuid())
    b.footprint("R1", 10, 10, 0, [], extra=(
        '(property "Hidden" "${DRC_WARNING hidden}" (at 0 4) (layer "F.Fab") (hide yes) '
        '(uuid "%s") (effects (font (face "FreeMono") (size 1 1))))\n'
        '\t\t(fp_line (start 0 1) (end 3 1) (stroke (width 0.1)) (layer "F.Fab") (uuid "%s"))'
        % (b.uuid(), b.uuid())))
    b.raw('\t(gr_line (start 10 11.2) (end 13 11.2) (stroke (width 0.1)) (layer "F.Fab") (uuid "%s"))' % b.uuid())
    return b


def glyph_stroke():
    """Check three saved outlines of the letter H against the same stroke limit."""
    b = Board("glyph_stroke", dru="""(version 1)
(rule narrow (layer "F.Fab") (condition "A.Type == 'Text Box'") (constraint text_thickness (min 0.1mm)))
""")
    b.outline(0, 0, 22, 10)
    # In nm, the crossbar slopes by 12 over its length. When KiCad removes
    # 50000 from each side, only the last crossbar stays connected.
    for x, extra in [(4, 1), (8, 10), (12, 12)]:
        bottom = 550000 + extra
        outline = [(0, 0), (300000, 0), (300000, 450000), (700000, 450012),
                   (700000, 0), (1000000, 0), (1000000, 1000000), (700000, 1000000),
                   (700000, bottom + 12), (300000, bottom), (300000, 1000000), (0, 1000000)]
        pts = " ".join(f"(xy {x + dx / 1e6:.6f} {4 + dy / 1e6:.6f})" for dx, dy in outline)
        b.raw(f'\t(gr_text_box "H" (start {x - 1} 3) (end {x + 2} 6) (layer "F.Fab") (uuid "{b.uuid()}") '
              '(effects (font (face "FreeMono") (size 1 1) (thickness 0.2))) '
              f'(render_cache "H" 0 (polygon (pts {pts}))))')
    return b


def text_box_rotation():
    """The board angle of a footprint text box includes the footprint rotation."""
    b = Board("text_box_rotation", dru="""(version 1)
(rule "turned" (condition "A.Type == 'Text Box' && A.Orientation == 90deg") (constraint text_height (min 2mm)))
(rule "block" (condition "A.Type == 'Text Box' && A.Orientation == 90deg") (constraint disallow text))
""").outline(0, 0, 60, 40)
    b.text_variables = {"LABEL": "Box"}
    # The reader must not count a quoted example as an unsupported field.
    b.raw('\t(property "caption" "(custom_property X Y)")')
    # Put the two variables on separate lines without relying on font-dependent wrapping.
    for i, (rotation, angle) in enumerate([(90, 0), (0, 90), (90, 270), (0, 0)]):
        b.footprint("T%d" % (i + 1), 10 + 12 * i, 20, rotation, [], extra=(
            f'(fp_text_box "${{REFERENCE}}\\n${{LABEL}}" (start 0 0) (end 6 4) (angle {angle}) (layer "F.SilkS") (uuid "{b.uuid()}") '
            '(effects (font (size 1 1) (thickness 0.1))))'))
    return b


def text_dims():
    """The first size is the height. Check visible text even when its string is empty."""
    b = Board("text_dims", rules={"min_text_height": 0.75, "min_text_thickness": 0.09},
              severities={"nonmirrored_text_on_back_layer": "error"},
              dru="""(version 1)
(rule "box" (condition "A.Type == 'Text Box'") (severity error)
 (constraint text_height (max 1mm)) (constraint text_thickness (max 0.15mm)))
(rule "fab" (layer "B.Fab") (condition "A.Type == 'Text'") (severity error)
 (constraint text_height (min 0.9mm)) (constraint text_thickness (min 0.1mm)))
(rule "mask" (condition "A.Layer == 'B.Mask'") (constraint text_height (min 0.7mm)))
(rule "ignore" (layer "F.Fab") (severity ignore) (constraint text_height (min 2mm)))
(rule "glyph" (layer "F.Fab") (condition "A.Type == 'Text Box'") (severity warning)
 (constraint text_thickness (min 0.09mm)))
""")
    b.outline(0, 0, 70, 60)
    for i, (value, layer, font, effect) in enumerate([
            ("", "B.SilkS", "(size 0.749999 1) (thickness 0.089999)", ""),
            ("bold", "F.SilkS", "(size 0.75 0.45) (bold yes)", "(justify mirror)"),
            ("clamp", "F.SilkS", "(size 1 0.3) (thickness 0.2)", ""),
            ("board", "F.SilkS", "(size 0.6 0.64)", "(hide yes)"),
            ("mask", "B.Mask", "(size 0.6 1)", ""),
            ("ignore", "F.Fab", "(size 0.6 1)", ""),
            ("tie", "B.SilkS", "(size 0.75 1) (thickness 0.09)", "(justify mirror)")]):
        b.raw(f'\t(gr_text "{value}" (at 12 {5 + i * 5}) (layer "{layer}") (uuid "{b.uuid()}") '
              f'(effects (font {font}) {effect}))')
    b.raw(f'\t(gr_text_box "Box" (start 5 45) (end 20 52) (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(effects (font (size 1.1 1) (thickness 0.16))))')
    b.footprint("T1", 40, 15, 90, [], extra=(
        f'(property "Value" "" (at 0 0) (layer "B.Fab") (uuid "{b.uuid()}") '
        '(hide yes) (effects (font (size 0.8 0.72)) (hide no)))\n'
        f'\t\t(property "Hidden" "H" (at 0 4) (layer "B.SilkS") (hide yes) (uuid "{b.uuid()}") '
        '(effects (font (size 0.2 0.2))))\n'
        f'\t\t(fp_text user "User" (at 0 8) (layer "B.SilkS" knockout) (uuid "{b.uuid()}") '
        '(effects (font (size 0.5 1) (bold yes) (thickness 0.07))))\n'
        f'\t\t(fp_text_box "Box" (start 0 12) (end 8 16) (layer "B.SilkS") (uuid "{b.uuid()}") '
        '(effects (font (size 1.2 1) (thickness 0.2)) (justify mirror)))'))
    b.raw(f'\t(dimension (type aligned) (layer "B.SilkS") (uuid "{b.uuid()}") '
          '(pts (xy 30 42) (xy 55 42)) (height 4) (format (units 2) (precision 2)) '
          '(style (thickness 0.1) (arrow_length 1) (text_position_mode 0) (extension_height 0.5)) '
          f'(gr_text "25" (at 42.5 46) (layer "B.SilkS") (uuid "{b.uuid()}") '
          '(effects (font (size 0.5 0.5) (thickness 0.05)))))')
    # Saved glyphs with the same literal text and face. The first disappears
    # when deflated. The second loses more than 10% of its area. The third
    # loses its hole. The two wider strokes keep their topology and area.
    for i, (w, h, hole) in enumerate([(0.08, 1, 0), (0.1, 0.1, 0), (1, 1, 0.04),
                                      (0.1, 1, 0), (1, 1, 0.3)]):
        x = 24 + 8 * i

        def ring(left, top, right, bottom):
            return f'(pts (xy {left:g} {top:g}) (xy {right:g} {top:g}) (xy {right:g} {bottom:g}) (xy {left:g} {bottom:g}))'

        pts = ring(x, 54, x + w, 54 + h)
        if hole:
            pts += ' ' + ring(x + hole, 54 + hole, x + w - hole, 54 + h - hole)
        uid = b.uuid()
        if i < 3:
            # Only the first saved marker matches. Move the second 1 nm and reverse the last two IDs.
            nil = "00000000-0000-0000-0000-000000000000"
            pair = f"{nil}|{uid}" if i == 2 else f"{uid}|{nil}"
            anchor = (x - 1) * 1000000 + int(i == 1)
            b.exclusions.append([f"text_thickness|{anchor}|53000000|{pair}", "saved glyph"])
        b.raw(f'\t(gr_text_box "I" (start {x-1} 53) (end {x+2} 56) (layer "F.Fab") (uuid "{uid}") '
              '(effects (font (face "FreeMono") (size 1 1) (thickness 0.2))) '
              f'(render_cache "I" 0 (polygon {pts})))')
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
    not in the bill of materials. R1 agrees, R2 differs in that attribute only (A~~B becomes
    A~B once), and R3 has its nets the other way round."""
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
    footprints = (footprint("R1", 5, "1k", "", ["~RST~", "GND"]) + footprint("R2", 15, "~V~1", "virtual", ["A~~B", "GND"]) +
                  footprint("R3", 25, "%R x", "", ["GND", "~RST~"]))
    nets = "".join('  (net %d "%s")\n' % (i, n) for i, n in enumerate(b.nets))
    b.text = ('(kicad_pcb (version 20210108) (generator pcbnew)\n  (general (thickness 1.6))\n  (paper "A4")\n'
              '  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (39 "F.Mask" user) (44 "Edge.Cuts" user) (49 "F.Fab" user))\n'
              '  (setup (pad_to_mask_clearance 0))\n%s%s'
              '  (gr_rect (start 0 0) (end 40 20) (layer "Edge.Cuts") (width 0.05) (fill none) (tstamp "%s"))\n)\n') % (
                  nets, footprints, b.uuid())
    sym = {"value": "1k", "footprint": "hyperdrc:R"}
    b.symbols = [dict(sym, reference="R1", pins=[("1", "~{RST}"), ("2", "GND")]),
                 dict(sym, reference="R2", value="~{V}1", pins=[("1", "A~B"), ("2", "GND")]),
                 dict(sym, reference="R3", value="${REFERENCE} x", pins=[("1", "~{RST}"), ("2", "GND")])]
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
    b.raw('\t(footprint "T:R16" (layer "F.Cu") (at 25 10 180) (uuid "%s") (property "Reference" "R16" (at 0 0) (layer "F.SilkS") (uuid "00000000-0000-4000-8000-000000000901"))'
          ' (pad "1" smd roundrect (at -2.9625 0 180) (size 1.225 3.35) (layers "F.Cu" "F.Mask") (roundrect_rratio 0.204082)'
          ' (net %d "SPX_Q") (uuid "00000000-0000-4000-8000-000000000101")))' % (b.uuid(), b.net("SPX_Q")))
    b.raw('\t(footprint "T:NT6" (layer "F.Cu") (at 27.3375 10.425) (uuid "%s") (property "Reference" "NT6" (at 0 0) (layer "F.SilkS") (uuid "00000000-0000-4000-8000-000000000902"))'
          ' (net_tie_pad_groups "1, 2")'
          ' (pad "1" smd circle (at -0.127 0) (size 0.254 0.254) (layers "F.Cu") (net %d "SXX_P") (uuid "00000000-0000-4000-8000-000000000102"))'
          ' (pad "2" smd circle (at 0.127 0) (size 0.254 0.254) (layers "F.Cu") (net %d "SPX_Q") (uuid "00000000-0000-4000-8000-000000000103")))'
          % (b.uuid(), b.net("SXX_P"), b.net("SPX_Q")))
    # 2b. Shrunk moteus-x1 NT5/R15: net-tie circle pad (lower UUID) touching unrelated roundrect -> short.
    b.raw('\t(footprint "T:NT5" (layer "F.Cu") (at 42.35 10.3) (uuid "%s") (property "Reference" "NT5" (at 0 0) (layer "F.SilkS") (uuid "00000000-0000-4000-8000-000000000903"))'
          ' (net_tie_pad_groups "1, 2")'
          ' (pad "1" smd circle (at -0.127 0) (size 0.254 0.254) (layers "F.Cu") (net %d "SXX_N") (uuid "00000000-0000-4000-8000-000000000201"))'
          ' (pad "2" smd circle (at 0.127 0) (size 0.254 0.254) (layers "F.Cu") (net %d "GNDPWR") (uuid "00000000-0000-4000-8000-000000000202")))'
          % (b.uuid(), b.net("SXX_N"), b.net("GNDPWR")))
    b.raw('\t(footprint "T:R15" (layer "F.Cu") (at 40 10) (uuid "%s") (property "Reference" "R15" (at 0 0) (layer "F.SilkS") (uuid "00000000-0000-4000-8000-000000000904"))'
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


def creep_groove_vee():
    """A V in the rim and a triangular hole, both narrower at the tip than the 0.2 mm link."""
    b = creep_board("creep_groove_vee", "(rule gap (constraint creepage (min 12mm)))\n",
                    outline=None, rules={"min_groove_width": 0.2})
    for points in ("(xy 0 0) (xy 7 0) (xy 10 4) (xy 13 0) (xy 40 0) (xy 40 20) (xy 0 20)",
                   "(xy 30 10) (xy 27 2) (xy 33 2)"):
        b.raw(f'\t(gr_poly (pts {points}) (stroke (width 0.05) (type default)) '
              f'(fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    for x, y in ((10, 1), (30, 8)):
        b.track(x - 4, y, x - 4, y + 1, 0.2, "F.Cu", f"A{x}")
        b.track(x + 4, y, x + 4, y + 1, 0.2, "F.Cu", f"B{x}")
    return b


def creep_groove_crossings():
    """At 18 or more equal-y crossings the Linux KiCad build changes their pairings."""
    b = creep_board("creep_groove_crossings", "(rule gap (constraint creepage (min 3mm)))\n",
                    rules={"min_groove_width": 0.03})
    for y, count in ((5, 8), (13, 9), (21, 10)):
        for i in range(count):
            x = 10 + 0.15 * i
            b.outline(x, y, x + 0.02, y + 4)
        b.track(9, y + 1, 9, y + 3, 0.2, "F.Cu", f"A{count}")
        b.track(11.8, y + 1, 11.8, y + 3, 0.2, "F.Cu", f"B{count}")
    return b


def creep_groove_limit():
    """KiCad includes equality. The physical model crosses only the first slot."""
    b = creep_board("creep_groove_limit", "(rule gap (constraint creepage (min 2.5mm)))\n",
                    rules={"min_groove_width": 0.03})
    for x, width in zip((10, 20, 30), (29999, 30000, 30001)):
        # Keep all six decimals of the right edge. Board.outline uses %g.
        b.raw(f'\t(gr_rect (start {x} 5) (end {x}.{width:06d} 9) (stroke (width 0.05) (type default)) '
              f'(fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
        b.track(x - 1, 6, x - 1, 8, 0.2, "F.Cu", f"A{width}")
        b.track(x + 1.4, 6, x + 1.4, 8, 0.2, "F.Cu", f"B{width}")
    return b


def creep_groove():
    """A minimum groove width of 0.2 mm (plan item 98), which KiCad uses only with its advanced
    option EnableCreepageSlot. It compares the square of a groove with the square of 0.2 mm in 32
    bits, thus it lets a path cross up to 36.678 um. A cutout of 36 um: straight across, 2.2 mm. One
    of 37 um: round its end, 2.9437 mm. Two cutouts of 40 um that overlap, together 60 um: round
    both, 2.9455 mm. Round a cutout, an unplated slot and a hole narrower than 0.2 mm, the last 0.2
    mm of the wall is one step. An unplated slot of 20 um whose pad has no copper: KiCad has a
    conductor with no net there. Between two boards of a panel, 30 um apart: across, 1.7 mm."""
    b = creep_board("creep_groove", "(rule all (constraint creepage (min 3mm)))\n", outline=(0, 0, 60, 40), rules={"min_groove_width": 0.2})
    b.outline(60.03, 0, 80, 40)
    b.outline(9.982, 5, 10.018, 9)
    b.track(9, 6, 9, 8, 0.2, "F.Cu", "A1").track(11.4, 6, 11.4, 8, 0.2, "F.Cu", "B1")
    b.outline(19.9815, 5, 20.0185, 9)
    b.track(19, 6, 19, 8, 0.2, "F.Cu", "A2").track(21.4, 6, 21.4, 8, 0.2, "F.Cu", "B2")
    b.outline(29.97, 5, 30.01, 9).outline(29.99, 4.5, 30.03, 8.5)
    b.track(29, 6, 29, 8, 0.2, "F.Cu", "A3").track(31.4, 6, 31.4, 8, 0.2, "F.Cu", "B3")
    edge_circle(b, 10, 20, 0.6)
    b.via(9, 20, 0.4, 0.2, "A4").via(11, 20, 0.4, 0.2, "B4")
    b.footprint("H1", 20, 20, 0, [("", "np_thru_hole", "oval", (0, 0), 0, '(size 0.8 1.6) (drill oval 0.8 1.6) (layers "*.Cu" "*.Mask")')])
    b.via(19, 20, 0.4, 0.2, "A5").via(21, 20.1, 0.4, 0.2, "B5")
    b.footprint("H2", 30, 20, 0, [("", "np_thru_hole", "circle", (0, 0), 0, '(size 0.15 0.15) (drill 0.15) (layers "*.Cu" "*.Mask")')])
    b.via(29.2, 20, 0.4, 0.2, "A6").via(30.8, 20, 0.4, 0.2, "B6")
    b.footprint("H3", 40, 8, 0, [("", "np_thru_hole", "oval", (0, 0), 0, '(size 0.02 0.62) (drill oval 0.02 0.62) (layers "*.Cu" "*.Mask")')])
    b.track(40.78, 7.7, 40.78, 8.7, 0.2, "F.Cu", "A7")
    b.track(2, 2, 3, 2, 0.2, "F.Cu", "").track(55, 38, 56, 38, 0.2, "F.Cu", "")
    b.track(59.6, 10, 59.6, 14, 0.2, "F.Cu", "A8").track(61.5, 10, 61.5, 14, 0.2, "F.Cu", "B8")
    return b


def creep_groove_padstack():
    """Seed 5053. A circle on the unused front layer decides whether the back pad extends net zero."""
    b = creep_board("creep_groove_padstack", "(rule gap (constraint creepage (min 1.5mm)))\n",
                    rules={"min_groove_width": 0.2})
    b.track(3, 26, 4, 26, 0.2, "B.Cu", "")
    for ref, x, y, size in [("P1", 25, 5, "1.399999"), ("P2", 30, 5, "1.4"), ("P3", 30, 18, "1.400001")]:
        body = ('(size 0.15 0.08) (drill oval 1.4 0.75) (layers "B.Cu" "B.Mask") '
                f'(padstack (mode front_inner_back) (layer "F.Cu" (shape circle) (size {size} {size})))')
        b.footprint(ref, x, y, 0, [("", "np_thru_hole", "rect", (0, 0), 0, body)])
    # Only P3 extends the box. Both slots are path endpoints, but only B is close to the box.
    for ref, y, net in [("H1", 5, "A"), ("H2", 22, "B")]:
        body = '(size 0.02 3.02) (drill oval 0.02 3.02) (layers "*.Cu" "*.Mask")'
        b.footprint(ref, 6, y, 0, [("", "np_thru_hole", "oval", (0, 0), 0, body)])
        b.track(7.31, y - 0.75, 7.31, y + 0.25, 0.3, "F.Cu", net)
    return b


def creep_bored_via():
    """Seed 2027015716. The via extends net zero's box but supplies no path endpoint."""
    b = creep_board("creep_bored_via", "(rule gap (constraint creepage (min 1mm)))\n",
                    rules={"min_groove_width": 0.5})
    b.track(5, 5, 6, 5, 0.2, "B.Cu", "")
    b.via(35, 25, 0.6, 0.3, "", machining='(backdrill (size 0.6) (layers "B.Cu" "B.Cu")) '
                                        '(tertiary_drill (size 0.6) (layers "F.Cu" "F.Cu"))')
    body = '(size 0.5 0.5) (drill 0.5) (layers "*.Cu" "*.Mask")'
    b.footprint("H1", 20, 15, 0, [("", "np_thru_hole", "circle", (0, 0), 0, body)])
    b.track(20.8, 14, 20.8, 16, 0.2, "B.Cu", "A")
    b.track(35.5, 24, 35.5, 26, 0.2, "B.Cu", "B")
    return b


def creep_bare_drill():
    """Seed 2027019516. A track overlaps the drill on an inner layer without a pad."""
    b = creep_board("creep_bare_drill", "(rule gap (constraint creepage (min 1mm)))\n",
                    inner=2, rules={"min_groove_width": 0.5})
    body = ('(size 0.5 0.5) (drill 0.4) (layers "*.Cu" "*.Mask") '
            '(remove_unused_layers yes) (keep_end_layers yes)')
    b.footprint("P1", 20, 15, 0, [("1", "thru_hole", "circle", (0, 0), 0, body)])
    b.track(19, 15.21, 21, 15.21, 0.2, "In1.Cu", "A")
    return b


def creep_groove_custom():
    """Seeds 2027015198 and 2027015249. A filled circle and a line by a round cutout."""
    b = creep_board("creep_groove_custom", "(rule gap (constraint creepage (min 1.5mm)))\n",
                    rules={"min_groove_width": 0.1})
    edge_circle(b, 11.5, 11, 0.25)
    for ref, x, net, primitive in [
        ("P1", 10, "A", "(gr_circle (center 0.5 0) (end 1 0) (width 0) (fill yes))"),
        ("P2", 13, "B", "(gr_line (start 0 0) (end -1 0) (width 0.2))"),
    ]:
        body = f' (options (clearance outline) (anchor circle)) (primitives {primitive})'
        smd_pad(b, ref, x, 10, 0.4, 0.4, net, shape="custom", extra=body)
    return b


def creep_groove_slots():
    """The same custom pad shapes across 22 slots, each narrower than the groove width."""
    b = creep_board("creep_groove_slots", "(rule gap (constraint creepage (min 3mm)))\n",
                    rules={"min_groove_width": 0.03})
    # Keep the drawing order. It exhausts the partition depth in order_crossings
    # and makes the heap sort pair the two edges of each slot.
    for i in (1, 13, 8, 14, 18, 9, 11, 21, 6, 16, 12, 17, 15, 10, 20, 19, 7, 3, 4, 5, 2, 0):
        y = 12.99 + 0.1 * i
        b.outline(10, y, 30, y + 0.02)
    for ref, y, net, primitive in [
        ("P1", 11.5, "A", "(gr_circle (center 0 0.5) (end 0 1) (width 0) (fill yes))"),
        ("P2", 16.5, "B", "(gr_line (start 0 0) (end 0 -1) (width 0.2))"),
    ]:
        body = f' (options (clearance outline) (anchor circle)) (primitives {primitive})'
        smd_pad(b, ref, 20, y, 0.4, 0.4, net, shape="custom", extra=body)
    return b


def creep_groove_arcs():
    b = creep_board("creep_groove_arcs", "(rule gap (constraint creepage (min 5mm)))\n",
                    rules={"min_groove_width": 0.2})
    # The curve closes the cutout. KiCad only uses its straight side for the path graph.
    for shape in ("gr_curve (pts (xy 7 8) (xy 6 9) (xy 6 11) (xy 7 12))", "gr_line (start 7 12) (end 7 8)"):
        b.raw(f'\t({shape} (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.arc((10, 7), (13, 10), (10, 13), 0.2, "F.Cu", "A")
    b.outline(11, 9, 11.5, 11)
    b.arc((18, 7), (15, 10), (18, 13), 0.2, "F.Cu", "B")
    smd_pad(b, "P1", 9, 10, 1, 2, "C")
    b.via(13, 5, 0.6, 0.3, "D")
    # The second arc has a radius of 6 mm. The corners near its centre exceed the 5 mm limit.
    b.arc((26, 5), (32, 11), (26, 17), 0.2, "F.Cu", "E")
    b.outline(26.2, 10.7, 26.5, 11.3)
    b.arc((24, 10), (23, 11), (24, 12), 0.2, "F.Cu", "F")
    b.track(24.5, 10, 24.5, 12, 0.2, "F.Cu", "H")
    b.track(28, 10, 28, 12, 0.2, "F.Cu", "G")
    return b


def creep_groove_walls():
    b = creep_board("creep_groove_walls", "(rule gap (constraint creepage (min 8mm)))\n",
                    rules={"min_groove_width": 0.2})
    edge_circle(b, 13, 10, 1)
    for shape in ("gr_arc (start 16 9) (mid 17 10) (end 16 11)", "gr_line (start 16 11) (end 16 9)"):
        b.raw(f'\t({shape} (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.outline(14.5, 8.9, 15, 11)
    smd_pad(b, "P1", 11, 10, 1, 1, "A")
    smd_pad(b, "P2", 18, 10, 1, 1, "B")
    # Both vertical sides of P4 reach the same two points on this circle. Put P3 first
    # so that P4 is the target and the nearer side must replace the first step.
    edge_circle(b, 32, 10, 1)
    smd_pad(b, "P3", 36, 10.2, 1, 1, "C")
    smd_pad(b, "P4", 27.28, 10, 1, 3, "D")
    return b


def creep_groove_guard():
    b = creep_board("creep_groove_guard", "(rule gap (constraint creepage (min 3mm)))\n",
                    rules={"min_groove_width": 0.2}, outline=None)
    edge_circle(b, 12, 10, 10)
    edge_circle(b, 10, 6, 0.5)
    b.arc((10, 8), (12, 10), (10, 12), 0.2, "F.Cu", "A")
    b.track(14, 9, 14, 11, 0.2, "F.Cu", "B")
    return b


def creep_groove_open():
    b = creep_board("creep_groove_open", "(rule gap (constraint creepage (min 3mm)))\n",
                    rules={"min_groove_width": 0.2}, outline=None)
    b.raw(f'\t(gr_line (start 1 2) (end 5 2) (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    smd_pad(b, "P1", 10, 10, 1, 1, "A")
    smd_pad(b, "P2", 12, 10, 1, 1, "B")
    return b


def creep_groove_round():
    b = creep_board("creep_groove_round", "(rule gap (constraint creepage (min 3mm)))\n",
                    rules={"min_groove_width": 0.2}, outline=None)
    edge_rect(b, 0, 0, 40, 30, radius=2)
    smd_pad(b, "P1", 10, 10, 1, 1, "A")
    smd_pad(b, "P2", 12, 10, 1, 1, "B")
    return b



def creep_arc_hole():
    b = creep_board("creep_arc_hole", "(rule gap (constraint creepage (min 3mm)))\n")
    edge_circle(b, 10, 6, 0.5)
    b.arc((10, 8), (12, 10), (10, 12), 0.2, "F.Cu", "A")
    b.track(14, 9, 14, 11, 0.2, "F.Cu", "B")
    return b


def creep_outline_overlap():
    b = creep_board("creep_outline_overlap", "(rule gap (constraint creepage (min 3mm)))\n", outline=None)
    b.outline(0, 0, 30, 20)
    b.outline(20, 5, 40, 15)
    smd_pad(b, "P1", 10, 10, 1, 1, "A")
    smd_pad(b, "P2", 12, 10, 1, 1, "B")
    return b


def creep_panel_outside():
    b = creep_board("creep_panel_outside", "(rule gap (constraint creepage (min 3mm)))\n", outline=None)
    b.outline(0, 0, 20, 20)
    b.outline(25, 0, 45, 20)
    smd_pad(b, "P1", 8, 10, 1, 1, "A")
    smd_pad(b, "P2", 10, 10, 1, 1, "B")
    smd_pad(b, "P3", 22.5, 10, 1, 1, "C")
    return b


def creep_copper_text():
    b = creep_board("creep_copper_text", "(rule gap (constraint creepage (min 3mm)))\n")
    smd_pad(b, "P1", 10, 10, 1, 1, "A")
    smd_pad(b, "P2", 12, 10, 1, 1, "B")
    b.raw(f'\t(gr_text "LABEL" (at 30 20 0) (layer "F.Cu") (uuid "{b.uuid()}") (effects (font (size 1 1) (thickness 0.15))))')
    return b


def creep_overlap_cutouts():
    """Overlapping cutouts in creepage: two overlapping rectangles where the second cutout's
    first corner lies inside the first, a round cutout overlapped by a rectangular cutout where
    hugging the circle arc would cross the rectangle, and two overlapping unplated holes."""
    dru = (
        '(rule r1 (condition "(A.NetName == \'A1\' && B.NetName == \'B1\') || (A.NetName == \'B1\' && B.NetName == \'A1\')") '
        '(constraint creepage (min 36mm)))\n'
        '(rule r2 (condition "(A.NetName == \'A2\' && B.NetName == \'B2\') || (A.NetName == \'B2\' && B.NetName == \'A2\')") '
        '(constraint creepage (min 30mm)))\n'
        '(rule r3 (condition "(A.NetName == \'A3\' && B.NetName == \'B3\') || (A.NetName == \'B3\' && B.NetName == \'A3\')") '
        '(constraint creepage (min 32mm)))\n'
        '(rule r4 (condition "(A.NetName == \'A4\' && B.NetName == \'B4\') || (A.NetName == \'B4\' && B.NetName == \'A4\')") '
        '(constraint creepage (min 25mm)))\n'
    )
    b = creep_board("creep_overlap_cutouts", dru, outline=(0, 0, 220, 60))
    # 1. Overlapping rects: (12,10)-(22,25) and (18,15)-(28,30); KiCad measures 35.3945 mm.
    edge_rect(b, 12, 10, 22, 25)
    edge_rect(b, 18, 15, 28, 30)
    b.track(5, 18, 5, 22, 0.5, "F.Cu", "A1")
    b.track(35, 18, 35, 22, 0.5, "F.Cu", "B1")
    # 2. Overlapping circle (70,20 r=6) + rect (69,8)-(71,32); KiCad measures 31.0000 mm.
    # Rule r2 asks 30 mm (pass) so an erroneous circle-arc shortcut (22.722 mm) would be an extra.
    edge_circle(b, 70, 20, 6)
    edge_rect(b, 69, 8, 71, 32)
    smd_pad(b, "P2A", 60, 20, 1, 1, "A2", shape="circle")
    smd_pad(b, "P2B", 80, 20, 1, 1, "B2", shape="circle")
    # 3. Same geometry at x+50 with rule r3 asking 32 mm (finding at 31.0000 mm).
    edge_circle(b, 120, 20, 6)
    edge_rect(b, 119, 8, 121, 32)
    smd_pad(b, "P3A", 110, 20, 1, 1, "A3", shape="circle")
    smd_pad(b, "P3B", 130, 20, 1, 1, "B3", shape="circle")
    # 4. Overlapping NPTH holes: (170,20 d=12) cut at top and bottom by (170,14 d=5) and (170,26 d=5).
    for idx, y in enumerate((20, 14, 26)):
        d = 12 if idx == 0 else 5
        b.footprint("H%d" % idx, 170, y, 0, [("", "np_thru_hole", "circle", (0, 0), 0,
                    '(size %g %g) (drill %g) (layers "*.Mask")' % (d, d, d))])
    b.track(160, 19, 160, 21, 0.5, "F.Cu", "A4")
    b.track(180, 19, 180, 21, 0.5, "F.Cu", "B4")
    return b


def filled_edge_cuts():
    """Filled Edge.Cuts graphics (gr_rect, gr_circle, gr_poly, fp_rect, fp_circle, fp_poly):
    KiCad keeps solid-filled rects and polys, and solid- or hatch-filled circles, as filled
    shapes in copper_edge_clearance, while hatched rects/polys and unfilled shapes check edges only."""
    b = Board("filled_edge_cuts", rules={"min_clearance": 0.2, "min_copper_edge_clearance": 0.5})
    b.items.append('\t(gr_rect (start 0 0) (end 140 80) (stroke (width 0.1) (type solid)) (fill none) '
                   '(layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    # Solid gr_rect, legacy 0-width gr_rect, hatched gr_rect.
    b.items.append('\t(gr_rect (start 5 5) (end 25 25) (stroke (width 0.1) (type solid)) (fill solid) '
                   '(layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    b.track(12, 15, 18, 15, 0.4, "F.Cu", "N1")  # inside solid rect: violation (0 mm)
    b.items.append('\t(gr_rect (start 30 5) (end 50 25) (stroke (width 0) (type solid)) '
                   '(layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    b.track(37, 15, 43, 15, 0.4, "F.Cu", "N2")  # inside 0-width auto-filled rect: violation (0 mm)
    b.items.append('\t(gr_rect (start 55 5) (end 75 25) (stroke (width 0.1) (type solid)) (fill hatch) '
                   '(layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    b.track(62, 15, 68, 15, 0.4, "F.Cu", "N3")  # inside hatched rect: no violation
    # Solid gr_circle, hatched gr_circle, unfilled gr_circle.
    b.items.append('\t(gr_circle (center 90 15) (end 98 15) (stroke (width 0.1) (type solid)) (fill solid) '
                   '(layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    b.track(88, 15, 92, 15, 0.4, "F.Cu", "N4")  # inside solid circle: violation (0 mm)
    b.track(98.5, 14, 98.5, 16, 0.4, "F.Cu", "N4B")  # 0.3 mm outside solid circle: violation (0.3 mm)
    b.items.append('\t(gr_circle (center 115 15) (end 123 15) (stroke (width 0.1) (type solid)) (fill hatch) '
                   '(layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    b.track(113, 15, 117, 15, 0.4, "F.Cu", "N5")  # inside hatched circle: violation (0 mm)
    # Concave solid gr_poly, hatched gr_poly, unfilled gr_poly.
    b.items.append('\t(gr_poly (pts (xy 5 35) (xy 35 35) (xy 35 65) (xy 25 65) (xy 25 45) (xy 15 45) '
                   '(xy 15 65) (xy 5 65)) (stroke (width 0.1) (type solid)) (fill solid) '
                   '(layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    b.track(28, 50, 32, 50, 0.4, "F.Cu", "N6")  # inside solid poly: violation (0 mm)
    b.track(19, 55, 21, 55, 0.4, "F.Cu", "N6B")  # inside concave bay (outside poly): no violation
    b.items.append('\t(gr_poly (pts (xy 40 35) (xy 60 35) (xy 60 55) (xy 40 55)) '
                   '(stroke (width 0.1) (type solid)) (fill hatch) (layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    b.track(47, 45, 53, 45, 0.4, "F.Cu", "N7")  # inside hatched poly: no violation
    # Rotated footprint with filled fp_rect, fp_circle, fp_poly on Edge.Cuts.
    b.items.append(
        '\t(footprint "FP" (layer "F.Cu") (at 85 50 30) (uuid "%s")\n'
        '\t\t(property "Reference" "G1" (at 0 0) (layer "F.SilkS") (uuid "%s"))\n'
        '\t\t(fp_rect (start -5 -5) (end 5 5) (stroke (width 0.1) (type solid)) (fill solid) (layer "Edge.Cuts") (uuid "%s"))\n'
        '\t\t(fp_circle (center 20 0) (end 25 0) (stroke (width 0.1) (type solid)) (fill solid) (layer "Edge.Cuts") (uuid "%s"))\n'
        '\t\t(fp_poly (pts (xy -5 15) (xy 5 15) (xy 5 25) (xy -5 25)) (stroke (width 0.1) (type solid)) (fill solid) (layer "Edge.Cuts") (uuid "%s"))\n'
        '\t)' % (b.uuid(), b.uuid(), b.uuid(), b.uuid(), b.uuid()))
    b.track(84, 50, 86, 50, 0.4, "F.Cu", "N8")   # inside rotated fp_rect: violation
    b.track(102, 40, 103, 40, 0.4, "F.Cu", "N9")  # inside rotated fp_circle (centre ~(102.32, 40)): violation
    b.track(94, 67, 96, 67, 0.4, "F.Cu", "N10")   # inside rotated fp_poly (centre ~(95, 67.32)): violation
    return b


def creep_rounded_slot():
    """KiCad issue 23578 (plan item 101): a routed slot drawn as a rectangle with rounded corners.
    KiCad corrected the path in 10.0.4. Three slots of 1 x 10 mm between two pads, limit 13 mm:
    corner radius 0.5 mm (half circles, 12.8583 mm), 0.2 mm (12.9666 mm) and no radius
    (13.0416 mm: no finding). The board's outline is rounded too, with a via 0.4 mm from the arc
    of one corner."""
    b = creep_board("creep_rounded_slot", HV_RULE.replace("6mm", "13mm") + "(rule edge (constraint edge_clearance (min 0.5mm)))\n",
                    outline=None)
    edge_rect(b, 0, 0, 100, 30, radius=4)
    for n, (x, radius) in enumerate(((6, 0.5), (40, 0.2), (74, 0)), 1):
        smd_pad(b, "P%d" % n, x, 15, 2, 2, "HV%d" % n)
        smd_pad(b, "Q%d" % n, x + 12, 15, 2, 2, "LV%d" % n)
        edge_rect(b, x + 5.5, 10, x + 6.5, 20, radius=radius)
    b.via(98.33345, 1.66655, 0.6, 0.3, "V")
    return b


def creep_two_slots():
    """KiCad issue 24523 (plan item 101): two parallel NPTH slots, and a path between their ends.
    KiCad corrected the path in 10.0.4. The slot ends are one above the other, 0.5 mm apart: down
    past the first end, across, and down past the second: 2.5 + sqrt(1.5^2 - 1) + asin(1 / 1.5)
    = 4.3478 mm < 5 mm."""
    return parallel_slots("creep_two_slots", HV_RULE.replace("6mm", "5mm"))


def creep_two_slots_all():
    """At 30 mm KiCad also checks each track against the pads that have no net."""
    return parallel_slots("creep_two_slots_all", "(rule all (constraint creepage (min 30mm)))\n")


def parallel_slots(name, rule):
    b = creep_board(name, rule)
    for ref, x, y in (("H1", 17.5, 14), ("H2", 12.5, 15.5)):
        b.footprint(ref, x, y, 0, [("", "np_thru_hole", "oval", (0, 0), 0, '(size 6 1) (drill oval 6 1) (layers "*.Cu" "*.Mask")')])
    b.track(13, 12.5, 17, 12.5, 0.5, "F.Cu", "HV").track(13, 17, 17, 17, 0.5, "F.Cu", "LV")
    return b


def creep_joined_slots():
    """KiCad issue 24875 (plan item 101): two rounded slots that overlap, so they are one hole in
    the board. An arc of each ends at the same point (16, 14.35), in the hole. The path is round
    the left end of the first slot, 4.3209 mm; there is none through the joint."""
    b = creep_board("creep_joined_slots", HV_RULE.replace("6mm", "5mm"))
    edge_rect(b, 10, 14, 16, 15.3, radius=0.35)
    edge_rect(b, 15.6, 13.35, 22, 14.35, radius=0.4)
    b.track(11, 12.5, 15.2, 12.5, 0.5, "F.Cu", "HV").track(11, 16.8, 17, 16.8, 0.5, "F.Cu", "LV")
    return b


def zone_footprints():
    """One pair on the board and one pair in a rotated footprint."""
    b = Board("zone_footprints", default_class={"clearance": 0})
    b.outline(-2, -32, 42, 32)
    for x, y in ((0, 0), (4, 4), (20, 0), (24, 4)):
        zone(b, "A", "F.Cu", [(x, y), (x+5, y), (x+5, y+5), (x, y+5)], clearance=0)
    inside = b.items[-2:]
    del b.items[-2:]
    b.footprint("U1", 30, 0, 90, [], extra=" ".join(inside))
    return b


def zone_mixed():
    """KiCad names the board zone and omits the footprint zone."""
    b = Board("zone_mixed", default_class={"clearance": 0})
    b.outline(-2, -2, 42, 32)
    zone(b, "A", "F.Cu", [(0, 0), (5, 0), (5, 5), (0, 5)], clearance=0)
    zone(b, "A", "F.Cu", [(4, 4), (9, 4), (9, 9), (4, 9)], clearance=0)
    b.footprint("U1", 0, 0, 0, [], extra=b.items.pop())
    return b


def sliver_drawings():
    """Rounded corners leave an exposed tip. KiCad treats a hatch as solid for slivers."""
    b = Board("sliver_drawings").outline(0, 0, 90, 30)
    for i, x in enumerate(range(10, 81, 10)):
        pts = " ".join(f"(xy {x+dx} {8+dy})" for dx, dy in
                       [(-6, -1.5), (-4, -1.5), (-4, -0.5), (0, 0), (-4, 0.5), (-4, 1.5), (-6, 1.5)])
        fill = "hatch" if i == 0 else "yes"
        b.raw(f'\t(gr_poly (pts {pts}) (width 0) (fill {fill}) (layer "F.Cu") (uuid "{b.uuid()}"))')
        if i == 0:
            continue
        # At 0.1 mm from the top left, the point lies outside the 1 mm corner.
        # Halfway along the left side, the rectangle covers the point.
        y = 7.9 if i % 2 else 6
        fill = "yes" if i <= 2 else "no" if i <= 4 else "cross_hatch"
        if i <= 4:
            b.raw(f'\t(gr_rect (start {x-0.1} {y}) (end {x+3} {y+4}) (radius 1) (width 0.1) '
                  f'(fill {fill}) (layer "F.Cu") (uuid "{b.uuid()}"))')
        else:
            b.footprint(f"G{i}", x, y, 45 if i == 7 else 0, [],
                        extra=f'(fp_rect (start -0.1 0) (end 3 4) (radius 1) (width 0.1) '
                              f'(fill {fill}) (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.footprint("G8", 10, 20, 30, [], extra=f'(fp_poly (pts (xy 0 0) (xy 3 0) '
                f'(arc (start 3 0) (mid 4 1) (end 3 2)) (xy 0 2)) (width 0) (fill yes) '
                f'(layer "F.Cu") (uuid "{b.uuid()}"))')
    return b


def sliver_odd():
    """The pad centre is 0.500001 mm beyond the tip. Only the last pad covers it."""
    b = Board("sliver_odd").outline(0, 0, 50, 24)
    for i, x in enumerate((10, 20, 30, 40)):
        pts = " ".join(f"(xy {x+dx} {9.5+dy})" for dx, dy in
                       [(-6, -1.5), (-4, -1.5), (-4, -0.5), (0, 0), (-4, 0.5), (-4, 1.5), (-6, 1.5)])
        b.raw(f'\t(gr_poly (pts {pts}) (width 0) (fill yes) (layer "F.Cu") (uuid "{b.uuid()}"))')
        b.footprint(f"P{i}", x, 9.5, 0, [("1", "smd", "rect", (0.500001, 0), 0,
                                         f'(size 1.00000{i} 2) (layers "F.Cu")')])
    return b


def zone_detail():
    """One 30 nm corner is far from both the gap and the overlap inside the L's box."""
    b = Board("zone_detail").outline(-1, -1, 14, 14)
    for pts in ([(0, 0.00003), (0.00003, 0), (9, 0), (9, 2), (2, 2), (2, 9), (0, 9)],
                [(5, 5), (8, 5), (8, 8), (5, 8)], [(1, 4), (3, 4), (3, 6), (1, 6)]):
        poured(b, "N", "F.Cu", pts, pts)
    # KiCad joins the hole to the outline with a cut. One square is in
    # the hole, one crosses the rim and the third is inside the copper.
    square = [(0, 0.00003), (0.00003, 0), (12, 0), (12, 12), (0, 12)]
    fill = square + [(0, 3), (3, 3), (3, 9), (9, 9), (9, 3), (3, 3), (0, 3)]
    poured(b, "N", "B.Cu", square, fill)
    hole = " (polygon (pts (xy 3 3) (xy 9 3) (xy 9 9) (xy 3 9)))"
    b.items[-1] = b.items[-1].replace(" (filled_polygon", hole + " (filled_polygon")
    for pts in (box(1, 2, 2, 4), box(4, 4, 6, 6), box(8, 7, 10, 8)):
        poured(b, "N", "B.Cu", pts, pts)
    return b


def pad_crossing_fills():
    """Seeds 2027038988 and 2027039023. The filled polygons cross themselves."""
    b = Board("pad_crossing_fills").outline(0, 0, 30, 20)
    for ref, x, size, parts in [
        ("P1", 5, "1.4 1.3",
         '(gr_poly (pts (xy 0.6 0.2) (xy 1.4 -1.35) (xy 1 0.3) (xy -0.4 0)) (width 0.2) (fill no)) '
         '(gr_poly (pts (xy 1.3 -0.7) (xy 0.3 0.708076) (xy -1.48 0) (xy -1.25 1.15)) (width 0) (fill yes)) '
         '(gr_line (start 0.45 -0.772878) (end -0.65 -0.4) (width 0.2))'),
        ("P2", 15, "0.764362 0.957274",
         '(gr_circle (center -1.01 1.43) (end -0.362711 1.43) (width 0) (fill yes)) '
         '(gr_poly (pts (xy -1.131892 1.2) (xy -0.37 -0.75) (xy -0.522667 1.34) (xy 0.880031 -0.55)) (width 0) (fill yes))'),
    ]:
        body = (f'(size {size}) (layers "F.Cu") (options (clearance outline) (anchor circle)) '
                f'(primitives {parts})')
        b.footprint(ref, x, 10, 0, [("1", "smd", "custom", (0, 0), 0, body)])
    return b


def connection_bridge():
    """Seed 2027039364. A cut to the top of a vertical edge leaves three necks."""
    b = Board("connection_bridge", rules={"min_connection": 0.162001}).outline(0, 0, 20, 20)
    body = ('(size 1.2 0.26) (layers "F.Cu") (options (clearance outline) (anchor circle)) '
            '(primitives (gr_rect (start 0.535797 0.3) (end -0.236176 1.4) (width 0.1) (fill no)))')
    b.footprint("P1", 10, 10, 0, [("1", "smd", "custom", (0, 0), 0, body)])
    return b


def pad_fill_edges():
    """A one-nanometre stroke and a shared edge at the rectangular anchor."""
    b = Board("pad_fill_edges").outline(0, 0, 30, 20)
    for i, part in enumerate([
        '(gr_poly (pts (xy 0 0) (xy 1.5 -1) (xy 1.5 1)) (width 0.000001) (fill yes))',
        '(gr_rect (start 0.5 -0.4) (end 1.5 0.4) (width 0) (fill yes))',
    ]):
        body = ('(size 1 1) (drill 0.3) (layers "*.Cu" "*.Mask") (options (clearance outline) (anchor rect)) '
                f'(primitives {part})')
        b.footprint(f"P{i+1}", 5 + 10*i, 10, 0, [("1", "thru_hole", "custom", (0, 0), 0, body)])
    return b


def horizontal_dimension(name, height, fmt):
    b = Board(name)
    b.raw(f'\t(dimension (type aligned) (layer "Edge.Cuts") (uuid "{b.uuid()}") '
          f'(pts (xy 75 35) (xy 78 35)) (height {height}) (format {fmt}) '
          '(style (thickness 0.1) (arrow_length 1) (text_position_mode 0) (extension_height 0.5) '
          '(extension_offset 0.5) (keep_text_aligned yes)) '
          f'(gr_text "d" (at 75 34 0) (layer "Edge.Cuts") (uuid "{b.uuid()}") '
          '(effects (font (size 1 1) (thickness 0.15)))))')
    return b


def outline_dimension():
    """Seed 2027039409. The dimension sets all four limits of the board."""
    return horizontal_dimension("outline_dimension", 1, "(units 3) (units_format 1) (precision 4)")


def outline_dimension_above():
    """A negative height puts the label above the witnesses. Drop the trailing zeroes."""
    return horizontal_dimension("outline_dimension_above", -1, "(units 2) (units_format 2) (precision 4) (suppress_zeroes yes)")


def dangling_arc_radius():
    """Seed 2027045308. The start on N1 touches the other arc. On N2 it is 1 nm farther left."""
    b = Board("dangling_arc_radius").outline(0, 0, 60, 45)
    # Board.arc and Board.via use six significant digits. Keep whole nanometres here.
    for name, dy, x in (("N1", 0, "46.637888"), ("N2", 10, "46.637887")):
        net = b.net(name)
        b.raw(f'\t(via (at 43.903145 {26+dy}.879492) (size 0.8) (drill 0.2) (layers "F.Cu" "B.Cu") '
              f'(net {net}) (uuid "{b.uuid()}"))')
        b.raw(f'\t(arc (start {x} {26+dy}.830872) (mid 45.252196 {27+dy}.443597) (end 43.77057 {27+dy}.126799) '
              f'(width 0.12) (layer "F.Cu") (net {net}) (uuid "{b.uuid()}"))')
        b.raw(f'\t(arc (start 42.388528 {24+dy}.836627) (mid 43.938904 {27+dy}.391767) (end 46.873663 {26+dy}.826435) '
              f'(width 0.2) (layer "F.Cu") (net {net}) (uuid "{b.uuid()}"))')
    return b


def annular_front_ratio():
    """Seed 104097207. A padstack sets the radius of the corner without a chamfer."""
    b = Board("annular_front_ratio", rules={"min_via_annular_width": 0.13}).outline(0, 0, 40, 20)
    for i, ratio in enumerate(("0.0144", "0", "0.25"), 1):
        body = ('(size 0.7 0.7) (drill 1.2) (layers "*.Cu" "*.Mask") '
                '(padstack (mode custom) (layer "F.Cu" (shape roundrect) (size 0.7 0.7) '
                f'(roundrect_rratio {ratio}) (chamfer_ratio 0.4515) (chamfer top_right bottom_right bottom_left)))')
        b.footprint(f"P{i}", i * 10, 10, 45, [("1", "thru_hole", "circle", (0, 0), 0, body)])
    return b


def thermal_pad_union():
    """Seed 104099124. One stored spoke crosses the expanded union of the pad and its arc."""
    b = Board("thermal_pad_union", rules={"min_resolved_spokes": 4}).outline(0, 0, 20, 20)
    custom = (' (options (clearance outline) (anchor circle))'
              ' (primitives (gr_poly (pts (xy 0.5 0.4) (xy -0.5 0.4)'
              ' (arc (start -0.5 -0.3) (mid 0 -0.6) (end 0.5 -0.3))) (width 0) (fill yes))'
              ' (gr_arc (start 1.2 0.4) (mid 0.8 0.7) (end 0.3 0.3) (width 0.15)))')
    smd_pad(b, "P1", 10, 10, 0.4, 0.4, "N1", shape="custom", angle=45, extra=custom)
    b.raw(filled_zone(b, "N1", "F.Cu", [(11.1, 9.5, 13, 9.7)], (6, 6, 14, 14))
          .replace("connect_pads yes", "connect_pads"))
    return b


def tie_arc_centre():
    """Seed 104099818. The placed arc misses the marker on its polygonal outline."""
    b = Board("tie_arc_centre").outline(65, 5, 85, 25)
    arc = ('(fp_arc (start -1.8 -0.369097) (mid -0.088257 0.1) (end -0.75 -1.35) '
           f'(stroke (width 0.1) (type solid)) (layer "F.Cu") (uuid "{b.uuid()}"))')
    line = ('(fp_line (start 0.8 -0.874406) (end -1.85 -0.339204) '
            f'(stroke (width 0.1) (type solid)) (layer "F.Cu") (uuid "{b.uuid()}"))')
    pads = [("1", "smd", "circle", (-1.65923, 0.356028), 0, '(size 0.574873 0.574873) (layers "F.Cu" "F.Mask")'),
            ("2", "smd", "circle", (0.00301, -0.377344), 0, '(size 0.959094 0.959094) (layers "F.Cu" "F.Mask")')]
    b.footprint("T1", 75, 15, 242, pads, extra='(net_tie_pad_groups "1" "2") ' + arc + " " + line)
    return b


def pad_ring_paste():
    """Seed 2027046725. Only P3 loses all paste when KiCad rotates the diameter."""
    b = Board("pad_ring_paste").outline(0, 0, 40, 20)
    b.paste = True
    for i, margin in enumerate(("1.3", "1.300001", "1.300002"), 1):
        body = ('(size 0.8 0.15) (layers "F.Cu" "F.Mask" "F.Paste") '
                f'(solder_paste_margin -{margin}) (options (clearance outline) (anchor rect)) '
                '(primitives (gr_line (start 0 0) (end -0.608907 -1.4) (width 0.1)) '
                '(gr_circle (center -0.608907 -1.4) (end -0.008907 -1.4) (width 0.1) (fill no)))')
        b.footprint(f"P{i}", i * 10, 10, 246.3, [("1", "smd", "custom", (0, 0), 0, body)], extra="(attr smd)")
    return b


def arc_pad_stroke():
    """Seed 2027039558. The last arc candidate leaves a gap beside the turned pad."""
    b = Board("arc_pad_stroke").outline(0, 0, 30, 20)
    arc = ('(fp_arc (start -1.55 0.1) (mid 1.7 0.6) (end -1.15 -1.1) '
           '(stroke (width 0.1) (type solid)) (layer "B.Cu") (uuid "4be85ee0-6e91-547a-936c-bdd27c8f0321"))')
    pad = ('(pad "3" thru_hole roundrect (at -1.584699 -0.329799 30) (size 0.869254 0.773119) '
           f'(drill 0.250001) (layers "*.Cu" "*.Mask") (roundrect_rratio 0.25) (net {b.net("N1")} "N1") (uuid "d3b9e603-7e44-5c3e-9cd0-6d96385391e8"))')
    b.footprint("T1", 15, 10, 30, [], extra=arc + " " + pad)
    return b


def creep_bored_pad():
    """Seed 2027039990. The bored pad extends the bounds of the unassigned net."""
    b = creep_board("creep_bored_pad", "(rule groove (constraint creepage (min 0.8mm)))\n",
                    rules={"min_groove_width": 0.04634})
    b.footprint("G1", 5, 15, 0, [("", "np_thru_hole", "oval", (0, 0), 0,
                '(size 1 1.6) (drill oval 1 1.6) (layers "*.Cu" "*.Mask")')])
    b.footprint("B1", 25, 15.8995, 0, [("", "np_thru_hole", "circle", (0, 0), 0,
                '(size 0.6 0.6) (drill 0.3) (backdrill (size 0.7) (layers "B.Cu" "F.Cu")) (layers "*.Cu" "*.Mask")')])
    b.track(4.475, 26.5, 4.475, 23.5, 0.3, "B.Cu", "")
    b.via(6.175, 15, 0.45, 0.2, "HV2")
    return b


def area_via_corner():
    """Only the second via's outside polygon fits the area."""
    dru = """(version 1)
(rule inside (condition "A.enclosedByArea('fast')") (constraint disallow via))
"""
    b = Board("area_via_corner", dru=dru).outline(0, 0, 80, 60)
    b.raw(f'\t(zone (net 0) (net_name "") (layers "F.Cu" "B.Cu") (uuid "{b.uuid()}") (name "fast") '
          '(hatch edge 0.5) (connect_pads (clearance 0)) (min_thickness 0.25) (filled_areas_thickness no) '
          '(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed)) '
          '(placement (enabled no) (sheetname "")) (fill (thermal_gap 0.5) (thermal_bridge_width 0.5)) '
          '(polygon (pts (xy 39.782199 45.187434) (xy 37.074431 48.386396) '
          '(xy 33.875469 45.678628) (xy 36.583237 42.479666))) '
          '(polygon (pts (xy 36 45) (xy 36 46) (xy 37 46) (xy 37 45))))')
    return b.via(35, 44.5444, 0.25, 0.1, "").via(35.7, 43.75, 0.25, 0.1, "")


def neck_copper_text():
    """The midpoint of the neck hits the rotated label between the two tracks."""
    b = Board("neck_copper_text", rules={"min_connection": 0.212001, "min_track_width": 0.2})
    b.outline(0, 0, 80, 60)
    b.raw(f'\t(gr_text "I" (at 15 45 135) (layer "F.Cu") (uuid "{b.uuid()}") '
          '(effects (font (size 1.2 1) (bold yes))))')
    b.track(15.55, 43.2, 15.55, 46.8, 0.15, "F.Cu", "N1")
    b.raw('\t(via (at 15.197532 43.410673) (size 0.6) (drill 0.3) '
          f'(layers "F.Cu" "B.Cu") (net 1) (uuid "{b.uuid()}"))')
    b.raw('\t(segment (start 14.197532 44.010674) (end 16.197532 44.010674) '
          f'(width 0.2) (layer "F.Cu") (net 1) (uuid "{b.uuid()}"))')
    return b


def neck_disabled_via():
    """The first microvia keeps the back pad. The second removes it."""
    b = Board("neck_disabled_via").outline(0, 0, 80, 60)
    # Keep KiCad's default minima for the drill and annular width.
    b.rules = {"min_connection": 0.212001, "min_hole_clearance": 0, "min_hole_to_hole": 0}
    for x, dx, remove in [(35, "34.685637", ""), (45, "44.685637", "(remove_unused_layers yes) ")]:
        b.raw(f'\t(via micro (at {x} 5) (size 0.3) (drill 0.12) (layers "In14.Cu" "B.Cu") '
              f'{remove}(net 0) (uuid "{b.uuid()}"))')
        b.raw(f'\t(via (at {dx} 4.549183) (size 0.8) (drill 0.2) (layers "F.Cu" "B.Cu") '
              f'(net 0) (uuid "{b.uuid()}"))')
    return b


def neck_custom_arc():
    """An arc goes past the search boxes. A stroked polygon has a narrow link."""
    b = Board("neck_custom_arc", rules={"min_connection": 0.211999}).outline(0, 0, 80, 60)
    b.footprint("D1", 5, 5, 0, [("1", "smd", "custom", (0, 0), 0,
                '(size 0.1 1) (layers "F.Cu") (options (clearance outline) (anchor rect)) '
                '(primitives (gr_arc (start -1.4993 0.33) (mid 1.454447 1.06) '
                '(end -1.454863 0.319028) (width 0.05)))')], extra="(attr smd board_only)")
    b.footprint("D2", 25, 5, 0, [("1", "smd", "custom", (0, 0), 0,
                '(size 1 1) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.01) '
                '(options (clearance outline) (anchor rect)) (primitives '
                '(gr_poly (pts (xy 0 0.05) (xy 1.5 0.05) (xy 1.5 0.5) (xy 2.5 0.5) '
                '(xy 2.5 -0.5) (xy 1.5 -0.5) (xy 1.5 -0.05) (xy 0 -0.05)) '
                '(width 0.05) (fill yes)))')], extra="(attr smd board_only)")
    return b


def pad_polygon_lobes():
    """Crossing polygon edges leave a separate lobe only on D1."""
    b = Board("pad_polygon_lobes").outline(0, 0, 80, 60)
    b.footprint("D1", 5, 5, 0, [("1", "smd", "custom", (0, 0), 0,
                '(size 1 1.3) (layers "F.Cu") (options (clearance outline) (anchor rect)) (primitives '
                '(gr_poly (pts (xy -0.7 -0.143836) (xy -0.3 -1.4) (xy -0.5 0.05)) (width 0.1) (fill no)) '
                '(gr_poly (pts (xy 1.374951 1.498611) (xy -0.49 -0.8) (xy 0.8 0.11) (xy 1 -0.743089) '
                '(xy 0.1 -1.2) (xy -0.43 -0.5) (xy 0.6 0.5)) (width 0) (fill yes)))')], extra="(attr smd board_only)")
    b.footprint("D2", 75, 5, 0, [("1", "smd", "custom", (0, 0), 0,
                '(size 1.333364 0.67) (layers "F.Cu") (options (clearance outline) (anchor circle)) (primitives '
                '(gr_rect (start 0.454959 0) (end -1 0.37) (width 0.1) (fill no)) '
                '(gr_poly (pts (xy 0.1 1.05) (xy 0.881796 -0.3) (xy -1.340167 1.4) (xy 1 0.5) (xy 0.15 -1.4)) '
                '(width 0.05) (fill yes)) (gr_poly (pts (xy -1.392178 -0.9) (xy -0.64 0.574436) '
                '(xy 0.03 -0.33) (xy -0.85 0.7)) (width 0) (fill yes)))')], extra="(attr smd board_only)")
    return b


def mask_pad_box():
    """The opening is 1 nm beyond the search box of the backdrilled pad."""
    b = Board("mask_pad_box", rules={"min_silk_clearance": 0}).outline(0, 0, 80, 60)
    b.footprint("H1", 45, 25, 0, [("", "np_thru_hole", "circle", (0, 0), 0,
                '(size 0.5 0.5) (drill 0.5) (layers "*.Cu" "*.Mask") '
                '(backdrill (size 0.55) (layers "B.Cu" "F.Cu"))')], extra="(attr board_only)")
    b.raw(f'\t(footprint "hyperdrc:D1" (layer "F.Cu") (uuid "{b.uuid()}") (at 45 25.550001 0) '
          '(attr board_only) (pad "1" smd circle (at 0 0 0) (size 0.6 0.6) (layers "F.Cu" "F.Mask") '
          f'(net {b.net("N1")} "N1") (uuid "{b.uuid()}")))')
    return b


def silk_joined_hole():
    """A 5 um gap in the board leaves a footprint cutout around two silk items."""
    b = Board("silk_joined_hole", write_project=False)
    for a, z in [("0 0", "20 0"), ("20 0", "20 20"), ("20 20", "0 20"), ("0 20", "0 0.005")]:
        b.raw(f'\t(gr_line (start {a}) (end {z}) (stroke (width 0.05) (type default)) '
              f'(layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.footprint("H1", 5, 6, 0, [
        ("2", "smd", "rect", (0, 0.02), 0, '(size 3 0.01) (layers "F.Cu")'),
        ("1", "smd", "circle", (5, 0), 0, '(size 1 1) (layers "F.Cu")')],
        extra='(fp_circle (center 0 0) (end 1 0) (stroke (width 0.05) (type solid)) '
              f'(fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text "I" (at 5 6) (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(effects (font (size 1 1) (thickness 0.1))))')
    b.raw('\t(gr_line (start 4.5 6) (end 5.5 6) (stroke (width 0.1) (type solid)) '
          f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_arc_gap():
    """The footprint arc ends just over 10 um from the line after rotation."""
    b = Board("silk_arc_gap").outline(0, 0, 80, 60)
    b.raw(f'\t(footprint "hyperdrc:H1" (layer "F.Cu") (uuid "{b.uuid()}") (at 35 5 30) (attr board_only)')
    for edge in ["fp_line (start -1.737619 1.167387) (end 1.879796 0.921129)",
                 "fp_arc (start -0.142177 -2.088516) (mid 1.770468 -1.195985) (end 1.883006 0.911658)",
                 "fp_arc (start -1.737619 1.167387) (mid -1.265487 -0.620108) (end -0.142177 -2.088516)"]:
        b.raw(f'\t\t({edge} (stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw('\t)')
    b.raw(f'\t(gr_text "I" (at 35 70) (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(effects (font (size 1 1) (thickness 0.1))))')
    b.raw('\t(gr_line (start 34.5 70) (end 35.5 70) (stroke (width 0.1) (type solid)) '
          f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    return b


def silk_arc_chord():
    """A chord crosses the gap between letters, outside the arc hit tolerance."""
    b = Board("silk_arc_chord", rules={"min_copper_edge_clearance": 0, "min_silk_clearance": 0})
    b.outline(0, 0, 80, 60)
    b.raw(f'\t(footprint "test:cutout" (layer "F.Cu") (uuid "{b.uuid()}") (at 25 45 0) (attr board_only exclude_from_bom)')
    b.raw(f'\t\t(property "Reference" "O9" (at 0 0) (layer "F.SilkS") (uuid "{b.uuid()}") (effects (font (size 1 1))))')
    b.raw('\t\t(fp_line (start -1.55409 -2.309817) (end -2.309817 1.55409) '
          f'(stroke (width 0) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw('\t\t(fp_arc (start 2.309817 -1.55409) (mid 0 0) (end 1.55409 2.309817) '
          f'(stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw('\t\t(fp_line (start 2.309817 -1.55409) (end -1.55409 -2.309817) '
          f'(stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw('\t\t(fp_line (start -2.309817 1.55409) (end 1.55409 2.309817) '
          f'(stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw('\t)')
    return b


def silk_arc_build():
    """The curved footprint crosses itself only at the project error."""
    b = Board("silk_arc_build", rules={"min_copper_edge_clearance": 0.3, "min_silk_clearance": 0})
    b.raw('\t(gr_rect (start 0 0) (end 80 60) (radius 3) '
          f'(stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw(f'\t(footprint "test:o6" (layer "B.Cu") (uuid "{b.uuid()}") (at 15 15 270) (attr board_only exclude_from_bom)')
    b.raw(f'\t\t(property "Reference" "O6" (at 0 0) (layer "F.SilkS") (uuid "{b.uuid()}") (effects (font (size 1 1))))')
    b.raw('\t\t(fp_line (start 0.118592 -2.713891) (end 2.291003 1.459649) '
          f'(stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw('\t\t(fp_arc (start -2.409595 1.254242) (mid 0.002326 -0.053234) (end 2.291003 1.459649) '
          f'(stroke (width 0.1) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw('\t\t(fp_curve (pts (xy 0.118592 -2.713891) (xy -1.830304 -2.281907) (xy -2.841579 -0.694654) (xy -2.409595 1.254242)) '
          f'(stroke (width 0.000001) (type default)) (layer "Edge.Cuts") (uuid "{b.uuid()}"))')
    b.raw('\t)')
    return b


def connection_ring_bridge():
    """Two intersecting rings leave a hole with a vertical left side and two local tops."""
    b = Board("connection_ring_bridge", rules={"min_connection": 0.222}).outline(0, 0, 40, 40)
    b.footprint("D1", 25, 25, 0, [("", "np_thru_hole", "custom", (0, 0), 0,
                '(size 1.3 0.1) (drill oval 0.3 0.7) (layers "F.Cu" "B.Mask") '
                '(options (clearance outline) (anchor circle)) (primitives '
                '(gr_circle (center 1.2 0.764031) (end 1.8 0.764031) (width 0) (fill no)) '
                '(gr_circle (center 1.3 1.3) (end 1.752823 1.3) (width 0.05) (fill no)))')])
    return b


def connection_scanline():
    """Seed 2027036206. Only the front layer has the distant arc."""
    b = Board("connection_scanline", rules={"min_connection": 0.212}).outline(0, 0, 50, 40)
    net = b.net("A")
    # Keep the coordinates in whole nm. Board.track and Board.arc use six significant digits.
    for layer in ("F.Cu", "B.Cu"):
        for start, end in (("14.90533 35.16456", "13.504018 37.600392"), ("16.495982 32.399608", "14.90533 35.16456")):
            b.raw(f'\t(segment (start {start}) (end {end}) (width 0.2) (layer "{layer}") (net {net}) (uuid "{b.uuid()}"))')
    b.raw('\t(arc (start 43.928298 35.696082) (mid 44.567636 35.728862) (end 44.944033 35.211026) '
          f'(width 0.12) (layer "F.Cu") (net {net}) (uuid "{b.uuid()}"))')
    return b


def connection_via_span():
    """Seed 2027019612. The microvia flashes on B.Cu despite its disabled start layer."""
    b = Board("connection_via_span", inner=4, rules={"min_connection": 0.111999}).outline(0, 0, 20, 20)
    b.via(4.675, 15, 0.45, 0.4, "A")
    b.via(5, 15, 0.2, 0.12, "A", ("In17.Cu", "B.Cu"), extra=" micro")
    return b


def connection_scanline_via():
    """A distant via changes the rounded intersection at the track joint."""
    b = Board("connection_scanline_via", rules={"min_connection": 0.172}).outline(0, 0, 80, 60)
    b.via(55, 55, 0.8, 0.3, "N")
    for start, end in (("35.376113 55.741527", "35.005766 55.011368"),
                       ("35.005766 55.011368", "33.64294 52.324484")):
        b.raw(f'\t(segment (start {start}) (end {end}) (width 0.15) (layer "B.Cu") '
              f'(net {b.net("N")}) (uuid "{b.uuid()}"))')
    return b


def connection_rect_order():
    """Seed 2027017397. The rectangle starts at its upper right corner."""
    b = Board("connection_rect_order", rules={"min_connection": 0.222}).outline(0, 0, 40, 60)
    body = ('(size 0.7 0.7) (layers "F.Cu") (options (clearance outline) (anchor circle)) '
            '(primitives (gr_rect (start 0.35 -0.77) (end -0.4 0.321922) (width 0.1) (fill no)))')
    b.footprint("P1", 25, 45, 290, [("1", "smd", "custom", (0, 0), 0, body)])
    return b


def connection_rect_rotated():
    """KiCad normalizes rectangle corners before it strokes a custom pad."""
    b = Board("connection_rect_rotated", rules={"min_connection": 0.112001}).outline(0, 0, 20, 20)
    b.footprint("D1", 5, 5, 45, [
        ("1", "thru_hole", "custom", (0, 0), 0,
         '(size 1.4 1) (drill oval 0.1 0.35) (layers "*.Cu" "*.Mask") '
         '(options (clearance outline) (anchor rect)) '
         '(primitives (gr_rect (start -0.11 0.7) (end -0.3 0.784962) (width 0.05) (fill no)))')
    ])
    return b


def connection_polygon_arc():
    """A custom pad has a semicircle at the end of a neck. The anchor sits on the left."""
    b = Board("connection_polygon_arc", rules={"min_connection": 0.2}).outline(0, 0, 14, 10)
    b.footprint("J1", 4, 5, 0, [("1", "smd", "custom", (0, 0), 0,
                '(size 1 1) (layers "F.Cu") (options (clearance outline) (anchor rect)) '
                '(primitives (gr_poly (pts (xy -1 -1) (xy 1 -1) (xy 1 0) (xy 3 0) (xy 3 -1) '
                '(arc (start 4 -1) (mid 5 0) (end 4 1)) (xy 3 1) (xy 3 0.15) (xy 1 0.15) '
                '(xy 1 1) (xy -1 1)) (width 0) (fill yes)))')])
    return b


def copper_alias():
    """Reports use the display name. Sliver exclusions use the standard name."""
    b = Board("copper_alias", inner=2, rules={"min_connection": 0.2}, dru="""(version 1)
(rule "N (class 'Default')" (condition "A.NetClass == 'Default'")
  (constraint connection_width (min 0.21mm)) (constraint creepage (min 0.1mm)))
""").outline(0, 0, 48, 30)
    pts = [(3, 7), (5, 7), (5, 8), (7, 8), (7, 7), (9, 7), (9, 10), (7, 10),
           (7, 8.15), (5, 8.15), (5, 10), (3, 10)]
    poured(b, "N", "In1.Cu", pts, pts)
    neck = last_uuid(b)
    b.raw(f'\t(gr_poly (pts (xy 3 13) (xy 5 13) (xy 5 14) (xy 9 14.5) (xy 5 15) (xy 5 16) (xy 3 16)) '
          f'(width 0) (fill yes) (layer "In1.Cu") (uuid "{b.uuid()}"))')
    zones = []
    for x in (25, 28):
        pts = [(x, 10), (x+6, 10), (x+6, 17), (x, 17)]
        poured(b, "Z", "In1.Cu", pts, pts)
        zones.append(last_uuid(b))
    zero = "00000000-0000-0000-0000-000000000000"
    b.exclusions = [[f"copper_sliver|9000000|14500000|{zero}|In1.Cu", "tip"],
                    [f"connection_width|7000000|8075000|{neck}|{zero}", "neck"],
                    [f"zones_intersect|29500000|10000000|{zones[0]}|{zones[1]}", "overlap"]]
    b.text = b.pcb().replace('(4 "In1.Cu" signal)', '(4 "In1.Cu" power "GND1")')
    return b


def connection_silent():
    """A pad, track and graphic meet. Neither possible rule reports the 0.15 mm neck."""
    b = Board("connection_silent", rules={"min_connection": 0.1}, dru="""(version 1)
(rule drawn (condition "A.Type == 'Graphic' || B.Type == 'Graphic'")
  (severity ignore) (constraint connection_width (min 0.25mm)))
""").outline(0, 0, 16, 10)
    body = f'(size 2 2) (layers "F.Cu") (net {b.net("N")} "N")'
    b.footprint("J1", 5, 5, 0, [("1", "smd", "rect", (0, 0), 0, body),
                                 ("2", "smd", "rect", (5, 0), 0, body)])
    b.track(5, 5, 10, 5, 0.15, "F.Cu", "N")
    b.raw(f'\t(gr_line (start 9 5) (end 9.1 5) (width 0.03) (layer "F.Cu") (net {b.net("N")}) (uuid "{b.uuid()}"))')
    return b


def zone_tip():
    """Outline details that KiCad drops before it compares the zones: an 80 nm by 20 nm tip that
    reaches into the next zone, and a neck 1 mm long and 31 nm wide that another zone crosses."""
    b = Board("zone_tip", default_class={"clearance": 0})
    b.outline(-1, -1, 10, 12)
    zone(b, "A", "F.Cu", [(0, 0), (5, 0), (5, 2), (5.000080, 2.000010),
                          (5, 2.000020), (5, 5), (0, 5)], clearance=0, fine=True)
    zone(b, "A", "F.Cu", [(5.000060, 1), (9, 1), (9, 4), (5.000060, 4)], clearance=0, fine=True)
    zone(b, "A", "F.Cu", [(0, 7), (1.5, 7), (1.5, 9), (2.5, 9), (2.5, 7), (4, 7), (4, 11), (2.5, 11),
                          (2.5, 9.000031), (1.5, 9.000031), (1.5, 11), (0, 11)], clearance=0, fine=True)
    zone(b, "A", "F.Cu", [(1.6, 8.8), (2.4, 8.8), (2.4, 9.2), (1.6, 9.2)], clearance=0, fine=True)
    # This check uses outlines. Suppress the unrelated warning for missing fills.
    b.items = [item.replace("(fill (thermal_gap", "(fill yes (thermal_gap") for item in b.items]
    return b


def connection_width_custom():
    """Seed 42. A reversed arc joins the other primitives of a rotated through-hole pad."""
    b = Board("connection_width_custom", inner=4, rules={"min_connection": 0.211999, "max_error": 0.005})
    b.outline(0, 0, 10, 10)
    body = ('(size 1.206639 0.94712) (drill 1.2) (layers "F.Cu" "F.Mask")'
            ' (options (clearance outline) (anchor rect)) (primitives'
            ' (gr_rect (start 0.1 -0.88) (end 1.444317 -0.9) (width 0.05) (fill no))'
            ' (gr_circle (center 0.8 -0.640261) (end 1.18342 -0.640261) (width 0.1) (fill yes))'
            ' (gr_arc (start 0.727057 0.55) (mid 0.15 -1.3) (end -0.5 0.9) (width 0.1)))')
    b.footprint("J1", 5, 5, 90, [("1", "thru_hole", "custom", (0, 0), 0, body)])
    return b


def connection_width():
    """Item 18. Fixed fills retain the corners of the necks at the rule limit."""
    b = Board("connection_width", rules={"min_connection": 0.2, "max_error": 0.005}, dru='''(version 1)
(rule back (layer "B.Cu") (severity error) (constraint connection_width (min 0.3mm)))
''')
    b.outline(0, 0, 50, 35)
    body = '(size 2 2) (layers "F.Cu") (net %d "N")' % b.net("N")
    b.footprint("J1", 5, 5, 0, [(str(i), "smd", "rect", (x, 0), 0, body)
                                 for i, x in enumerate([0, 5], 1)])
    b.track(5, 5, 10, 5, 0.15, "F.Cu", "N")

    def fill(points, layer="F.Cu", priority=0):
        zone(b, "N", layer, points, priority=priority, fine=True)
        pts = " ".join("(xy %.6f %.6f)" % p for p in points)
        b.items[-1] = b.items[-1][:-1].replace("(fill (thermal", "(fill yes (thermal")
        b.items[-1] += ' (filled_polygon (layer "%s") (pts %s)))' % (layer, pts)

    for x, width in [(5, 0.187999), (15, 0.188), (25, 0.188001)]:
        pts = [(x, 10), (x+2, 10), (x+2, 11), (x+4, 11), (x+4, 10), (x+6, 10),
               (x+6, 13), (x+4, 13), (x+4, 11+width), (x+2, 11+width), (x+2, 13), (x, 13)]
        fill(pts)
        fill(pts, "B.Cu")
    # A pad and two fills meet at narrow corners.
    b.footprint("J2", 5, 20, 0, [("1", "smd", "rect", (0, 0), 0, body)])
    fill([(6, 20.9), (8, 20.9), (8, 23), (6, 23)])
    fill([(8, 22.87), (10, 22.87), (10, 25), (8, 25)], priority=1)
    # The fill leaves four 0.12 mm thermal spokes at the pad.
    b.footprint("J3", 30, 24, 0, [("1", "smd", "rect", (0, 0), 0, body)])
    for i in range(4):
        def turn(x, y):
            for _ in range(i):
                x, y = -y, x
            return 30 + x, 24 + y
        fill([turn(x, y) for x, y in [(-4, -4), (4, -4), (2, -2), (0.06, -2),
                                      (0.06, -1), (-0.06, -1), (-0.06, -2), (-2, -2)]], priority=i)
    return b


def zones_intersect():
    """Item 18: copper zones of one net and one priority whose outlines overlap or touch, one pair
    in each 12 mm cell. The outlines count, not the fills (no zone here has a fill polygon)."""
    b = Board("zones_intersect", inner=2)
    b.outline(0, 0, 102, 64)
    cells = iter([(2 + 12 * i, 2 + 12 * j) for j in range(5) for i in range(8)])

    def box(x0, y0, x1, y1):
        return [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]

    def pair(first, second, net="GND", net2=None, layers=("F.Cu",), layers2=None, prio2=0, more=""):
        ox, oy = next(cells)
        at = lambda p: "%.6f %.6f" % (ox + p[0], oy + p[1])
        for n, ls, prio, extra, rings in ((net, layers, 0, "", first),
                                          (net if net2 is None else net2, layers2 or layers, prio2, more, second)):
            body = ""
            for ring in rings:
                pts = ["(arc (start %s) (mid %s) (end %s))" % tuple(at(q) for q in p) if isinstance(p[0], tuple)
                       else "(xy %s)" % at(p) for p in ring]
                body += " (polygon (pts %s))" % " ".join(pts)
            b.items.append('\t(zone (net %d) (net_name "%s") (layers %s) (uuid "%s") (hatch edge 0.5) (priority %d)%s'
                           ' (connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no)'
                           ' (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))%s)' % (
                               b.net(n), n, " ".join('"%s"' % l for l in ls), b.uuid(), prio, extra, body))

    base, over = box(0, 0, 5, 5), box(4, 4, 9, 9)
    ell = [(0, 0), (9, 0), (9, 2), (2, 2), (2, 9), (0, 9)]
    # Reported: 14 pairs, one of them on two layers.
    pair([base], [over])
    pair([base], [over], net="")                                                  # no net counts as one net
    pair([base], [over], layers=("F.Cu", "In1.Cu", "B.Cu"), layers2=("In1.Cu", "In2.Cu", "B.Cu"))
    pair([base], [box(5, 0, 9, 5)])                                               # an edge touches
    pair([base], [box(5, 5, 9, 9)])                                               # a corner touches
    pair([base], [box(1, 1, 2, 2)])                                               # one inside the other
    pair([base, box(1, 1, 4, 4)], [box(1, 2, 3, 3)])                              # touches a hole from inside
    pair([base, box(3, 1, 5, 4)], [box(5, 3, 7, 4.5)])                            # past a hole open to the outside
    pair([ell, box(4, 4, 8, 8)], [box(5, 5, 6, 6)])                               # a hole outside its outline is copper
    pair([[(0, 0), (5, 5), (5, 0), (0, 5)]], [box(4, 2, 4.5, 3)])                 # an outline that crosses itself
    pair([[(0, 0), (9, 0), (9, 9), (2, 9), (2, 2), (7, 2), (7, 7), (0, 7)]], [box(3, 3, 4, 4)])
    h = 5 * 0.5 ** 0.5
    disc = [((5, 0), (h, h), (0, 5)), (0, 0)]
    corner = lambda off: [((5 + off) * 0.5 ** 0.5,) * 2, (8, 7), (8, 8), (7, 8)]
    pair([disc], [corner(0.0003)])                 # 0.3 um off the arc: KiCad's chain runs 0.5 um outside it
    pair([base], [[(4.999999, 0), (9, 0), (9, 5), (4.999999, 5)]])
    pair([[(8, 3), (3, 3), (3, 2), (2, 2), (2, 4), (3, 4), (3, 3)]], [base])      # a spike crosses the outline
    # Not reported.
    pair([base], [over], net2="VCC")
    pair([base], [over], net2="")
    pair([base], [over], prio2=1)
    pair([base], [over], layers=("F.Cu", "In1.Cu"), layers2=("In2.Cu", "B.Cu"))
    pair([base], [over], more=" (attr (teardrop (type padvia)))")
    pair([base], [box(5.000001, 0, 9, 5)])                                        # 1 nm apart
    pair([base, box(1, 1, 4, 4)], [box(2, 2, 3, 3)])                              # inside a hole
    pair([base, box(3, 1, 5, 4)], [box(5, 2, 7, 3)])                              # at a hole's edge along the outline
    pair([base, box(3, 1, 9, 4)], [box(7, 2, 8, 3)])                              # outside the outline's own box
    pair([[(0, 0), (5, 0), (5, 2), (9, 2), (5, 2), (5, 5), (0, 5)]], [box(8, 1, 10, 3)])     # at a spike
    pair([ell], [box(3, 3, 8, 8)])                                                # only the boxes meet
    pair([disc], [corner(0.0008)])
    return b


def creep_graphics():
    """Board copper graphics can start, end or shorten a creepage path in KiCad 10.0.9.
    Footprint drawings bridge physical creepage only."""
    b = creep_board("creep_graphics", '(rule all (constraint creepage (min 3mm)))\n'
                    '(rule drawing (condition "A.Type == \'Graphic\'") (constraint creepage (min 3.5mm)))\n',
                    outline=(0, 0, 90, 42))
    pen = '(stroke (width 0.2) (type solid))'
    # Floating board line (no net) 1.8 mm from LINE track: KiCad reports a creepage finding.
    b.raw(f'\t(gr_line (start 5 5) (end 10 5) {pen} (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.track(5, 7, 10, 7, 0.2, "F.Cu", "LINE")
    # Footprint drawing 0.8 mm from FOOTPRINT track: excluded from KiCad's model, physical only.
    b.footprint("P1", 20, 7, 0, [], extra=f'(fp_line (start -1 0) (end 1 0) {pen} (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.track(19, 6, 21, 6, 0.2, "F.Cu", "FOOTPRINT")
    # Connected board line touching SH_A shortens the SH_A -> SH_B creepage from 6.8 mm to 1.8 mm.
    b.track(32, 5, 32, 7, 0.2, "F.Cu", "SH_A")
    b.raw(f'\t(gr_line (start 32 6) (end 37 6) {pen} (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.track(39, 5, 39, 7, 0.2, "F.Cu", "SH_B")
    # Floating board line between two 4.8 mm tracks: bridges physical path to 1.6 mm.
    b.track(50, 5, 50, 7, 0.2, "F.Cu", "BR_A")
    b.raw(f'\t(gr_line (start 51 6) (end 54 6) {pen} (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.track(55, 5, 55, 7, 0.2, "F.Cu", "BR_B")
    # Every board graphic shape on B.Cu: off-center-mid arc (KiCad swaps ends), unfilled circle
    # ring, filled circle disc (width 0), filled rect, filled triangle, and Bezier curve.
    for x, body, name in [
        (8, f"arc (start 7 24) (mid 7.04 23.72) (end 9 24) {pen}", "ARC"),
        (21, f"circle (center 21 24) (end 22 24) {pen} (fill no)", "RING"),
        (34, 'circle (center 34 24) (end 35 24) (stroke (width 0) (type solid)) (fill yes)', "DISC"),
        (47, f"rect (start 46 23) (end 48 25) {pen} (fill yes)", "RECT"),
        (60, f"poly (pts (xy 59 25) (xy 60 23) (xy 61 25)) {pen} (fill yes)", "POLY"),
        (73, f"curve (pts (xy 72 24) (xy 72.5 22.8) (xy 73.5 22.8) (xy 74 24)) {pen}", "CURVE"),
    ]:
        b.raw(f'\t(gr_{body} (layer "B.Cu") (net {b.net(name)}) (uuid "{b.uuid()}"))')
        b.track(x - 1, 21, x + 1, 21, 0.2, "B.Cu", name + "_TRACK")
    return b


def creep_text_graphics():
    """Board drawings can end a creepage path. Plain text and footprint drawings cannot."""
    b = creep_board("creep_text_graphics", '(rule all (constraint creepage (min 3mm)))\n'
                    '(rule drawing (condition "A.Type == \'Graphic\'") (constraint creepage (min 3.5mm)))\n',
                    outline=(0, 0, 70, 36))
    pen = '(stroke (width 0.2) (type solid))'
    style = '(effects (font (size 2.1 2.1) (thickness 0.2)))'
    # The no-net lines bound the board text box. Its label contains brackets.
    b.raw(f'\t(gr_line (start 5 5) (end 10 5) {pen} (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.track(5, 7, 10, 7, 0.2, "F.Cu", "LINE")
    b.raw(f'\t(gr_line (start 55 30) (end 60 30) {pen} (layer "B.Cu") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_text_box "[V]" (start 17 11) (end 23 15) (layer "F.Cu") (uuid "{b.uuid()}") '
          f'{pen} (margins 0.4 0.4 0.4 0.4) {style})')
    b.track(19, 10, 21, 10, 0.2, "F.Cu", "BOX")
    b.raw(f'\t(gr_text "I" (at 32 11) (layer "F.Cu") (uuid "{b.uuid()}") {style})')
    b.track(31, 9, 33, 9, 0.2, "F.Cu", "PLAIN")
    b.footprint("P1", 44, 11, 0, [], extra=f'(fp_line (start -1 0) (end 1 0) {pen} (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.track(43, 10, 45, 10, 0.2, "F.Cu", "FOOTPRINT")
    # KiCad swaps the arc ends because the midpoint is close to the start.
    for x, body, name in [(8, "arc (start 7 24) (mid 7.04 23.72) (end 9 24)", "ARC"),
                          (21, "circle (center 21 24) (end 22 24) (fill no)", "RING"),
                          (35, "rect (start 34 23) (end 36 25) (fill yes)", "RECT")]:
        b.raw(f'\t(gr_{body} {pen} (layer "B.Cu") (net {b.net(name)}) (uuid "{b.uuid()}"))')
        b.track(x - 1, 21, x + 1, 21, 0.2, "B.Cu", name + "_TRACK")
    # A track inside the box is closer to the glyph than to any border.
    b.raw(f'\t(gr_text_box "I" (start 47 18) (end 57 28) (layer "F.Cu") (uuid "{b.uuid()}") '
          f'{pen} (margins 0.4 0.4 0.4 0.4) (effects (font (face "FreeMono") (size 2.1 2.1))) '
          '(render_cache "I" 0 (polygon (pts (xy 51.8 22) (xy 52.1 22) (xy 52.1 24) (xy 51.8 24)))))')
    b.track(53, 22, 53, 24, 0.2, "F.Cu", "GLYPH")
    return b


def creep_text_box():
    """A text box alone does not extend the no-net bounding box."""
    b = creep_board("creep_text_box", "(rule all (constraint creepage (min 3mm)))\n")
    b.track(19, 10, 21, 10, 0.2, "F.Cu", "A")
    b.raw(f'\t(gr_text_box "I" (start 17 11) (end 23 15) (layer "F.Cu") (uuid "{b.uuid()}") '
          '(stroke (width 0.2) (type solid)) (margins 0.4 0.4 0.4 0.4) (effects (font (size 2.1 2.1) (thickness 0.2))))')
    return b


REVIEW_CREEPAGE_BOARDS = [creep_nested_panel, creep_floating_npth, creep_graphics, creep_text_graphics, creep_text_box, creep_panel, creep_bezier, creep_round, creep_max_only, creep_back_rule, creep_hole_track, creep_kicad_arcs,
                          creep_renet, creep_target, creep_target_alone, creep_edge_copper, creep_edge_track, creep_round_rects,
                          creep_round_walls, creep_fine_walls, creep_coarse_slot, creep_slot_limits,
                          creep_slot_sides, creep_small_cutouts, creep_track_ends, creep_zero_tracks,
                          creep_groove, creep_groove_crossings, creep_groove_vee, creep_groove_limit,
                          creep_groove_padstack, creep_bored_pad, creep_bored_via, creep_bare_drill, creep_groove_custom,
                          creep_groove_slots, creep_groove_arcs, creep_groove_walls,
                          creep_groove_guard, creep_groove_open, creep_groove_round,
                          creep_arc_hole, creep_outline_overlap, creep_panel_outside, creep_copper_text,
                          creep_overlap_cutouts,
                          creep_rounded_slot, creep_two_slots, creep_two_slots_all, creep_joined_slots, creep_wall_visibility]

CREEPAGE_BOARDS = [creep_ties, creep_gap, creep_conditional, creep_slot, creep_round_slot, creep_disabled, creep_npth,
                   creep_npth_slot, creep_notch, creep_arcs,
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
    0.1 mm annular width, 0.1 mm microvia drill, 0.3 mm Default class microvia diameter, 0.2 mm clearance,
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
    # Default's microvia diameter overrides the board minimum of 0.2 mm.
    b.via(30, 5, 0.25, 0.10, "A", ("F.Cu", "In1.Cu"), " micro")
    b.via(33, 5, 0.30, 0.10, "A", ("F.Cu", "In1.Cu"), " micro")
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


def outline_old():
    """Item 54: arcs in the format before KiCad 6 (centre, start and angle), in the board's outline,
    in a cutout of two arcs that go opposite ways, and in a turned footprint, each with copper
    about 0.3 mm from it. All are closed."""
    b = Board("outline_old", rules={"min_copper_edge_clearance": 0.5})
    b.version = 20171130

    def old_arc(centre, start, angle, kind="gr"):
        return '(%s_arc (start %g %g) (end %g %g) (angle %g) (layer "Edge.Cuts") (width 0.05) (uuid "%s"))' % (
            (kind,) + centre + start + (angle, b.uuid()))
    loop(b, [(40, 0), (0, 0), (0, 30), (40, 30)], close=False)
    b.raw("\t" + old_arc((40, 15), (40, 0), 180))
    b.via(54.2, 15, 0.8, 0.4, "A")
    b.raw("\t" + old_arc((15, 15), (18, 15), 180))
    b.raw("\t" + old_arc((15, 15), (18, 15), -180))
    b.via(15, 11.3, 0.8, 0.4, "A")
    b.track(12, 18.4, 18, 18.4, 0.25, "F.Cu", "A")
    b.footprint("J1", 28, 15, 30, [], extra=" ".join([
        old_arc((0, 0), (3, 0), 90, "fp"), edge(b, "line", "(start 0 0) (end 3 0)", "fp"), edge(b, "line", "(start 0 0) (end 0 3)", "fp")]))
    b.via(31.574, 15.958, 0.8, 0.4, "A")
    return b


def margin_edges():
    """Both edge searches can report the same via. Only Margin keeps its stroke."""
    b = Board("margin_edges", rules={"min_copper_edge_clearance": 0.3}, extra_layers=('(27 "Margin" user)',),
              dru="""(version 1)
(rule wide (condition "A.Layer == 'Margin' && A.Line_Width == 0.4mm") (constraint edge_clearance (min 0.5mm)))
""").outline(0, 0, 50, 40)
    line, via = b.uuid(), b.uuid()
    b.raw(f'\t(gr_line (start 2 0.1) (end 10 0.1) (stroke (width 0.4) (type solid)) (layer "Margin") (uuid "{line}"))')
    b.via(5, 0.5, 0.6, 0.3, "A", uid=via)
    b.exclusions.append([f"copper_edge_clearance|5000000|100000|{line}|{via}", "Margin only"])
    b.track(7, 0.8, 9, 0.8, 0.2, "B.Cu", "B")
    b.footprint("J1", 15, 10, 90, [], extra=f'(fp_line (start 0 0) (end 0 5) (stroke (width 0.6) (type solid)) '
                f'(layer "Margin") (uuid "{b.uuid()}"))')
    b.track(16, 10.6, 18, 10.6, 0.2, "F.Cu", "C")
    b.raw(f'\t(gr_rect (start 22 10) (end 26 14) (stroke (width 0.6) (type solid)) (fill yes) (layer "Margin") (uuid "{b.uuid()}"))')
    b.track(23, 14.6, 25, 14.6, 0.2, "F.Cu", "D")
    b.raw(f'\t(gr_circle (center 35 12) (end 37 12) (stroke (width 0.6) (type solid)) (fill no) (layer "Margin") (uuid "{b.uuid()}"))')
    b.track(37.6, 12, 39, 12, 0.2, "F.Cu", "E")
    for i, stroke in enumerate(("(width 0.4) (stroke (type solid))",
                                "(width 0.4) (stroke (width 0.8) (type solid))",
                                "(stroke (width 0.8) (type solid)) (width 0.4)")):
        x = 15 + 10 * i
        b.raw(f'\t(gr_line (start {x} 4) (end {x+5} 4) {stroke} (layer "Margin") (uuid "{b.uuid()}"))')
        b.track(x, 4.65, x + 5, 4.65, 0.2, "F.Cu", f"Width{i}")
    # A 0.4 mm stroke selects the 0.5 mm rule. KiCad drops the stroke
    # against segments and polygon edges, but keeps it against round copper.
    for y, fill in ((23, "no"), (34, "yes")):
        for x in (7, 19, 31, 43):
            b.raw(f'\t(gr_circle (center {x} {y}) (end {x+2} {y}) (stroke (width 0.4) (type solid)) '
                  f'(fill {fill}) (layer "Margin") (uuid "{b.uuid()}"))')
        b.track(6, y - 2.4, 8, y - 2.4, 0.2, "F.Cu", "Near" + fill)
        b.track(6, y + 2.65, 8, y + 2.65, 0.2, "F.Cu", "Far" + fill)
        b.via(9.65, y, 0.6, 0.3, "Via" + fill)
        b.raw(filled_zone(b, "", "F.Cu", [(21.35, y - 1, 23, y + 1)]))
        b.raw(filled_zone(b, "", "F.Cu", [(15, y - 1, 16.4, y + 1)]))
        b.arc((20, y - 3.65), (19, y - 2.65), (18, y - 3.65), 0.2, "F.Cu", "Arc" + fill)
        smd_pad(b, f"R{y}1", 33.65, y, 0.6, 0.6, "Round" + fill, "circle")
        smd_pad(b, f"R{y}2", 28.35, y, 0.6, 0.6, "Rect" + fill)
        smd_pad(b, f"R{y}3", 31, y + 2.65, 0.6, 0.6, "Turned" + fill, angle=45)
        smd_pad(b, f"R{y}4", 45.65, y, 0.6, 1, "Oval" + fill, "oval")
        smd_pad(b, f"R{y}5", 40.35, y, 0.6, 0.6, "Corners" + fill, "roundrect", extra=" (roundrect_rratio 0.25)")
    return b


def graphic_negative_width():
    """KiCad preserves the negative stroke in a saved filled polygon but measures zero."""
    b = Board("graphic_negative_width", dru="""(version 1)
(rule fill (layer F.SilkS) (condition "A.Line_Width == 0mm") (constraint disallow graphic))
(rule line (layer F.Fab) (condition "A.Line_Width == 0.1mm") (constraint disallow graphic))
""").outline(0, 0, 40, 40)
    b.footprint("J1", 10, 10, 0, [], extra=f'(fp_poly (pts (xy 0 0) (xy 2 0) (xy 0 2)) '
                f'(stroke (width -0.000001) (type solid)) (fill yes) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_line (start 14 10) (end 16 10) (width -0.5) (layer "F.Fab") (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_rect (start 17 10) (end 19 12) (stroke (width -0.000001) (type solid)) (layer "F.Fab") (uuid "{b.uuid()}"))')
    return b


def outline_variables():
    """Use left and top justification so both dimensions affect the marker position."""
    b = Board("outline_variables", severities={"unresolved_variable": "warning"})
    b.text_variables = {"LABEL": "AA"}
    for text, x, y in (("${DRC_WARNING}", 40, 10), ("${DRC_ERROR message}", 10, 30),
                       ("${LABEL}", 12, 40), ("${MISSING}", 5, 20)):
        b.raw(f'\t(gr_text "{text}" (at {x} {y} 0) (layer "F.Fab") (uuid "{b.uuid()}") '
              '(effects (font (size 1 1) (thickness 0.15)) (justify left top)))')
    return b


def outline_none():
    """Item 54: a board without an outline is one finding about the board; text on the layer is
    not an outline."""
    b = Board("outline_none")
    b.track(10, 10, 30, 10, 0.25, "F.Cu", "A")
    b.raw('\t(gr_text "t" (at 20 20) (layer "Edge.Cuts") (uuid "%s") (effects (font (size 1 1) (thickness 0.15))))' % b.uuid())
    return b


BD = '(backdrill (size %g) (layers "B.Cu" "In2.Cu"))'
UNUSED = "(remove_unused_layers yes) (keep_end_layers no)"
BORED_CREEPAGE = ("(rule hv (condition \"A.NetName == 'H*' && B.NetName == 'L*'\") (constraint creepage (min 2mm)))\n"
                  "(rule all_hole (condition \"A.NetName == 'AH' && B.NetName == ''\") (constraint creepage (min 0.45mm)))\n")
FIRST, LAST = "00000000-0000-4000-8000-%012d", "ffffffff-0000-4000-8000-%012d"


def bored_pad(b, ref, x, y, net, machining, kind="thru_hole", shape="circle", body="(size 0.6 0.6) (drill 0.3)",
              layers='"*.Cu" "*.Mask"'):
    b.footprint(ref, x, y, 0, [("1", kind, shape, (0, 0), 0, "%s %s (layers %s)%s" % (
        body, machining, layers, ' (net %d "%s")' % (b.net(net), net) if net else ""))])


def bore_ends():
    """Each track starts inside the backdrill but outside the original pad or via."""
    b = Board("bore_ends", inner=2)
    b.outline(0, 0, 30, 24)
    for i, layer in enumerate(("In2.Cu", "In1.Cu")):
        for j in range(2):
            x, y, net = 5 + 12 * j, 5 + 10 * i, "T%d%d" % (i, j)
            if j:
                bored_pad(b, net, x, y, net, BD % 0.9)
            else:
                b.via(x, y, 0.6, 0.3, net, machining=BD % 0.9)
            bored_pad(b, "J" + net, x + 4, y, net, "")
            b.track(x + 0.28, y + 0.28, x + 4, y, 0.1, layer, net)
    return b


def bore_tertiary_ring():
    """The original pair from seed 2027034603. Only the remaining copper is too close."""
    b = Board("bore_tertiary_ring", inner=2, rules={"min_hole_clearance": 0.25},
              default_class={"clearance": 0.2}).outline(0, 0, 80, 60)
    b.raw(f'\t(segment (start 72 25) (end 74.335267 25) (width 0.1) (layer "In1.Cu") '
          f'(net {b.net("D_P")}) (uuid "{b.uuid()}"))')
    b.raw(f'\t(via buried (at 71.526043 25.004601) (size 0.6) (drill 0.25) '
          '(tertiary_drill (size 0.5) (layers "F.Cu" "In2.Cu")) '
          f'(layers "In1.Cu" "In2.Cu") (net {b.net("N1")}) (uuid "{b.uuid()}"))')
    return b


def graphic_bores():
    """A graphic beside a machined via or pad on two inner layers."""
    b = Board("graphic_bores", inner=2, dru="""(version 1)
(rule inner (layer "In2.Cu") (condition "A.Type == 'Graphic'") (severity warning) (constraint clearance (min 0.22mm)))
(rule back (layer "B.Cu") (condition "A.Type == 'Graphic'") (constraint disallow graphic))
""")
    b.outline(0, 0, 50, 30)

    def line(x, y, layer, net, uid=None):
        b.raw(f'\t(gr_line (start {x} {y}) (end {x + 2} {y}) (stroke (width 0.1) (type solid)) '
              f'(layer "{layer}") (net {b.net(net)}) (uuid "{b.uuid(uid)}"))')

    # KiCad tests a via against a graphic from the via, even when the graphic has the lower UUID.
    for i, (first, second) in enumerate(((FIRST, LAST), (LAST, FIRST))):
        x = 5 + 10 * i
        b.via(x, 5, 0.6, 0.3, f"V{i}", uid=first % 1, machining=UNUSED + " " + BD % 0.9)
        line(x - 1, 5.6, "In2.Cu", f"G{i}", second % 2)
        line(x - 1, 5.6, "In1.Cu", f"H{i}")
    bored_pad(b, "P1", 25, 5, "P", BD % 0.9)
    line(24, 5.6, "In2.Cu", "GP")
    line(24, 5.6, "In1.Cu", "HP")

    # The narrow bore leaves copper too close to the graphic. KiCad does not report this pair.
    b.via(35, 5, 0.6, 0.3, "N", machining=BD % 0.4)
    line(34, 5.5, "B.Cu", "GN")

    # Each line starts inside the bore only. Only the second line connects the two pads.
    for i, layer in enumerate(("In1.Cu", "In2.Cu")):
        x, net = 5 + 15 * i, f"Route{i}"
        bored_pad(b, f"A{i}", x, 18, net, BD % 0.9)
        bored_pad(b, f"B{i}", x + 2.28, 18.28, net, "")
        line(x + 0.28, 18.28, layer, net)
    return b


def bore_routes():
    """Two large arcs connect the same pads on different inner layers. The backdrill reaches
    only one of these layers. A third arc tests the length and width rules on that layer."""
    dru = """(version 1)
(rule path (condition "A.fromTo('U2','J2')") (constraint track_width (min 0.3mm)))
(rule length (condition "A.NetName == 'L'") (constraint length (max 6mm)))
(rule count (condition "A.NetName == 'V'") (constraint via_count (max 0)))
"""
    b = Board("bore_routes", inner=2, dru=dru)
    b.outline(0, 0, 60, 40)
    stack = ('(padstack (mode front_inner_back) (layer "Inner" (shape circle) (size 0.8 0.8))'
             ' (layer "B.Cu" (shape rect) (size 0.6 0.6)))')

    def terminal(ref, x, y, net):
        b.footprint(ref, x, y, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                                    '(size 0.6 0.6) (drill 0.3) %s (layers "*.Cu" "*.Mask") %s (net %d "%s")'
                                    % (BD % 1, stack, b.net(net), net))])

    terminal("U1", 10, 10, "A")
    bored_pad(b, "J1", 50, 10, "A", "")
    for layer in ("In1.Cu", "In2.Cu"):
        b.arc((10, 10), (30, 10.1), (50, 10), 0.2, layer, "A")
        b.track(9.35, 9, 9.35, 11, 0.2, layer, "B")
    terminal("U2", 10, 20, "L")
    bored_pad(b, "J2", 14, 21, "L", "")
    b.arc((10, 20), (12, 18), (14, 20), 0.2, "In2.Cu", "L")
    b.via(10, 30, 0.6, 0.3, "V", machining=BD % 1)
    bored_pad(b, "J3", 50, 30, "V", "")
    b.arc((10, 30), (30, 30.1), (50, 30), 0.2, "In2.Cu", "V")
    # Only U2 clips the arc. If both pads clip it, KiCad rounds the
    # length differently depending on which pad it visits first.
    b.track(14, 20, 14, 21, 0.3, "In2.Cu", "L")
    return b


def backdrill():
    """Item 84: vias and pads drilled out from the back on In2.Cu and B.Cu. A track that ends on
    one there is a finding. Elsewhere KiCad takes the bore's circle for the copper on those
    layers, whether it is wider or narrower than the pad, but looks only as far as the pad's box
    allows. For creepage a pad narrower than the bore is gone."""
    b = Board("backdrill", inner=2, rules={"min_copper_edge_clearance": 0.2}, dru="(version 1)\n" + BORED_CREEPAGE)
    b.outline(-5, -5, 95, 75)
    # A track on every layer to each: found on In2.Cu and B.Cu only.
    ends = [BD % 0.7, '(backdrill (size 0.7) (layers "In2.Cu" "B.Cu"))', BD % 0.4,
            '(tertiary_drill (size 0.7) (layers "F.Cu" "In1.Cu"))', "(backdrill (size 0.7))", UNUSED + " " + BD % 0.7]
    for i, m in enumerate(ends):
        b.via(12 * i, 0, 0.6, 0.3, "E%d" % i, machining=m)
        for layer in b.copper():
            b.track(12 * i, 0, 12 * i + 3, 0, 0.2, layer, "E%d" % i)
    bored_pad(b, "J1", 72, 0, "E6", BD % 0.7)
    for layer in b.copper():
        b.track(72, 0, 75, 0, 0.2, layer, "E6")
    b.via(82, 0, 0.6, 0.3, "E7", machining=BD % 0.7).via(88, 0, 0.6, 0.3, "E7", machining=BD % 0.7)
    b.track(82, 0, 88, 0, 0.2, "B.Cu", "E7")                       # bored at both ends: one finding

    # A track beside each on In2.Cu (bored) and In1.Cu (not), 0.05 mm from a bore of 0.9 mm.
    n = 0
    for i, m in enumerate([BD % 0.9, BD % 0.4, UNUSED + " " + BD % 0.9]):
        for k, (first, second) in enumerate([(FIRST, LAST), (LAST, FIRST)]):
            x, n = 8 * (2 * i + k), n + 1
            b.via(x, 8, 0.6, 0.3, "V%d" % n, uid=first % n, machining=m)
            b.track(x - 2, 8.6, x + 2, 8.6, 0.2, "In2.Cu", "T%d" % n, uid=second % (100 + n))
            b.track(x - 2, 8.6, x + 2, 8.6, 0.2, "In1.Cu", "T%d" % n)
            b.track(x - 2, 7.45, x + 2, 7.45, 0.2, "In2.Cu", "S%d" % n, uid=second % (200 + n))
    for i, m in enumerate([BD % 0.9, BD % 0.4, UNUSED + " " + BD % 0.9]):
        x = 48 + 8 * i
        bored_pad(b, "K%d" % i, x, 8, "P%d" % i, m)
        b.track(x - 2, 8.6, x + 2, 8.6, 0.2, "In2.Cu", "PT%d" % i)
    # Two together: bored with bored, bored with plain (the plain one tested first and last).
    for i, (m1, m2, u1, u2) in enumerate([(BD % 0.9, BD % 0.9, FIRST, LAST), (UNUSED + " " + BD % 0.9, "", FIRST, LAST),
                                          (UNUSED + " " + BD % 0.9, "", LAST, FIRST)]):
        b.via(8 * i, 16, 0.6, 0.3, "W%d" % i, uid=u1 % (300 + i), machining=m1)
        b.via(8 * i + 0.8, 16, 0.6, 0.3, "X%d" % i, uid=u2 % (310 + i), machining=m2)
    # A short on the bored layers and a clearance on the others: both are reported.
    b.via(60, 16, 0.6, 0.3, "Y1", machining=BD % 1.1).via(60.75, 16, 0.6, 0.3, "Y2")
    # Pads whose hole is a slot, or unplated, with and without copper round it.
    bored_pad(b, "M1", 24, 16, "M1", BD % 0.9, shape="rect", body="(size 2 2) (drill oval 1.2 0.6)")
    b.track(22, 16.6, 26, 16.6, 0.2, "In2.Cu", "M2")
    bored_pad(b, "M2", 32, 16, "", BD % 0.9, kind="np_thru_hole", shape="rect", body="(size 2 2) (drill 0.6)")
    b.track(30, 16.6, 34, 16.6, 0.2, "In2.Cu", "M3")
    bored_pad(b, "M3", 40, 16, "", BD % 0.9, kind="np_thru_hole", body="(size 0.6 0.6) (drill 0.6)")
    b.track(38, 16.6, 42, 16.6, 0.2, "In2.Cu", "M4")
    # A bore of 3 mm: found from the pad's box and twice the board's largest clearance (1 mm).
    b.via(52, 16, 0.6, 0.3, "N1", machining=BD % 3).track(50, 17.65, 54, 17.65, 0.2, "In2.Cu", "N2")

    # Pours filled beforehand, 0.05 mm from a narrow bore, 0.21 mm from it, and under a wide one;
    # the last is 0.01 mm from a bore but outside the pad's box and clearance: KiCad is silent.
    for i, (size, gap) in enumerate([(0.4, 0.25), (0.4, 0.41), (1.0, 0.49), (1.0, 0.51)]):
        x, y = 8 * i, 24 + gap
        b.via(x, 24, 0.6, 0.3, "ZV%d" % i, machining=BD % size)
        pts = "(xy %g %g) (xy %g %g) (xy %g %g) (xy %g %g)" % (x - 2, y, x + 2, y, x + 2, y + 2, x - 2, y + 2)
        b.raw('\t(zone (net %d) (net_name "Z%d") (layer "In2.Cu") (uuid "%s") (hatch edge 0.5) (connect_pads (clearance 0.2))'
              ' (min_thickness 0.25) (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))'
              ' (polygon (pts %s)) (filled_polygon (layer "In2.Cu") (pts %s)))' % (b.net("Z%d" % i), i, b.uuid(), pts, pts))
    # The board's edge: 0.05 mm from a bore, and under one; then 0.05 mm from a bore too wide to be found.
    for i, (y, size) in enumerate([(-4.3, 1.3), (-4.4, 1.3), (-3.0, 3.9)]):
        b.via(12 * i, y, 0.6, 0.3, "ED%d" % i, machining='(backdrill (size %g) (layers "F.Cu" "In1.Cu"))' % size)

    # Creepage on In2.Cu, to a track 1.4 mm from the centre: a pad no bore removes counts with its
    # bore's circle (a pad) or its full width (a via).
    bores = [BD % 0.4, BD % 0.6, BD % 1.0, UNUSED, UNUSED + " " + BD % 0.4,
             '(tertiary_drill (size 0.6) (layers "B.Cu" "In2.Cu"))', ""]
    for i, m in enumerate(bores):
        b.via(12 * i, 34, 0.6, 0.3, "HV%d" % i, machining=m)
        b.track(12 * i + 1.5, 33, 12 * i + 1.5, 35, 0.2, "In2.Cu", "LV%d" % i)
    pads = [("circle", m) for m in bores] + [("circle", BD % d) for d in (0.603, 0.606, 0.612)] + [
        ("rect", BD % d) for d in (0.848, 0.85, 0.6)]
    for i, (shape, m) in enumerate(pads):
        x, y = 12 * (i % 7), 44 + 10 * (i // 7)
        bored_pad(b, "H%d" % i, x, y, "HP%d" % i, m, shape=shape)
        b.track(x + 1.5, y - 1, x + 1.5, y + 1, 0.2, "In2.Cu", "LP%d" % i)
    # An unplated pad that is all hole counts for creepage too, with its shape or its bore's, where
    # the box round the other copper of its net (none here) is near the track.
    bored_pad(b, "HN", 60, 24, "", BD % 0.8, kind="np_thru_hole", body="(size 1 1) (drill 1)")
    for layer in b.copper():
        b.track(57, 23.35, 63, 23.35, 0.1, layer, "AH")
    b.track(58, 23.8, 58, 28, 0.2, "F.Cu", "")

    # A rule area on In2.Cu that bars vias and pads: it meets the bore, but KiCad sees it only where
    # it meets the pad's box too (the first of each two).
    for i, gap in enumerate([0.25, 0.35, 0.25, 0.35]):
        x = 70 + 6 * i
        if i < 2:
            b.via(x, 24, 0.6, 0.3, "AR%d" % i, machining=BD % 0.9)
        else:
            bored_pad(b, "AR%d" % i, x, 24, "AR%d" % i, BD % 0.9)
        b.raw('\t(zone (net 0) (net_name "") (layer "In2.Cu") (uuid "%s") (hatch edge 0.5) (connect_pads (clearance 0))'
              ' (min_thickness 0.25) (keepout (tracks allowed) (vias not_allowed) (pads not_allowed) (copperpour allowed)'
              ' (footprints allowed)) (fill (thermal_gap 0.5) (thermal_bridge_width 0.5)) (polygon (pts (xy %g 23.5)'
              ' (xy %g 23.5) (xy %g 24.5) (xy %g 24.5))))' % (b.uuid(), x + gap, x + gap + 1, x + gap + 1, x + gap))
    # A net tie whose pad 2 is bored: its track may enter pad 1 where pad 2's bore covers the place.
    for i, size in enumerate([2, 0.6]):
        x, nets = 34 + 10 * i, [b.net("NA%d" % i), b.net("NB%d" % i)]
        b.footprint("NT%d" % i, x, 24, 0, [
            ("1", "thru_hole", "circle", (0, 0), 0, '(size 2 2) (drill 0.3) (layers "*.Cu") (net %d "NA%d")' % (nets[0], i)),
            ("2", "thru_hole", "circle", (1.4, 0), 0, '(size 1 1) (drill 0.3) %s (layers "*.Cu") (net %d "NB%d")' % (BD % size, nets[1], i))],
                    extra='(net_tie_pad_groups "1,2")')
        b.track(x + 0.95, 24, x + 5, 24, 0.2, "In2.Cu", "NB%d" % i)
    return b


def post_machining():
    """Item 84: counterbores and countersinks, on a board whose dielectrics differ (0.1 mm in two
    sublayers, 1.2 mm, 0.15 mm), so the layers a bore reaches depend on the stackup. A track ends
    on each via on every layer."""
    b = Board("post_machining", inner=2)
    b.outline(-5, -5, 75, 45)
    layer = '\t\t\t(layer "%s" (type "%s") (thickness %s))\n'
    b.stackup = ('\t\t(stackup\n' + layer % ("F.Mask", "Top Solder Mask", "0.01") + layer % ("F.Cu", "copper", "0.035") +
                 '\t\t\t(layer "dielectric 1" (type "prepreg") (thickness 0.06) addsublayer (thickness 0.04))\n' +
                 layer % ("In1.Cu", "copper", "0.0175") + layer % ("dielectric 2", "core", "1.2") +
                 layer % ("In2.Cu", "copper", "0.0175") + layer % ("dielectric 3", "prepreg", "0.15") +
                 layer % ("B.Cu", "copper", "0.035") + layer % ("B.Mask", "Bottom Solder Mask", "0.01") + '\t\t)\n')
    # In1.Cu is 0.14375 mm down from F.Cu, In2.Cu 0.19375 mm up from B.Cu.
    F, B = "(front_post_machining %s)", "(back_post_machining %s)"
    cases = [F % "counterbore (size 0.8) (depth 0.1437)", F % "counterbore (size 0.8) (depth 0.1438)",
             F % "counterbore (size 0.8) (depth 1.5)", F % "counterbore (size 0.8)",
             B % "counterbore (size 0.8) (depth 0.1937)", B % "counterbore (size 0.8) (depth 0.1938)",
             F % "countersink (size 0.2875) (angle 90)", F % "countersink (size 0.2876) (angle 90)",
             B % "countersink (size 1.2) (angle 90)", B % "countersink (size 1.2) (depth 0.19) (angle 90)",
             B % "countersink (size 1.2) (depth 0.6)", F % "countersink (size 1) (depth 0.2) (angle 82)" + " " + BD % 0.7]
    for i, m in enumerate(cases):
        x, y, net = 12 * (i % 6), 8 * (i // 6), "N%d" % i
        b.via(x, y, 0.6, 0.3, net, machining=m)
        for cu in b.copper():
            b.track(x, y, x + 3, y, 0.2, cu, net)
    # On an SMD pad, and beside other copper: the bore's full width counts on every layer it
    # reaches, however narrow its taper is there.
    bored_pad(b, "J1", 0, 20, "P1", F % "counterbore (size 1.4) (depth 0.05)", kind="smd", shape="rect",
              body="(size 1 1)", layers='"F.Cu" "F.Mask"')
    b.track(0, 20, 3, 20, 0.2, "F.Cu", "P1").track(-2, 20.85, 2, 20.85, 0.2, "F.Cu", "P2")
    b.via(12, 20, 0.6, 0.3, "C1", machining=F % "countersink (size 0.9) (angle 90)")
    b.track(10, 20.6, 14, 20.6, 0.2, "In1.Cu", "C2").track(10, 20.6, 14, 20.6, 0.2, "In2.Cu", "C3")
    # KiCad looks for the tracks at an unplated pad on its first copper layer only, and nowhere at
    # one that is all hole: of these, the track on F.Cu at H1.
    for i, (size, m) in enumerate([(1, F % "counterbore (size 1.2) (depth 0.5)"), (1, BD % 1.2),
                                   (0.6, F % "counterbore (size 1.2) (depth 0.5)")]):
        bored_pad(b, "H%d" % (i + 1), 24 + 12 * i, 20, "", m, kind="np_thru_hole", body="(size %g %g) (drill 0.6)" % (size, size))
        for cu in b.copper():
            b.track(24 + 12 * i, 20, 27 + 12 * i, 20, 0.2, cu, "H%d" % (i + 1))
    return b


def filled_zone(b, net, layer, fills, outline=None, indent="\t"):
    """A copper pour with its fill written out: rectangles (x0, y0, x1, y1), one island each.
    Returned, for a footprint's own zone; `filled` below adds it to the board."""
    x0, y0, x1, y1 = outline or (min(f[0] for f in fills), min(f[1] for f in fills),
                                 max(f[2] for f in fills), max(f[3] for f in fills))
    pts = lambda a, b, c, d: "(pts (xy %g %g) (xy %g %g) (xy %g %g) (xy %g %g))" % (a, b, c, b, c, d, a, d)
    return ('%s(zone (net %d) (net_name "%s") (layer "%s") (uuid "%s") (hatch edge 0.5) (connect_pads yes (clearance 0.2))'
            ' (min_thickness 0.25) (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))'
            ' (polygon %s)%s)' % (indent, b.net(net), net, layer, b.uuid(), pts(x0, y0, x1, y1), "".join(
                ' (filled_polygon (layer "%s") %s)' % (layer, pts(*f)) for f in fills)))


def isolated():
    """A via must reach a pad, even on an inner layer. Each empty fill gets a marker."""
    b = Board("isolated", inner=2, severities={"isolated_copper": "error"})
    b.outline(-5, -5, 45, 30)
    for i, layer in enumerate(["F.Cu", "In1.Cu"]):
        y, net = 10 * i, "PLANE%d" % i
        b.raw(filled_zone(b, net, layer, [(x, y, x + 6, y + 6) for x in (0, 10, 20, 30)]))
        b.via(13, y + 3, 0.6, 0.3, net).via(23, y + 3, 0.6, 0.3, net)
        smd_pad(b, "J%d" % i, 26, y + 3, 1, 1, net, layer="B")
        b.track(23, y + 3, 26, y + 3, 0.2, "B.Cu", net)
        b.track(31, y + 3, 35, y + 3, 0.2, layer, net)
    b.raw(filled_zone(b, "", "B.Cu", [(0, 20, 5, 25)]))
    return b


def thermal_properties():
    """Two spokes meet the project minimum. A matching rule asks for three."""
    cases = [
        ("Gap", "B.Thermal_Relief_Gap == 0.5mm"),
        ("Width", "B.Thermal_Relief_Spoke_Width == 0.5mm"),
        ("Null", "B.Thermal_Relief_Gap == null"),
        ("Unequal", "B.Thermal_Relief_Spoke_Width != 0mm"),
        ("Late", "(B.Thermal_Relief_Gap == 0mm || B.Minimum_Width == 0.25mm)"),
        ("Early", "(B.Minimum_Width == 0.25mm || B.Thermal_Relief_Gap == 0mm)"),
        ("Swapped", "B.Thermal_Relief_Gap == null"),
        ("Control", "B.Minimum_Width == 0.25mm"),
    ]
    b = Board("thermal_properties", rules={"min_resolved_spokes": 2}).outline(0, 0, 10 * len(cases), 10)
    rules = ["(version 1)"]
    for i, (net, test) in enumerate(cases):
        x = 5 + 10 * i
        smd_pad(b, f"T{i}", x, 5, 2, 2, net)
        fills = [(x + 0.7, 4.8, x + 3, 5.2), (x - 3, 4.8, x - 0.7, 5.2)]
        b.raw(filled_zone(b, net, "F.Cu", fills, (x - 4, 1, x + 4, 9)).replace("connect_pads yes", "connect_pads"))
        # Only Swapped can match with the pad as B. Its gap override is null.
        pad = "" if net == "Swapped" else "A.Type == 'Pad' && "
        condition = f"{pad}A.NetName == '{net}' && {test}"
        rules.append(f'(rule "{net}" (condition "{condition}") (constraint min_resolved_spokes +3.5e+0))')
    b.dru = "\n".join(rules) + "\n"
    return b


def thermals():
    """One to four spokes, pad and rule overrides, a manual spoke and a single connection."""
    b = Board("thermals", rules={"min_resolved_spokes": 3}, dru="""(version 1)
(rule decimal (condition "A.NetName == 'N2'") (constraint min_resolved_spokes +4.5e+0))
(rule four (condition "A.NetName == 'N3'") (constraint min_resolved_spokes 4294967300))
(rule solid (condition "A.NetName == 'N6'") (constraint zone_connection solid))
(rule gap (condition "A.NetName == 'N7'") (constraint thermal_relief_gap (min 0.4mm)) (severity warning))
(rule skip (condition "A.NetName == 'N9'") (constraint min_resolved_spokes 2) (severity ignore))
""")
    b.outline(-5, -6, 110, 7)
    for i, count in enumerate([1, 2, 3, 3, 4, 1, 1, 2, 2, 1, 2]):
        x, net = i * 10, "N%d" % i
        extra = {5: " (zone_connect 2)", 10: " (thermal_gap 0.8)"}.get(i, "")
        smd_pad(b, "T%d" % i, x, 0, 2, 2, net, extra=extra)
        fills = [(x + 0.7, -0.2, x + 3, 0.2), (x - 3, -0.2, x - 0.7, 0.2),
                 (x - 0.2, 0.7, x + 0.2, 3), (x - 0.2, -3, x + 0.2, -0.7)]
        b.raw(filled_zone(b, net, "F.Cu", fills[:count], (x - 4, -4, x + 4, 4)).replace("connect_pads yes", "connect_pads"))
        if i in (0, 1, 3, 7, 8, 10):
            pad = b.items[-2].rsplit('(uuid "', 1)[1][:36]
            zone = b.items[-1].split('(uuid "', 1)[1][:36]
            main, aux = (pad, zone) if i == 3 else (zone, pad)
            layer = {1: "B.Cu", 8: "Other", 10: "F.Mask"}.get(i, "F.Cu")
            at = {8: 78750000, 10: 98600000}.get(i, x * 1000000 + int(i == 7))
            comment = {0: "front", 1: "wrong layer", 3: "reverse order", 7: "one nm away",
                       8: "unknown layer", 10: "mask layer"}[i]
            b.exclusions.append([f"starved_thermal|{at}|0|{main}|{aux}|{layer}", comment])
        if i == 8:
            b.track(x, 0, x + 2, 0, 0.2, "F.Cu", net)
        if i == 10:
            smd_pad(b, "END", x + 2, 0, 0.5, 0.5, net, extra=" (zone_connect 2)")
    # The three proxy vectors override the minimum of one. The end pad
    # gives the fill another connection, so the one spoke counts.
    custom = (" (options (clearance outline) (anchor circle))"
              " (primitives (gr_poly (pts (xy -1 -1) (xy 1 -1) (xy 1 1) (xy -1 1)) (width 0) (fill yes))"
              " (gr_vector (start 0 0) (end 2 0)) (gr_vector (start 0 0) (end 0 2))"
              " (gr_vector (start 0 0) (end -2 0)))")
    smd_pad(b, "P1", 106, 0, 0.5, 0.5, "PROXY", shape="custom", extra=custom)
    smd_pad(b, "P2", 108.5, 0, 0.5, 0.5, "PROXY", extra=" (zone_connect 2)")
    b.raw(filled_zone(b, "PROXY", "F.Cu", [(106.7, -0.2, 109, 0.2)], (104, -4, 109, 4))
          .replace("connect_pads yes", "connect_pads"))
    b.dru += """(rule one (condition "A.NetName == 'PROXY'") (constraint min_resolved_spokes 1))\n"""
    return b


def graphic_routes():
    """Use the board graphic for connectivity. Only tracks add route length here."""
    b = Board("graphic_routes", dru="""(version 1)
(rule width (condition "A.fromTo('J1-1','J2-1')") (constraint track_width (min 0.3mm)))
(rule route (condition "A.fromTo('J1-1','J2-1')") (constraint length (max 9mm)))
(rule propagated (condition "A.NetName == 'Route'") (constraint via_count (max 0)))
""").outline(0, 0, 40, 45)

    def pad(ref, x, y, net, layer="F.Cu"):
        body = f'(size 0.08 0.08) (layers "{layer}") (net {b.net(net)} "{net}")'
        b.footprint(ref, x, y, 0, [("1", "smd", "circle", (0, 0), 0, body)])

    def graphic(shape, layer, net):
        b.raw(f'\t({shape} (stroke (width 0.2) (type solid)) (layer "{layer}") '
              f'(net {b.net(net)}) (uuid "{b.uuid()}"))')

    for i, net in enumerate(("Line", "Rect", "OtherLayer")):
        y = 6 + i * 8
        pad(f"P{i}", 10, y, net)
        b.track(10, y, 20, y, 0.25, "F.Cu", net)
        if i == 1:
            graphic(f"gr_rect (start 20 {y - 1}) (end 25 {y + 1}) (fill yes)", "F.Cu", net)
        else:
            graphic(f"gr_line (start 20 {y}) (end 25 {y})", "B.Cu" if i == 2 else "F.Cu", net)

    # Two pads fix the net. The graphic links a track to the via on the front only.
    pad("J1", 10, 35, "Route")
    pad("J2", 25, 35, "Route", "B.Cu")
    b.track(10, 35, 15, 35, 0.25, "F.Cu", "Old")
    graphic("gr_line (start 15 35) (end 20 35)", "F.Cu", "Old")
    b.via(20, 35, 0.6, 0.3, "Old")
    b.track(20, 35, 25, 35, 0.25, "B.Cu", "Route")

    # Seed 104063746. One curve reaches both ends but only counts for the nearer end.
    b.raw(f'\t(segment (start 30.681049 15.238247) (end 30.681049 14.761753) (width 0.15) (layer "B.Cu") '
          f'(net {b.net("Curve")}) (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_curve (pts (xy 30 15.800461) (xy 30.922311 15.40023) (xy 30.922311 14.59977) (xy 30 14.199539)) '
          f'(stroke (width 0.15) (type solid)) (layers "B.Cu" "B.Mask") (net {b.net("Curve")}) (uuid "{b.uuid()}"))')
    return b


def from_to_missing():
    """A missing argument invalidates both rules, including the independent width rule."""
    b = Board("from_to_missing", dru="""(version 1)
(rule good (constraint track_width (min 0.4mm)))
(rule bad (condition "A.fromTo('J1')") (constraint track_width (min 0.5mm)))
""")
    b.outline(0, 0, 40, 30)
    b.track(5, 5, 12, 5, 0.2, "F.Cu", "N")
    return b


def from_to_cap():
    """Nine routes exceed the search limit. The independent route has a fixed length."""
    b = Board("from_to_cap", dru="""(version 1)
(rule paths (condition "A.fromTo('J?-1', 'U?-1')") (constraint length (max 25mm)) (constraint skew (max 25mm)))
(rule absent (condition "A.fromTo('X', 'Y') && A.fromTo('J1', 'U1')") (constraint length (max 0mm)))
(rule fixed (condition "A.fromTo('J2-1', 'U2-1')") (constraint length (max 9mm)))
""")
    b.outline(-5, -12, 25, 20)
    for ref, x in [("U1", 0), ("J1", 20)]:
        smd_pad(b, ref, x, 0, 1, 20, "FORK")
    for y in range(-8, 9, 2):
        b.track(0, y, 20, y, 0.2, "F.Cu", "FORK")
    for ref, x in [("U2", 0), ("J2", 10)]:
        smd_pad(b, ref, x, 15, 1, 1, "FIXED")
    b.track(0, 15, 10, 15, 0.2, "F.Cu", "FIXED")
    return b


def from_to():
    """Item 64. Select a branch, a path through a via and a path through a zone."""
    b = Board("from_to", dru="""(version 1)
(rule branch (condition "A.fromTo('u?-1', 'J1')") (constraint track_width (min 0.3mm)))
(rule ends (condition "A.fromTo('U1', 'J1-*')") (constraint disallow pad))
(rule both_names (severity warning) (condition "A.fromTo('J1*', 'U1')") (constraint track_width (min 0.6mm)))
(rule ambiguous (condition "A.fromTo('J?-1', 'U1')") (constraint disallow via pad))
(rule two_pads (condition "A.fromTo('U1', 'J?-1')") (constraint disallow track))
(rule layers (condition "A.fromTo('V2-1', 'V1-1')") (constraint via_diameter (min 0.8mm)))
(rule routes (severity warning) (condition "A.fromTo('V1', 'V2')") (constraint track_width (min 0.4mm)))
(rule plane_only (condition "A.fromTo('P1', 'P2')") (constraint disallow pad))
(rule plane (condition "A.fromTo('P3', 'P4')") (constraint disallow zone))
(rule route_assert (condition "A.Type == 'Track' && A.NetName == 'BRANCH'")
      (constraint assertion "A.fromTo('U1-1', 'J1-1')"))
(rule via_assert (condition "A.Type == 'Via' && A.fromTo('V1-1', 'V2-1')")
      (constraint assertion "A.Diameter > 0.7mm"))
""")
    b.outline(-5, -5, 25, 40)
    for ref, x, y in [("U1", 0, 0), ("J1", 20, 0), ("J2", 10, 5)]:
        smd_pad(b, ref, x, y, 1, 1, "BRANCH")
    for x, y in [(0, 0), (20, 0), (10, 5)]:
        b.track(x, y, 10, 0, 0.2, "F.Cu", "BRANCH")
    smd_pad(b, "V1", 0, 10, 1, 1, "VIA")
    smd_pad(b, "V2", 20, 10, 1, 1, "VIA", layer="B")
    b.track(0, 10, 10, 10, 0.2, "F.Cu", "VIA").via(10, 10, 0.6, 0.3, "VIA")
    b.track(10, 10, 20, 10, 0.2, "B.Cu", "VIA")
    # A zone alone cannot select the destination. Once tracks connect the pads,
    # the search can use the shorter path through the zone.
    for i, y in [(1, 20), (3, 30)]:
        net = "PLANE%d" % i
        smd_pad(b, "P%d" % i, 0, y, 1, 1, net)
        smd_pad(b, "P%d" % (i + 1), 20, y, 1, 1, net)
        b.raw(filled_zone(b, net, "F.Cu", [(-1, y - 1, 21, y + 1)]))
    for x in range(0, 20, 5):
        b.track(x, 30, x + 5, 30, 0.2, "F.Cu", "PLANE3")
    return b


def unconnected():
    """Split planes, a bridge, inner connections, and ratsnest ties."""
    b = Board("unconnected", inner=2, severities={"unconnected_items": "warning"})
    b.outline(-5, -5, 45, 35)
    # One zone, two populated islands and an empty island. Only one connection is missing.
    b.raw(filled_zone(b, "PLANE", "F.Cu", [(0, 0, 8, 5), (12, 0, 20, 5), (25, 0, 30, 5)]))
    smd_pad(b, "P1", 3, 2, 1, 1, "PLANE")
    smd_pad(b, "P2", 17, 2, 1, 1, "PLANE")
    b.track(5, 2, 10, 2, 0.2, "F.Cu", "PLANE")
    b.track(-1, 2, 1, 2, 0.2, "F.Cu", "PLANE")
    # The first two vias connect only through the inner fill. The third has no pad there.
    b.raw(filled_zone(b, "INNER", "In1.Cu", [(0, 9, 20, 12)]))
    b.via(2, 10, 0.6, 0.3, "INNER").via(7, 10, 0.6, 0.3, "INNER")
    b.raw('\t(via (at 14 10) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (remove_unused_layers yes)'
          ' (keep_end_layers yes) (zone_layer_connections) (net %d) (uuid "%s"))' % (b.net("INNER"), b.uuid()))
    smd_pad(b, "P3", 25, 10, 1, 1, "SINGLE")
    for i, (x, y) in enumerate(((0, 20), (10, 20), (10, 30), (0, 30))):
        smd_pad(b, "T%d" % i, x, y, 1, 1, "SQUARE")
    smd_pad(b, "F1", 22, 20, 1, 1, "STACK")
    smd_pad(b, "B1", 22, 20, 1, 1, "STACK", layer="B")
    # The first pad can take a net for clearance. Its ratsnest still uses its own net.
    name = "unconnected-(J1-Pad1)"
    smd_pad(b, "J1", 30, 20, 1, 1, name, extra=' (pintype "free")')
    smd_pad(b, "J2", 35, 20, 1, 1, name)
    b.track(30, 20, 30, 24, 0.2, "F.Cu", "OTHER")
    # As on One-Air-Max, two pads connect through a solid copper rectangle.
    # A separate rectangle supplies the other ratsnest anchor.
    smd_pad(b, "R1", 21, 29, 1, 1, "BRIDGE")
    smd_pad(b, "R2", 26, 29, 1, 1, "BRIDGE")
    for x in (20, 33):
        b.raw('\t(gr_rect (start %d 28) (end %d 30) (stroke (width 0.2) (type solid))'
              ' (fill yes) (layer "F.Cu") (net %d) (uuid "%s"))' % (x, x + 7, b.net("BRIDGE"), b.uuid()))
    smd_pad(b, "J3", 30, 23, 0.1, 0.1, "OTHER", shape="circle")
    return b


def dangling():
    """Item 7 of docs/PLAN.md (group C): what KiCad calls a dangling track or via. Row by row, 10 mm
    apart: every kind of track end, tracks with both ends on one item, arcs and tracks of no
    length, vias by layer and span, vias connected through zones, the net a via takes from the
    zones it touches, unused layers, and via_dangling rules. The fills are written out, not made
    by KiCad."""
    dru = """(version 1)
(rule stitch (severity ignore) (condition "A.NetName == 'STITCH'") (constraint via_dangling))
(rule power (severity error) (condition "A.NetName == 'POWER'") (constraint via_dangling))
(rule back (layer "B.Cu") (severity error) (constraint via_dangling))
"""
    b = Board("dangling", inner=2, dru=dru)
    b.outline(-5, -5, 135, 75)
    smd = '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "A")' % b.net("A")
    pth = '(size 1 1) (drill 0.5) (layers "*.Cu" "*.Mask") (net %d "A")' % b.net("A")
    both = '(size 1 1) (layers "F.Cu" "B.Cu") (net %d "A")' % b.net("A")
    n = [0]

    def pad(x, y, kind="smd", shape="rect", body=smd, extra=""):
        n[0] += 1
        b.footprint("P%d" % n[0], x, y, 0, [("1", kind, shape, (0, 0), 0, body)], extra=extra)

    def zone(net, layer, *fills):
        b.raw(filled_zone(b, net, layer, fills))

    def track(x0, y0, x1, y1, layer="F.Cu", net="A", w=0.2):
        # %g has six digits: enough here except for the ends 1 nm apart
        b.raw('\t(segment (start %.6f %.6f) (end %.6f %.6f) (width %g) (layer "%s") (net %d) (uuid "%s"))' % (
            x0, y0, x1, y1, w, layer, b.net(net), b.uuid()))

    # Row 0: from a pad to each kind of end.
    for i in range(9):
        pad(10 * i, 0)
    track(0, 0, 4, 0)                                                   # air: dangles
    track(10, 0, 14, 0); pad(14, 0)                                     # a pad
    track(20, 0, 24, 0); b.via(24, 0, 0.6, 0.3, "A"); track(24, 0, 20, 0, "B.Cu")  # a via; the B.Cu track's end is in air
    track(30, 0, 34, 0); track(34, 0, 34, 4); pad(34, 4)                # a track's end
    track(40, 0, 44, 0); track(44, -3, 44, 3); pad(44, -3); pad(44, 3)  # a track's middle
    track(50, 0, 54, 0); zone("A", "F.Cu", (53, -1, 56, 1))             # a zone
    track(60, 0, 64, 0); zone("A", "B.Cu", (63, -1, 66, 1))             # a zone on another layer: dangles
    track(70, 0, 70.6, 0); track(80, 0, 80.7, 0, w=0.4)                 # the far end only touches its own pad: both dangle
    track(90.6, 0, 94, 0); pad(90, 0); pad(94, 0)                       # an end that only touches a pad: dangles
    track(100.599999, 0, 104, 0); pad(100, 0); pad(104, 0)              # 1 nm more
    track(110, 0, 114, 0, net=""); track(120, 0, 124, 0, net="LOOSE")   # nothing at all: both dangle
    # Row 1: both ends on one item, and past it on both sides.
    pad(0, 10); track(-0.2, 10, 0.2, 10, w=0.1)
    b.via(10, 10, 0.6, 0.3, "A"); track(9.9, 10, 10.1, 10, w=0.1); track(9.9, 10, 10.1, 10, "B.Cu", w=0.1)
    zone("A", "F.Cu", (19, 9, 21, 11)); track(19.8, 10, 20.2, 10, w=0.1)
    zone("A", "F.Cu", (29, 9, 31, 11), (33, 9, 35, 11)); track(30, 10, 34, 10)      # two islands of one zone
    pad(40, 10); pad(48, 10); track(40, 10, 48, 10, w=0.5); track(43, 10, 43.2, 10, w=0.1)  # in another track: dangles
    track(47, 10, 47.2, 10, w=0.1)                                       # ... nearer its other end
    pad(60, 10); track(58, 10, 62, 10)                                   # over a pad: dangles
    zone("B", "F.Cu", (69, 9, 71, 11)); track(70, 10, 74, 10)            # a zone of another net counts
    pad(74, 10)
    b.footprint("Z1", 80, 10, 0, [("1", "smd", "rect", (0, 0), 0, smd)],
                extra=filled_zone(b, "A", "F.Cu", [(83, 9, 85, 11)], indent=""))
    track(80, 10, 84, 10)                                                # a footprint's own zone doesn't: dangles
    pad(90, 10, "smd", "rect", both); track(90, 10, 94, 10, "B.Cu"); pad(94, 10, "thru_hole", "circle", pth)  # KiCad knows an SMD pad on its first layer only: dangles
    # Row 2: arcs and tracks of no length.
    pad(0, 20); pad(4, 20); b.arc((0, 20), (2, 22), (4, 20), 0.2, "F.Cu", "A"); track(2, 22, 2, 25)  # from an arc's middle: dangles
    pad(10, 20); b.arc((10, 20), (12, 22), (14, 20), 0.2, "F.Cu", "A")   # dangles
    pad(20, 20); track(20, 20, 20, 20)
    track(30, 20, 30, 20)                                                # dangles
    pad(40, 20); pad(44, 20); track(40, 20, 44, 20); track(42, 20, 42, 20)   # on a track: dangles
    pad(50, 20); pad(54, 20); b.arc((50, 20), (52, 22), (54, 20), 0.2, "F.Cu", "A")
    b.arc((50, 20), (52, 22), (54, 20), 0.2, "F.Cu", "A")                # one arc on another: connected at both ends
    # Row 3: vias by layer and span.
    b.via(0, 30, 0.6, 0.3, "A").via(5, 30, 0.6, 0.3, "")                 # alone: dangles only with a net
    b.via(10, 30, 0.6, 0.3, "A"); track(10, 30, 13, 30)                  # one layer: dangles
    b.via(20, 30, 0.6, 0.3, "A"); track(20, 30, 23, 30); track(20, 30, 23, 30, "In2.Cu")
    blind, buried = ("F.Cu", "In1.Cu"), ("In1.Cu", "In2.Cu")
    b.via(30, 30, 0.6, 0.3, "A", blind, " blind"); track(30, 30, 33, 30, "In1.Cu")      # dangles
    b.via(40, 30, 0.6, 0.3, "A", blind, " blind"); track(40, 30, 43, 30, "In1.Cu"); track(40, 30, 43, 30)
    b.via(50, 30, 0.6, 0.3, "A", buried, " buried"); track(50, 30, 53, 30, "In2.Cu")    # dangles
    b.via(60, 30, 0.6, 0.3, "A", buried, " buried"); track(60, 30, 63, 30, "In2.Cu"); track(60, 30, 63, 30, "In1.Cu")
    b.via(70, 30, 0.6, 0.3, "A", blind, " blind"); track(70, 30, 73, 30, "B.Cu")        # out of its span: dangles
    pad(80, 30, "thru_hole", "circle", pth); b.via(80.6, 30, 0.6, 0.3, "A"); track(80.6, 30, 84, 30)  # dangles
    pad(90, 30, "thru_hole", "circle", pth); b.via(90.6, 30, 0.6, 0.3, "A"); track(90.6, 30, 94, 30, "B.Cu")
    b.via(100, 30, 0.6, 0.3, "A").via(100.4, 30, 0.6, 0.3, "A")          # two through vias: both dangle
    b.via(110, 30, 0.6, 0.3, "A", blind, " blind").via(110.4, 30, 0.6, 0.3, "A", buried, " buried")  # stacked: both dangle
    # Row 4: vias connected through zones.
    b.via(0, 40, 0.6, 0.3, "A"); zone("A", "In1.Cu", (-1, 39, 1, 41))    # one inner layer: dangles
    b.via(10, 40, 0.6, 0.3, "A"); zone("A", "In1.Cu", (9, 39, 11, 41)); track(10, 40, 13, 40)
    b.via(20, 40, 0.6, 0.3, "A"); zone("A", "In1.Cu", (19, 39, 21, 41)); zone("A", "In2.Cu", (19, 39, 21, 41))
    b.via(30, 40, 0.6, 0.3, "A"); zone("A", "In1.Cu", (30.3, 39, 32, 41)); track(30, 40, 30, 43)  # only touches it: dangles
    zone("A", "F.Cu", (39, 39, 41, 41)); zone("A", "F.Cu", (40.5, 39, 43, 41)); b.via(40.75, 40, 0.6, 0.3, "A")  # dangles
    # Row 5: the net a via takes from the zones it touches: with it, no clearance findings.
    b.via(0, 50, 0.6, 0.3, "C"); zone("A", "In1.Cu", (-1, 49, 1, 51))
    b.via(10, 50, 0.6, 0.3, ""); zone("B", "In1.Cu", (9, 49, 11, 51)); zone("B", "In2.Cu", (9, 49, 11, 51))
    b.via(20, 50, 0.6, 0.3, "C", ("F.Cu", "B.Cu"), ""); zone("B", "In1.Cu", (19, 49, 21, 51)); zone("A", "In2.Cu", (19, 49, 21, 51))
    b.via(30, 50, 0.6, 0.3, "B"); zone("B", "In1.Cu", (29, 49, 31, 51)); zone("A", "In2.Cu", (29, 49, 31, 51))
    b.via(40, 50, 0.6, 0.3, "C"); zone("A", "In1.Cu", (39, 49, 41, 51)); track(40, 50, 43, 50, net="C")  # a track: keeps C
    b.raw('\t(via (at 50 50) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (free yes) (net %d) (uuid "%s"))' % (b.net("C"), b.uuid()))
    zone("A", "In1.Cu", (49, 49, 51, 51))                                # free: keeps C, and isn't connected
    # Row 6: unused layers, and the rules.
    for x, extra in ((0, ""), (10, " (zone_layer_connections)"), (20, ' (zone_layer_connections "In1.Cu")')):
        b.raw('\t(via (at %d 60) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (remove_unused_layers yes) (keep_end_layers yes)%s'
              ' (net %d) (uuid "%s"))' % (x, extra, b.net("A"), b.uuid()))
        zone("A", "In1.Cu", (x - 1, 59, x + 1, 61))
        track(x, 60, x + 3, 60)
    b.via(40, 60, 0.6, 0.3, "STITCH").via(50, 60, 0.6, 0.3, "POWER").via(60, 60, 0.6, 0.3, "A")
    # Row 7: arcs whose copper overlaps other copper that KiCad does not connect (seed 70 of the
    # nightly comparison): it needs their centre line to cross the outline of a rectangle on the axes.
    def small(x):
        b.arc((x, 70), (x + 0.2, 69.92), (x + 0.4, 70), 0.1, "F.Cu", "A")
    pad(0, 70); small(0)                                                 # fully in the pad: dangles
    b.footprint("T1", 10, 70, 0, [("1", "smd", "rect", (0, 0), 30, smd)]); small(10)  # in a turned pad, a polygon
    pad(20, 70, "smd", "roundrect", smd + " (roundrect_rratio 0.1)"); small(20 - 0.2)  # in a rounded pad: dangles
    pad(30, 70, "smd", "roundrect", smd + " (roundrect_rratio 0.1)"); small(30)  # ... on the stroke of its corners
    pad(40, 70); b.arc((40.55, 70), (41.7, 71), (43, 70), 0.2, "F.Cu", "A"); pad(43, 70)  # only its end cap is on a pad: dangles
    pad(50, 70); b.arc((50.45, 70), (51.7, 71), (53, 70), 0.2, "F.Cu", "A"); pad(53, 70)
    pad(58, 70); pad(62, 70)                                             # end caps of two arcs about one centre: both dangle
    b.arc((58, 70), (58.585786, 68.585786), (60, 68), 0.2, "F.Cu", "A")
    b.arc((60.104672, 68.002741), (61.450749, 68.62329), (62, 70), 0.2, "F.Cu", "A")
    return b


def copper_bezier_inflection():
    """Inflecting copper Bezier strokes (one inflection and two inflections) checked for clearance
    against nearby tracks on F.Cu, exercising find_inflections() and flatten_bezier()."""
    b = Board("copper_bezier_inflection", rules={"min_clearance": 0.4},
              severities={"track_dangling": "ignore"})
    b.outline(0, 0, 50, 30)
    # Single inflection (S-curve) copper Bezier: passes through (10, 10), peaks near y=8.27 and y=11.73
    b.raw(f'\t(gr_curve (pts (xy 5 10) (xy 8 4) (xy 12 16) (xy 15 10)) '
          f'(stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.track(6, 7.8, 10, 7.8, 0.2, "F.Cu", "A")
    # Two inflections (t ~= 0.311 and t ~= 0.689) copper Bezier: peaks at y=14.5
    b.raw(f'\t(gr_curve (pts (xy 25 10) (xy 33 16) (xy 27 16) (xy 35 10)) '
          f'(stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid "{b.uuid()}"))')
    b.track(28, 15.0, 32, 15.0, 0.2, "F.Cu", "B")
    return b


def disabled_copper_checks():
    """Disabled copper layers (In3.Cu / In5.Cu on a 2-layer board): tracks, arcs, pads (SMD,
    non-copper F.Mask, and no-ring NPTH), existsOnLayer exact and wildcard rules, disabled-layer
    and wildcard keepouts, blind and buried vias with disabled endpoints, edge clearance, and
    diff-pair disabled-layer filtering (seed 4975)."""
    dru = """(version 1)
(rule "off_exact" (condition "A.existsOnLayer('In3.Cu') && A.NetName == 'EX1'") (constraint disallow track))
(rule "off_wild" (condition "A.existsOnLayer('*.Cu') && A.NetName == 'EX2'") (constraint disallow track))
(rule "via_in3" (condition "A.existsOnLayer('In3.Cu') && A.NetName == 'BUR'") (constraint disallow via))
(rule "via_bcu" (condition "A.existsOnLayer('B.Cu') && A.NetName == 'BLI'") (constraint disallow via))
"""
    b = Board("disabled_copper_checks",
              rules={"min_clearance": 0.2, "min_copper_edge_clearance": 0.25, "min_hole_clearance": 0.25},
              severities={"track_dangling": "warning", "via_dangling": "warning",
                          "unconnected_items": "error", "missing_courtyard": "ignore"},
              dru=dru)
    b.outline(0, 0, 80, 60)
    # 1. Disabled-layer track, arc, SMD pads, non-copper pad, and no-annular-ring NPTH pad.
    b.track(10, 10, 20, 10, 0.25, "In3.Cu", "PADNET")
    b.arc((10, 20), (15, 25), (10, 30), 0.25, "In3.Cu", "ARCNET")
    n_pad = b.net("PADNET")
    n_arc = b.net("ARCNET")
    b.footprint("U1", 20, 10, 0, [
        ("1", "smd", "rect", (0, 0), 0, f'(size 2 2) (layers "In3.Cu") (net {n_pad} "PADNET")'),
        ("2", "smd", "rect", (0, 10), 0, f'(size 2 2) (layers "In3.Cu") (net {n_arc} "ARCNET")'),
        ("3", "smd", "rect", (5, 0), 0, f'(size 1 1) (layers "F.Mask") (net {n_pad} "PADNET")'),
        ("4", "np_thru_hole", "circle", (10, 0), 0, f'(size 1 1) (drill 1) (layers "In3.Cu") (net {n_pad} "PADNET")'),
    ])
    # 2. Disabled-layer keepouts: explicit In3.Cu, *In.Cu wildcard, and *.Cu (trimmed to enabled).
    for y, net, lspec in [(10, "KEEP1", '(layer "In3.Cu")'),
                          (20, "KEEP2", '(layers "*In.Cu")'),
                          (30, "KEEP3", '(layers "*.Cu")')]:
        b.track(35, y, 45, y, 0.25, "In3.Cu", net)
        b.raw(f'\t(zone (net 0) (net_name "") {lspec} (uuid "{b.uuid()}") (hatch edge 0.5)'
              f' (connect_pads (clearance 0.2)) (min_thickness 0.1)'
              f' (keepout (tracks not_allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))'
              f' (fill yes) (polygon (pts (xy 33 {y - 3}) (xy 47 {y - 3}) (xy 47 {y + 3}) (xy 33 {y + 3}))))')
    # 3. existsOnLayer exact and wildcard tracks.
    b.track(10, 40, 20, 40, 0.25, "In3.Cu", "EX1")
    b.track(10, 45, 20, 45, 0.25, "In3.Cu", "EX2")
    # 4. Blind (reversed In3.Cu/F.Cu) and buried (In3.Cu/In5.Cu) vias with disabled endpoints.
    b.track(55, 10, 60, 10, 0.25, "In3.Cu", "BLI")
    b.track(60, 10, 65, 10, 0.25, "F.Cu", "BLI")
    b.track(60, 10, 60, 15, 0.25, "B.Cu", "BLI")
    b.raw(f'\t(via blind (at 60 10) (size 0.6) (drill 0.3) (layers "In3.Cu" "F.Cu") (net {b.net("BLI")}) (uuid "{b.uuid()}"))')
    b.raw(f'\t(via blind (at 70 10) (size 0.6) (drill 0.3) (layers "F.Cu" "In3.Cu") (net {b.net("BLI2")}) (uuid "{b.uuid()}"))')
    b.track(68, 9.5, 72, 9.5, 0.25, "B.Cu", "OTHER")
    b.track(55, 30, 60, 30, 0.25, "In3.Cu", "BUR")
    b.raw(f'\t(via buried (at 60 30) (size 0.6) (drill 0.3) (layers "In3.Cu" "In5.Cu") (net {b.net("BUR")}) (uuid "{b.uuid()}"))')
    # 5. Disabled-layer buried via and track near Edge.Cuts, plus disabled-layer diff pair (seed 4975).
    b.raw(f'\t(via buried (at 0.2 45) (size 0.6) (drill 0.3) (layers "In3.Cu" "In5.Cu") (net {b.net("BUREDGE")}) (uuid "{b.uuid()}"))')
    b.track(10, 0.2, 20, 0.2, 0.25, "In3.Cu", "TRKEDGE")
    b.track(55, 50, 65, 50, 0.25, "In3.Cu", "DP_N")
    b.track(55, 49.7, 65, 49.7, 0.25, "In3.Cu", "DP_P")
    return b


def arc_short_and_glyphs():
    """Arc-vs-segment shorting, enclosedByArea polygon edge crossing (any_proper_cross),
    and pinched/inscribed-hole render_cache text glyphs."""
    dru = """(version 1)
(rule "enc" (condition "A.enclosedByArea('A1')") (constraint disallow pad))
(rule "glyph" (layer "F.Fab") (condition "A.Type == 'Text Box'") (severity warning)
 (constraint text_thickness (min 0.2mm)))
"""
    b = Board("arc_short_and_glyphs",
              rules={"min_clearance": 0.25},
              severities={"track_dangling": "ignore", "unconnected_items": "ignore",
                          "missing_courtyard": "ignore"},
              dru=dru)
    b.outline(0, 0, 70, 50)
    def anchor(ref, x, y, net):
        n = b.net(net)
        b.footprint(ref, x, y, 0, [
            ("1", "smd", "rect", (0, 0), 0, f'(size 0.5 0.5) (layers "F.Cu") (net {n} "{net}")')
        ])
    # 1. Copper graphic arc crossed twice by segment.
    anchor("U1", 5, 10, "A1"); anchor("U2", 6, 13, "B1")
    b.raw(f'\t(gr_arc (start 5 10) (mid 10 15) (end 15 10) (stroke (width 0.2) (type solid)) (layer "F.Cu") (net {b.net("A1")}) (uuid "{b.uuid()}"))')
    b.track(6, 13, 14, 13, 0.2, "F.Cu", "B1")
    # 2. Copper graphic arc grazed by segment.
    anchor("U3", 25, 10, "A2"); anchor("U4", 34, 15.18, "B2")
    b.raw(f'\t(gr_arc (start 25 10) (mid 30 15) (end 35 10) (stroke (width 0.2) (type solid)) (layer "F.Cu") (net {b.net("A2")}) (uuid "{b.uuid()}"))')
    b.track(30, 15.18, 34, 15.18, 0.2, "F.Cu", "B2")
    # 3. Near-full-circle copper graphic arc shorted by segment.
    anchor("U5", 45, 10, "A3"); anchor("U6", 44, 10, "B3")
    b.raw(f'\t(gr_arc (start 45 10) (mid 49 10) (end 45 10.05) (stroke (width 0.2) (type solid)) (layer "F.Cu") (net {b.net("A3")}) (uuid "{b.uuid()}"))')
    b.track(44, 10, 46, 10, 0.2, "F.Cu", "B3")
    # 4. Rotated pad crossing rule area A1 (hits any_proper_cross) + pad strictly inside A1.
    b.raw(f'\t(zone (net 0) (net_name "") (layer "F.Cu") (uuid "{b.uuid()}") (name "A1") (hatch edge 0.5)'
          f' (connect_pads (clearance 0)) (min_thickness 0.1)'
          f' (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))'
          f' (fill yes) (polygon (pts (xy 5 25) (xy 15 25) (xy 15 35) (xy 5 35))))')
    b.footprint("U7", 15, 30, 0, [
        ("1", "smd", "rect", (0, 0), 45, f'(size 4 2) (layers "F.Cu") (net {b.net("P1")} "P1")')
    ])
    b.footprint("U8", 10, 30, 0, [
        ("1", "smd", "rect", (0, 0), 45, f'(size 2 2) (layers "F.Cu") (net {b.net("P2")} "P2")')
    ])
    # 5. Pinched dumbbell render_cache glyph (hits polyset::split, collinear, exterior).
    dumbbell = ("(pts (xy 25 25) (xy 27 25) (xy 27 26.4) (xy 28 26.4) (xy 28 25) (xy 30 25)"
                " (xy 30 28) (xy 28 28) (xy 28 26.6) (xy 27 26.6) (xy 27 28) (xy 25 28))")
    b.raw(f'\t(gr_text_box "H" (start 24 24) (end 31 29) (layer "F.Fab") (uuid "{b.uuid()}") '
          '(effects (font (face "FreeMono") (size 1 1) (thickness 0.2))) '
          f'(render_cache "H" 0 (polygon {dumbbell})))')
    # 6. Inscribed diamond hole render_cache glyph.
    outer_sq = "(pts (xy 35 25) (xy 39 25) (xy 39 29) (xy 35 29))"
    inner_dm = "(pts (xy 37 25.241421) (xy 35.241421 27) (xy 37 28.758579) (xy 38.758579 27))"
    b.raw(f'\t(gr_text_box "O" (start 34 24) (end 40 30) (layer "F.Fab") (uuid "{b.uuid()}") '
          '(effects (font (face "FreeMono") (size 1 1) (thickness 0.2))) '
          f'(render_cache "O" 0 (polygon {outer_sq} {inner_dm})))')
    return b


def creep_pad_removed():
    """Backdrilled oval and round PTH pads under creepage (Checker::pad_removed)."""
    b = Board("creep_pad_removed", inner=2,
              rules={"min_clearance": 0.25},
              severities={"track_dangling": "ignore", "unconnected_items": "ignore",
                          "missing_courtyard": "ignore"},
              dru='(version 1)\n(rule "bd_creep" (condition "A.NetName == \'BD1\' || B.NetName == \'BD1\'") (constraint creepage (min 2.0mm)))\n')
    b.outline(0, 0, 30, 25)
    n_bd1 = b.net("BD1")
    n_bd2 = b.net("BD2")
    b.footprint("U1", 10, 10, 0, [
        ("1", "thru_hole", "oval", (0, 0), 0,
         f'(size 1.6 1.2) (drill 0.5) (layers "*.Cu") (backdrill (layers "F.Cu" "In1.Cu") (size 0.8)) (net {n_bd1} "BD1")'),
        ("2", "thru_hole", "oval", (0, 6), 0,
         f'(size 1.0 0.8) (drill 0.5) (layers "*.Cu") (backdrill (layers "F.Cu" "In1.Cu") (size 1.5)) (net {n_bd1} "BD1")'),
        ("3", "thru_hole", "oval", (6, 0), 0,
         f'(size 1.4 1.4) (drill 0.5) (layers "*.Cu") (backdrill (layers "F.Cu" "In1.Cu") (size 0.8)) (net {n_bd2} "BD2")'),
    ])
    b.track(12.2, 10, 14.0, 10, 0.2, "F.Cu", "BD2")
    return b


def legacy_overbars():
    """Pre-20210606 net table overbar conversion (new_overbar): ~, ~{A}, ~~{A}, ~~X, ~RST~, ~EN )."""
    b = Board("legacy_overbars",
              rules={"min_clearance": 0.3},
              severities={"track_dangling": "ignore"},
              dru='(version 1)\n(rule "rst" (condition "A.NetName == \'~{RST}\'") (constraint clearance (min 0.5mm)))\n')
    b.version = 20210101
    b.outline(0, 0, 40, 20)
    for name in ("~", "~{A}", "~~{A}", "~~X", "~RST~", "~EN )"):
        b.net(name)
    b.track(5, 5, 15, 5, 0.2, "F.Cu", "~RST~")
    b.track(5, 5.6, 15, 5.6, 0.2, "F.Cu", "~EN )")
    b.track(20, 5, 30, 5, 0.2, "F.Cu", "~~X")
    b.track(20, 5.4, 30, 5.4, 0.2, "F.Cu", "~{A}")
    return b

def physical():
    """Physical clearance has no net exception. A drill can give a second finding."""
    b = Board("physical", inner=2, extra_layers=['(39 "User.1" user "Inspection")'], dru="""(version 1)
(rule alias (layer "Insp*") (condition "A.Layer == 'Inspection' && L.Layer == 'User.1' && A.intersectsArea('inspect')") (constraint physical_clearance (min 0.2mm)))
(rule bodies (layer "F.Cu") (severity warning) (constraint physical_clearance (min 0.25mm)))
(rule holes (layer "F.Cu") (constraint physical_hole_clearance (min 0.4mm)))
(rule back (layer "B.Cu") (constraint physical_clearance (min 0.3mm)))
(rule fab (layer "F.Fab") (condition "A.Line_Width == 0.1mm && B.Line_Width == 0.1mm") (constraint physical_clearance (min 0.25mm)))
(rule mask (layer "F.Mask") (constraint physical_hole_clearance (min 0.4mm)))
(rule openings (layer "F.Mask") (constraint physical_clearance (min 0.2mm)))
(rule relax (layer "F.Cu") (condition "A.NetName == 'RELAX'") (severity ignore) (constraint physical_clearance (min 1mm)))
""")
    b.outline(0, 0, 40, 30)
    for x, net, other, gap in [(3, "S", "S", .24), (8, "S", "S", .25), (13, "S", "T", .22),
                               (18, "RELAX", "RELAX", .1), (23, "", "", .1)]:
        b.track(x, 3, x + 2, 3, .2, "F.Cu", net)
        b.track(x, 3.2 + gap, x + 2, 3.2 + gap, .2, "F.Cu", other)
    b.via(4, 10, .6, .3, "S").via(4.8, 10, .6, .3, "S")
    b.footprint("P", 10, 10, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                '(size 1 1) (drill 0.7) (layers "*.Cu" "*.Mask") (net %d "S")' % b.net("S"))])
    b.track(9, 10.8, 11, 10.8, .2, "F.Cu", "S")
    b.track(15, .36, 18, .36, .2, "F.Cu", "T")  # 0.235 mm to the stroked edge
    for x, y, layer in [(15, 10, "F.Fab"), (15, 10.3, "F.Fab"), (15, 10.2, "B.Fab"), (3, 10.5, "F.Mask")]:
        b.raw('\t(gr_line (start %g %g) (end %g %g) (stroke (width 0.1) (type default)) '
              '(layer "%s") (uuid "%s"))' % (x, y, x + 3, y, layer, b.uuid()))
    b.raw('\t(gr_poly (pts (xy 20 10) (xy 23 10) (xy 23 10.2) (xy 20 10.2)) '
          '(stroke (width 0.05) (type default)) (fill no) (layer "F.Cu") (uuid "%s"))' % b.uuid())
    # An exposed via and a covered via at the same distance from the mask.
    b.raw('\t(via (at 4 20) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") '
          '(tenting (front no) (back yes)) (net %d) (uuid "%s"))' % (b.net("S"), b.uuid()))
    b.via(6, 20, .6, .3, "S")
    b.raw('\t(gr_line (start 3 20.5) (end 7 20.5) (stroke (width 0.1) (type default)) '
          '(layer "F.Mask") (uuid "%s"))' % b.uuid())
    b.raw('\t(segment (start 10 20) (end 12 20) (width 0.2) (layers "F.Cu" "F.Mask") '
          '(solder_mask_margin 0.05) (net %d) (uuid "%s"))' % (b.net("S"), b.uuid()))
    b.raw('\t(gr_line (start 10 20.38) (end 12 20.38) (stroke (width 0.1) (type default)) '
          '(layer "F.Mask") (uuid "%s"))' % b.uuid())
    b.raw('\t(gr_rect (start 15 8) (end 18 9.8) (radius 0.3) (stroke (width 0.1) (type default)) '
          '(fill yes) (layer "F.Fab") (uuid "%s"))' % b.uuid())
    rule_area(b, "inspect", ["User.1"], box(14, 23, 19, 25), keepout=False)
    for y in (24, 24.2, 26, 26.2):
        b.raw(f'\t(gr_line (start 15 {y}) (end 18 {y}) (stroke (width 0.1) (type default)) '
              f'(layer "User.1") (uuid "{b.uuid()}"))')
    return b


def physical_search():
    """A conditional minimum does not enlarge an existing physical search."""
    b = Board("physical_search", dru="""(version 1)
(rule little (layer F.Cu) (constraint physical_clearance (min 0.2mm)))
(rule big (condition "A.Type == 'Track' || B.Type == 'Track'") (layer F.Cu) (constraint physical_clearance (min 1.5mm)))
(rule holes (condition "A.Type == 'Via'") (layer F.Cu) (constraint physical_hole_clearance (min 1.5mm)))
""")
    b.outline(0, 0, 60, 20)
    # Retain the reduced case, including the 1 nm offset between tracks.
    for x0, x1, y in ((35.99, 36.01, "10.400002"), (36.99, 38.01, "10.400003")):
        b.raw('\t(segment (start %.2f %s) (end %.2f %s) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (x0, y, x1, y, b.net("B"), b.uuid()))
    # The first pair of each kind qualifies. The second is at the search limit.
    for y, gap in ((5, .19), (10, .2)):
        b.track(5, y, 7, y, .2, "F.Cu", "B").track(5, y + .2 + gap, 7, y + .2 + gap, .2, "F.Cu", "B")
        b.via(15, y, .6, .3, "B").via(15.6 + gap, y, .6, .3, "B")
    return b


def physical_large_arc():
    """The physical provider searches from both items. Copper uses the lower UUID."""
    b = Board("physical_large_arc", dru="(version 1)\n(rule test (constraint physical_clearance (min 1.5mm)))\n")
    b.outline(0, 0, 60, 20)
    b.arc((10, 10), (30, 10.1), (50, 10), 0.2, "F.Cu", "A", uid="80000000-1111-4222-8333-444444444444")
    b.footprint("P1", 10, 10, 0, [("1", "smd", "circle", (0, 0), 0,
                                 '(size 0.08 0.08) (layers "F.Cu") (net %d "A")' % b.net("A"))])
    # At each boundary two tracks differ by 1 nm. Three extended tracks
    # also give physical findings against a neighbour on the same net.
    for x, y, first in [(20, "9.30", False),
                        (14, "6.699999", False), (16, "6.699998", False),
                        (18, "6.799998", True), (22, "6.799997", True),
                        (24, "13.400002", False), (26, "13.400003", False),
                        (28, "13.300001", True), (30, "13.300002", True),
                        (32, "9.699998", False), (34, "9.699997", False),
                        (36, "10.400002", True), (38, "10.400003", True)]:
        uid = ("%08x" % (x if first else 0x90000000 + x)) + "-1111-4222-8333-444444444444"
        start = x - (1.01 if x in (18, 28, 38) else 0.01)
        b.raw('\t(segment (start %.2f %s) (end %.2f %s) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (start, y, x + 0.01, y, b.net("B"), uid))
    return b


def physical_zones():
    """The first fill has a slit to a narrow hole. A second island has a small gap."""
    b = Board("physical_zones", dru="""(version 1)
(rule pair (layer "F.Fab") (condition "A.intersectsArea('B')") (constraint physical_clearance (min 0.2mm)))
(rule pour (layer "F.Cu") (constraint physical_clearance (min 0.25mm))
    (constraint physical_hole_clearance (min 0.4mm)))
(rule courtyard (layer "F.CrtYd") (condition "A.Type == 'Footprint'")
    (constraint physical_clearance (min 0.2mm)))
""")
    b.outline(0, 0, 25, 20)
    b.via(4.5, 7, .6, .3, "S")
    b.raw('\t(zone (net %d) (net_name "S") (layer "F.Cu") (uuid "%s") (hatch edge 0.5) '
          '(connect_pads yes (clearance 0)) (min_thickness 0.1) (filled_areas_thickness no) '
          '(fill yes) (polygon (pts (xy 5 5) (xy 15 5) (xy 15 10) (xy 5 10))) '
          '(filled_polygon (layer "F.Cu") (pts (xy 5 5) (xy 10 5) (xy 10 10) (xy 5 10) (xy 5 8) '
          '(xy 6 8) (xy 9 8) (xy 9 7.8) (xy 6 7.8) (xy 6 8) (xy 5 8))) '
          '(filled_polygon (layer "F.Cu") (pts (xy 10.2 5) (xy 15 5) (xy 15 10) (xy 10.2 10))))'
          % (b.net("S"), b.uuid()))
    for x in (4, 6.1):
        b.footprint("P%d" % int(x), x, 15, 0, [],
                    extra='(fp_rect (start -1 -1) (end 1 1) (stroke (width 0.05) (type default)) '
                          '(fill no) (layer "F.CrtYd") (uuid "%s"))' % b.uuid())
    b.raw(f'\t(zone (net 0) (layer "F.Fab") (uuid "{b.uuid()}") '
          '(polygon (pts (xy 3 3) (xy 6 3) (xy 6 6) (xy 3 6))))')
    for y in (4, 6.1):
        b.raw(f'\t(gr_line (start 4 {y}) (end 5 {y}) (stroke (width 0.1) (type default)) '
              f'(layer "F.Fab") (uuid "{b.uuid()}"))')
    return b


def text_legacy():
    """Test the stored value in a rule and the displayed value in the report."""
    b = Board("text_legacy", dru="""(version 1)
(rule value (layer F.Fab) (condition "A.Text == '*VALUE*'") (constraint disallow text))
(rule reference (layer F.Fab) (condition "A.Text == '*REFERENCE*'") (constraint disallow text))
(rule file (layer F.Fab) (condition "A.Text == '*FILENAME*'") (constraint disallow text))
""")
    b.outline(0, 0, 60, 35)
    for i, value in enumerate(("%V", "%R", "${FILENAME}")):
        b.raw(f'\t(gr_text "{value}" (at 30 {8 + i * 8}) (layer "F.Fab") (uuid "{b.uuid()}"))')
    return b


def text_leader_rules():
    """A formatted leader and a rule area need more than the saved text string."""
    b = Board("text_leader_rules", dru="""(version 1)
(rule label (condition "A.Text == '*label*'") (constraint text_height (min 0.5mm)))
(rule area (condition "A.intersectsArea('panel')") (constraint text_thickness (min 0.05mm)))
(rule silk (layer "F.SilkS") (constraint text_height (min 1mm)))
""")
    b.outline(0, 0, 70, 40)
    rule_area(b, "panel", ["F.Fab"], [(8, 8), (45, 8), (45, 25), (8, 25)], keepout=False)
    b.raw(f'\t(dimension (type leader) (layer "F.Fab") (uuid "{b.uuid()}") '
          '(pts (xy 10 10) (xy 20 15)) (format (prefix "Item ") (override_value "label")) '
          '(style (thickness 0.1) (arrow_length 1) (text_position_mode 0)) '
          f'(gr_text "old" (at 30 15) (layer "F.Fab") (uuid "{b.uuid()}") '
          '(effects (font (size 1 1) (thickness 0.15)))))')
    b.raw(f'\t(gr_text "small" (at 35 30) (layer "F.SilkS") (uuid "{b.uuid()}") '
          '(effects (font (size 0.7 0.7) (thickness 0.1))))')
    return b


def rule_variable_syntax():
    """The project supplies an opening parenthesis without a closing one."""
    b = Board("rule_variable_syntax", dru="""(version 1)
(rule width (constraint track_width (min 0.5mm)))
${MORE}
""")
    b.text_variables = {"MORE": "(rule extra"}
    return b.outline(0, 0, 30, 25).track(4, 5, 14, 5, 0.2, "F.Cu", "N1")


def text_indirect():
    """Each variable names a graphic after expansion. No rule file requests drawings."""
    b = Board("text_indirect")
    uid = b.uuid()
    b.outline(0, 0, 70, 30)
    b.raw(f'\t(gr_line (start 5 10) (end 15 10) (stroke (width 0.2) (type default)) '
          f'(layer "F.Fab") (uuid "{uid}"))')
    b.text_variables = {"LABEL": f"${{{uid}:VALUE}}", "ID": uid}
    for i, value in enumerate(("${LABEL}", f"{{dollar}}{{{uid}:VALUE}}", "${${ID}:VALUE}")):
        b.raw(f'\t(gr_text "{value}" (at 35 {5 + 8 * i}) (layer "F.Fab") (uuid "{b.uuid()}"))')
    return b


def text_project_drawing(name, variables):
    """Only the project file contains the UUID reference to the board line."""
    b = Board(name)
    uid = b.uuid()
    if "REVISION" in variables:
        b.raw('\t(title_block (rev "${REVISION}"))')
    b.outline(0, 0, 70, 30)
    b.raw(f'\t(gr_line (start 5 10) (end 15 10) (stroke (width 0.2) (type default)) '
          f'(layer "F.Fab") (uuid "{uid}"))')
    for i, (key, code) in enumerate(variables.items()):
        b.text_variables[key] = f"${{{uid}:VALUE}}"
        b.raw(f'\t(gr_text "{code}" (at 35 {10 + 8 * i}) (layer "F.Fab") (uuid "{b.uuid()}"))')
    return b


def text_legacy_drawing():
    return text_project_drawing("text_legacy_drawing", {"VALUE": "%V", "REFERENCE": "%R"})


def text_revision():
    return text_project_drawing("text_revision", {"REVISION": "${REVISION}"})


def text_visibility():
    """The implicit value is visible. The implicit datasheet and description are hidden."""
    b = Board("text_visibility", dru="""(version 1)
(rule visible (layer F.Fab) (condition "A.Visible") (severity warning) (constraint disallow text))
(rule hidden (layer F.Fab) (condition "!A.Visible") (constraint disallow text))
""")
    return b.outline(0, 0, 30, 25).footprint("R1", 15, 12, 0, [])


def text_slash():
    """Only the second slash touches the area."""
    b = Board("text_slash", dru="""(version 1)
(rule panel (layer F.Fab) (condition "A.intersectsArea('panel')") (constraint disallow text))
""")
    b.outline(0, 0, 30, 25)
    rule_area(b, "panel", ["F.Fab"], [(11, 5), (20, 5), (20, 20), (11, 20)], keepout=False)
    for x, y in [(10, 10), (11, 15)]:
        b.raw(f'\t(gr_text "{{slash}}" (at {x} {y}) (layer "F.Fab") (uuid "{b.uuid()}") '
              '(effects (font (size 1 1) (thickness 0.15))))')
    return b


def rule_nested_name():
    """The rule parser receives a variable after the single expansion pass."""
    b = Board("rule_nested_name", dru="""(version 1)
(rule "${LABEL}" (constraint track_width (min 0.5mm)))
""")
    b.text_variables = {"LABEL": "${FILENAME}"}
    return b.outline(0, 0, 30, 25).track(4, 5, 14, 5, 0.2, "F.Cu", "N1")


def rule_nonfootprint():
    """The UUID names a graphic, so KiCad does not try a reference designator."""
    b = Board("rule_nonfootprint")
    uid = b.uuid()
    b.dru = f"""(version 1)
(rule "${{{uid}:VALUE}}" (constraint track_width (min 0.5mm)))
"""
    b.raw(f'\t(gr_line (start 5 10) (end 15 10) (stroke (width 0.2) (type default)) '
          f'(layer "F.Fab") (uuid "{uid}"))')
    return b.outline(0, 0, 30, 25).track(4, 5, 14, 5, 0.2, "F.Cu", "N1")


def physical_fab():
    """The drawing is 0.1 mm from the drill on an explicit fabrication layer."""
    b = Board("physical_fab", dru="""(version 1)
(rule drill (layer "F.Fab") (constraint physical_hole_clearance (min 0.2mm)))
""")
    b.outline(0, 0, 30, 25)
    b.footprint("J1", 10, 10, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                                  '(size 1.2 1.2) (drill 0.6) (layers "*.Cu" "*.Mask" "F.Fab")')])
    return b.raw(f'\t(gr_line (start 10.5 8) (end 10.5 12) (stroke (width 0.2) (type default)) '
                 f'(layer "F.Fab") (uuid "{b.uuid()}"))')


def physical_islands():
    """Save the same two islands in both orders. Each gap is 0.2 mm."""
    b = Board("physical_islands", dru="""(version 1)
(rule pour (layer "F.Cu") (constraint physical_clearance (min 0.25mm)))
""")
    b.outline(0, 0, 45, 20)
    for x in (5, 25):
        def rectangle(x1, y1, x2, y2):
            return f'(pts (xy {x1} {y1}) (xy {x2} {y1}) (xy {x2} {y2}) (xy {x1} {y2}))'

        islands = [rectangle(x, 4, x + 6, 14), rectangle(x + 6.2, 6, x + 10, 12)]
        if x == 5:
            islands.reverse()
        b.raw(f'\t(zone (net 0) (layer "F.Cu") (uuid "{b.uuid()}") (hatch edge 0.5) '
              '(connect_pads yes (clearance 0)) (min_thickness 0.1) (filled_areas_thickness no) '
              f'(fill yes) (polygon {rectangle(x, 4, x + 10, 14)}) '
              f'(filled_polygon (layer "F.Cu") {islands[0]}) (filled_polygon (layer "F.Cu") {islands[1]}))')
    return b


def physical_wide_fill():
    """The vertices fit KiCad coordinates, but the width exceeds a signed 32-bit distance."""
    b = Board("physical_wide_fill", dru="""(version 1)
(rule pour (layer "F.Cu") (constraint physical_clearance (min 0.25mm)))
""")
    b.outline(-1110, 0, 1110, 20)
    points = "(pts (xy -1100 4) (xy 1100 4) (xy 1100 14) (xy -1100 14))"
    b.raw(f'\t(zone (net 0) (layer "F.Cu") (uuid "{b.uuid()}") (hatch edge 0.5) '
          '(connect_pads yes (clearance 0)) (min_thickness 0.1) (filled_areas_thickness no) '
          f'(fill yes) (polygon {points}) (filled_polygon (layer "F.Cu") {points}))')
    return b


def physical_drill_order():
    """With no body rule, only native shapes can start a pair on the selected layer."""
    b = Board("physical_drill_order", dru="""(version 1)
(rule silk (layer "F.SilkS") (constraint physical_hole_clearance (min 0.4mm)))
(rule copper (layer "F.Cu") (constraint physical_hole_clearance (min 0.4mm)))
""")
    b.outline(0, 0, 55, 20)
    for x in (5, 15, 35):
        b.via(x, 10, .6, .3, "GND")
    b.raw(f'\t(gr_line (start 5.5 8) (end 5.5 12) (stroke (width 0.2) (type default)) '
          f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    pad = ("1", "thru_hole", "circle", (0, 0), 0, '(size 1 1) (drill 0.4) (layers "*.Cu" "*.Mask")')
    for x, ref, pads in ((15, "J1", []), (25, "J2", [pad])):
        b.footprint(ref, x, 10, 0, pads, extra='(fp_line (start 0.5 -2) (end 0.5 2) '
                    f'(stroke (width 0.2) (type default)) (layer "F.SilkS") (uuid "{b.uuid()}"))')
    b.track(35.5, 8, 35.5, 12, .2, "F.Cu", "GND")
    b.track(45.5, 8, 45.5, 12, .2, "F.Cu", "GND")
    return b.via(45, 10, .6, .3, "GND")


def physical_drill_ignore():
    """The ignored hole check must leave the second layer available for the body check."""
    b = Board("physical_drill_ignore", severities={"hole_clearance": "ignore"}, dru="""(version 1)
(rule drill (layer "F.Cu") (constraint physical_hole_clearance (min 0.4mm)))
(rule body (layer "B.Cu") (constraint physical_clearance (min 0.25mm)))
""")
    return b.outline(0, 0, 30, 25).via(5, 5, .6, .3, "GND").via(5.8, 5, .6, .3, "GND")


def physical_ignore():
    """The project disables the first check for a pair that shares two layers."""
    b = Board("physical_ignore", severities={"clearance": "ignore"}, dru="""(version 1)
(rule body (layer "F.Cu") (constraint physical_clearance (min 0.25mm)))
(rule drill (layer "B.Cu") (constraint physical_hole_clearance (min 0.4mm)))
""")
    return b.outline(0, 0, 30, 25).via(5, 5, .6, .3, "GND").via(5.8, 5, .6, .3, "GND")


def physical_inner():
    """Unflashed inner holes, expanded and custom-stackup PTH pads, piercing pads and a fractured second zone island."""
    b = Board("physical_inner", inner=2, severities={"track_dangling": "ignore", "via_dangling": "ignore",
                                                     "unconnected_items": "ignore"}, dru="""(version 1)
(rule in1 (layer "In1.Cu") (constraint physical_clearance (min 0.5mm))
    (constraint physical_hole_clearance (min 0.5mm)))
(rule front (layer "F.Cu") (condition "A.Type == 'Track' || B.Type == 'Track'")
    (constraint physical_clearance (min 0.5mm))
    (constraint physical_hole_clearance (min 0.5mm)))
(rule silk (layer "F.SilkS") (condition "A.Type == 'Graphic' || B.Type == 'Graphic'")
    (constraint physical_clearance (min 0.5mm))
    (constraint physical_hole_clearance (min 0.5mm)))
(rule mask (layer "F.Mask") (condition "A.Type == 'Graphic' || B.Type == 'Graphic'")
    (constraint physical_clearance (min 0.5mm))
    (constraint physical_hole_clearance (min 0.5mm)))
""")
    b.outline(0, 0, 65, 40)
    # Unflashed vias on In1.Cu: 0.35 mm to drill fails, 0.55 mm to drill passes.
    for y, dx in [(10, 0.65), (16, 0.85)]:
        b.raw('\t(via (at 10 %g) (size 1.0) (drill 0.4) (layers "F.Cu" "B.Cu") '
              '(remove_unused_layers yes) (keep_end_layers yes) (net %d) (uuid "%s"))' % (y, b.net("S"), b.uuid()))
        b.track(10 + dx, y - 1.5, 10 + dx, y + 1.5, 0.2, "In1.Cu", "S")
    # Unflashed PTH pads on In1.Cu: 0.35 mm to drill fails, 0.55 mm to drill passes.
    for i, (y, dx) in enumerate([(10, 0.75), (16, 0.95)]):
        b.footprint("P%d" % i, 20, y, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                    '(size 1.2 1.2) (drill 0.6) (layers "*.Cu" "*.Mask") '
                    '(remove_unused_layers yes) (keep_end_layers yes) (net %d "S")' % b.net("S"))])
        b.track(20 + dx, y - 1.5, 20 + dx, y + 1.5, 0.2, "In1.Cu", "S")
    # PTH pad on F.Cu and B.Cu with remove_unused_layers piercing In1.Cu.
    b.footprint("PFB", 30, 10, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                '(size 1.2 1.2) (drill 0.6) (layers "F.Cu" "B.Cu" "*.Mask") '
                '(remove_unused_layers yes) (keep_end_layers yes) (net %d "S")' % b.net("S"))])
    b.track(30.75, 8.5, 30.75, 11.5, 0.2, "In1.Cu", "S")
    # NPTH pads on F.Cu and B.Cu piercing In1.Cu: checked against track, skipped against zone.
    b.footprint("NFB1", 40, 10, 0, [("", "np_thru_hole", "circle", (0, 0), 0,
                '(size 0.6 0.6) (drill 0.6) (layers "F.Cu" "B.Cu")')])
    b.track(40.75, 8.5, 40.75, 11.5, 0.2, "In1.Cu", "S")
    b.footprint("NFB2", 40, 16, 0, [("", "np_thru_hole", "circle", (0, 0), 0,
                '(size 0.6 0.6) (drill 0.6) (layers "F.Cu" "B.Cu")')])
    b.raw('\t(zone (net %d) (net_name "S") (layer "In1.Cu") (uuid "%s") (hatch edge 0.5) '
          '(connect_pads yes (clearance 0)) (min_thickness 0.1) (filled_areas_thickness no) '
          '(fill yes) (polygon (pts (xy 40.65 14.5) (xy 43 14.5) (xy 43 17.5) (xy 40.65 17.5))) '
          '(filled_polygon (layer "In1.Cu") (pts (xy 40.65 14.5) (xy 43 14.5) (xy 43 17.5) (xy 40.65 17.5))))'
          % (b.net("S"), b.uuid()))
    # Mask-only NPTH pad: skipped on copper and F.SilkS, checked on F.Mask.
    b.footprint("NM", 50, 10, 0, [("", "np_thru_hole", "circle", (0, 0), 0,
                '(size 0.6 0.6) (drill 0.6) (layers "*.Mask")')])
    b.track(50.75, 8.5, 50.75, 11.5, 0.2, "F.Cu", "S")
    b.track(50.75, 8.5, 50.75, 11.5, 0.2, "In1.Cu", "S")
    b.raw('\t(gr_line (start 49 10.7) (end 51 10.7) (stroke (width 0.1) (type default)) '
          '(layer "F.SilkS") (uuid "%s"))' % b.uuid())
    b.raw('\t(gr_line (start 49 9.3) (end 51 9.3) (stroke (width 0.1) (type default)) '
          '(layer "F.Mask") (uuid "%s"))' % b.uuid())
    # Second zone island with a slit and hole near the first island: only its outer loop counts.
    b.raw('\t(zone (net %d) (net_name "S") (layer "In1.Cu") (uuid "%s") (hatch edge 0.5) '
          '(connect_pads yes (clearance 0)) (min_thickness 0.1) (filled_areas_thickness no) '
          '(fill yes) (polygon (pts (xy 10 24) (xy 26 24) (xy 26 34) (xy 10 34))) '
          '(filled_polygon (layer "In1.Cu") (pts (xy 10 24) (xy 15 24) (xy 15 34) (xy 10 34))) '
          '(filled_polygon (layer "In1.Cu") (pts (xy 15.3 24) (xy 25 24) (xy 25 29) (xy 23 29) '
          '(xy 23 26) (xy 15.4 26) (xy 15.4 32) (xy 23 32) (xy 23 29) (xy 25 29) (xy 25 34) (xy 15.3 34))))'
          % (b.net("S"), b.uuid()))
    # PTH pads with (layers "F.Cu" "B.Cu") expand onto inner layers (FixUpPadsForBoard):
    # with remove_unused_layers they report bare-hole clearance (0.30 mm); without it they
    # overlap at 0.00 mm. NPTH pairs and custom-stackup PTH pairs are not native to In1.Cu.
    for tag, x in [("PFBA", 32.0), ("PFBB", 32.9)]:
        b.footprint(tag, x, 26, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                    '(size 1.2 1.2) (drill 0.6) (layers "F.Cu" "B.Cu" "*.Mask") '
                    '(remove_unused_layers yes) (keep_end_layers yes) (net %d "S")' % b.net("S"))])
    for tag, x in [("PP1", 40.0), ("PP2", 40.9)]:
        b.footprint(tag, x, 26, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                    '(size 1.2 1.2) (drill 0.6) (layers "F.Cu" "B.Cu" "*.Mask") '
                    '(net %d "S")' % b.net("S"))])
    for tag, x in [("NFBA", 56.0), ("NFBB", 56.9)]:
        b.footprint(tag, x, 16, 0, [("", "np_thru_hole", "circle", (0, 0), 0,
                    '(size 0.6 0.6) (drill 0.6) (layers "F.Cu" "B.Cu")')])
    custom_stack = '(stackup (layer "F.Cu") (layer "B.Cu"))'
    for tag, x in [("CS1", 48.0), ("CS2", 48.9)]:
        b.footprint(tag, x, 26, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                    '(size 1.2 1.2) (drill 0.6) (layers "F.Cu" "B.Cu" "*.Mask") '
                    '(net %d "S")' % b.net("S"))], extra=custom_stack)
    b.footprint("CS3", 56.0, 26, 0, [("1", "thru_hole", "circle", (0, 0), 0,
                '(size 1.2 1.2) (drill 0.6) (layers "F.Cu" "B.Cu" "*.Mask") '
                '(net %d "S")' % b.net("S"))], extra=custom_stack)
    b.track(56.75, 24.5, 56.75, 27.5, 0.2, "In1.Cu", "S")
    return b


ARC_BOARDS = [arc_ties, round_edge_via, polygon_arc, large_arc, large_arc_search, large_circle, outline_curve, bezier_edge, flex_edges,
              full_polygon, full_graphic, full_track, full_pad, full_circle, legacy_arc_copper, copper_bezier_inflection]
BOARDS = ARC_BOARDS + [
    sliver_drawings, sliver_odd, zone_detail, connection_scanline, connection_bridge, connection_via_span,
    dangling_arc_radius, pad_ring_paste, annular_front_ratio, thermal_pad_union, tie_arc_centre,
    connection_rect_order, connection_polygon_arc, pad_crossing_fills, pad_fill_edges, arc_pad_stroke,
    outline_dimension, outline_dimension_above,
    copper_alias, connection_silent,
    area_via_corner, neck_copper_text, neck_disabled_via, neck_custom_arc, pad_polygon_lobes, mask_pad_box,
    silk_joined_hole, silk_arc_chord, silk_arc_build, silk_arc_gap,
    sliver_text,
    silk_curve_order, silk_curve_footprint, connection_rect_rotated, connection_scanline_via, connection_ring_bridge, padstack_front_radius,
    disabled_turned_box, disabled_box_lines, creep_arc_slot_wall, outline_markup, outline_dimension_label,
    arc_pad_slice, mask_bored_pad, mask_both_faces, mask_tertiary_via, mask_disabled_via, creep_groove_arc_wall, silk_mask_round_rect,
    silk_corner_arc, silk_corner_line, disabled_knockout, silk_joined_outline, outline_cutouts, courtyard_strip, silk_open_outline, silk_knockout, silk_edges, silk_mask_ignored, silk,
    silk_footprint_hole, silk_nested_fp, silk_tiny_rect, silk_external_cutout, silk_tiny_arc, graphic_tie_ring, mask_bored_via,
    silk_area_bounds, mask_inset_shapes, mask_arc_pads, silk_circle_inside, silk_cutout, silk_cutout_link, silk_unjoined_cutout,
    creep_bored_box, creep_unflashed_hole, creep_table_labels,
    silk_healed, silk_dimensions, silk_mask_curves, silk_custom_arcs, silk_custom_bezier, silk_healed_1nm, silk_ignore_fallback,
    silk_mask_hidden, mask_hidden_text, silk_healed_rotbox, silk_mask_sme, text_comb,
    text_copper, silk_mask_text_error, text_mixed, text_mixed_healed, mask,
    mask_silk_pro, mask_neg_and_text, mask_ignored_silk_dru, mask_noncopper_shape, mask_track_margin,
    mask_arc_margin, mask_other_gr_sme, mask_other_fp_sme, mask_user_group, mask_user_lines, mask_user_turn,
    mask_edge_sme, mask_local_beats_sme, mask_track_arc_sme,
    disabled_copper_checks, arc_short_and_glyphs, creep_pad_removed, legacy_overbars,
    rule_arc_legacy, rule_arc_properties, rule_edge_properties, rule_properties, text_dims, text_properties, roundrect_ties, polygon_ties,
    graphic_chain_limits, npth_via_clearance,
    zone_ties, zone_vertex, lengths, skews, from_to, from_to_cap, from_to_missing, kicad_limits, netclass_patterns, netclass_regex_flavor,
    netclass_priority_schema4, netclass_priority_schema3, long_net_patterns, via_over_via, arc_touch, colocated, custom_rules, pad_shapes,
    padstacks, footprint_faults, pad_rules, pad_holes, annular_disabled, annular_max, annular_odd, annular_ovals, annular_sides, annular_disabled_layer,
    via_types, uvia_default_unset,
    uvia_no_classes, zone_query_assertion, zone_query_mask_assertion, zone_query_track, zone_query_both, zone_query_twopours, zone_query_holes, zone_query_providers, zone_query_mixed,
    zone_query_paths, zone_query_tracks, codex_pins, cw_arcs, touching, short_severity, short_ignored, layer_severity, crossing_no_shorts,
    crossing_no_holes, fuzz_found, no_hole_to_hole, hole_spacing_limit, hole_ties, filled_edge_cuts, bus_clearances, rule_rect_properties, zone_islands,
    straight_graphics, literal_classes, numeric_pad_net, rule_stack, arc_rect_overlap, arc_circle_ends, arc_centres, turned_pads, pad_circles, net_of_group,
    track_shape, track_collinear, track_directed, track_precision, track_half_turn, rule_members, group_number, group_property, group_literal,
    rule_operators, rule_functions, class_pairs, class_priorities, circle_in_rect, edge_npth_and_multi, no_project_defaults, noncopper_keepout,
    corpus_parity_1, graphic_members, escaped_layers, fill_layers, fill_points, tie_compounds, drawn_net_ties, graphic_tie_edges, ring_pad_search, net_zero_ties,
    pad_arc_paste, pad_chords, graphic_tie_positions, graphic_routes,
    schematic_parity, schematic_parity_old, outline_faults, outline_cross, outline_none, outline_old, margin_edges, graphic_negative_width, outline_variables, edge_areas, dangling, unconnected, isolated,
    thermal_properties, thermals, large_arc_links, via_counts, via_count_limits, via_counts_no_height, diff_pairs, diff_uncoupled,
    diff_uncoupled_no_gap, diff_uncoupled_min_clr, long_net_classes, tuning, tuning_error, tuning_ignore, tuning_fast, tuning_inherit,
    tuning_comp_override, tuning_order_bucket, tuning_order_prefix, courtyard_markers, courtyards, backdrill, bore_ends, bore_routes, bore_tertiary_ring, graphic_bores,
    post_machining, via_centre, via_stack_centre, via_stack_layers, via_stack_order, via_drill_order, via_class_drill, via_bus_drill,
    via_drill_limits, glyph_inscribed, glyph_angles, glyph_stroke, exclusions, exclusion_creepage_tie, exclusion_anchors, exclusion_shapes, exclusion_graphic_pad, exclusion_pads, severities, severity_exclusion,
    sliver_pad_arcs, sliver_pad_holes, annular_pad_holes, annular_pad_rotation, arc_roundrect_tie, arc_roundrect_core,
    sliver_hole_tip, sliver_scanline, zone_arc_rounding, connection_odd_pads, connection_witnesses, connection_zone_order,
    neck_graphics, curved_slivers, slivers, sliver_limits, zones_intersect, zone_footprints, zone_mixed, zone_tip, connection_width, connection_width_custom,
] + CREEPAGE_BOARDS

BOARDS += [text_leader_rules, rule_variable_syntax, text_legacy, text_indirect, text_visibility, text_slash, rule_nested_name, rule_nonfootprint,
           text_legacy_drawing, text_revision, physical_fab, physical_islands, physical_drill_ignore, physical_drill_order, physical_wide_fill]
BOARDS += [text_stacked_pins, rule_file_incomplete, drawing_context, text_pad_fields, rule_file_units, rule_file_selectors, physical_drawings]
BOARDS += [disallow_drawings, disallow_wildcards, physical, physical_ignore, physical_inner, physical_zones, physical_large_arc, physical_search, drawing_route, cached_rules, glyph_rules, text_variables, text_sheet, text_ignore, rule_file_accept, rule_file_reject]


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


def zone(b, net, layer, pts, priority=0, clearance=0.2, name=None, teardrop=False, fine=False):
    """A copper pour (unfilled: zones_board has KiCad fill it), on one layer or a list of them."""
    on = '(layer "%s")' % layer if isinstance(layer, str) else "(layers %s)" % " ".join('"%s"' % l for l in layer)
    extra = (' (name "%s")' % name if name else "") + (" (attr (teardrop (type padvia)))" if teardrop else "")
    xy = "(xy %.6f %.6f)" if fine else "(xy %g %g)"
    body = " ".join(xy % p for p in pts)
    b.items.append('\t(zone (net %d) (net_name "%s") %s (uuid "%s")%s (hatch edge 0.5) (priority %d)'
                   ' (connect_pads (clearance %g)) (min_thickness 0.25) (filled_areas_thickness no)'
                   ' (fill (thermal_gap 0.5) (thermal_bridge_width 0.5)) (polygon (pts %s)))' % (
                       b.net(net), net, on, b.uuid(), extra, priority, clearance, body))


def copper_graphics():
    """Item 10: graphics on copper layers. Each shape, stroked and filled, on the board and in a
    footprint, 0.1 mm from a track of another net (0.2 mm asked); then what KiCad does with them:
    a graphic takes the net of the pads it touches, a footprint's graphic has none (it conflicts
    with its own footprint's pads, and its short with a track is a short or a clearance finding
    by the order of the two uuids), a net tie's graphic with neither of its nets, a graphic
    against holes and the board outline, custom rules about graphics (a rule on their type, and
    disallow), layers given as (layers "F.Cu" "F.Mask"), rings as KiCad measures them, and net-tie
    footprints whose graphics join pads of different groups."""
    import re
    b = Board("copper_graphics", inner=2, rules={"min_hole_clearance": 0.25, "min_copper_edge_clearance": 0.5, "max_error": 0.01},
              dru="""(version 1)
(rule wide (condition "A.Type == 'Graphic' && B.NetName == 'WIDE'") (constraint clearance (min 0.5mm)))
(rule bare_back (layer "B.Cu") (condition "A.NetName != 'OK'") (constraint disallow graphic))
""")
    b.outline(-5, -5, 95, 55)
    smd = '(size 1 1) (layers "F.Cu" "F.Mask")'
    def pad(num, at, net="", body=smd, kind="smd", shape="rect"):
        return (num, kind, shape, at, 0, body + (' (net %d "%s")' % (b.net(net), net) if net else ""))
    def shape(prefix, kind, body, x, y, w=0.2, fill=None, net="", layers='(layer "F.Cu")', uid=None):
        """A graphic whose points are given about (x, y)."""
        def at(m):
            return "(%s %g %g)" % (m.group(1), float(m.group(2)) + x, float(m.group(3)) + y)
        body = re.sub(r"\((start|mid|end|center|xy) ([-\d.]+) ([-\d.]+)\)", at, body)
        return '(%s_%s %s (stroke (width %g) (type solid))%s %s%s (uuid "%s"))' % (
            prefix, kind, body, w, " (fill %s)" % fill if fill else "", layers,
            " (net %d)" % b.net(net) if net else "", b.uuid(uid))
    def board(*args, **kw):
        b.raw("\t" + shape("gr", *args, **kw))
    def footprint(ref, x, y, angle, pads, *graphics, **kw):
        b.footprint(ref, x, y, angle, pads, extra="\n\t\t".join(graphics), **kw)
    box = "(start -1 -0.5) (end 1 0.5)"
    poly = "(pts (xy -1 -0.5) (xy 1 -0.5) (xy 1 0.5) (xy -1 0.5))"
    arched = "(pts (xy -1 0.5) (xy -1 -0.5) (arc (start -1 -0.5) (mid 0 -0.9) (end 1 -0.5)) (xy 1 0.5))"
    # (kind, points, stroke, fill, how far down the copper reaches)
    cases = [("line", "(start -1 0) (end 1 0)", 0.2, None, 0.1),
             ("arc", "(start -1 0) (mid 0 1) (end 1 0)", 0.2, None, 1.1),
             ("circle", "(center 0 0) (end 0.8 0)", 0.2, "no", 0.9),
             ("circle", "(center 0 0) (end 0.8 0)", 0, "yes", 0.8),
             ("rect", box, 0.2, "no", 0.6),
             ("rect", box, 0.1, "yes", 0.55),
             ("rect", box + " (radius 0.3)", 0, "yes", 0.5),
             ("rect", box + " (radius 0.3)", 0.2, "no", 0.6),
             ("poly", poly, 0.2, "no", 0.6),
             ("poly", arched, 0.1, "hatch", 0.55),
             ("curve", "(pts (xy -1 0) (xy -0.5 1) (xy 0.5 1) (xy 1 0))", 0.2, None, 0.85)]
    for i, (kind, body, w, fill, reach) in enumerate(cases):
        x = 5 * i
        board(kind, body, x, 0, w, fill, "A")
        b.track(x - 0.3, reach + 0.2, x + 0.3, reach + 0.2, 0.2, "F.Cu", "B")
        # The same in a footprint, turned; and one far enough away.
        footprint("F%d" % (i + 1), x, 6, 90, [], shape("fp", kind, body, 0, 0, w, fill))
        b.track(x + reach + 0.2, 5.7, x + reach + 0.2, 6.3, 0.2, "F.Cu", "B")
        b.track(x - 1.5, 7.6, x + 1.5, 7.6, 0.2, "F.Cu", "B")
    # A stroked ring and an unfilled box are hollow: a track inside is clear of them.
    b.track(9.8, 0, 10.2, 0, 0.2, "F.Cu", "B")
    b.track(19.8, 0, 20.2, 0, 0.2, "F.Cu", "B")
    # The net of a pad: the bar of net B joins pad P1 (net A), and a track of A may touch it.
    b.footprint("P1", 0, 12, 0, [pad("1", (0, 0), "A")])
    board("line", "(start 0 0) (end 3 0)", 0, 12, 0.3, net="B")
    b.track(3, 12, 5, 12, 0.2, "F.Cu", "A")
    b.track(1, 12.35, 5, 12.35, 0.2, "F.Cu", "B")          # 0.1 from the bar, which is A now
    # Its own footprint's pad: a graphic with no net 0.1 from pad 1, over pad 2.
    footprint("P2", 10, 12, 0, [pad("1", (0, 0), "A"), pad("2", (3, 0), "B")],
              shape("fp", "line", "(start 0.7 0) (end 1.5 0)", 0, 0),
              shape("fp", "line", "(start 3 0) (end 3 2)", 0, 0))
    # A track over a footprint's graphic: a short when the track's uuid is the larger, else not.
    low, high = "00000000-0000-4000-8000-00000000000%d", "ffffffff-0000-4000-8000-00000000000%d"
    for k, (g, t) in enumerate(((low, high), (high, low))):
        footprint("P%d" % (3 + k), 18 + 5 * k, 12, 0, [], shape("fp", "rect", box, 0, 0, 0, "yes", uid=g % k))
        b.track(17 + 5 * k, 12, 19 + 5 * k, 12, 0.2, "F.Cu", "A", uid=t % (k + 2))
    # A net tie: tracks of its two nets may run over its bar, one of a third may not be near it.
    bar = shape("fp", "poly", "(pts (xy -1.5 -0.2) (xy 1.5 -0.2) (xy 1.5 0.2) (xy -1.5 0.2))", 0, 0, 0, "yes")
    footprint("NT1", 30, 12, 0, [pad("1", (-1.5, 0), "A"), pad("2", (1.5, 0), "B")], '(net_tie_pad_groups "1, 2")', bar)
    b.track(28.5, 12, 30.2, 13, 0.2, "F.Cu", "A")
    b.track(31.5, 12, 29.8, 11, 0.2, "F.Cu", "B")
    b.track(29.8, 11.6, 30.2, 11.6, 0.2, "F.Cu", "C")
    # The same bar without the group is a graphic like any other: both its pads are too close.
    bar = shape("fp", "poly", "(pts (xy -1.5 -0.2) (xy 1.5 -0.2) (xy 1.5 0.2) (xy -1.5 0.2))", 0, 0, 0, "yes")
    footprint("NT2", 37, 12, 0, [pad("1", (-1.5, 0), "A"), pad("2", (1.5, 0), "B")], bar)
    # Holes: a graphic of no net 0.2 from the hole of a via, a plated pad and an unplated one.
    pth = '(size 0.9 0.9) (drill 0.8) (layers "*.Cu" "*.Mask")'
    b.via(45, 12, 0.5, 0.4, "A")
    board("line", "(start -0.5 0) (end 0.5 0)", 45, 12.5)
    b.footprint("H1", 50, 12, 0, [pad("1", (0, 0), "A", pth, "thru_hole", "circle")])
    board("line", "(start -0.5 0) (end 0.5 0)", 50, 12.7)
    b.footprint("H2", 55, 12, 0, [pad("", (0, 0), "", '(size 0.8 0.8) (drill 0.8) (layers "*.Cu" "*.Mask")', "np_thru_hole", "circle")])
    board("line", "(start -0.5 0) (end 0.5 0)", 55, 12.7)
    # The outline: 0.3 from it, across it, and a footprint's.
    board("rect", box, 5, -4.2, 0, "yes", "A")
    board("line", "(start 0 0) (end 0 -2)", 10, -4, net="A")
    footprint("E1", 15, -4.2, 0, [], shape("fp", "poly", poly, 0, 0, 0, "yes"))
    # Custom rules: 0.4 from a track that asks 0.5 of graphics; barred from the back, but for net OK.
    board("line", "(start -1 0) (end 1 0)", 60, 0, net="A")
    b.track(59.5, 0.6, 60.5, 0.6, 0.2, "F.Cu", "WIDE")
    board("line", "(start -1 0) (end 1 0)", 65, 0, net="A", layers='(layer "B.Cu")')
    board("line", "(start -1 0) (end 1 0)", 70, 0, net="OK", layers='(layer "B.Cu")')
    footprint("B1", 75, 0, 0, [], shape("fp", "circle", "(center 0 0) (end 0.5 0)", 0, 0, layers='(layer "B.Cu")', fill="yes"))
    # With a solder mask opening the file lists the layers.
    board("line", "(start -1 0) (end 1 0)", 80, 0, net="A", layers='(layers "F.Cu" "F.Mask")')
    b.track(79.5, 0.3, 80.5, 0.3, 0.2, "F.Cu", "B")
    footprint("M1", 85, 0, 0, [], shape("fp", "rect", box, 0, 0, 0, "yes", layers='(layers "F.Cu" "F.Mask")'))
    b.track(84.5, 0.7, 85.5, 0.7, 0.2, "F.Cu", "B")
    # Two graphics of the board; of two footprints; and of one footprint (never tested).
    board("line", "(start -1 0) (end 1 0)", 60, 6, net="A")
    board("line", "(start -1 0) (end 1 0)", 60, 6.3, net="B")
    footprint("G1", 66, 6, 0, [], shape("fp", "line", "(start -1 0) (end 1 0)", 0, 0), shape("fp", "line", "(start -1 0.3) (end 1 0.3)", 0, 0))
    footprint("G2", 66, 5.7, 0, [], shape("fp", "line", "(start -1 0) (end 1 0)", 0, 0))
    board("line", "(start -1 0) (end 1 0)", 66, 6.6, net="A")
    # Rings (radius 1, stroke 0.2). Straight copper is measured from the ring's centre line, and one
    # that comes near it from inside is a short with the disc; a round pad and an upright rectangle
    # are measured from the stroke, but only by their outline.
    ring_body = "(center 0 0) (end 1 0)"
    def ring(x):
        board("circle", ring_body, x, 20, 0.2, "no", "A")
    for i, y in enumerate((1.25, 1.31)):                    # 0.15 from the centre line: found; 0.21: not
        ring(4 * i)
        b.track(4 * i - 0.5, 20 + y, 4 * i + 0.5, 20 + y, 0.2, "F.Cu", "B")
    for i, end in enumerate((0.6, 0.75)):                   # inside: clear, a short
        ring(8 + 4 * i)
        b.track(8 + 4 * i - 0.6, 20, 8 + 4 * i + end, 20, 0.2, "F.Cu", "B")
    big = '(size 3 3) (layers "F.Cu" "F.Mask")'
    for i, (kind, x, angle, size) in enumerate((
            ("circle", 1.75, 0, smd), ("rect", 1.75, 0, smd),    # 0.15 from the stroke: found
            ("rect", 1.957, 45, smd),                            # turned, 0.25 from the centre line: not found
            ("circle", 0, 0, big), ("rect", 0, 0, big),          # the ring well inside: not found
            ("rect", 0, 45, big))):                              # and inside a turned one: found
        footprint("R%d" % (i + 1), 18 + 5 * i, 20, 0, [("1", "smd", kind, (x, 0), angle, size + ' (net %d "B")' % b.net("B"))],
                  shape("fp", "circle", ring_body, 0, 0, 0.2, "no"))
    # KiCad's check of net-tie footprints: pads that one piece of the footprint's graphics joins must
    # be in one group. It names the graphic, or only the pads inside an arc's curve.
    def small(num, x, net, size=0.6):
        return pad(num, (x, 0), net, '(size %g %g) (layers "F.Cu" "F.Mask")' % (size, size))
    two = [small("1", -1, "A"), small("2", 1, "B")]
    line = ("line", "(start -1 0) (end 1 0)", 0.3, None)
    for i, (groups, pads, items) in enumerate((
            ('"1"', two, [line]),
            ('"1"', two, [("arc", "(start -1 0) (mid 0 1) (end 1 0)", 0.3, None)]),
            ('"1"', [small("1", -1, "A"), small("2", 0, "B", 0.3)], [("circle", ring_body, 0.2, "no")]),   # inside the ring
            ('"1"', two, [("circle", ring_body, 0, "yes")]),
            ('"1"', two, [("line", "(start 0 0) (end 1 0)", 0.3, None), ("line", "(start -1 0) (end 0 0)", 0.3, None)]),
            ('"1"', two, [("line", "(start -1 0) (end -0.3 0)", 0.4, None), ("line", "(start 0.3 0) (end 1 0)", 0.4, None)]),
            ('"1" "2"', two, [line]),
            ('"1, 2"', [small("3", 0, "C")] + two, [line]),
            ('"1, 2"', two, [line]),
            ('"7"', two, [line]))):
        footprint("T%d" % (i + 1), 6 * i, 26, 0, pads, "(net_tie_pad_groups %s)" % groups,
                  *[shape("fp", kind, body, 0, 0, w, fill) for kind, body, w, fill in items])
    # Both forms default to F.Cu. Each track has a gap of 0.1 mm.
    board("line", "(start -1 0) (end 1 0)", 64, 36, net="A", layers="")
    footprint("O1", 70, 36, 0, [], shape("fp", "line", "(start -1 0) (end 1 0)", 0, 0, layers=""))
    for x in (64, 70):
        b.track(x - 0.3, 36.3, x + 0.3, 36.3, 0.2, "F.Cu", "B")
    # The second layer puts O2 on F.Cu. Both wildcard lists select the disabled In30.Cu.
    line_body = "(start -1 0) (end 1 0)"
    footprint("O2", 64, 40, 0, [], shape("fp", "line", line_body, 0, 0, layers='(layer "F.SilkS") ( layer F.Cu)'))
    board("line", line_body, 70, 40, net="A", layers='(layers "*In.Cu")')
    footprint("O3", 76, 40, 0, [], shape("fp", "line", line_body, 0, 0, layers='(layers "*.Cu")'))
    for x, layer in ((64, "F.Cu"), (70, "F.Cu"), (76, "B.Cu")):
        b.track(x - 0.3, 40.3, x + 0.3, 40.3, 0.2, layer, "B")
    # KiCad reads the old name Inner14.Cu as In1.Cu. Only the inner track is too close.
    footprint("O4", 64, 44, 0, [], shape("fp", "line", line_body, 0, 0, layers='(layers "F&B.Cu" "Inner14.Cu")'))
    for layer in ("In1.Cu", "B.Cu"):
        b.track(63.7, 44.3, 64.3, 44.3, 0.2, layer, "B")
    # The rounded ends touch at the midpoint. KiCad names the pads in the short.
    footprint("T11", 70, 44, 0, two, '(net_tie_pad_groups "1")',
              shape("fp", "line", "(start -1 0) (end -0.2 0)", 0, 0, 0.4),
              shape("fp", "line", "(start 0.2 0) (end 1 0)", 0, 0, 0.4))
    # Rotation, a pad offset and overlapping end caps change the nearest boundary point.
    for ref, x, angle, offset, end in (("T12", 76, 30, 0, 0.2), ("T13", 82, 0, 0.02, 0.2), ("T14", 88, 0, 0, 0.15)):
        footprint(ref, x, 44, angle, [small("1", -1, "A"), small("2", 1 + offset, "B")], '(net_tie_pad_groups "1")',
                  shape("fp", "line", "(start -1 0) (end -%g 0)" % end, 0, 0, 0.4),
                  shape("fp", "line", "(start %g 0) (end 1 0)" % end, 0, 0, 0.4))
    # A footprint zone joins pads on the same net but in different groups.
    # KiCad reports the graphic on the other layer that crosses the fill boundary.
    pts = "(pts (xy 63 48.8) (xy 65 48.8) (xy 65 49.2) (xy 63 49.2))"
    def zone_fill(pts):
        return ('(zone (net %d) (net_name "A") (layer "F.Cu") (uuid "%s") (hatch edge 0.5) '
                '(connect_pads yes (clearance 0)) (min_thickness 0.1) (filled_areas_thickness no) '
                '(fill yes) (polygon %s) (filled_polygon (layer "F.Cu") %s))' % (b.net("A"), b.uuid(), pts, pts))
    fill = zone_fill(pts)
    footprint("T15", 64, 49, 0, [small("1", -1, "A"), small("2", 1, "A")], '(net_tie_pad_groups "1")',
              shape("fp", "line", "(start 0 -0.5) (end 0 0.5)", 0, 0, 0.1, layers='(layer "B.Cu")'), fill)
    # The corrected end caps meet in T16. In T17 a further 0.012 mm separates them.
    same_net = [small("1", -1, "A"), small("2", 1, "A")]
    for ref, x, start in (("T16", 70, 0.198), ("T17", 76, 0.210)):
        footprint(ref, x, 49, 0, [small("1", -1, "A"), pad("2", (1, 0.065), "A", '(size 0.6 0.6) (layers "F.Cu" "F.Mask")')],
                  '(net_tie_pad_groups "1")', shape("fp", "line", "(start -1 0) (end -0.2 0)", 0, 0, 0.4),
                  shape("fp", "line", "(start %g 0.065) (end 1 0.065)" % start, 0, 0, 0.4))
    # Two equally close edges. Each has a different graphic on the back.
    def marker(start, end, width):
        return shape("fp", "line", "(start 0 %g) (end 0 %g)" % (start, end), 0, 0, width, layers='(layer "B.Cu")')
    footprint("T18", 82, 49, 0, same_net, '(net_tie_pad_groups "1")',
              shape("fp", "line", "(start -1 0) (end -0.2 0)", 0, 0, 0.4),
              shape("fp", "line", "(start 0.2 0) (end 1 0)", 0, 0, 0.4),
              marker(0.2, 0.025, 0.01), marker(-0.2, -0.025, 0.01))
    other_pts = "(pts (xy 87 48.8) (xy 89 48.8) (xy 89 49.2) (xy 87 49.2))"
    footprint("T19", 88, 49, 0, same_net, '(net_tie_pad_groups "1")',
              marker(-0.5, -0.1, 0.1), marker(0.1, 0.5, 0.1), zone_fill(other_pts))
    # Pad 2 meets the corrected polygon in T20. It is clear in T21.
    def offset_lines():
        return [shape("fp", "line", "(start -1 0) (end -0.2 0)", 0, 0, 0.4),
                shape("fp", "line", "(start 0.198 0.065) (end 1 0.065)", 0, 0, 0.4)]
    for ref, x, end in (("T20", 64, 1.209), ("T21", 70, 1.212)):
        dot = pad("2", (end, 0.102), "A", '(size 0.02 0.02) (layers "F.Cu")', shape="circle")
        footprint(ref, x, 53, 0, [small("1", -1, "A"), dot], '(net_tie_pad_groups "1")', *offset_lines())
    # Vertical end caps select the left marker. An enclosed stroke does
    # not change the boundary, but it remains in the list for HitTest.
    for ref, x, angle in (("T22", 76, 90), ("T23", 82, 0)):
        ends = [shape("fp", "line", "(start -1 0) (end -0.2 0)", 0, 0, 0.4),
                shape("fp", "line", "(start 0.2 0) (end 1 0)", 0, 0, 0.4)]
        if angle:
            ends += [marker(0.2, 0.025, 0.01), marker(-0.2, -0.025, 0.01)]
        else:
            ends.append(shape("fp", "line", "(start -0.8 0) (end -0.6 0)", 0, 0, 0.1))
        footprint(ref, x, 53, angle, same_net, '(net_tie_pad_groups "1")', *ends)
    # The contact position is on the rectangular pad, inside its net-tie exclusion.
    tiny = pad("1", (-1.209, 0.047), "A", '(size 0.02 0.02) (layers "F.Cu")')
    other = pad("2", (1, 0.065), "A", '(size 0.6 0.6) (layers "F.Cu")')
    footprint("T24", 88, 53, 0, [tiny, other], '(net_tie_pad_groups "1")', *offset_lines())
    # T25 and T26 differ by 0.011 mm at the end of a corrected stroke.
    for ref, x, start in (("T25", 4, -0.001), ("T26", 10, 0.010)):
        footprint(ref, x, 49, 0, [small("1", -1, "A"), other], '(net_tie_pad_groups "1")',
                  shape("fp", "line", "(start -1 0) (end -0.2 0)", 0, 0, 0.4),
                  shape("fp", "rect", "(start %g 0.035) (end 1.05 0.095)" % start, 0, 0, 0, "yes"))
    # Neither enclosed drawing changes the boundary of the two lines.
    for ref, x, kind, body in (("T27", 16, "circle", "(center -0.7 0) (end -0.65 0)"),
                               ("T28", 22, "rect", "(start -0.8 -0.05) (end -0.6 0.05)")):
        footprint(ref, x, 49, 0, same_net, '(net_tie_pad_groups "1")',
                  shape("fp", "line", "(start -1 0) (end -0.2 0)", 0, 0, 0.4),
                  shape("fp", "line", "(start 0.2 0) (end 1 0)", 0, 0, 0.4),
                  shape("fp", kind, body, 0, 0, 0.02, "yes"))
    # Later group declarations change membership. A nonempty group
    # string activates the check even if it assigns no pads.
    for ref, x, groups in (("T29", 28, '(net_tie_pad_groups "1,2") (net_tie_pad_groups "2")'),
                           ("T30", 34, '(net_tie_pad_groups "1") (net_tie_pad_groups "1,2")'),
                           ("T31", 40, '(net_tie_pad_groups "   ")'),
                           ("T32", 46, '(net_tie_pad_groups ",")'),
                           ("T33", 52, r'(net_tie_pad_groups "1,2" "\x32")'),
                           ("T34", 58, r'(net_tie_pad_groups "1,2" "\062")')):
        footprint(ref, x, 49, 0, same_net, groups,
                  shape("fp", "line", "(start -1 0) (end -0.2 0)", 0, 0, 0.4),
                  shape("fp", "line", "(start 0.2 0) (end 1 0)", 0, 0, 0.4))
    return b


def copper_graphics_parity():
    """Pins five KiCad 10.0.9 copper-graphics and collision behaviours found by parity tests:
    (1) SHAPE_ARC::Collide(SEG) overwrites actual with the last colliding candidate, so a shallow
        arc-to-segment overlap reports clearance while a crossing reports shorting_items;
    (2) Collide(SHAPE_RECT, SHAPE_CIRCLE) computes edge distance when the circle lies inside an
        upright unrounded rectangle, reporting clearance instead of shorting_items (while a 45 deg
        rectangle reports shorting_items);
    (3) DRC_RTREE::QueryColliding tests rings at m_DRCMaxClearance (>= 1.0 mm), dropping a small
        unfilled circle against a short segment while keeping a filled circle or a long segment;
    (4) A board gr_* without an explicit (net ...) stays on ORPHANED_ITEM, so it conflicts with
        a no-net pad or an explicit (net 0) graphic, but not with another omitted-net graphic or
        a no-net track.
    (5) KiCad checks a segment against the corner arcs of a filled round rectangle. A shift
        along the edge can change the result at an overlap of 1 nm (seed 104063546)."""
    b = Board("copper_graphics_parity", rules={"min_hole_clearance": 0.25})
    b.outline(0, 0, 80, 60)
    # 1) Arc-to-segment last-candidate actual (y = 10):
    #    a) gr_arc + fp_line overlapping by 0.6 um at mid -> clearance (not shorting_items)
    b.footprint("A1", 11.945885, 10, 90, [], extra=(
        '(fp_line (start -0.245074 0) (end 0.245074 0) (stroke (width 0.25) (type solid)) (layer "F.Cu") (uuid "%s"))' % b.uuid()))
    b.raw('\t(gr_arc (start 11.55702 9.208863) (mid 11.746485 10) (end 11.55702 10.791137) (stroke (width 0.15) (type solid)) (layer "F.Cu") (net %d) (uuid "%s"))' % (b.net("N1"), b.uuid()))
    #    b) fp_arc + oval pad overlapping by 0.5 um at mid -> clearance (not shorting_items)
    b.footprint("A2", 25, 10, 90, [
        ("1", "smd", "oval", (0, 2.075594), 0, '(size 0.650554 0.25) (layers "F.Cu" "F.Mask") (net %d "N2")' % b.net("N2")),
    ], extra='(fp_arc (start 1.816925 0.182762) (mid 0 1.826094) (end -1.816925 0.182762) (stroke (width 0.25) (type solid)) (layer "F.Cu") (uuid "%s"))' % b.uuid())
    #    c) gr_arc crossed by a segment (pads keep nets N1 and N2 distinct) -> shorting_items
    b.footprint("A3", 41.55702, 9.208863, 0, [("1", "smd", "circle", (0, 0), 0, '(size 0.15 0.15) (layers "F.Cu" "F.Mask") (net %d "N1")' % b.net("N1"))])
    b.footprint("A4", 42.5, 10, 0, [("1", "smd", "circle", (0, 0), 0, '(size 0.25 0.25) (layers "F.Cu" "F.Mask") (net %d "N2")' % b.net("N2"))])
    b.raw('\t(gr_arc (start 41.55702 9.208863) (mid 41.746485 10) (end 41.55702 10.791137) (stroke (width 0.15) (type solid)) (layer "F.Cu") (net %d) (uuid "%s"))' % (b.net("N1"), b.uuid()))
    b.track(41.6, 10, 42.5, 10, 0.25, "F.Cu", "N2")

    # 2) Circle inside upright rect vs 45 deg rect (y = 25):
    #    a) via centered inside upright rect pad -> clearance + hole_clearance (no shorting_items)
    b.footprint("B1", 10, 25, 0, [("1", "smd", "rect", (0, 0), 0, '(size 0.6 0.6) (layers "F.Cu" "F.Mask")')])
    b.via(10, 25, 0.45, 0.3, "N1")
    #    b) via centered inside 45 deg rect pad -> shorting_items + hole_clearance
    b.footprint("B2", 20, 25, 45, [("1", "smd", "rect", (0, 0), 0, '(size 0.6 0.6) (layers "F.Cu" "F.Mask")')])
    b.via(20, 25, 0.45, 0.3, "N1")
    #    c) round pad centered inside upright rect pad -> clearance (no shorting_items)
    b.footprint("B3", 30, 25, 0, [("1", "smd", "rect", (0, 0), 0, '(size 0.6 0.6) (layers "F.Cu" "F.Mask") (net %d "N2")' % b.net("N2"))])
    b.footprint("B4", 30, 25, 0, [("1", "smd", "circle", (0, 0), 0, '(size 0.45 0.45) (layers "F.Cu" "F.Mask") (net %d "N1")' % b.net("N1"))])

    # 3) Small unfilled circle R-tree rejection at m_DRCMaxClearance >= 1.0 mm (y = 40):
    #    a) unfilled r=0.35 mm + short segment inside in=0.80 mm -> 0 findings
    b.raw('\t(gr_circle (center 10 40) (end 10.35 40) (stroke (width 0.12) (type solid)) (fill no) (layer "F.Cu") (net %d) (uuid "%s"))' % (b.net("N1"), b.uuid()))
    b.track(9.7, 39.45, 10.3, 39.45, 0.3, "F.Cu", "N2")
    #    b) filled r=0.35 mm + same short segment -> clearance
    b.raw('\t(gr_circle (center 20 40) (end 20.35 40) (stroke (width 0.12) (type solid)) (fill yes) (layer "F.Cu") (net %d) (uuid "%s"))' % (b.net("N1"), b.uuid()))
    b.track(19.7, 39.45, 20.3, 39.45, 0.3, "F.Cu", "N2")
    #    c) unfilled r=0.35 mm + long segment reaching outside in=0.80 mm -> clearance
    b.raw('\t(gr_circle (center 30 40) (end 30.35 40) (stroke (width 0.12) (type solid)) (fill no) (layer "F.Cu") (net %d) (uuid "%s"))' % (b.net("N1"), b.uuid()))
    b.track(29.0, 39.45, 31.0, 39.45, 0.3, "F.Cu", "N2")

    # 4) Board gr_* without explicit (net ...) vs no-net pad and explicit (net 0) (y = 50):
    #    a) omitted net gr_line near no-net pad -> clearance
    b.raw('\t(gr_line (start 9 50) (end 11 50) (stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid "%s"))' % b.uuid())
    b.footprint("D1", 10, 50.25, 0, [("1", "smd", "circle", (0, 0), 0, '(size 0.2 0.2) (layers "F.Cu" "F.Mask")')])
    #    b) omitted net gr_circle overlapping no-net pad -> shorting_items
    b.raw('\t(gr_circle (center 20 50) (end 20.2 50) (stroke (width 0.1) (type solid)) (fill yes) (layer "F.Cu") (uuid "%s"))' % b.uuid())
    b.footprint("D2", 20, 50.1, 0, [("1", "smd", "circle", (0, 0), 0, '(size 0.2 0.2) (layers "F.Cu" "F.Mask")')])
    #    c) explicit (net 0) gr_line near no-net pad -> 0 findings
    b.raw('\t(gr_line (start 29 50) (end 31 50) (stroke (width 0.2) (type solid)) (layer "F.Cu") (net 0) (uuid "%s"))' % b.uuid())
    b.footprint("D3", 30, 50.25, 0, [("1", "smd", "circle", (0, 0), 0, '(size 0.2 0.2) (layers "F.Cu" "F.Mask")')])
    #    d) two omitted-net gr_lines -> 0 findings
    b.raw('\t(gr_line (start 39 50) (end 41 50) (stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid "%s"))' % b.uuid())
    b.raw('\t(gr_line (start 39 50.25) (end 41 50.25) (stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid "%s"))' % b.uuid())
    #    e) omitted-net gr_line near explicit (net 0) gr_line -> clearance
    b.raw('\t(gr_line (start 49 50) (end 51 50) (stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid "%s"))' % b.uuid())
    b.raw('\t(gr_line (start 49 50.25) (end 51 50.25) (stroke (width 0.2) (type solid)) (layer "F.Cu") (net 0) (uuid "%s"))' % b.uuid())
    #    f) omitted-net gr_line near no-net track -> 0 findings
    b.raw('\t(gr_line (start 59 50) (end 61 50) (stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid "%s"))' % b.uuid())
    b.track(59, 50.25, 61, 50.25, 0.2, "F.Cu", "")
    # 5) The first rectangle clears the edge. The second gives one finding.
    for left, right in (("20.670648", "22.067382"), ("11", "12.396734")):
        b.raw('\t(gr_rect (start %s -0.000001) (end %s 1.947259) (radius 0.349183)'
              ' (stroke (width 0) (type solid)) (fill hatch) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (left, right, b.net("N1"), b.uuid()))
    return b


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


def box(x0, y0, x1, y1):
    return [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]


def poured(b, net, layer, outline, fill, priority=0):
    """A copper pour with the fill given, which need not follow its outline: the rule functions
    ask about the outline, the clearance test measures from the fill."""
    pts = lambda ring: " ".join("(xy %g %g)" % p for p in ring)
    return b.raw('\t(zone (net %d) (net_name "%s") (layer "%s") (uuid "%s") (hatch edge 0.5) (priority %d)'
                 ' (connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no) (fill yes)'
                 ' (polygon (pts %s)) (filled_polygon (layer "%s") (pts %s)))' % (
                     b.net(net), net, layer, b.uuid(), priority, pts(outline), layer, pts(fill)))


def last_uuid(b):
    """The uuid of the item added last (a footprint's own)."""
    return b.items[-1].split('(uuid "')[1].split('"')[0]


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
    # Keepout flags do not bar drawings. The custom rule tests the named area.
    rule_area(b, "legend", ["F.SilkS"], [(60, 30), (75, 30), (75, 45), (60, 45)], keepout=False)
    extra.append(b.items[-1])
    for x in (65, 80):
        extra.append(f'\t(gr_text "ABC" (at {x} 34) (layer "F.SilkS") (uuid "{b.uuid()}") '
                     '(effects (font (size 1 1) (thickness 0.15))))')
        extra.append(f'\t(gr_line (start {x} 37) (end {x + 3} 40) (stroke (width 0.2) (type default)) '
                     f'(layer "F.SilkS") (uuid "{b.uuid()}"))')
    # Both anchors are outside. Only the stroke of A enters the area.
    for char, y in (("A", 39), ("I", 42)):
        extra.append(f'\t(gr_text "{char}" (at 59.64 {y}) (layer "F.SilkS") (uuid "{b.uuid()}") '
                     '(effects (font (size 1 1) (thickness 0.1))))')
    with open(os.path.join(HERE, "keepouts.kicad_dru"), "w", encoding="utf-8", newline="\n") as f:
        f.write("""(version 1)
(rule legend (layer "F.SilkS") (condition "A.intersectsArea('legend')") (severity warning) (constraint disallow text graphic))
""")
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
    (disallow rules); a via's hole in 'nohole'.

    Item 68: 'A' and 'B' as the argument, for the item of the pair itself. Tracks 0.4 mm from a
    pour's fill, inside its outline (0.5 mm there) or not; a track enclosed by the outline or
    crossing it; two pours with their outlines overlapping or apart; a via beside pours on two
    layers, inside the outline on one of them; footprints in their own courtyard, on the front
    and on the back, where KiCad's front courtyard is the footprint's own front. And the old
    names insideCourtyard, insideFrontCourtyard, insideBackCourtyard, insideArea and memberOf:
    a track in a group, one in a group inside it, one in another group, a tuning pattern's
    track, and a footprint in the group with its pad."""
    dru = """(version 1)
(rule fast (condition "A.intersectsArea('fast') && B.intersectsArea('fast')") (constraint clearance (min 0.1mm)))
(rule thick (condition "A.enclosedByArea('fast')") (constraint track_width (min 0.3mm)))
(rule under_u1 (condition "A.intersectsCourtyard('U1')") (constraint clearance (min 0.5mm)))
(rule no_via (condition "A.intersectsArea('novia')") (constraint disallow via))
(rule no_fp (condition "A.intersectsArea('nofp')") (constraint disallow footprint))
(rule no_hole (condition "A.intersectsArea('nohole')") (constraint disallow hole))
(rule over_pour (condition "A.intersectsArea('B') && A.NetName == 'D*'") (constraint clearance (min 0.5mm)))
(rule in_pour (condition "B.enclosedByArea('A') && B.NetName == 'E*'") (constraint clearance (min 0.5mm)))
(rule pours (condition "A.intersectsKeepout('B') && A.NetName == 'F*'") (constraint clearance (min 0.5mm)))
(rule itself (condition "A.intersectsArea('A') && A.NetName == 'G*'") (constraint clearance (min 0.5mm)))
(rule own (condition "A.intersectsCourtyard('A') && A.Reference == 'V1'") (constraint disallow footprint))
(rule own_front (condition "A.intersectsFrontCourtyard('A') && A.Reference == 'V2*'") (constraint disallow footprint))
(rule own_back (condition "A.intersectsBackCourtyard('A') && A.Reference == 'V3*'") (constraint disallow footprint))
(rule no_other (condition "A.intersectsCourtyard('B') && A.Reference == 'V4'") (constraint disallow footprint))
(rule old_any (condition "A.insideCourtyard('W*') && A.NetName == 'H*'") (constraint track_width (min 0.3mm)))
(rule old_front (condition "A.insideFrontCourtyard('W*') && A.NetName == 'J*'") (constraint track_width (min 0.4mm)))
(rule old_back (condition "A.insideBackCourtyard('W*') && A.NetName == 'K*'") (constraint track_width (min 0.5mm)))
(rule old_area (condition "A.insideArea('old')") (constraint track_width (min 0.6mm)))
(rule old_group (condition "A.memberOf('pw?')") (constraint track_width (min 0.7mm)) (constraint hole_size (min 0.7mm)) (constraint disallow footprint))
(rule old_tuned (condition "A.memberOf('Tuning Pattern')") (constraint track_width (min 0.8mm)))
"""
    b = Board("area_rules", inner=2, dru=dru)
    b.outline(0, 0, 100, 100)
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
    # A pour, and a track 0.4 mm left of its fill: in the outline, crossing it, and outside it.
    for x, net, left in ((2, "D1", 0), (12, "D2", 2), (22, "E1", 0), (32, "E2", 1.5)):
        poured(b, "P", "F.Cu", box(x + left, 55, x + 8, 65), box(x + 2, 57, x + 6, 63))
        b.track(x + 1.5, 58, x + 1.5, 62, 0.2, "F.Cu", net)
    b.track(43.5, 58, 43.5, 62, 0.2, "F.Cu", "G1")                 # its rule asks about the track itself
    poured(b, "P", "F.Cu", box(42, 55, 50, 65), box(44, 57, 48, 63))
    # Two pours, 0.3 mm between the fills (one in the corner of the other's L).
    for x, net, inner in ((55, "F1", box(57, 57, 63, 63)), (70, "F2", box(74, 59, 79, 63))):
        poured(b, "P", "In1.Cu", box(x, 55, x + 10, 65) if net == "F1" else [(70, 55), (80, 55), (80, 56), (71, 56), (71, 65), (70, 65)],
               [(x, 55), (x + 10, 55), (x + 10, 56), (x + 1, 56), (x + 1, 65), (x, 65)])
        poured(b, net, "In1.Cu", inner, box(x + 1.3, 56.3, x + 8, 62), priority=1)
    # A via 0.4 mm from the fills of a pour on In1.Cu (in its outline) and one on In2.Cu (not).
    b.via(85, 60, 0.6, 0.3, "D3")
    poured(b, "P", "In1.Cu", box(84, 55, 95, 65), box(85.7, 57, 92, 63))
    poured(b, "P", "In2.Cu", box(85.7, 57, 92, 63), box(85.7, 57, 92, 63))
    pad = [("1", "smd", "rect", (0, 0), 0, SMD)]
    for i, (ref, back, side) in enumerate((("V1", False, "F"), ("V2f", False, "F"), ("V2b", True, "B"), ("V2x", False, "B"),
                                           ("V3f", False, "F"), ("V3b", True, "B"), ("V3x", False, "B"), ("V4", False, "F"))):
        # V1 has no pads: its courtyard's own lines are in the courtyard.
        b.footprint(ref, 5 + 6 * i, 72, 0, [] if ref == "V1" else pad, back=back, extra=courtyard(b, -2, -2, 2, 2, side))
    # Tracks across the courtyard of a footprint on the front, one on the back, one on the front
    # with a back courtyard: insideCourtyard finds all three, the front the first two, the back the last.
    for i, (ref, back, side) in enumerate((("W1", False, "F"), ("W2", True, "B"), ("W3", False, "B"))):
        b.footprint(ref, 8 + 10 * i, 82, 0, [], back=back, extra=courtyard(b, -4, -3, 4, 3, side))
        for j, net in enumerate("HJK"):
            b.track(5 + 10 * i, 80 + 2 * j, 11 + 10 * i, 80 + 2 * j, 0.25, "F.Cu", net + ref[1])
    rule_area(b, "old", ["F.Cu"], box(40, 79, 50, 85), keepout=False)
    b.track(42, 82, 48, 82, 0.25, "F.Cu", "L1").track(42, 88, 48, 88, 0.25, "F.Cu", "L2")
    members = {}
    for i, name in enumerate(("in", "deep", "other", "tuned", "none")):
        b.track(5, 90 + 1.5 * i, 15, 90 + 1.5 * i, 0.25, "F.Cu", "M%d" % (i + 1))
        members[name] = last_uuid(b)
    for ref, x in (("X1", 25), ("X2", 35)):
        b.footprint(ref, x, 92, 0, [("1", "thru_hole", "circle", (0, 0), 0, '(size 1.2 1.2) (drill 0.5) (layers "*.Cu" "*.Mask")')])
        members[ref] = last_uuid(b)
    group(b, "inner", [members["deep"], members["X1"]])
    group(b, "pwr", [members["in"], last_uuid(b)])
    group(b, "PWR", [members["other"], members["X2"]])
    b.raw('\t(generated (uuid "%s") (type tuning_pattern) (name "mine") (layer "F.Cu") (members "%s"))' % (b.uuid(), members["tuned"]))
    return b


def rule_fields(name="rule_fields"):
    """Item 66: getField(). One footprint for each case, with a rule for it that disallows it if
    KiCad gives the field that text. Only a footprint has fields: a pad, a track and an absent B
    give an empty text, which is a value ('!=' is true for it)."""
    prop = lambda n, v: '(property "%s" "%s" (at 0 2 0) (layer "F.Fab") (hide yes) (uuid "%s") (effects (font (size 1 1))))' % (n, v, b.uuid())
    bare = lambda n, v: '(property "%s" "%s")' % (n, v)
    text = lambda kind, v, end="": '(fp_text %s "%s" (at 0 3 0) (layer "F.Fab")%s (uuid "%s") (effects (font (size 1 1))))' % (kind, v, end, b.uuid())
    b = Board(name)
    # The content of the footprint, and the condition on it. X: KiCad finds the condition true.
    volt = lambda: prop("Voltage", "230V")
    cases = [
        (volt, "A.getField('Voltage') == '230V'"),                                      # X
        (volt, "A.getField('Voltage') != '230V'"),
        (volt, "A.getField('Voltage') == '230v'"),                                      # X: the text in any case
        (volt, "A.getField('voltage') == '230V'"),                                      # the name exactly
        (volt, "A.getField('Volt*') == '230V'"),                                        # the name is no pattern
        (volt, "A.getField('Voltage') == '2?0*'"),                                      # X: the text of the rule is
        (volt, "A.getField('None') == ''"),                                             # X: no such field
        (volt, "A.getField('None') != 'x'"),                                            # X
        (volt, "A.getField('Voltage')"),                                                # text is not true
        (volt, "A.getField('Voltage') > 1mm"),                                          # nor a number
        (volt, "AB.getField('Voltage') == '230V'"),                                     # X: AB is A
        (volt, "B.getField('Voltage') == ''"),                                          # X: there is no B
        (lambda: prop("Empty", ""), "A.getField('Empty') == ''"),                       # X
        (lambda: prop("Empty", ""), "A.getField('Empty') == '?*'"),
        (lambda: prop("Star", "a*c"), "'abc' == A.getField('Star')"),                   # the text of a field is no pattern
        (lambda: prop("Star", "a*c"), "A.getField('Star') == 'a*c'"),                   # X
        (lambda: prop("Value", "10\u00b5F"), "A.getField('Value') == '10?F'"),          # X: '?' is a character, not a byte
        (lambda: prop("Value", "10\u00b5F"), "A.getField('Value') == '10??F'"),
        (lambda: prop("Value", "10\u00b5F"), "A.getField('Value') == '10\u00b5f'"),     # X
        (lambda: prop("Note", '5 \\"in\\" (x)'), "A.getField('Note') == '5 ?in? (x)'"),  # X
        (lambda: "", "A.getField('Reference') == 'F*' && A.getField('Datasheet') == ''"),  # X: always there
        (lambda: prop("Datasheet", "~"), "A.getField('Datasheet') == '~'"),             # X
        (lambda: prop("Value", "${REFERENCE}"), "A.getField('Value') == 'F*'"),         # not expanded
        (lambda: prop("Value", "${REFERENCE}"), "A.getField('Value') == '?{*}'"),       # X
        (lambda: volt() + prop("Voltage", "12V"), "A.getField('Voltage') == '12V'"),    # X: the last one
        (lambda: prop("Footprint", "a:b"), "A.getField('Footprint') == 'a:b'"),         # never a field
        (lambda: prop("ki_fp_filters", "R_*"), "A.getField('ki_fp_filters') != ''"),    # nor this
        # Before file version 20230620 these are not fields, or are the description:
        (lambda: bare("Sheetname", "top"), "A.getField('Sheetname') == 'top'"),
        (lambda: bare("Sheet file", "top"), "A.getField('Sheet file') == 'top'"),
        (lambda: bare("ki_keywords", "k"), "A.getField('ki_keywords') == 'k'"),
        (lambda: bare("ki_description", "d"), "A.getField('Description') == 'd'"),
        (lambda: prop("", "a") + prop("", "b"), "A.getField('Field43') == 'b'"),        # X: numbered from 42
        (lambda: text("user", "h", " (hide yes)"), "A.getField('Field4') == 'h'"),      # X: hidden text is a field
        (lambda: volt() + text("user", "h", " hide"), "A.getField('Field5') == 'h'"),   # X
        (lambda: text("user", "h"), "A.getField('Field4') == 'h'"),                     # text that shows is not
        (lambda: text("value", "4k7 %R"), "A.getField('Value') == '4k7 ?{REF*}'"),  # X
        (lambda: text("value locked", "4k7"), "A.getField('Value') == '4k7'"),          # X
    ]
    smd = '(size 1 1) (layers "F.Cu" "F.Mask")'
    dru = ["(version 1)"]
    for i, (content, cond) in enumerate(cases):
        ref = "F%d" % (i + 1)
        b.footprint(ref, 5 * (i % 10), 10 * (i // 10), 0, [("1", "smd", "rect", (0, 0), 0, smd)], extra=content())
        dru.append("(rule %s (condition \"A.Reference == '%s' && %s\") (constraint disallow footprint))" % (ref, ref, cond.replace('"', '\\"')))
    # Items that are not footprints: X for the pad of F1, the track W and the pair C, D.
    b.track(0, 40, 5, 40, 0.2, "F.Cu", "W").track(10, 40, 15, 40, 0.2, "F.Cu", "V")
    b.track(20, 40, 25, 40, 0.2, "F.Cu", "C").track(20, 40.5, 25, 40.5, 0.2, "F.Cu", "D")
    b.track(30, 40, 35, 40, 0.2, "F.Cu", "E").track(30, 40.5, 35, 40.5, 0.2, "F.Cu", "G")
    dru += [
        "(rule pad_none (condition \"A.memberOfFootprint('F1') && A.getField('Voltage') == ''\") (constraint disallow pad))",
        "(rule pad_volt (condition \"A.memberOfFootprint('F2') && A.getField('Voltage') == '230V'\") (constraint disallow pad))",
        "(rule w (condition \"A.NetName == 'W' && A.getField('Voltage') != 'x' && B.getField('Voltage') == ''\") (constraint track_width (min 0.3mm)))",
        "(rule v (condition \"A.NetName == 'V' && A.getField('Voltage') == 'x'\") (constraint track_width (min 0.3mm)))",
        "(rule c (condition \"A.NetName == 'C' && B.getField('Voltage') == ''\") (constraint clearance (min 0.4mm)))",
        "(rule e (condition \"A.NetName == 'E' && B.getField('Voltage') == 'G'\") (constraint clearance (min 0.4mm)))"]
    b.dru = "\n".join(dru) + "\n"
    b.outline(-5, -5, 55, 45)
    return b


def rule_fields_old():
    """The same board as a file of KiCad 7, where some properties are not fields."""
    b = rule_fields("rule_fields_old")
    b.version = 20221018
    return b


def assign(name, conditions, op="ALL"):
    """A component class assignment of the project: conditions are {type: primary value}."""
    return {"component_class": name, "conditions_operator": op,
            "conditions": {k: {"primary": v} for k, v in conditions.items()} or None}


def class_exclusions():
    """A component class set by a field, a graphic on copper, and disallowed items
    with saved markers. A via at the edge of a keepout and one wholly inside it."""
    b = Board("class_exclusions", dru="""(version 1)
(rule block (condition "A.hasComponentClass('blocked')") (constraint disallow footprint pad))
(rule copper (layer "F.Cu") (constraint disallow graphic track))
(rule holes (condition "A.NetName == 'DRILL'") (constraint disallow via))
""")
    b.class_assignments = [{"component_class": "blocked", "conditions_operator": "ALL",
                            "conditions": {"FOOTPRINT_FIELD": {"primary": "State", "secondary": "omit"}}}]
    b.outline(0, 0, 65, 30)

    def exclude(uid, x, y):
        b.exclusions.append(["items_not_allowed|%d|%d|%s|00000000-0000-0000-0000-000000000000" %
                             (round(x * 1e6), round(y * 1e6), uid), "allowed here"])

    for ref, x, state in (("R1", 10, "omit"), ("R2", 20, "keep")):
        uid = b.uuid()
        b.footprint(ref, x, 8, 0, [("1", "smd", "rect", (1, 0), 0, SMD)], uid=uid,
                    extra='(property "State" "%s" (at 0 3 0) (layer "F.Fab") (hide yes) (uuid "%s") '
                          '(effects (font (size 1 1))))' % (state, b.uuid()))
        exclude(uid, x, 8)
        exclude(b.items[-1].rsplit('(uuid "', 1)[1][:36], x + 1, 8)
    graphic = b.uuid()
    b.raw('\t(gr_line (start 30 8) (end 35 8) (stroke (width 0.25) (type default)) (layer "F.Cu") (uuid "%s"))' % graphic)
    exclude(graphic, 30, 8)
    track = b.uuid()
    b.track(40, 8, 45, 8, 0.25, "F.Cu", "A", uid=track)
    exclude(track, 40, 8)
    rule_area(b, "no_vias", ["F.Cu", "B.Cu"], box(10, 15, 30, 25),
              tracks=False, pads=False, pours=False, footprints=False)
    for x, net in ((20, "A"), (30, "B"), (40, "DRILL")):
        via = b.uuid()
        b.via(x, 20, 0.6, 0.3, net, uid=via)
        exclude(via, x, 20)
    text = b.uuid()
    b.raw('\t(gr_text "tie" (at 50 8) (layer "F.SilkS") (uuid "%s") '
          '(effects (font (size 1 1) (thickness 0.15)) (justify mirror)))' % text)
    b.exclusions.append(["mirrored_text_on_front_layer|50000000|8000000|%s|00000000-0000-0000-0000-000000000000" % text,
                         "read from the back"])
    return b


def component_classes():
    """Item 67: component classes, from the board file and from the project's assignments. Row 1:
    each footprint has the same row of pads, and pad n is not allowed when condition n is true, so
    the findings are a table of KiCad's answers (footprint by condition). N1 has no class, C1 has
    one, C2 has two (not in name order in the file), C3 has one from the file and more from the
    project; R1 to R5 only have classes from the project (by sheet and by group too). Row 2: classes of A and B compared (two
    pairs of pads 0.3 mm apart, 0.5 mm when the classes are equal), a class as the selector of a
    courtyard (a via in it is not allowed), and the footprint as the item itself. Row 3: the
    outline graphic and the milled slot of a footprint with a class, 0.6 mm from a track (1 mm for
    that class), and those of a footprint without a class (allowed)."""
    conditions = [
        "A.hasComponentClass('one')",
        "A.hasComponentClass('ONE')",                # never: the name is case-sensitive
        "A.hasComponentClass('o*')",                 # never: no wildcards
        "A.ComponentClass == 'analog'",              # one of its classes
        "A.ComponentClass == 'analog,power'",        # all of them, in name order
        "A.ComponentClass == 'power,analog'",        # never
        "A.componentclass == 'ANALOG'",              # not case-sensitive here
        "A.ComponentClass == 'pow*'",
        "A.ComponentClass == 'analog,p*'",
        "A.ComponentClass != 'power'",
        "A.ComponentClass == ''",                    # no class
        "A.hasComponentClass('byref')",
        "A.hasComponentClass('byfp')",
        "A.hasComponentClass('back')",
        "A.hasComponentClass('turned')",
        "A.hasComponentClass('rot270')",             # never: KiCad's angles end at 180
        "A.hasComponentClass('rotm90')",
        "A.hasComponentClass('custom')",
        "A.hasComponentClass('either')",
        "A.memberOfFootprint('${class:one}')",
        "A.memberOfFootprint('${Class:ONE}')",       # never
        "A.hasComponentClass('sheet')",
        "A.hasComponentClass('group')",
    ]
    rules = "".join('(rule c%d (condition "A.Pad_Number == \'%d\' && %s") (constraint disallow pad))\n' % (i, i, c)
                    for i, c in enumerate(conditions, 1))
    dru = "(version 1)\n" + rules + """(rule same (condition "A.NetName == 'M*' && B.NetName == 'M*' && A.ComponentClass == B.ComponentClass") (constraint clearance (min 0.5mm)))
(rule yard (condition "A.intersectsCourtyard('${Class:yard}')") (constraint disallow via))
(rule itself (condition "A.hasComponentClass('yard')") (constraint disallow footprint))
(rule not_in_itself (condition "A.memberOfFootprint('N1')") (constraint disallow footprint))
(rule cutout (condition "A.hasComponentClass('cutout')") (constraint edge_clearance (min 1mm)))
"""
    b = Board("component_classes", dru=dru)
    b.class_assignments = [
        assign("byref", {"REFERENCE": " R1, R2,R3 "}),       # not R2: the name is ' R2'
        assign("byfp", {"FOOTPRINT": "hyperdrc:R2"}),
        assign("back", {"SIDE": "Back"}),
        assign("turned", {"SIDE": "Front", "ROTATION": "90"}),
        assign("rot270", {"ROTATION": "270"}),
        assign("rotm90", {"ROTATION": "-90"}),
        assign("custom", {"CUSTOM": "A.Reference == '*4' && A.Type == 'Footprint'"}),
        assign("either", {"REFERENCE": "R1", "ROTATION": "Any", "SIDE": "Back"}, "ANY"),
        assign("one", {"REFERENCE": "C3,R3"}),
        assign("sheet", {"SHEET_NAME": "/power/"}),         # not the sheet /power/buck/
        assign("group", {"CUSTOM": "A.memberOfGroup('G*')"}),
    ]
    b.outline(-5, -5, 115, 65)
    grouped = "67676767-0000-4000-8000-000000000001"
    classes = lambda *names: "(component_classes %s)" % " ".join('(class "%s")' % n for n in names)
    pads = [(str(i), "smd", "rect", (0, 1.0 * i), 0, '(size 0.5 0.5) (layers "$S.Cu" "$S.Mask")') for i in range(1, len(conditions) + 1)]
    for i, (ref, angle, back, extra) in enumerate((
            ("N1", 0, False, ""), ("C1", 0, False, classes("one")), ("C2", 0, False, classes("power", "analog")),
            ("C3", 0, False, '(sheetname "/power/") ' + classes("power")), ("R1", 0, False, '(sheetname "/power/buck/")'),
            ("R2", 0, True, '(sheetname "/power/")'))):
        b.footprint(ref, 10 * i, 0, angle, pads, back=back, extra=extra, uid=grouped if ref == "R2" else None)
    group(b, "G1", [grouped])
    b.footprint("R3", 60, 0, 90, pads)
    b.footprint("R4", 85, 10, 270, pads)
    b.footprint("R5", 85, 20, 90, pads, back=True)
    # Row 2.
    def one_pad(net):
        return [("1", "smd", "rect", (0, 0), 0, SMD + ' (net %d "%s")' % (b.net(net), net))]
    for i, (ca, cb) in enumerate(((classes("x", "y"), classes("y", "x")), (classes("x"), classes("x", "y")), ("", ""))):
        b.footprint("M%da" % i, 10 * i, 35, 0, one_pad("M%dA" % i), extra=ca)
        b.footprint("M%db" % i, 10 * i + 1.3, 35, 0, one_pad("M%dB" % i), extra=cb)
    b.footprint("Y1", 40, 35, 0, one_pad("Y"), extra=courtyard(b, -1, -1, 4, 1) + " " + classes("yard"))
    b.footprint("Y2", 50, 35, 0, one_pad("Y"), extra=courtyard(b, -1, -1, 4, 1))
    b.via(42.5, 35, 0.6, 0.3, "V").via(52.5, 35, 0.6, 0.3, "V")
    # Row 3.
    slot = [("", "np_thru_hole", "oval", (5, 0), 0, '(size 1 2) (drill oval 1 2) (layers "*.Cu" "*.Mask")')]
    for ref, x, extra in (("E1", 5, classes("cutout")), ("E2", 25, "")):
        hole = ('(fp_circle (center 0 0) (end 1 0) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))'
                % b.uuid())
        b.footprint(ref, x, 50, 0, slot, extra=(hole + " " + extra).strip())
        b.track(x - 1.5, 51.7, x + 1.5, 51.7, 0.2, "F.Cu", "T")          # 0.6 from the circle
        b.track(x + 4.5, 51.7, x + 6.5, 51.7, 0.2, "F.Cu", "T")          # 0.6 from the slot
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
    # Assertions see the whole rectangle and its stroke. The edge clearance
    # checker uses a separate zero-width segment for each side.
    ("edge_original", EDGE + " && A.Shape == 'Rectangle' && A.Line_Width == 0.05mm", "A.Width == 0mm", ""),
    ("edge_segment", EDGE + " && A.Shape == 'Segment'", "1 == 2", ""),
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


def class_assertions():
    """Item 125. Only the assertion expressions read the classes of the footprint."""
    b = Board("class_assertions", dru="""(version 1)
(rule member (condition "A.Type == 'Footprint' && A.Reference == 'R1'") (constraint assertion "A.hasComponentClass('red')"))
(rule missing (condition "A.Type == 'Footprint' && A.Reference == 'R1'") (constraint assertion "A.hasComponentClass('green')"))
(rule full (condition "A.Type == 'Pad'") (constraint assertion "A.Component_Class == 'blue,red'"))
(rule single (condition "A.Type == 'Footprint' && A.Reference == 'R1'") (constraint assertion "A.Component_Class == 'red'"))
(rule numeric (condition "A.Type == 'Footprint' && A.Reference == 'R2'") (constraint assertion "A.Component_Class == 2mm"))
""")
    b.outline(0, 0, 20, 10)
    b.footprint("R1", 5, 5, 0, [("1", "smd", "rect", (0, 0), 0, SMD)],
                extra='(component_classes (class "red") (class "blue"))')
    b.footprint("R2", 15, 5, 0, [], extra='(component_classes (class "2mm"))')
    return b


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
    dimension = ('(dimension (type %s) (layer "%s") (uuid "%s") (pts (xy %g 52) (xy %g 52)) (height 2)%s'
                 ' (format (prefix "") (suffix "") (units 3) (units_format 1) (precision 4))'
                 ' (style (thickness 0.1) (arrow_length 1.27) (text_position_mode 0) (extension_height 0.58)'
                 ' (extension_offset 0.5) keep_text_aligned))')
    # The text's layer decides. Check the label on both kinds of dimension.
    for kind, x, own, text in (("orthogonal", 20, off, off), ("aligned", 30, "F.Fab", off), ("aligned", 40, off, "F.Fab")):
        uid = b.uuid()
        b.raw("\t" + dimension % (kind, own, uid, x, x + 5, ' (gr_text "5" (at %g 53 0) (layer "%s") (uuid "%s") %s)' % (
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
    parts.append(dimension % ("aligned", off, u(), 80, 85, ""))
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


def disabled_drawings():
    """Both the board line and the footprint line fail the assertion. The latter
    reaches the plated annuli without reaching the holes on a two-layer board."""
    b = Board("disabled_drawings", severities={"item_on_disabled_layer": "ignore", "assertion_failure": "ignore"},
              dru="""(version 1)
(rule inner (condition "A.Type == 'Graphic' && A.existsOnLayer('In1.Cu')") (constraint assertion "1 == 2"))
""")
    b.outline(0, 0, 40, 30)
    b.raw('\t(gr_line (start 5 5) (end 10 5) (stroke (width 0.2) (type default)) (layer "In1.Cu") (uuid "%s"))' % b.uuid())
    pads = [(str(i), "thru_hole", "circle", (5 * (i - 1), 0), 0,
             '(size 2 2) (drill 0.8) (layers "*.Cu" "*.Mask") (net %d "%s")' % (b.net(net), net))
            for i, net in enumerate(("A", "B"), 1)]
    return b.footprint("NT1", 10, 15, 0, pads, extra='(net_tie_pad_groups "1" "2")\n'
                       '\t\t(fp_line (start 0 0.75) (end 5 0.75) (stroke (width 0.2) (type default)) '
                       '(layer "In1.Cu") (uuid "%s"))' % b.uuid())


def arc_markers():
    b = Board("arc_markers", dru="""(version 1)
(rule arc (condition "A.Type == 'Track'") (constraint assertion "1 == 2"))
(rule also (severity exclusion) (condition "A.Type == 'Track'") (constraint assertion "1 == 2"))
""")
    uid = b.uuid()
    b.exclusions = [["item_on_disabled_layer|35000000|20000000|%s|%s" % (uid, str(uuid.UUID(int=0))), "arc centre"]]
    return b.outline(0, 0, 50, 40).arc((30, 20), (35, 15), (40, 20), 0.2, "In1.Cu", "C", uid=uid)


def pad_overrides():
    b = Board("pad_overrides", severities={"padstack_invalid": "ignore", "via_diameter": "ignore"},
              rules={"min_via_diameter": 0.8})
    b.outline(0, 0, 50, 40)
    for x in (10, 20):
        pad = b.uuid()
        b.raw('\t(footprint "hyperdrc:P" (layer "F.Cu") (uuid "%s") (at %d 10)\n'
              '\t\t(pad "1" thru_hole circle (at 0 0) (size 1 1) (drill 0.000004) '
              '(layers "*.Cu" "*.Mask") (uuid "%s")))' % (b.uuid(), x, pad))
    b.exclusions = [["padstack_invalid|20000000|10000000|%s|%s" % (pad, str(uuid.UUID(int=0))), "tiny drill"]]
    return b.via(30, 20, 0.6, 0.3, "A")


def pad_gate():
    b = Board("pad_gate", severities={"padstack": "ignore", "through_hole_pad_without_hole": "ignore"})
    return b.outline(0, 0, 40, 30).footprint("P", 10, 10, 0, [
        ("1", "thru_hole", "circle", (0, 0), 0, '(size 1 1) (drill 0.000004) (layers "*.Cu" "*.Mask")')])


def outline_drawings():
    b = Board("outline_drawings")
    return b.raw('\t(gr_line (start 10 20) (end 50 40) (stroke (width 0.2) (type default)) '
                 '(layer "F.SilkS") (uuid "%s"))' % b.uuid())


def outline_extents():
    """The footprint circle and copper rectangle set the horizontal bounds.
    A zone and the top of an arc set the vertical bounds."""
    b = Board("outline_extents")
    b.raw('\t(gr_rect (start 10 20) (end 20 40) (stroke (width 0.2) (type default)) (fill no) '
          '(layer "F.Cu") (uuid "%s"))' % b.uuid())
    b.footprint("P", 40, 30, 0, [("1", "smd", "rect", (0, 0), 0, SMD)],
                extra='(fp_circle (center 5 0) (end 10 0) (stroke (width 0.2) (type default)) '
                      '(fill no) (layer "F.Fab") (uuid "%s"))' % b.uuid())
    b.arc((23, 15), (28, 10), (33, 15), 0.2, "F.Cu", "A").via(23, 15, 0.6, 0.3, "A")
    rule_area(b, "lower", ["B.Cu"], box(25, 45, 35, 50))
    # Interior text box, table, and dimension (104080850..104084827) stay inside the outer bounds.
    b.raw('\t(gr_text_box "b" (pts (xy 22 25) (xy 25 25) (xy 25 28) (xy 22 28)) (margins 0.1 0.1 0.1 0.1)'
          ' (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1) (thickness 0.15)))'
          ' (border yes) (stroke (width 0.1) (type solid)))' % b.uuid())
    b.raw('\t(table (column_count 1) (layer "F.SilkS") (uuid "%s")'
          ' (border (external yes) (header no) (stroke (width 0.1) (type solid)))'
          ' (separators (rows no) (cols no) (stroke (width 0.1) (type solid)))'
          ' (column_widths 2) (row_heights 1)'
          ' (cells (table_cell "c" (start 26 25) (end 28 26) (margins 0.1 0.1 0.1 0.1) (span 1 1)'
          ' (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1) (thickness 0.15))))))' % (b.uuid(), b.uuid()))
    b.raw('\t(dimension (type aligned) (layer "F.SilkS") (uuid "%s") (pts (xy 25 32) (xy 28 32)) (height 1)'
          ' (format (prefix "") (suffix "") (units 2) (units_format 1) (precision 4))'
          ' (style (thickness 0.1) (arrow_length 1) (text_position_mode 0) (extension_height 0.5) (extension_offset 0.5))'
          ' (gr_text "3" (at 26 31 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1) (thickness 0.15)))))'
          % (b.uuid(), b.uuid()))
    return b


BOARDS += [assertions, disabled_layer, disabled_drawings, arc_markers, pad_overrides, pad_gate, outline_drawings, outline_extents]


def legacy_edge_arcs():
    """Pre-KiCad-6 (angle ...) arcs on Edge.Cuts: both signs, small angles, >360 and >720
    normalization (+-450, +-721, +-1080), near-360, full-circle (0, +-360, +-720, tiny rounding),
    zero-radius, rotated fp_arc, copper-to-edge, custom edge_clearance, silk-to-edge, and assertions."""
    b = Board(
        "legacy_edge_arcs",
        rules={"min_copper_edge_clearance": 0.5},
        dru="""(version 1)
(rule "assert_pos" (condition "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts' && A.Shape == 'Arc' && A.Position_X == 110mm && A.Start_Y == 10mm && A.End_Y == 50mm && A.Radius == 20mm && A.Line_Width == 0.05mm") (constraint assertion "A.Position_Y == 31mm"))
(rule "assert_neg" (condition "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts' && A.Shape == 'Arc' && A.Position_X == 20mm && A.Start_Y == 50mm && A.End_Y == 10mm && A.Radius == 20mm") (constraint assertion "A.Position_Y == 31mm"))
(rule "assert_full" (condition "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts' && A.Shape == 'Arc' && A.Position_X == 25mm && A.Position_Y == 20mm && A.Start_X == 27mm && A.End_X == 27mm") (constraint assertion "A.Radius == 3mm"))
(rule "assert_fp" (condition "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts' && A.Shape == 'Arc' && A.Position_X == 95mm && A.Position_Y == 40mm && A.Start_X == 93mm && A.Start_Y == 40mm && A.End_X == 95mm && A.End_Y == 38mm && A.Line_Width == 0.1mm") (constraint assertion "A.Radius == 3mm"))
(rule "custom_edge" (condition "A.Type == 'Graphic' && A.Shape == 'Arc' && A.Position_X == 110mm && A.Line_Width == 0mm") (constraint edge_clearance (min 1.0mm)))
""",
    )
    items = [
        # Closed pill outer outline: -180 left semicircle, +180 right semicircle, top and bottom lines
        '\t(gr_arc (start 20 30) (end 20 10) (angle -180) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(gr_line (start 20 10) (end 110 10) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(gr_arc (start 110 30) (end 110 10) (angle 180) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(gr_line (start 110 50) (end 20 50) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        # Copper near left (-180) and right (+180, custom 1.0 mm rule) arcs + silk crossing right arc
        '\t(segment (start 0.3 28) (end 0.3 32) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(segment (start 129.3 28) (end 129.3 32) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_line (start 129.8 29) (end 130.2 29) (layer "F.SilkS") (width 0.15) (tstamp "%s"))' % b.uuid(),
        # Full-circle cutouts: +360, -360, 0, +720, -720, +1080, -1080, and tiny angle rounding to full circle
        '\t(gr_arc (start 25 20) (end 27 20) (angle 360) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 27.3 19) (end 27.3 21) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 35 20) (end 37 20) (angle -360) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(via (at 37.2 20) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 45 20) (end 47 20) (angle 0) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 42.7 19) (end 42.7 21) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 55 20) (end 57 20) (angle 720) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 52.7 19) (end 52.7 21) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 65 20) (end 67 20) (angle -720) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 62.7 19) (end 62.7 21) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 75 20) (end 77 20) (angle 0.000001) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 72.7 19) (end 72.7 21) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 30 30) (end 32 30) (angle 1080) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 27.7 29) (end 27.7 31) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 42 30) (end 44 30) (angle -1080) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 39.7 29) (end 39.7 31) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        # >720 non-multiple angles (+721 = +1, -721 = -1)
        '\t(gr_arc (start 54 30) (end 58 30) (angle 721) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 58.3 29.5) (end 58.3 30.5) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 66 30) (end 70 30) (angle -721) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 70.3 29.5) (end 70.3 30.5) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        # Near-360 arcs: +359.5, -359.5, and small r < edge_clearance 359 ring (interior ignored vs exterior hit)
        '\t(gr_arc (start 25 40) (end 28 40) (angle 359.5) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 21.7 39) (end 21.7 41) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 38 40) (end 41 40) (angle -359.5) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 34.7 39) (end 34.7 41) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 48 40) (end 48.2 40) (angle 359) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 47.95 40) (end 48.05 40) (width 0.1) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(segment (start 48.6 39.8) (end 48.6 40.2) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        # >360 normalized angles (+450 = +90, -450 = -90) and small angles (+1.0, -0.5)
        '\t(gr_arc (start 58 40) (end 61 40) (angle 450) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 60 42.5) (end 60 43.3) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 68 40) (end 71 40) (angle -450) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 70 36.7) (end 70 37.5) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 75 40) (end 79 40) (angle 1.0) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 79.3 39.5) (end 79.3 40.5) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        '\t(gr_arc (start 83 40) (end 87 40) (angle -0.5) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 87.3 39.5) (end 87.3 40.5) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        # Zero-radius legacy arc (invalid_outline + zero-radius ring Collide skip)
        '\t(gr_arc (start 90 20) (end 90 20) (angle 90) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))' % b.uuid(),
        '\t(segment (start 90.25 19.8) (end 90.25 20.2) (width 0.1) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        # Rotated footprint fp_arc on Edge.Cuts (90 deg and 37 deg, negative and positive angles)
        ('\t(footprint "hyperdrc:U1" (layer "F.Cu") (tstamp "%s") (at 95 40 90)\n'
         '\t\t(fp_arc (start 0 0) (end 2 0) (angle -90) (layer "Edge.Cuts") (width 0.1) (tstamp "%s"))\n'
         '\t)') % (b.uuid(), b.uuid()),
        '\t(segment (start 93.3 38.3) (end 93.7 38.7) (width 0.2) (layer "F.Cu") (net %d) (tstamp "%s"))' % (b.net("N1"), b.uuid()),
        ('\t(footprint "hyperdrc:U2" (layer "F.Cu") (tstamp "%s") (at 102 20 37)\n'
         '\t\t(fp_arc (start 0 0) (end 3 0) (angle 90) (layer "Edge.Cuts") (width 0.05) (tstamp "%s"))\n'
         '\t\t(pad "1" smd rect (at 2.4 1.6 37) (size 0.8 0.8) (layers "F.Cu") (net %d "N1") (tstamp "%s"))\n'
         '\t)') % (b.uuid(), b.uuid(), b.net("N1"), b.uuid()),
    ]
    nets = "\n".join('\t(net %d "%s")' % (i, n) for i, n in enumerate(b.nets))
    b.text = (
        '(kicad_pcb\n\t(version 20210925)\n\t(generator "hyperdrc-tests")\n'
        '\t(general (thickness 1.6))\n\t(paper "A4")\n'
        '\t(layers\n'
        '\t\t(0 "F.Cu" signal)\n\t\t(31 "B.Cu" signal)\n'
        '\t\t(37 "F.SilkS" user)\n\t\t(36 "B.SilkS" user)\n'
        '\t\t(39 "F.Mask" user)\n\t\t(38 "B.Mask" user)\n'
        '\t\t(44 "Edge.Cuts" user)\n'
        '\t\t(47 "F.CrtYd" user)\n\t\t(46 "B.CrtYd" user)\n'
        '\t)\n'
        '\t(setup (pad_to_mask_clearance 0))\n'
        '%s\n%s\n)\n'
    ) % (nets, "\n".join(items))
    return b


def seed_gate_shapes():
    """Items 26 and 27 3,600-seed gate: rounded Edge.Cuts corner-arc midpoint rounding
    (seed 1036), custom-pad gr_arc bounding box without origin leak (seeds 741/1264/1521/1576),
    filled rounded gr_rect edge-clearance and connectivity boxes (seeds 2470/2225), and
    non-cardinally rotated zero-height fp_rect treated as empty copper (seeds 398/414/1070/2782)."""
    b = Board("seed_gate_shapes", rules={"min_copper_edge_clearance": 0.5, "min_clearance": 0.2})
    # Rounded Edge.Cuts outline (radius 2 mm): KiCad rounds corner-arc midpoints to whole nm.
    b.raw('\t(gr_rect (start 0 0) (end 80 60) (radius 2) (stroke (width 0.05) (type default))'
          ' (fill no) (layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    # Track at exact 1 nm tie on the top-left rounded corner (clear on F.Cu at 0.913174, hit on B.Cu at 0.913173).
    b.raw('\t(segment (start 0.913174 1.156905) (end 1.201698 0.87986) (width 0.25) (layer "F.Cu") (net %d) (uuid "%s"))' % (
        b.net("EDGE_OK"), b.uuid()))
    b.raw('\t(segment (start 0.913173 1.156905) (end 1.201698 0.87986) (width 0.25) (layer "B.Cu") (net %d) (uuid "%s"))' % (
        b.net("EDGE_HIT"), b.uuid()))
    # Filled zero-width rounded gr_rect whose chorded polygon sags past the 0.5 mm edge limit,
    # while the exact rounded corner is at 0.499499 mm (must still report copper_edge_clearance).
    b.raw('\t(gr_rect (start 22.988443 3.048701) (end 21.869779 0.499499) (radius 0.559332)'
          ' (stroke (width 0) (type solid)) (fill yes) (layer "F.Cu") (net %d) (uuid "%s"))' % (
              b.net("FILL_EDGE"), b.uuid()))
    # Filled stroked rounded gr_rect vs gr_line 1 nm apart on the same net: EDA_SHAPE::getBoundingBox
    # keeps them disconnected (unconnected_items) even though CalcArcCenter snaps the arc +27 nm.
    n_gap = b.net("RECT_GAP")
    b.raw('\t(gr_line (start 46.499039 55.201246) (end 46.499039 54.798754)'
          ' (stroke (width 0.15) (type solid)) (layer "B.Cu") (net %d) (uuid "%s"))' % (n_gap, b.uuid()))
    b.raw('\t(gr_rect (start 43.650962 55.531065) (end 46.349038 54.468935) (radius 0.531065)'
          ' (stroke (width 0.15) (type solid)) (fill yes) (layer "B.Cu") (net %d) (uuid "%s"))' % (n_gap, b.uuid()))
    # Custom pad with gr_arc primitive offset away from (0, 0) and negative solder mask margin
    # larger than the arc's true bbox height (0.057 mm < 0.2 mm), plus a wide control arc.
    b.footprint("P1", 30, 30, 46.4, [
        ("1", "connect", "custom", (0, 0), 0,
         '(size 0.8 0.9) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.2)'
         ' (options (clearance outline) (anchor rect))'
         ' (primitives (gr_arc (start -0.09 1.256852) (mid 0.8 1.21) (end -0.39 1.25) (width 0.05)))')
    ])
    b.footprint("P2", 40, 30, 0, [
        ("1", "connect", "custom", (0, 0), 0,
         '(size 0.8 0.9) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.2)'
         ' (options (clearance outline) (anchor rect))'
         ' (primitives (gr_arc (start 0 0) (mid 0.5 0.5) (end 1 0) (width 0.05)))')
    ])
    # Non-cardinally rotated net-tie footprint with a zero-height fp_rect: KiCad leaves its
    # rotated polygon empty (no copper, no net-tie short, complete report).
    b.footprint("T1", 55, 25, 30, [
        ("1", "smd", "rect", (-1, 0), 0, '(size 0.8 0.8) (layers "F.Cu" "F.Mask") (net %d "NA")' % b.net("NA")),
        ("2", "smd", "rect", (1, 0), 0, '(size 0.8 0.8) (layers "F.Cu" "F.Mask") (net %d "NB")' % b.net("NB")),
    ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1" "2")'
             ' (fp_rect (start -1.8 0) (end 1.8 0) (stroke (width 0.2) (type solid)) (fill yes)'
             ' (layer "F.Cu") (uuid "%s"))' % b.uuid())
    return b


def net_tie_collisions():
    """Items 26 and 27 3,600-seed gate: KiCad aLocation and SHAPE_COMPOUND sub-shape ordering
    for net-tie footprint graphics against pads (seeds 410, 486, 502, 804, 961, 1269, 1722, 1884, 2421)."""
    dru = '(version 1)\n(rule g_clr (condition "A.Type == \'Graphic\'") (constraint clearance (min 0.2mm)))\n'
    b = Board("net_tie_collisions", inner=2, rules={"min_clearance": 0.2, "min_through_hole_diameter": 0.2}, dru=dru)
    b.outline(0, 0, 100, 80)
    # 1. Filled fp_rect + stroke overlapping a circle pad (seed 1422): filled polygon (sub-shape 0)
    # is exempt at actual == 0 and suppresses the stroke segments at actual == 0.
    b.footprint("T1", 15, 15, 0, [
        ("1", "smd", "circle", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N1")' % b.net("N1")),
        ("2", "smd", "circle", (3, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N2")' % b.net("N2")),
    ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1,2")'
             ' (fp_rect (start -0.2 -0.2) (end 0.2 1.2) (stroke (width 0.1) (type solid)) (fill yes)'
             ' (layer "F.Cu") (uuid "%s"))' % b.uuid())
    # 2. Rotated rect pad (30 deg) vs fp_line (seed 804): SHAPE_LINE_CHAIN_BASE::Collide(SEG)
    # places aLocation on the polygon (inside the pad -> exempt).
    b.footprint("T2", 35, 15, 30, [
        ("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N3")' % b.net("N3")),
        ("2", "smd", "rect", (3, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N4")' % b.net("N4")),
    ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1,2")'
             ' (fp_line (start 0.68 -0.2) (end 0.68 0.2) (stroke (width 0.1) (type solid))'
             ' (layer "F.Cu") (uuid "%s"))' % b.uuid())
    # 3. Filled fp_poly vs oval pad (seed 1269): aLocation lies on fp_poly (outside pad -> clearance).
    b.footprint("T3", 55, 15, 0, [
        ("1", "smd", "oval", (0, 0), 0, '(size 1 0.6) (layers "F.Cu" "F.Mask") (net %d "N5")' % b.net("N5")),
        ("2", "smd", "oval", (3, 0), 0, '(size 1 0.6) (layers "F.Cu" "F.Mask") (net %d "N6")' % b.net("N6")),
    ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1,2")'
             ' (fp_poly (pts (xy 0.62 -0.2) (xy 1.2 -0.2) (xy 1.2 0.2) (xy 0.62 0.2))'
             ' (stroke (width 0) (type solid)) (fill yes) (layer "F.Cu") (uuid "%s"))' % b.uuid())
    # 4. fp_arc vs axis-aligned roundrect pad with overshoot (seed 961): SHAPE_ARC::NearestPoints(SHAPE_RECT)
    # returns non-zero actual on overshoot so stroke segments win and place aLocation on the arc.
    b.footprint("T4", 15, 45, 0, [
        ("1", "thru_hole", "roundrect", (-1.600306, -0.33612), 0,
         '(size 1.01481 0.926903) (drill 0.250001) (layers "*.Cu" "*.Mask") (roundrect_rratio 0.25)'
         ' (net %d "N7")' % b.net("N7")),
        ("2", "smd", "rect", (0.125463, 0.077623), 0,
         '(size 0.528601 1.097826) (layers "F.Cu" "F.Mask") (net %d "N8")' % b.net("N8")),
    ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1" "2")'
             ' (fp_arc (start 0.42182 -1.2) (mid -1.6 -1) (end -1.4 1.7) (stroke (width 0.32019) (type solid))'
             ' (layer "In2.Cu") (uuid "%s"))' % b.uuid())
    # 5. fp_arc vs circle pad (seed 1722) and unrounded rect pad (seed 1884).
    b.footprint("T5", 45, 45, 0, [
        ("1", "smd", "circle", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N9")' % b.net("N9")),
        ("2", "smd", "rect", (4, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N10")' % b.net("N10")),
    ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1" "2")'
             ' (fp_arc (start 0.72 -0.5) (mid 0.66 0) (end 0.72 0.5) (stroke (width 0.2) (type solid))'
             ' (layer "F.Cu") (uuid "%s"))'
             ' (fp_arc (start 3.25 -0.5) (mid 3.31 0) (end 3.25 0.5) (stroke (width 0.1) (type solid))'
             ' (layer "F.Cu") (uuid "%s"))' % (b.uuid(), b.uuid()))
    # 6. Self-intersecting bowtie fp_poly in CheckNetTies (seed 502): width 0.05 drops reversed lobe
    # via ClipperOffset (no shorting_items); width 0 joins both pads (shorting_items).
    b.footprint("T6", 75, 25, 30, [
        ("1", "smd", "circle", (-1.548288, 0.338478), 0,
         '(size 0.819266 0.996293) (layers "F.Cu" "F.Mask") (net %d "N11")' % b.net("N11")),
        ("2", "smd", "circle", (0.022476, -0.07583), 0,
         '(size 0.719887 0.817961) (layers "F.Cu" "F.Mask") (net %d "N12")' % b.net("N12")),
    ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1" "2")'
             ' (fp_poly (pts (xy -1.421437 0) (xy 1.85 -0.6) (xy -1.8 -1.3) (xy 1.8 1.33))'
             ' (stroke (width 0.05) (type solid)) (fill yes) (layer "B.Cu") (uuid "%s"))' % b.uuid())
    b.footprint("T7", 75, 55, 30, [
        ("1", "smd", "circle", (-1.548288, 0.338478), 0,
         '(size 0.819266 0.996293) (layers "F.Cu" "F.Mask") (net %d "N13")' % b.net("N13")),
        ("2", "smd", "circle", (0.022476, -0.07583), 0,
         '(size 0.719887 0.817961) (layers "F.Cu" "F.Mask") (net %d "N14")' % b.net("N14")),
    ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1" "2")'
             ' (fp_poly (pts (xy -1.421437 0) (xy 1.85 -0.6) (xy -1.8 -1.3) (xy 1.8 1.33))'
             ' (stroke (width 0) (type solid)) (fill yes) (layer "B.Cu") (uuid "%s"))' % b.uuid())
    # 7. Ring (360-deg SHAPE_ARC from fp_circle stroke) vs circular and rectangular pads:
    # Collide(SHAPE_ARC, SHAPE_CIRCLE/SHAPE_RECT) adjusts ptA by stroke half-width before
    # averaging (ptA + ptB) / 2 (ring0 filled circle, ring1 unfilled circle, ring2 rect pad).
    b.footprint("T8", 15, 70, 0, [
        ("1", "smd", "circle", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N15")' % b.net("N15")),
        ("2", "smd", "circle", (3, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N16")' % b.net("N16")),
    ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1" "2")'
             ' (fp_circle (center 0.77 0) (end 0.52 0) (stroke (width 0.1) (type solid)) (fill yes)'
             ' (layer "F.Cu") (uuid "%s"))' % b.uuid())
    b.footprint("T9", 35, 70, 0, [
        ("1", "smd", "circle", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N17")' % b.net("N17")),
        ("2", "smd", "circle", (3, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N18")' % b.net("N18")),
    ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1" "2")'
             ' (fp_circle (center 0.77 0) (end 0.52 0) (stroke (width 0.1) (type solid)) (fill no)'
             ' (layer "F.Cu") (uuid "%s"))' % b.uuid())
    b.footprint("T10", 55, 70, 0, [
        ("1", "smd", "rect", (0, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N19")' % b.net("N19")),
        ("2", "smd", "circle", (3, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "N20")' % b.net("N20")),
    ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1" "2")'
             ' (fp_circle (center 0.77 0) (end 0.52 0) (stroke (width 0.1) (type solid)) (fill no)'
             ' (layer "F.Cu") (uuid "%s"))' % b.uuid())
    return b


def creep_clipped_walls():
    """A path between the two faces can use only the exposed parts of the walls."""
    b = creep_board("creep_clipped_walls", "(rule wall (constraint creepage (min 12mm)))\n")
    edge_rect(b, 12, 10, 16, 18)
    edge_circle(b, 16, 14, 2)
    edge_circle(b, 19, 14, 2)
    smd_pad(b, "P1", 15, 9, 1, 1, "A")
    smd_pad(b, "P2", 18, 11, 1, 1, "B", layer="B")
    return b


def creep_groove_caps():
    """A slot with two tangent semicircles at the physical width limit."""
    b = creep_board("creep_groove_caps", "(rule slot (constraint creepage (min 5mm)))\n",
                    rules={"min_groove_width": 1})
    edge(b, "line", "(start 10 8) (end 10 16)")
    edge(b, "arc", "(start 10 16) (mid 10.5 16.5) (end 11 16)")
    edge(b, "line", "(start 11 16) (end 11 8)")
    edge(b, "arc", "(start 11 8) (mid 10.5 7.5) (end 10 8)")
    b.track(8, 11, 8, 13, 0.2, "F.Cu", "A").track(13, 11, 13, 13, 0.2, "F.Cu", "B")
    return b


def creep_curve_contacts():
    """Two Bezier cutouts cross each other. A third cutout crosses a curve."""
    b = creep_board("creep_curve_contacts", "(rule curves (constraint creepage (min 3mm)))\n")
    for x, y in ((10, 10), (15, 11)):
        edge(b, "curve", "(pts (xy %d %d) (xy %d %d) (xy %d %d) (xy %d %d))" %
             (x, y, x, y + 10, x + 10, y + 10, x + 10, y))
        edge(b, "line", "(start %d %d) (end %d %d)" % (x + 10, y, x, y))
    edge_circle(b, 23, 17, 1)
    smd_pad(b, "P1", 5, 5, 1, 1, "A")
    smd_pad(b, "P2", 7, 5, 1, 1, "B")
    return b


def creep_slot_island():
    """The material between the four slots has its own outer wall and a cutout."""
    b = creep_board("creep_slot_island", "(rule island (constraint creepage (min 6mm)))\n", outline=(0, 0, 40, 40))
    for bounds in ((8, 8, 32, 12), (8, 28, 32, 32), (9, 9, 11, 31), (29, 9, 31, 31), (18, 16, 22, 24)):
        edge_rect(b, *bounds)
    smd_pad(b, "P1", 16, 20, 1, 1, "A")
    smd_pad(b, "P2", 17, 22, 1, 1, "B", layer="B")
    return b


def outline_fill_gaps():
    """The open ends are near solid circles and rectangles with round and square corners."""
    b = Board("outline_fill_gaps")
    edge(b, "circle", "(center 10 10) (end 11 10) (fill yes)")
    edge(b, "arc", "(start 12 10) (mid 14 8) (end 16 10)")
    edge(b, "rect", "(start 17 10) (end 22 15) (radius 1) (fill yes)")
    edge(b, "line", "(start 23 15) (end 29 10)")
    edge(b, "circle", "(center 31 10) (end 32 10) (fill yes)")
    edge(b, "curve", "(pts (xy 33 10) (xy 34 11) (xy 35 12) (xy 36 10))")
    edge(b, "rect", "(start 37 10) (end 40 14) (fill yes)")
    return b


def arc_tie_pads():
    """Routed arcs approach round, rectangular and turned pads in net ties."""
    b = Board("arc_tie_pads", rules={"min_clearance": 0.25}).outline(0, 0, 90, 30)
    for n, (shape, angle, gap) in enumerate((("circle", 0, 0.1), ("circle", 0, -0.2), ("rect", 0, 0.1),
                                             ("rect", 30, 0.1), ("oval", 0, 0.1), ("rect", 0, -0.2)), 1):
        x = 10 * n
        b.footprint("T%d" % n, x, 10, 0, [
            ("1", "smd", shape, (0, 0), angle, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "A")' % b.net("A")),
            ("2", "smd", "circle", (-3, 0), 0, '(size 1 1) (layers "F.Cu" "F.Mask") (net %d "B")' % b.net("B")),
        ], extra='(attr smd board_only exclude_from_bom) (net_tie_pad_groups "1,2")')
        c = x + 1.5 + gap
        b.arc((c, 9), (c - 1, 10), (c, 11), 0.1, "F.Cu", "C")
    return b


def creep_curve_gap():
    """The control boxes overlap. A 0.1 mm gap separates the curves."""
    b = creep_board("creep_curve_gap", "(rule gap (constraint creepage (min 4mm)))\n", outline=None)
    edge(b, "curve", "(pts (xy 0 0) (xy 0 4) (xy 20 4) (xy 20 0))")
    loop(b, [(20, 0), (20, 20), (0, 20), (0, 0)], close=False)
    edge(b, "curve", "(pts (xy 6 6.1) (xy 6 2.1) (xy 14 2.1) (xy 14 6.1))")
    loop(b, [(14, 6.1), (14, 10), (6, 10), (6, 6.1)], close=False)
    smd_pad(b, "P1", 5, 15, 1, 1, "A")
    smd_pad(b, "P2", 8, 15, 1, 1, "B")
    return b


def legacy_edge_parts():
    """The edge search must check all parts of a pad or graphic near a small ring."""
    b = Board("legacy_edge_parts", rules={"min_copper_edge_clearance": 0.5}, dru="""(version 1)
(rule wide (condition "A.Type == 'Graphic' && A.Position_X == 70mm") (constraint edge_clearance (min 1mm)))
""").outline(0, 0, 80, 60)
    b.version = 20171130
    for x in (20, 40):
        edge(b, "arc", "(start %d 20) (end %d.2 20) (angle 359)" % (x, x))
    b.footprint("P1", 20, 20, 0, [
        ("1", "smd", "custom", (0, 0), 0, '(size 0.1 0.1) (layers "F.Cu") (options (clearance outline) (anchor circle))'
         ' (primitives (gr_line (start 0.6 -0.2) (end 0.6 0.2) (width 0.2))'
         ' (gr_line (start 0.5 -1.1) (end 0.5 1.1) (width 0.2)))')
    ])
    b.raw('\t(gr_rect (start 40.6 19.8) (end 41.3 20.2) (stroke (width 0.2) (type solid))'
          ' (fill none) (layer "F.Cu") (uuid "%s"))' % b.uuid())
    return b


def creep_groove_lips():
    """The short side limits one V link. The two links on a triangular cutout overlap."""
    b = creep_board("creep_groove_lips", "(rule gap (constraint creepage (min 5mm)))\n",
                    outline=None, rules={"min_groove_width": 1})
    loop(b, [(0, 0), (8, 0), (8, 3), (8.3, 2.7), (14, 2.7), (16, 4.7),
             (18, 2.7), (40, 2.7), (40, 20), (0, 20)])
    loop(b, [(26, 10), (27.5, 10), (26.75, 11.3)])
    loop(b, [(32, 10), (36, 10), (34, 11.5)])
    smd_pad(b, "P1", 25, 10, 1, 1, "A")
    smd_pad(b, "P2", 29, 10, 1, 1, "B")
    return b


BOARDS += [legacy_edge_arcs, legacy_edge_arc_probe, legacy_edge_chords, legacy_edge_off_axis,
           seed_gate_shapes, net_tie_collisions, arc_tie_pads, legacy_edge_parts, outline_fill_gaps,
           creep_clipped_walls, creep_curve_contacts, creep_curve_gap, creep_slot_island, creep_groove_caps,
           creep_groove_lips]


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


def length_terminals():
    """Clip both ends of an arc in separate nets. Measure a via that starts in a pad."""
    # This file version stores the pad delay in board units.
    # The radius of the remaining arc depends on which end touches the pad.
    # The span includes 6 mm of track, 1.58 mm of via and 0.5 mm in the package.
    dru = """(version 1)
(rule forward (condition "A.NetName == 'Forward'") (constraint length (min 9.421014mm) (max 9.421014mm)))
(rule reverse (condition "A.NetName == 'Reverse'") (constraint length (min 9.420128mm) (max 9.420128mm)))
(rule span (condition "A.NetName == 'Span'") (constraint length (min 8.08mm) (max 8.08mm)))
(rule delay (condition "A.Type == 'Pad' && A.Pad_To_Die_Delay == 2mm") (constraint disallow pad))
"""
    b = Board("length_terminals", dru=dru, default_class={"tuning_profile": "Clock"})
    layers = [dict(signal_layer=layer, top_reference_layer="F.Cu", bottom_reference_layer="B.Cu",
                   width=200000, diff_pair_gap=150000, delay=rate)
              for layer, rate in [("F.Cu", 6000000), ("B.Cu", 6500000)]]
    via = dict(signal_layer_from="F.Cu", signal_layer_to="B.Cu",
               via_layer_from="F.Cu", via_layer_to="B.Cu", delay=9000000)
    b.profiles.append(dict(profile_name="Clock", type=0, target_impedance=50,
                           enable_time_domain_tuning=True, via_prop_delay=7500000,
                           via_overrides=[via], layer_entries=layers))
    b.outline(0, 0, 20, 26)

    def pad(ref, y, net, extra=""):
        body = f'(size 2 2) (layers "F.Cu") (net {b.net(net)} "{net}")' + extra
        b.footprint(ref, 5, y, 0, [("1", "smd", "rect", (0, 0), 0, body)])

    pad("U1", 7, "Forward")
    b.arc((5, 7), (8, 4), (11, 7), 0.2, "F.Cu", "Forward")
    pad("U2", 15, "Reverse")
    b.arc((11, 15), (8, 12), (5, 15), 0.2, "F.Cu", "Reverse")
    pad("U3", 22, "Span", " (die_length 0.5) (die_delay 2)")
    b.via(5, 22, 0.6, 0.3, "Span")
    b.track(5, 22, 11, 22, 0.2, "B.Cu", "Span")
    return b


def legacy_net_ties():
    """KiCad uses the initial words of the keywords field to identify an old net tie."""
    b = Board("legacy_net_ties")
    b.version = 20220815
    b.outline(0, 0, 24, 15)
    # KiCad puts the pad numbers in one string and splits it at each comma.
    for i, tags in enumerate(("net tie jumper", "jumper net tie", "net tie")):
        pads = []
        for j, number in enumerate(("1,2" if i == 2 else "1", "3")):
            net = f"N{i}{j}"
            body = f'(size 1 1) (layers "F.Cu") (net {b.net(net)} "{net}")'
            pads.append((number, "smd", "rect", (0.8 * j, 0), 0, body))
        b.footprint(f"NT{i + 1}", 4 + i * 7, 7, 0, pads, extra=f'(tags "{tags}")')
    return b


def legacy_module():
    """A module with an arc in the old format and two mounting holes."""
    b = Board("legacy_module", rules={"min_hole_to_hole": 0.3}, severities={"hole_near_hole": "warning"})
    b.version = 20171130
    b.outline(0, 0, 24, 16)
    b.raw('''\t(module "hyperdrc:Mount" (layer "F.Cu") (tstamp 5A3BC0A1) (at 8 8)
        (fp_text reference "J1" (at 0 -4) (layer "F.SilkS") (effects (font (size 1 1))))
        (fp_arc (start 0 0) (end 2 0) (angle 180) (layer "F.Cu") (width 0.2) (tstamp 5A3BC0A2))
        (pad "" np_thru_hole circle (at 6 0) (size 1 1) (drill 1) (layers "*.Cu" "*.Mask") (tstamp 5A3BC0A3))
        (pad "" np_thru_hole circle (at 7.2 0) (size 1 1) (drill 1) (layers "*.Cu" "*.Mask") (tstamp 5A3BC0A4)))''')
    b.track(6, 10.3, 10, 10.3, 0.2, "F.Cu", "SIG")
    return b


def user_layer_zones():
    """The two fills overlap in the plane. Only one shares a layer with the keepout."""
    b = Board("user_layer_zones")
    b.user_layers = [1, 45]
    b.outline(0, 0, 20, 16)
    rule_area(b, "detail", ["User.45"], box(5, 4, 10, 12))
    pts = "(xy 7 5) (xy 14 5) (xy 14 11) (xy 7 11)"
    for i in b.user_layers:
        b.raw(f'\t(zone (net 0) (layer "User.{i}") (uuid "{b.uuid()}") (hatch edge 0.5) '
              '(connect_pads (clearance 0)) (min_thickness 0.25) (filled_areas_thickness no) '
              f'(fill yes) (polygon (pts {pts})) (filled_polygon (layer "User.{i}") (pts {pts})))')
    return b


def legacy_nets():
    """KiCad converts overbars in a numbered net table before it evaluates rules."""
    b = Board("legacy_nets", dru="""(version 1)
(rule reset (condition "A.NetName == '~{RESET}'") (constraint track_width (min 0.25mm)))
""")
    b.version = 20210424
    b.outline(0, 0, 20, 22)
    for i, name in enumerate(("~RESET~", "A~~B", "Net-(U1-~CS)", "/~EN", "~{IRQ}", "~A B", "~")):
        y = 5 + 2 * i
        b.items.append('\t(segment (start 5 %d) (end 15 %d) (width 0.2) (layer "F.Cu") (net %d) (tstamp %08X))'
                       % (y, y, b.net(name), 0x5A3BC0D1 + i))
    return b


def legacy_teardrop():
    """Some KiCad 9 boards lack the opening bracket before filter_ratio."""
    b = Board("legacy_teardrop")
    b.outline(0, 0, 30, 15)
    body = ('(size 1 1) (layers "F.Cu") (net %d "A") '
            '(teardrops (best_length_ratio 0.5) (max_length 1) (best_width_ratio 1) '
            '(max_width 2) (curved_edges no)filter_ratio 0.9) '
            '(enabled yes) (allow_two_segments yes) (prefer_zone_connections yes))') % b.net("A")
    b.footprint("J1", 5, 5, 0, [("1", "smd", "rect", (0, 0), 0, body)],
                extra='(descr "Quoted bracket ) and filter_ratio")')
    b.track(5, 5, 20, 5, 0.2, "F.Cu", "A")
    b.track(5, 5.75, 20, 5.75, 0.2, "F.Cu", "B")
    return b


def copper_curves():
    """Bends and inflections on copper, with a track beside the start of each stroke."""
    b = Board("copper_curves", rules={"max_error": 0.005})
    b.outline(0, 0, 65, 30)
    for i, points in enumerate((((2, 2), (2, -2), (4, 0)), ((5, 2), (-1, 2), (4, 0)),
                                ((4, 1), (-3, 1.2), (1, 2)), ((2.5, 1), (0, 1), (2, -1.5)),
                                ((2, -1.5), (3, 0.5), (-1, -3)))):
        x = 8 + i * 12
        pts = " ".join("(xy %g %g)" % (x + dx, 10 + dy) for dx, dy in ((0, 0), *points))
        b.items.append('\t(gr_curve (pts %s) (stroke (width 0.2) (type default)) (layer "F.Cu") (uuid "%s"))'
                       % (pts, b.uuid()))
        b.track(x - 2, 10, x - 0.3, 10, 0.2, "F.Cu", "N%d" % i)
    # A straight Bezier inside a custom pad, with the last control point nearest the track.
    body = ('(size 1 1) (layers "F.Cu") (net %d "P") (options (clearance outline) (anchor rect)) '
            '(primitives (gr_curve (pts (xy 0 0) (xy 1 0) (xy 2 0) (xy 3 0)) (width 0.2)))') % b.net("P")
    b.footprint("P1", 8, 20, 0, [("1", "smd", "custom", (0, 0), 0, body)])
    b.track(11.3, 20, 15, 20, 0.2, "F.Cu", "Q")
    return b


def area_courtyards():
    """Footprints by their pad shapes in an area, or by their graphics in a courtyard."""
    b = Board("area_courtyards")
    b.outline(0, 0, 65, 46)
    rule_area(b, "assembly", ["F.Cu"], box(4, 4, 26, 18), keepout=False)
    uid = last_uuid(b)
    b.dru = f"""(version 1)
(rule entire (condition "A.Reference == 'P*' && A.enclosedByArea('assembly')") (constraint disallow footprint))
(rule selected (condition "A.intersectsArea('{uid}')") (constraint via_diameter (min 0.9mm)))
(rule graphics (condition "A.Reference == 'C*' && A.intersectsFrontCourtyard('T1')") (constraint disallow footprint))
(rule narrow (condition "A.intersectsCourtyard('T1')") (constraint track_width (min 0.1mm)))
(rule fine (condition "A.enclosedByArea('assembly')") (constraint track_width (min 0.1mm)))
(rule pour (condition "A.intersectsCourtyard('T2')") (constraint disallow zone))
"""
    # P2 crosses the area edge. P3 has one pad on each side.
    rounded = '(size 3 2) (layers "F.Cu") (roundrect_rratio 0.25)'
    for i, x in enumerate((9, 25, 23), 1):
        pads = [("1", "smd", "roundrect", (0, 0), 30, rounded)]
        if i == 3:
            pads.append(("2", "smd", "rect", (6, 0), 0, SMD))
        b.footprint("P%d" % i, x, 6 + 3 * i, 0, pads)
    b.via(15, 9, 0.6, 0.3, "A").via(31, 9, 0.6, 0.3, "B")
    b.footprint("T1", 25, 32, 0, [], extra=courtyard(b, -19, -4, 19, 4))
    for i, (shape, fill) in enumerate((("rect (start -1 -1) (end 1 1)", "yes"),
                                        ("circle (center 0 0) (end 1 0)", "yes"),
                                        ("circle (center 0 0) (end 1 0)", "no"),
                                        ("rect (start -1 -1) (end 1 1)", "no"),
                                        ("rect (start -1 -1) (end 1 1)", "no"))):
        extra = '(fp_%s (stroke (width 0.05) (type default)) (fill %s) (layer "F.CrtYd") (uuid "%s"))'
        b.footprint("C%d" % i, 10 + 7 * i, 32 if i < 4 else 39, 0, [], extra=extra % (shape, fill, b.uuid()))
    # A thin track ends in the courtyard. Only one of the two 2 nm tracks lies wholly inside assembly.
    b.track(12, 25, 12, 32, 0.004, "F.Cu", "C")
    b.track(10, 16, 18, 16, 0.000002, "F.Cu", "F")
    b.track(10, 17, 30, 17, 0.000002, "F.Cu", "G")
    b.footprint("T2", 54, 31, 0, [], extra=courtyard(b, -4, -4, 4, 4))
    b.raw(filled_zone(b, "Z", "F.Cu", [(52, 29, 56, 33)]))
    return b


def rounded_slots():
    """Rectangles whose radius leaves one pair of straight sides, or none."""
    b = Board("rounded_slots", rules={"min_copper_edge_clearance": 0.25})
    b.outline(0, 0, 60, 42)
    for i, (w, h) in enumerate(((2, 6), (6, 2), (2, 2))):
        x = 10 + 18 * i
        for layer, y in (("Edge.Cuts", 8), ("F.Cu", 26)):
            b.raw('\t(gr_rect (start %d %d) (end %d %d) (radius 1) (stroke (width 0.1) (type default)) '
                  '(fill no) (layer "%s") (uuid "%s"))' % (x, y, x + w, y + h, layer, b.uuid()))
            # The track approaches the midpoint of the left side from outside.
            b.track(x - 3, y + h / 2, x - 0.25, y + h / 2, 0.2, "F.Cu", "N%d_%d" % (y, i))
    return b


def zone_query_order(name="zone_query_order", by_rule=False):
    """Only the outline enters cut. The fill enters right."""
    b = Board(name, inner=2).outline(0, 0, 25, 20)
    b.track(14, 7.2205, 16, 7.2205, 0.2, "In1.Cu", "D")
    poured(b, "", "In1.Cu", box(9, 4, 20, 16),
           [(10, 4), (20, 4), (20, 7), (12, 7), (12, 13), (20, 13), (20, 16), (10, 16)], priority=2)
    zone = last_uuid(b)
    rule_area(b, "cut", ["In1.Cu"], box(4, 3, 10, 17))
    rule_area(b, "right", ["In1.Cu"], box(18, 3, 21, 9))
    severity = " (severity exclusion)" if by_rule else ""
    b.dru = f"""(version 1)
(rule q (condition "A.intersectsArea('cut') && A.Type == 'Via'") (constraint clearance (min 0.12mm)))
(rule force{severity} (condition "A.intersectsArea('cut')") (constraint disallow zone))
"""
    if not by_rule:
        nil = "00000000-0000-0000-0000-000000000000"
        b.exclusions.append([f"items_not_allowed|9000000|4000000|{zone}|{nil}", "Zone origin"])
    return b


def zone_query_severity():
    return zone_query_order("zone_query_severity", by_rule=True)


def zone_query_layers():
    """The two fills of one pour intersect different keepouts."""
    b = Board("zone_query_layers", inner=2).outline(0, 0, 25, 20)
    b.track(14, 7.2205, 16, 7.2205, 0.2, "In1.Cu", "D")
    b.raw(f'\t(zone (net 0) (net_name "") (layers "In1.Cu" "In2.Cu") (uuid "{b.uuid()}") (hatch edge 0.5)'
          ' (priority 2) (connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no) (fill yes)'
          ' (polygon (pts (xy 9 4) (xy 20 4) (xy 20 16) (xy 9 16)))'
          ' (filled_polygon (layer "In1.Cu") (pts (xy 10 4) (xy 20 4) (xy 20 7) (xy 12 7) (xy 12 13)'
          ' (xy 20 13) (xy 20 16) (xy 10 16)))'
          ' (filled_polygon (layer "In2.Cu") (pts (xy 10 4) (xy 17 4) (xy 17 16) (xy 10 16))))')
    for name, pts in [("cut", box(4, 3, 10, 17)), ("top", box(14, 8, 16, 10)), ("right", box(18, 3, 21, 9))]:
        rule_area(b, name, ["In1.Cu", "In2.Cu"], pts, tracks=False, vias=False, pads=False, footprints=False)
    b.dru = """(version 1)
(rule q (condition "A.intersectsArea('cut') && A.Type == 'Via'") (constraint clearance (min 0.12mm)))
(rule force (severity exclusion)
  (condition "A.intersectsArea('cut') || !(A.intersectsKeepout('top') && A.intersectsKeepout('right'))")
  (constraint disallow zone))
"""
    return b


def zone_query_marker():
    """A disallow marker at the pour origin must not hide a different keepout collision."""
    b = Board("zone_query_marker", inner=2).outline(0, 0, 25, 20)
    poured(b, "", "In1.Cu", box(9, 4, 20, 16), box(10, 4, 20, 16))
    zone = last_uuid(b)
    rule_area(b, "cut", ["In1.Cu"], box(4, 3, 10, 17), keepout=False)
    rule_area(b, "right", ["In1.Cu"], box(18, 3, 21, 9))
    b.dru = """(version 1)
(rule force (condition "A.intersectsArea('cut') && !A.intersectsKeepout('cut')") (constraint disallow zone))
"""
    nil = "00000000-0000-0000-0000-000000000000"
    b.exclusions.append([f"items_not_allowed|9000000|4000000|{zone}|{nil}", "Custom rule at the zone origin"])
    return b


def edge_markers():
    """Place a via centre on a straight edge. KiCad marks the first intersection with the rim."""
    b = Board("edge_markers", rules={"min_copper_edge_clearance": 0.3})
    corners = [(0, 0), (0, 30), (40, 30), (40, 0)]
    for start, end in zip(corners, corners[1:] + corners[:1]):
        b.raw('\t(gr_line (start %d %d) (end %d %d) (stroke (width 0.05) (type default)) '
              '(layer "Edge.Cuts") (uuid "%s"))' % (*start, *end, b.uuid()))
    edge = last_uuid(b)
    for i, x in enumerate((10, 20, 30)):
        b.via(x, 0, 0.6, 0.3, "V%d" % i)
        # The edge runs from right to left. The other end of the diameter and the centre are controls.
        at = x * 1000000 + (-300000, 300000, 0)[i]
        b.exclusions.append(["copper_edge_clearance|%d|0|%s|%s" % (at, edge, last_uuid(b)), "panel tab"])
    return b


def assembly_rules():
    """Footprint overrides and numeric properties of marked parts."""
    b = Board("assembly_rules").outline(0, 0, 75, 35)
    rules = ["(version 1)"]
    for i, (prop, value) in enumerate((("Clearance_Override", "0.3mm"),
                                        ("Solderpaste_Margin_Override", "-0.1mm"),
                                        ("Solderpaste_Margin_Ratio_Override", "15 / 100"),
                                        ("Zone_Connection_Style", "'Solid'"))):
        for j, extra in enumerate(("(clearance 0.3) (solder_paste_margin -0.1) (solder_paste_margin_ratio 0.15) (zone_connect 2)", "")):
            b.footprint("J%d%d" % (i, j), 10 + 15 * i, 7 + j * 8, 0, [("1", "smd", "rect", (0, 0), 0, SMD)], extra=extra)
        rules.append(f"""(rule pick{i} (condition "A.Type == 'Footprint' && A.Reference == 'J{i}*' && A.{prop} == {value}") (constraint disallow footprint))""")
    for i, number in enumerate(("1.5mm", "1500um", "0.15cm", "1.5", "1.5V")):
        b.footprint("P%d" % i, 8 + 12 * i, 25, 0, [(number, "smd", "rect", (0, 0), 0, SMD)])
    rules.append("""(rule size (condition "A.memberOfFootprint('hyperdrc:P*') && A.Pad_Number == 1.5mm") (constraint disallow pad))""")
    b.dru = "\n".join(rules) + "\n"
    return b


def arc_rect_limits():
    """A rectangular pad faces the crown of an arc at three distances 1 nm apart."""
    b = Board("arc_rect_limits").outline(0, 0, 40, 16)
    for i, delta in enumerate((-1, 0, 1)):
        x = 8 + i * 12
        smd_pad(b, "P%d" % i, x, 5, 2, 2, "P%d" % i)
        y = 6 + (299500 + delta) / 1e6
        b.raw('\t(arc (start %d %.6f) (mid %d %.6f) (end %d %.6f) (width 0.2) (layer "F.Cu") (net %d) (uuid "%s"))'
              % (x - 2, y + 2, x, y, x + 2, y + 2, b.net("A%d" % i), b.uuid()))
    return b


def creep_arc_notch():
    """The path from the arc to the round pad has to pass both corners of the notch."""
    b = creep_board("creep_arc_notch", HV_RULE.replace("6mm", "25mm"), outline=None)
    b.raw('\t(gr_poly (pts (xy 0 0) (xy 40 0) (xy 40 30) (xy 22 30) (xy 22 20) (xy 18 20) (xy 18 30) (xy 0 30))'
          ' (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "%s"))' % b.uuid())
    b.arc((11, 26), (14, 23), (17, 26), 0.2, "F.Cu", "HV")
    smd_pad(b, "P2", 25, 28, 1, 1, "LV", shape="circle")
    return b


def area_hairlines():
    """A 1 nm straight track has no area. An arc of the same width has a different polygon."""
    b = Board("area_hairlines")
    b.outline(0, 0, 40, 30)
    rule_area(b, "assembly", ["F.Cu"], box(3, 3, 35, 26), keepout=False)
    b.dru = """(version 1)
(rule fine (condition "A.enclosedByArea('assembly')") (constraint track_width (min 0.1mm)))
"""
    b.track(8, 6, 18, 6, 0.000001, "F.Cu", "thin")
    b.track(8, 8, 18, 8, 0.000002, "F.Cu", "wide")
    b.arc((8, 16), (13, 11), (18, 16), 0.000001, "F.Cu", "curve")
    return b


def empty_rule_name():
    """KiCad accepts a quoted empty custom rule name and distinguishes it from board setup."""
    b = Board("empty_rule_name", rules={"min_track_width": 0.2}, dru="""(version 1)
(rule "" (condition "A.NetName == 'LOW' || A.NetName == 'HIGH'") (constraint via_count (min 1) (max 2)))
(rule "" (condition "A.NetName == 'THIN'") (constraint track_width (min 0.3mm)))
(rule "" (condition "A.NetName == 'BAR'") (constraint disallow track))
""")
    b.outline(0, 0, 36, 24)
    b.track(4, 6, 12, 6, 0.25, "F.Cu", "LOW")
    for i in range(4):
        b.via(4 + 3 * i, 12, 0.6, 0.3, "HIGH")
    b.track(4, 18, 12, 18, 0.25, "F.Cu", "THIN")
    b.track(18, 18, 26, 18, 0.15, "F.Cu", "BOARD")
    b.track(18, 6, 26, 6, 0.25, "F.Cu", "BAR")
    return b


def field_overbars_old():
    """Pre-20210606 footprint field overbar conversion: fp_text value, property, legacy module,
    hidden user text, literal non-match, and fp_text without (effects ...)."""
    b = Board("field_overbars_old", dru="""(version 1)
(rule f1_new (condition "A.Reference == 'F1' && A.getField('Value') == '~{CLK}'") (constraint disallow footprint))
(rule f1_old (condition "A.Reference == 'F1' && A.getField('Value') == '~CLK~'") (constraint disallow footprint))
(rule f2_prop (condition "A.Reference == 'F2' && A.getField('Voltage') == '~{CLK}'") (constraint disallow footprint))
(rule f3_mod (condition "A.Reference == 'F3' && A.getField('Value') == '~{CLK}'") (constraint disallow footprint))
(rule f4_noeff_new (condition "A.Reference == 'F4' && A.getField('Value') == '~{CLK}'") (constraint disallow footprint))
(rule f4_noeff_old (condition "A.Reference == 'F4' && A.getField('Value') == '~CLK~'") (constraint disallow footprint))
(rule f5_user (condition "A.Reference == 'F5' && A.getField('Field4') == '~{EN}'") (constraint disallow footprint))
""")
    b.version = 20210605
    b.outline(-5, -5, 45, 15)
    smd = '(size 1 1) (layers "F.Cu" "F.Mask")'
    # F1: fp_text value with effects -> ~{CLK} (matches f1_new, not f1_old).
    b.footprint("F1", 0, 0, 0, [("1", "smd", "rect", (0, 0), 0, smd)],
                extra='(fp_text value "~CLK~" (at 0 2 0) (layer "F.Fab") (hide yes) (uuid "%s") (effects (font (size 1 1))))' % b.uuid())
    # F2: property with effects -> ~{CLK} (matches f2_prop).
    b.footprint("F2", 10, 0, 0, [("1", "smd", "rect", (0, 0), 0, smd)],
                extra='(property "Voltage" "~CLK~" (at 0 2 0) (layer "F.Fab") (hide yes) (uuid "%s") (effects (font (size 1 1))))' % b.uuid())
    # F3: legacy module with tstamp and bare hide + effects -> ~{CLK} (matches f3_mod).
    b.raw('\t(module "hyperdrc:F3" (layer "F.Cu") (tstamp 5A3BC0A1) (at 20 0 0)\n'
          '\t\t(fp_text reference "F3" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(fp_text value "~CLK~" (at 0 2 0) (layer "F.Fab") hide (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(pad "1" smd rect (at 0 0 0) %s (uuid "%s"))\n\t)' % (b.uuid(), b.uuid(), smd, b.uuid()))
    # F4: fp_text value WITHOUT (effects ...) -> stays ~CLK~ (matches f4_noeff_old, not f4_noeff_new).
    b.raw('\t(footprint "hyperdrc:F4" (layer "F.Cu") (uuid "%s") (at 30 0 0)\n'
          '\t\t(fp_text reference "F4" (at 0 -3 0) (layer "F.SilkS") (uuid "%s"))\n'
          '\t\t(fp_text value "~CLK~" (at 0 2 0) (layer "F.Fab") (hide yes) (uuid "%s"))\n'
          '\t\t(pad "1" smd rect (at 0 0 0) %s (uuid "%s"))\n\t)' % (b.uuid(), b.uuid(), b.uuid(), smd, b.uuid()))
    # F5: hidden fp_text user with effects -> Field4 == ~{EN} (matches f5_user).
    b.footprint("F5", 40, 0, 0, [("1", "smd", "rect", (0, 0), 0, smd)],
                extra='(fp_text user "~EN~" (at 0 2 0) (layer "F.Fab") (hide yes) (uuid "%s") (effects (font (size 1 1))))' % b.uuid())
    return b


def field_overbars_at():
    """Version 20210606 boundary: footprint field overbars are not converted even with (effects ...)."""
    b = Board("field_overbars_at", dru="""(version 1)
(rule f1_new (condition "A.Reference == 'F1' && A.getField('Value') == '~{CLK}'") (constraint disallow footprint))
(rule f1_old (condition "A.Reference == 'F1' && A.getField('Value') == '~CLK~'") (constraint disallow footprint))
(rule f2_prop (condition "A.Reference == 'F2' && A.getField('Voltage') == '~CLK~'") (constraint disallow footprint))
""")
    b.version = 20210606
    b.outline(-5, -5, 25, 15)
    smd = '(size 1 1) (layers "F.Cu" "F.Mask")'
    b.footprint("F1", 0, 0, 0, [("1", "smd", "rect", (0, 0), 0, smd)],
                extra='(fp_text value "~CLK~" (at 0 2 0) (layer "F.Fab") (hide yes) (uuid "%s") (effects (font (size 1 1))))' % b.uuid())
    b.footprint("F2", 10, 0, 0, [("1", "smd", "rect", (0, 0), 0, smd)],
                extra='(property "Voltage" "~CLK~" (at 0 2 0) (layer "F.Fab") (hide yes) (uuid "%s") (effects (font (size 1 1))))' % b.uuid())
    return b


def thin_courtyards():
    """Seeds 69, 170, 174: courtyards collapsed by the 5 um shrink (8 um, 10 um) or left
    with zero triangles (10.01 um -> 10 nm) under 'A' courtyard predicates, vs a 12 um control."""
    b = Board("thin_courtyards", dru="""(version 1)
(rule back_self (condition "A.insideBackCourtyard('A')") (constraint disallow footprint))
(rule any_self (condition "A.insideCourtyard('A')") (constraint disallow footprint))
(rule track_sliver (condition "A.intersectsBackCourtyard('C0')") (constraint disallow track))
(rule track_empty (condition "A.intersectsBackCourtyard('C1')") (constraint disallow track))
""")
    b.outline(-5, -5, 45, 15)
    # C0 (flipped on B.Cu, F.CrtYd = back courtyard): 10.01 um tall -> 10 nm shrunk -> 0 triangles.
    b.raw('\t(footprint "hyperdrc:C0" (layer "B.Cu") (uuid "%s") (at 5 5 180)\n'
          '\t\t(property "Reference" "C0" (at 0 -3 0) (layer "B.SilkS") (uuid "%s") (effects (font (size 1 1)) (justify mirror)))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(fp_rect (start -2.093603 -0.005005) (end 2.093603 0.005005) (stroke (width 0.05) (type default)) (fill no) (layer "F.CrtYd") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid()))
    # C1 (F.Cu, B.CrtYd = back courtyard): 8 um tall -> empty after 5 um shrink.
    b.raw('\t(footprint "hyperdrc:C1" (layer "F.Cu") (uuid "%s") (at 15 5 0)\n'
          '\t\t(property "Reference" "C1" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(fp_rect (start -0.557801 -0.004) (end 0.557801 0.004) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid()))
    # C2 (F.Cu, B.CrtYd = back courtyard): 10 um tall fp_poly -> empty after 5 um shrink.
    b.raw('\t(footprint "hyperdrc:C2" (layer "F.Cu") (uuid "%s") (at 25 5 0)\n'
          '\t\t(property "Reference" "C2" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(fp_poly (pts (xy -2 -0.005) (xy 2 -0.005) (xy 2 0.005) (xy -2 0.005)) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid()))
    # C3 (F.Cu, B.CrtYd = back courtyard): 12 um tall -> 2 um shrunk -> valid triangles (control).
    b.raw('\t(footprint "hyperdrc:C3" (layer "F.Cu") (uuid "%s") (at 35 5 0)\n'
          '\t\t(property "Reference" "C3" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(fp_rect (start -1 -0.006) (end 1 0.006) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid()))
    b.track(4, 5, 6, 5, 0.2, "F.Cu", "N1")
    b.track(14, 5, 16, 5, 0.2, "F.Cu", "N2")
    return b


def thin_courtyards_multi():
    """Circular/oval pads on zero-triangle courtyards and multi-outline courtyards (with and
    without holes) where one outline survives while another collapses (8 um) or has zero
    triangles (10.01 um), plus a 10 nm-wall frame around a hole."""
    b = Board("thin_courtyards_multi", dru="""(version 1)
(rule pad_inv (condition "A.memberOfFootprint('P1') && !A.intersectsBackCourtyard('S1')") (constraint disallow pad))
(rule m4_trk (condition "A.intersectsBackCourtyard('M4')") (constraint disallow track))
(rule m4_via (condition "A.intersectsBackCourtyard('M4')") (constraint disallow via))
(rule m5_pad (condition "A.intersectsBackCourtyard('M5')") (constraint disallow pad))
(rule m5_trk (condition "A.intersectsBackCourtyard('M5')") (constraint disallow track))
(rule h1_pad (condition "A.memberOfFootprint('HX') && A.intersectsBackCourtyard('H1')") (constraint disallow pad))
(rule h1_inv (condition "A.memberOfFootprint('HX') && !A.intersectsBackCourtyard('H1')") (constraint disallow pad))
(rule f1_pad (condition "A.memberOfFootprint('FX') && A.intersectsBackCourtyard('F1')") (constraint disallow pad))
(rule st_pad (condition "A.memberOfFootprint('STX') && A.intersectsBackCourtyard('ST1')") (constraint disallow pad))
(rule dm_inv (condition "A.memberOfFootprint('DMX') && !A.intersectsBackCourtyard('DM1')") (constraint disallow pad))
""")
    b.outline(-5, -5, 115, 20)
    b.raw('\t(footprint "hyperdrc:S1" (layer "F.Cu") (uuid "%s") (at 10 5 0)\n'
          '\t\t(property "Reference" "S1" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(fp_rect (start -1.5 -0.005005) (end 1.5 0.005005) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid()))
    b.raw('\t(footprint "hyperdrc:P1" (layer "F.Cu") (uuid "%s") (at 10 5 0)\n'
          '\t\t(property "Reference" "P1" (at 0 3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(pad "1" smd circle (at -0.5 0) (size 0.4 0.4) (layers "F.Cu" "F.Mask") (uuid "%s"))\n'
          '\t\t(pad "2" smd oval (at 0.5 0) (size 0.6 0.4) (layers "F.Cu" "F.Mask") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid(), b.uuid()))
    b.raw('\t(footprint "hyperdrc:M4" (layer "F.Cu") (uuid "%s") (at 25 5 0)\n'
          '\t\t(property "Reference" "M4" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(fp_rect (start 3 -1) (end 5 1) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t\t(fp_rect (start -1.5 -0.004) (end 1.5 0.004) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid(), b.uuid()))
    b.track(24, 5, 26, 5, 0.2, "F.Cu", "N1")
    b.via(25, 5, 0.6, 0.3, "N1")
    b.raw('\t(footprint "hyperdrc:M5" (layer "F.Cu") (uuid "%s") (at 40 5 0)\n'
          '\t\t(property "Reference" "M5" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(fp_rect (start 3 -1) (end 5 1) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t\t(fp_rect (start -1.5 -0.005005) (end 1.5 0.005005) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid(), b.uuid()))
    b.raw('\t(footprint "hyperdrc:MR" (layer "F.Cu") (uuid "%s") (at 40 5 0)\n'
          '\t\t(property "Reference" "MR" (at 0 3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(pad "1" smd rect (at 0 0) (size 0.4 0.4) (layers "F.Cu" "F.Mask") (uuid "%s"))\n'
          '\t\t(pad "2" smd circle (at 4 0) (size 0.4 0.4) (layers "F.Cu" "F.Mask") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid(), b.uuid()))
    b.track(39, 5, 41, 5, 0.2, "F.Cu", "N2")
    b.arc((39, 6), (40, 5), (41, 6), 0.2, "F.Cu", "N2")
    # H1: separate outline with a hole + 10.01 um sliver.
    b.raw('\t(footprint "hyperdrc:H1" (layer "F.Cu") (uuid "%s") (at 55 5 0)\n'
          '\t\t(property "Reference" "H1" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(fp_rect (start 3 -1) (end 5 1) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t\t(fp_rect (start 3.4 -0.6) (end 4.6 0.6) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t\t(fp_rect (start -1.5 -0.005005) (end 1.5 0.005005) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid(), b.uuid(), b.uuid()))
    b.raw('\t(footprint "hyperdrc:HX" (layer "F.Cu") (uuid "%s") (at 55 5 0)\n'
          '\t\t(property "Reference" "HX" (at 0 3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(pad "1" smd rect (at 0 0) (size 0.4 0.4) (layers "F.Cu" "F.Mask") (uuid "%s"))\n'
          '\t\t(pad "2" smd circle (at 4 0) (size 0.4 0.4) (layers "F.Cu" "F.Mask") (uuid "%s"))\n'
          '\t\t(pad "3" smd rect (at 4.8 0) (size 0.2 0.2) (layers "F.Cu" "F.Mask") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid(), b.uuid(), b.uuid()))
    # F1: 10 nm wall frame around a hole -> zero triangles after fracturing.
    b.raw('\t(footprint "hyperdrc:F1" (layer "F.Cu") (uuid "%s") (at 72 5 0)\n'
          '\t\t(property "Reference" "F1" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(fp_rect (start -1.01001 -1.01001) (end 1.01001 1.01001) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t\t(fp_rect (start -1.00000 -1.00000) (end 1.00000 1.00000) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid(), b.uuid()))
    b.raw('\t(footprint "hyperdrc:FX" (layer "F.Cu") (uuid "%s") (at 73.005 5 0)\n'
          '\t\t(property "Reference" "FX" (at 0 3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(pad "1" smd rect (at 0 0) (size 0.4 0.4) (layers "F.Cu" "F.Mask") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid()))
    # ST1: staggered two-hole courtyard (10 nm left wall dropped by KiCad's horizontal bridge).
    b.raw('\t(footprint "hyperdrc:ST1" (layer "F.Cu") (uuid "%s") (at 88 5 0)\n'
          '\t\t(property "Reference" "ST1" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t\t(fp_rect (start -1.989990 -1.989990) (end -0.005005 1) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t\t(fp_rect (start 0.005005 -1) (end 1.989990 1.989990) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid(), b.uuid(), b.uuid()))
    b.raw('\t(footprint "hyperdrc:STX" (layer "F.Cu") (uuid "%s") (at 88 5 0)\n'
          '\t\t(property "Reference" "STX" (at 0 3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(pad "1" smd rect (at -1.995 0) (size 0.12 0.12) (layers "F.Cu" "F.Mask") (uuid "%s"))\n'
          '\t\t(pad "2" smd rect (at 1.995 0) (size 0.12 0.12) (layers "F.Cu" "F.Mask") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid(), b.uuid()))
    # DM1: 45-degree diamond 10 nm frame around a hole (exercises slanted-edge rescale_int).
    b.raw('\t(footprint "hyperdrc:DM1" (layer "F.Cu") (uuid "%s") (at 104 5 0)\n'
          '\t\t(property "Reference" "DM1" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(fp_poly (pts (xy -2 0) (xy 0 -2) (xy 2 0) (xy 0 2)) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t\t(fp_poly (pts (xy -1.985844 0) (xy 0 -1.985844) (xy 1.985844 0) (xy 0 1.985844)) (stroke (width 0.05) (type default)) (fill no) (layer "B.CrtYd") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid(), b.uuid()))
    b.raw('\t(footprint "hyperdrc:DMX" (layer "F.Cu") (uuid "%s") (at 104 5 0)\n'
          '\t\t(property "Reference" "DMX" (at 0 3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))\n'
          '\t\t(attr allow_missing_courtyard)\n'
          '\t\t(pad "1" smd rect (at 1 1) (size 0.12 0.12) (layers "F.Cu" "F.Mask") (uuid "%s"))\n'
          '\t)' % (b.uuid(), b.uuid(), b.uuid()))
    return b


BOARDS += [area_courtyards, rounded_slots, area_hairlines, zone_query_order, zone_query_severity, zone_query_layers, zone_query_marker]
BOARDS += [edge_markers, assembly_rules, arc_rect_limits, creep_arc_notch, empty_rule_name, field_overbars_old, field_overbars_at, thin_courtyards, thin_courtyards_multi]
BOARDS += [length_terminals, legacy_net_ties, legacy_module, user_layer_zones]
BOARDS += [legacy_nets, legacy_teardrop, copper_curves, rule_fields, rule_fields_old, component_classes, class_exclusions]


def arc_chord_shorts():
    """A short arc with an off-centre middle point is straight to KiCad's 1 nm tolerance."""
    b = Board("arc_chord_shorts").outline(-2, -6, 15, 5)
    # Anchor both nets with pads so propagation cannot change either net at a short.
    for i, offset in enumerate((0, 0.075, 0.125)):
        x = 5 * i
        a, s = f"A{i}", f"S{i}"
        b.arc((x, 0), (x + 0.003, 0.000001), (x + 0.5, 0), 0.1, "F.Cu", a)
        smd_pad(b, f"P{i}", x, 0, 0.04, 0.04, a, shape="circle")
        b.track(x + 0.4, -1, x + 0.4, -offset, 0.1, "F.Cu", s)
        smd_pad(b, f"Q{i}", x + 0.4, -1, 0.1, 0.1, s, shape="circle")
    return b


def creep_round_board():
    """The curve is written against the direction of travel round the cutout."""
    b = creep_board("creep_round_board", HV_RULE, outline=None)
    edge_circle(b, 10, 10, 9)
    stroke = '(stroke (width 0.05) (type default)) (layer "Edge.Cuts")'
    b.raw(f'\t(gr_line (start 10 9) (end 10 11) {stroke} (uuid "{b.uuid()}"))')
    b.raw(f'\t(gr_curve (pts (xy 10 9) (xy 11 9) (xy 11 11) (xy 10 11)) {stroke} (uuid "{b.uuid()}"))')
    smd_pad(b, "P1", 8, 9, 1, 1, "HV", shape="circle")
    smd_pad(b, "P2", 12, 9, 1, 1, "LV", shape="circle")
    return b


def creep_wall_paths():
    """Two faces, a blocked route to the board edge and a rectangular pad crossing two rims."""
    b = creep_board("creep_wall_paths", HV_RULE.replace("6mm", "7mm"), outline=(0, 0, 30, 20))
    smd_pad(b, "P1", 6, 3, 1, 1, "HV1", shape="circle")
    smd_pad(b, "P2", 6, 1, 1, 1, "LV1", layer="B")
    smd_pad(b, "P3", 10, 3, 1, 1, "LV2")
    edge_circle(b, 6, 1.5, 0.5)
    edge_circle(b, 8, 3, 0.5)
    smd_pad(b, "P4", 20, 0.5, 2, 2, "HV2")
    smd_pad(b, "P5", 20, 1, 1, 1, "LV3", layer="B")
    edge_circle(b, 21.1, 1.5, 0.6)
    return b


def glyph_triangle():
    """A 1 nm inset makes the triangular hole touch all four sides of the outer square."""
    b = Board("glyph_triangle",
              dru='(version 1)\n(rule glyph (layer "F.Fab") (constraint text_thickness (min 0.000002mm)))\n')
    b.outline(0, 0, 40, 20)
    square = "(pts (xy 5 5) (xy 6 5) (xy 6 6) (xy 5 6))"
    triangle = "(pts (xy 5.000002 5.999998) (xy 5.999998 5.28) (xy 5.77 5.000002))"
    b.raw(f'\t(gr_text_box "O" (start 4 4) (end 10 10) (layer "F.Fab") (uuid "{b.uuid()}") '
          '(effects (font (face "FreeMono") (size 1 1) (thickness 0.2))) '
          f'(render_cache "O" 0 (polygon {square} {triangle})))')
    return b


def netclass_braces():
    """Distinguish a repeated literal brace from a possessive quantifier in a net class pattern."""
    b = Board("netclass_braces", severities={"via_dangling": "ignore"},
              classes=[{"name": "Strong", "priority": 1, "clearance": 0.39}])
    # A leading character class keeps KiCad from parsing the braces as a bus group.
    b.project_patterns = [{"netclass": "Strong", "pattern": p}
                          for p in (r"[A]\{2,3}+", r"[B]\{4}+", r"[C]\{x}+",
                                    r"(?:D)(?=P)P[[]1\]", r"(C)(L)(K)(_)(D)(I)(V)([0-9])\8")]
    b.outline(-5, -5, 45, 10)
    for i, name in enumerate(("A{2,3}", "A{2,3}}", "B{4}", "B{5}", "C{x}", "C{y}", "DP[1]", "CLK_DIV33", "CLK_DIV32")):
        b.via(5 * i, 0, 0.6, 0.3, name)
        b.via(5 * i + 0.91, 0, 0.6, 0.3, f"Z{i}")
    return b


BOARDS += [class_assertions, arc_chord_shorts, creep_round_board, creep_wall_paths, glyph_triangle, netclass_braces,
           text_box_rotation]


def main():
    for make in BOARDS:
        make().write()
    creep_zones_board()
    copper_graphics().write()
    copper_graphics_parity().write()
    area_rules().write()
    zones_board()
    keepouts_board()


if __name__ == "__main__":
    main()
