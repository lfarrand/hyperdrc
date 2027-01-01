#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Randomised parity against KiCad (docs/PLAN.md, item 3).

The fixture boards in tests/kicad only prove what they contain. This generates small valid
boards from a seed, checks each with hyperdrc and with kicad-cli, and compares the findings
exactly as tools/bench.py does (same scope, same matching, KiCad's own unreported overlaps set
aside). Geometry is placed near thresholds on purpose: gaps at a rule plus or minus 0.4 and
0.6 µm (KiCad's DRC epsilon is 0.5 µm), touching, coincident and zero length.

  python3 tools/parity_fuzz.py gen 17 --out case17          # write the board of seed 17
  python3 tools/parity_fuzz.py corpus --out fuzz/corpus     # small boards for the reader's fuzz target
  python3 tools/parity_fuzz.py run --hyperdrc build/hyperdrc --seeds 0:200 --jobs 4 \\
      --out fuzz-out --json fuzz.json                        # check seeds 0 to 199
  python3 tools/parity_fuzz.py run --hyperdrc build/hyperdrc --seed-file tools/parity_seeds.json
  python3 tools/parity_fuzz.py issue --summary fuzz.json --repo lfarrand/hyperdrc \\
      --run-url URL                                          # open or update the mismatch issue

A board is 2, 4 or 6 copper layers with a rectangular or round-cornered outline and a round
cutout or not, tracks, arcs drawn both ways, through, blind, buried and micro vias, backdrilled
and post-machined vias and pads, footprints
with every pad shape at any rotation on either side (custom pads with arcs among them), graphics
of every shape on copper layers (on the board and in footprints, net ties among them), copper
pours that KiCad fills and saves first (kicad-cli --refill-zones --save-board; both checkers
then read the saved board), pairs of pours whose outlines overlap, touch or just miss, outlines
that are open, cross themselves or nearly don't, text on
Edge.Cuts, rule areas, groups, sheets, net classes and board minimums in the project, and custom
rules drawn from the grammar hyperdrc supports. About a third of the boards include a schematic.
The generator also tests track angles and segment lengths on about 40% of the boards,
assertions on about 40%, items on disabled copper layers on about one board in seven, and
faulty padstacks, footprint types and net ties on most boards without pours.
It adds a via count rule to one board in eight.
On each board it joins copper of one net end to end through tracks, arcs, pads, vias and zones,
or almost (what dangles).
About one board in four has a minimum groove width, with
narrow cutouts, holes and slots between copper of two nets; both checkers then use the width
(bench.groove_width).

Half the boards also have groups of footprints with courtyards below the board: good, open,
crossing and missing ones, near a threshold. Every project sets track_not_centered_on_via to
"error", because KiCad ignores it by default.

`run` fails (exit 1) on a missed or extra finding, a severity difference, a checker failure,
or an incomplete check. HyperDRC must report a complete check even with findings and exit 2.
Each failing seed is shrunk: items, then
custom rules, then schematic symbols, are deleted while the same mismatch persists, and the original and the minimal
board go to <out>/seed-<N>/ with what was found. A mismatch listed in
tools/parity_fuzz_ignore.json (a documented KiCad nondeterminism, with its reason) is reported
and does not fail the run: for "kicad_varies", KiCad checks the same file again from folders of
other name lengths and with other allocator settings, and one of its reports must agree in full
with hyperdrc's one report on the original file (hyperdrc is not run again).
--time-limit S stops starting new seeds after S seconds and fails the run: a time-boxed run
never passes with fewer seeds than it was asked for.

`issue` keeps one open GitHub issue (label parity-fuzz) for mismatches found by the nightly
run: opened when there is none, its body replaced and a comment added when there is, never a
second one. Each failed run adds the seeds in the format of tools/parity_seeds.json.
Confirm the cause before you add an entry to the file. A clean run makes no change.
The issue command needs GITHUB_TOKEN.
"""
import argparse
import concurrent.futures
import copy
from datetime import date, datetime, timezone
import json
import math
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import uuid

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench  # noqa: E402
import schematic  # noqa: E402
import rule_parity  # noqa: E402

NAMESPACE = uuid.UUID("2b7d8a52-55f1-4d0c-9c1e-5a3f8f0d4e61")
EPS_NM = 500                                   # KiCad's DRCEpsilon
DELTAS_NM = [-600, -400, 0, 400, 600]          # around a threshold: either side of the epsilon
TOUCH_NM = [0, 0, -1, 1, -EPS_NM, EPS_NM]
HERE = os.path.dirname(os.path.abspath(__file__))
IGNORE_FILE = os.path.join(HERE, "parity_fuzz_ignore.json")
ISSUE_LABEL = "parity-fuzz"
ALL = object()                                 # Case.write: all the symbols of the case


def mm(nm):
    """nm (int) as a millimetre string, exact to the nanometre (KiCad's internal unit)."""
    nm = int(round(nm))
    s = "-" if nm < 0 else ""
    nm = abs(nm)
    whole, frac = divmod(nm, 1000000)
    return "%s%d" % (s, whole) if frac == 0 else ("%s%d.%06d" % (s, whole, frac)).rstrip("0")


def nm(v):
    """Millimetres (float) as whole nm."""
    return int(round(v * 1e6))


def rot(x, y, a):
    """(x, y) turned by a radians about the origin."""
    c, s = math.cos(a), math.sin(a)
    return x * c - y * s, x * s + y * c


# ---------------------------------------------------------------------------------------------
# The board

TRACK_ITEM = re.compile(r'\t\(segment \(start (\S+) (\S+)\) \(end (\S+) (\S+)\) .*\(uuid "([^"]+)"\)\)$')
VIA_ITEM = re.compile(r'\t\(via( \w+)? \(at (\S+) (\S+)\) .*\(uuid "([^"]+)"\)\)$')


class Case:
    """A generated board: its items (one top-level s-expression each), nets, project rules, net
    classes and custom rules. Uuids come from the seed and a counter, so a seed always gives
    the same text."""

    def __init__(self, seed, inner):
        self.seed = seed
        self.inner = inner
        self.name = "fuzz%d" % seed
        self.nets = [""]
        self.items = []
        self.dru = []                 # custom rules, one string each
        self.mask_min_width = 0
        self.n = 0
        self.rules = {}
        self.classes = []
        self.patterns = []
        self.default_class = {}
        self.generate_exclusions = True
        self.class_assignments = []   # the project's component class assignments
        self.profiles = []
        self.zones = False
        self.fixed = 0                # leading items (the board's outline) the shrinker keeps
        self.symbols = None           # the schematic's (tools/schematic.py), or None without one
        self.severities = {}
        self.paste = False            # list the paste layers

    def uuid(self):
        self.n += 1
        return str(uuid.uuid5(NAMESPACE, "%d/%d" % (self.seed, self.n)))

    def net(self, name):
        if not name:
            return 0
        if name not in self.nets:
            self.nets.append(name)
        return self.nets.index(name)

    def copper(self):
        return ["F.Cu"] + ["In%d.Cu" % i for i in range(1, self.inner + 1)] + ["B.Cu"]

    def add(self, text):
        self.items.append(text)

    def pcb(self, items=None):
        items = self.items if items is None else items
        cu = self.copper()
        ids = [0] + [4 + 2 * (i - 1) for i in range(1, self.inner + 1)] + [2]
        layers = "\n".join('\t\t(%d "%s" signal)' % (i, n) for i, n in zip(ids, cu))
        layers += ('\n\t\t(5 "F.SilkS" user "F.Silkscreen")\n\t\t(7 "B.SilkS" user "B.Silkscreen")'
                   '\n\t\t(1 "F.Mask" user)\n\t\t(3 "B.Mask" user)\n\t\t(25 "Edge.Cuts" user)'
                   '\n\t\t(31 "F.CrtYd" user "F.Courtyard")\n\t\t(29 "B.CrtYd" user "B.Courtyard")'
                   '\n\t\t(35 "F.Fab" user)\n\t\t(33 "B.Fab" user)')
        if self.paste:
            layers += '\n\t\t(13 "F.Paste" user)\n\t\t(15 "B.Paste" user)'
        if any("render_cache" in item for item in items):
            layers += '\n\t\t(39 "User.1" user)'
        nets = "\n".join('\t(net %d "%s")' % (i, n) for i, n in enumerate(self.nets))
        setup = "\t\t(pad_to_mask_clearance 0)"
        if self.mask_min_width > 0:
            setup += "\n\t\t(solder_mask_min_width %s)" % mm(self.mask_min_width)
        return ('(kicad_pcb\n\t(version 20241229)\n\t(generator "hyperdrc-parity-fuzz")\n\t(generator_version "9.0")\n'
                '\t(general\n\t\t(thickness 1.6)\n\t\t(legacy_teardrops no)\n\t)\n\t(paper "A4")\n'
                '\t(layers\n%s\n\t)\n\t(setup\n%s\n\t)\n%s\n%s\n)\n') % (
                    layers, setup, nets, "\n".join(items))

    def project(self):
        default = {"name": "Default", "clearance": 0.2, "track_width": 0.2, "via_diameter": 0.6, "via_drill": 0.3,
                   "microvia_diameter": 0.3, "microvia_drill": 0.1, "diff_pair_gap": 0.25, "diff_pair_width": 0.2,
                   "priority": 2147483647}
        default.update(self.default_class)
        default = {k: v for k, v in default.items() if v is not None}      # None: the class doesn't set it
        ns = {"classes": [default] + self.classes, "meta": {"version": 4}}
        if self.patterns:
            ns["netclass_patterns"] = self.patterns
        severities = {"track_not_centered_on_via": "error"}
        severities.update(self.severities)
        settings = {"rules": self.rules, "rule_severities": severities}
        if self.generate_exclusions:
            settings["drc_exclusions"] = self.exclusions()
        project = {"board": {"design_settings": settings}, "meta": {"filename": self.name + ".kicad_pro", "version": 3},
                   "net_settings": ns}
        if self.class_assignments:
            project["component_class_settings"] = {"assignments": self.class_assignments, "meta": {"version": 0},
                                                   "sheet_component_classes": {"enabled": False}}
        if self.profiles:
            ns["meta"]["version"] = 5
            project["tuning_profiles"] = {"meta": {"version": 0}, "tuning_profiles_impedance_geometric": self.profiles}
        return project

    def exclusions(self):
        """DRC exclusions for findings that the board can have, where KiCad's marker is at a place that
        the items give: the middle of a straight track, the centre of a via, and the centre of the first
        of two vias for their holes. A third of them are 1 nm away and match nothing. From a random
        stream of their own, so that they change no board."""
        r = random.Random("exclusions/%d" % self.seed)
        nil = "00000000-0000-0000-0000-000000000000"
        out, vias = [], []

        def exclude(kinds, x, y, main, aux=nil):
            for kind in kinds:
                if r.random() < 0.5:
                    text = "%s|%d|%d|%s|%s" % (kind, x + (r.random() < 1 / 3), y, main, aux)
                    out.append(r.choice([text, [text, ""], [text, "note %d" % len(out)]]))

        def half(v):
            return (abs(v) + 1) // 2 * (1 if v > 0 else -1)

        for item in self.items:
            m = TRACK_ITEM.match(item)
            if m:
                x0, y0, x1, y1 = (round(float(v) * 1e6) for v in m.groups()[:4])
                exclude(["track_width", "track_segment_length"], half(x0 + x1), half(y0 + y1), m[5])
            m = VIA_ITEM.match(item)
            if m:
                x, y, uid = round(float(m[2]) * 1e6), round(float(m[3]) * 1e6), m[4]
                exclude(["annular_width", "microvia_drill_out_of_range" if m[1] == " micro" else "drill_out_of_range"], x, y, uid)
                for micro, vx, vy, other in vias:
                    if (x - vx) ** 2 + (y - vy) ** 2 < 1500000 ** 2 and not micro:
                        exclude(["hole_to_hole"], vx, vy, *sorted((other, uid)))
                vias.append((m[1] == " micro", x, y, uid))
        return out

    def dru_text(self, rules=None):
        rules = self.dru if rules is None else rules
        return "(version 1)\n" + "".join(r + "\n" for r in rules) if rules else ""

    def schematic_text(self, symbols):
        """The schematic's text. Its uuids are counted apart, so every write gives the same ones."""
        ids = iter(range(1, 1 << 30))
        return schematic.schematic(self.name, symbols, lambda: str(uuid.uuid5(NAMESPACE, "%d/schematic/%d" % (
            self.seed, next(ids)))))

    def write(self, folder, items=None, rules=None, symbols=ALL):
        """Writes <name>.kicad_pcb, .kicad_pro and (if there are custom rules) .kicad_dru and (if
        there are symbols, even an empty list) .kicad_sch into folder; returns the board's path."""
        os.makedirs(folder, exist_ok=True)
        base = os.path.join(folder, self.name)
        with open(base + ".kicad_pcb", "w", encoding="utf-8", newline="\n") as f:
            f.write(self.pcb(items))
        with open(base + ".kicad_pro", "w", encoding="utf-8", newline="\n") as f:
            json.dump(self.project(), f, indent=2)
            f.write("\n")
        dru = self.dru_text(rules)
        if dru:
            with open(base + ".kicad_dru", "w", encoding="utf-8", newline="\n") as f:
                f.write(dru)
        elif os.path.exists(base + ".kicad_dru"):
            os.remove(base + ".kicad_dru")
        symbols = self.symbols if symbols is ALL else symbols
        if symbols is not None:
            with open(base + ".kicad_sch", "w", encoding="utf-8", newline="\n") as f:
                f.write(self.schematic_text(symbols))
        elif os.path.exists(base + ".kicad_sch"):
            os.remove(base + ".kicad_sch")
        return base + ".kicad_pcb"


# ---------------------------------------------------------------------------------------------
# Generator

class Gen:
    """Builds one Case from a seed. All lengths are in nm."""

    W, H, CELL = 80000000, 60000000, 10000000

    def __init__(self, seed):
        self.r = random.Random(seed)
        self.c = Case(seed, self.r.choice([0, 2, 4]))
        self.netnames = ["N1", "N2", "N3", "N4", "HV1", "HV2", "LV1", "D_P", "D_N", ""]
        self.targets = {"clearance": [], "hole_clearance": [], "edge_clearance": [], "hole_to_hole": [],
                        "track_width": [], "via_diameter": [], "hole_size": [], "annular_width": []}
        self.areas = []           # names of rule areas, for intersectsArea()
        self.creepage = False     # the board has creepage rules (creepage_rules())
        self.extended = True
        self.arc_margin = 0
        self.pair = None          # the clearance (nm) that its rules on pairs ask for (pair_rules())
        self.graphic_arc = False
        self.flat_fp_rect = False
        self.shape = None         # a generator of its own when the board has track shape rules (shape_rules())
        self.mixed_joint = False
        self.class_r = None       # draws the footprints' component classes, on boards that have them
        self.parts = []           # (index of the item, reference, [(pad number, net)]) of each footprint
        self.reserve_for_pads = False  # KiCad rewrites faulty pads when it refills zones
        self.off = []             # copper layers the board does not use, during disabled_layers()
        self.cells = [(x, y) for x in range(self.W // self.CELL) for y in range(self.H // self.CELL)]
        self.r.shuffle(self.cells)
        self.overflow_bores = 0

    # -- helpers --
    def pick(self, seq):
        return self.r.choice(seq)

    def layer(self):
        if self.off:
            return self.pick(self.off + self.off + self.c.copper())
        return self.pick(self.c.copper())

    def nets2(self):
        """Two net names, usually different; sometimes the same or without a net."""
        a = self.pick(self.netnames)
        b = self.pick([n for n in self.netnames if n != a]) if self.r.random() < 0.85 else a
        return a, b

    def width(self):
        return self.pick([100000, 120000, 150000, 200000, 250000, 300000])

    def gap(self, kind="clearance", turned=False):
        """Use the full minimum for creepage and the reduced minimum for drills.
        Keep the same number of random choices for the 13 hole seeds from item 22."""
        if turned and (self.creepage or kind == "hole_to_hole"):
            return self.boundary_gap(kind)
        roll = self.r.random()
        if roll < 0.7:
            deltas = [-1, 0, 1, 400, 600] if self.creepage and kind == "clearance" else DELTAS_NM
            if kind == "hole_to_hole":
                deltas = [-EPS_NM - 1, -EPS_NM, -EPS_NM + 1, 0, 600]
            return self.pick(self.targets.get(kind) or [200000]) + self.pick(deltas)
        if roll < 0.85:
            return self.pick(TOUCH_NM)
        return self.r.randint(-200000, 400000)

    def boundary_gap(self, kind="clearance"):
        """Test contact and the effective limit. Keep four choices for old seeds."""
        roll = self.r.random()
        if roll < 0.7:
            value = self.pick(self.targets[kind])
            if self.creepage and kind == "clearance":
                return value + self.pick([-1, 0, 1, -EPS_NM])
            return max(0, value - EPS_NM) + self.pick([-1, 0, 1, EPS_NM])
        if roll < 0.85:
            return self.pick([-1, 0, -EPS_NM, 1])
        return self.r.randint(-200000, 400000)

    def cell(self):
        if not self.cells:
            return (self.r.randint(5000000, self.W - 5000000), self.r.randint(5000000, self.H - 5000000))
        cx, cy = self.cells.pop()
        return (cx * self.CELL + self.CELL // 2, cy * self.CELL + self.CELL // 2)

    def angle(self):
        return self.pick([0.0, math.pi / 2, math.pi, -math.pi / 2, self.r.uniform(-math.pi, math.pi)])

    @staticmethod
    def axis(a):
        """Whether an angle from angle() keeps geometry on the axes."""
        return a in (0.0, math.pi / 2, math.pi, -math.pi / 2)

    @staticmethod
    def nearest_axis(a):
        """The axis angle nearest to a, for collinear tracks whose dot product near 1 would
        otherwise depend on whether KiCad's compiler contracts multiply-add (ARM FMA)."""
        return (0.0, math.pi / 2, math.pi, -math.pi / 2)[round(a / (math.pi / 2)) % 4]

    # -- items --
    def track(self, p, q, w, layer, net):
        self.c.add('\t(segment (start %s %s) (end %s %s) (width %s) (layer "%s") (net %d) (uuid "%s"))' % (
            mm(p[0]), mm(p[1]), mm(q[0]), mm(q[1]), mm(w), layer, self.c.net(net), self.c.uuid()))

    def arc(self, s, m, e, w, layer, net):
        self.c.add('\t(arc (start %s %s) (mid %s %s) (end %s %s) (width %s) (layer "%s") (net %d) (uuid "%s"))' % (
            mm(s[0]), mm(s[1]), mm(m[0]), mm(m[1]), mm(e[0]), mm(e[1]), mm(w), layer, self.c.net(net), self.c.uuid()))

    def via(self, p, size, drill, net, kind=None, machining="", extra=""):
        """kind: None (through), 'blind', 'buried' or 'micro', with layers to suit."""
        cu = self.c.copper()
        if self.off:
            layers, word = self.off_pair(kind), " " + kind if kind else ""
        elif kind is None or self.c.inner == 0:
            layers, word = (cu[0], cu[-1]), ""
        elif kind == "micro":
            layers, word = self.pick([(cu[0], cu[1]), (cu[-2], cu[-1])]), " micro"
        elif kind == "blind":
            k = self.r.randint(1, len(cu) - 2)
            layers, word = self.pick([(cu[0], cu[k]), (cu[k], cu[-1])]), " blind"
        else:
            a = self.r.randint(1, len(cu) - 3)
            layers, word = (cu[a], cu[self.r.randint(a + 1, len(cu) - 2)]), " buried"
        self.c.add('\t(via%s (at %s %s) (size %s) (drill %s)%s (layers "%s" "%s")%s (net %d) (uuid "%s"))' % (
            word, mm(p[0]), mm(p[1]), mm(size), mm(drill), machining, layers[0], layers[1], extra, self.c.net(net), self.c.uuid()))

    def off_pair(self, kind):
        """The two layers of a via with at least one end on a layer the board does not use, in
        either order. KiCad takes F.Cu and B.Cu for a through via (None) whatever the file says."""
        cu, off = self.c.copper(), self.pick(self.off)
        pair = [off, self.pick([cu[0], cu[-1]] if kind in (None, "micro") else cu + [x for x in self.off if x != off])]
        self.r.shuffle(pair)
        return tuple(pair)

    def via_kind(self):
        if self.off:
            return self.pick([None, "blind", "blind", "buried", "buried", "micro"])
        return self.pick([None, None, None, "blind", "buried", "micro"])

    def via_dims(self, kind):
        if kind == "micro":
            return self.pick([200000, 250000, 300000]), self.pick([100000, 120000])
        return self.pick([450000, 500000, 600000, 800000]), self.pick([200000, 250000, 300000, 400000])

    def pad_body(self, shape, size, side, net, kind="smd", drill=None, rot_deg=0.0, extra=""):
        layers = '"%s.Cu" "%s.Mask"' % (side, side) if kind == "smd" else '"*.Cu" "*.Mask"'
        body = '(size %s %s)' % (mm(size[0]), mm(size[1]))
        if drill:
            body += ' (drill %s)' % drill
        body += ' (layers %s)' % layers
        if shape == "roundrect":
            body += ' (roundrect_rratio %s)' % self.pick(["0.1", "0.25", "0.5"])
        elif shape == "trapezoid":
            body += ' (rect_delta %s %s)' % self.pick([("0.2", "0"), ("0", "0.2"), ("-0.15", "0")])
        if extra:
            body += " " + extra
        if net:
            body += ' (net %d "%s")' % (self.c.net(net), net)
        return body

    def footprint(self, ref, p, angle_deg, back, pads, extra=""):
        """pads: (number, kind, shape, (local x, local y) nm, local angle, body)."""
        side = "B" if back else "F"
        out = ['\t(footprint "fuzz:%s" (layer "%s.Cu") (uuid "%s") (at %s %s %s)' % (
            ref, side, self.c.uuid(), mm(p[0]), mm(p[1]), fmt_angle(angle_deg)),
               '\t\t(property "Reference" "%s" (at 0 -3 0) (layer "%s.SilkS") (uuid "%s") (effects (font (size 1 1))))'
               % (ref, side, self.c.uuid())]
        # Keep-upright labels do not turn or mirror with the board. The
        # transformation suite hides the automatic reference on each part.
        if not self.extended:
            out[-1] = out[-1][:-1] + " (hide yes))"
        if self.class_r:
            names = self.class_r.sample(self.CLASS_NAMES, self.class_r.choice([0, 1, 1, 2]))
            if names:
                extra += "(component_classes %s)" % " ".join('(class "%s")' % x for x in names)
        if extra:
            out.append("\t\t" + extra)
        for number, kind, shape, (px, py), local, body in pads:
            out.append('\t\t(pad "%s" %s %s (at %s %s %s) %s (uuid "%s"))' % (
                number, kind, shape, mm(px), mm(py), fmt_angle((angle_deg + local) % 360), body, self.c.uuid()))
        out.append("\t)")
        self.parts.append((len(self.c.items), ref, [(number, "".join(re.findall(r'\(net \d+ "([^"]*)"\)', body)))
                                                    for number, _, _, _, _, body in pads]))
        self.c.add("\n".join(out))

    # -- project and rules --
    def project(self):
        r = self.r
        rules = {"min_clearance": self.pick([0.0, 0.0, 0.1, 0.15]),
                 "min_track_width": self.pick([0.0, 0.1, 0.15]),
                 "min_via_diameter": self.pick([0.0, 0.4, 0.5]),
                 "min_through_hole_diameter": self.pick([0.0, 0.2, 0.3]),
                 "min_via_annular_width": self.pick([0.0, 0.1, 0.13]),
                 "min_hole_to_hole": self.pick([0.0, 0.25, 0.3]),
                 "min_hole_clearance": self.pick([0.0, 0.2, 0.25]),
                 "min_copper_edge_clearance": self.pick([0.0, 0.3, 0.5]),
                 "min_microvia_diameter": self.pick([0.2, 0.25]),
                 "min_microvia_drill": self.pick([0.1, 0.12])}
        self.c.rules = rules
        dflt = self.pick([0.1, 0.15, 0.2])
        self.c.default_class = {"clearance": dflt, "microvia_diameter": rules["min_microvia_diameter"],
                                "microvia_drill": rules["min_microvia_drill"], "diff_pair_gap": self.pick([0.1, 0.15])}
        self.c.classes = [{"name": "HV", "clearance": self.pick([0.3, 0.45, 0.6]), "priority": 0},
                          {"name": "LV", "clearance": self.pick([0.08, 0.12]), "priority": 1}]
        self.c.patterns = [{"netclass": "HV", "pattern": "HV*"}, {"netclass": "LV", "pattern": "LV*"}]
        self.targets["clearance"] += [nm(dflt), nm(rules["min_clearance"]), nm(self.c.classes[0]["clearance"]),
                                      nm(self.c.classes[1]["clearance"]), nm(self.c.default_class["diff_pair_gap"])]
        self.targets["hole_clearance"].append(nm(rules["min_hole_clearance"]))
        self.targets["edge_clearance"].append(nm(rules["min_copper_edge_clearance"]))
        self.targets["hole_to_hole"].append(nm(rules["min_hole_to_hole"]))
        self.targets["track_width"].append(nm(rules["min_track_width"]))
        self.targets["via_diameter"] += [nm(rules["min_via_diameter"]), nm(rules["min_microvia_diameter"])]
        self.targets["hole_size"] += [nm(rules["min_through_hole_diameter"]), nm(rules["min_microvia_drill"])]
        self.targets["annular_width"].append(nm(rules["min_via_annular_width"]))
        for _ in range(r.randint(0, 5)):
            self.custom_rule()
        if self.extended:
            self.component_class_rules()
        self.creepage_rules()

    CLASS_NAMES = ["alpha", "beta", "Gamma"]

    def component_class_rules(self):
        """Component classes on about a third of the boards: classes in the footprints, classes that
        the project assigns, and rules that use them. The rules ask distances that the board's
        gaps are placed around already. Like the creepage rules, they have a generator of their
        own, so the items of each board are what they were before."""
        r = random.Random(self.c.seed * 2654435761 + 67)
        if r.random() >= 0.35:
            return
        self.class_r = r
        for _ in range(r.randint(0, 3)):
            pool = {"REFERENCE": ["P*", "P1*,Q*", "q*", "P2, P3"], "FOOTPRINT": ["fuzz:P*", "fuzz:q*"], "SIDE": ["Front", "Back", "Any"],
                    "ROTATION": ["0", "90", "180", "-90", "270", "45", "Any"],
                    "SHEET_NAME": ["/power", "/power/*", "/"],
                    "CUSTOM": ["A.Reference != 'P*'", "A.Orientation > 0 deg", "A.Layer == 'B.Cu' || A.Type == 'Pad'",
                               "A.memberOfGroup('*')", "A.memberOfSheetOrChildren('/power')"]}
            kinds = r.sample(sorted(pool), r.choice([0, 1, 1, 2]))
            self.c.class_assignments.append({"component_class": r.choice(self.CLASS_NAMES + ["delta"]), "conditions_operator": r.choice(["ALL", "ANY"]),
                                             "conditions": {k: {"primary": r.choice(pool[k])} for k in sorted(kinds)} or None})
        near = sorted({t for t in self.targets["clearance"] if t > 0})
        for _ in range(r.randint(1, 3)):
            n = len(self.c.dru) + 1
            c = r.choice(self.CLASS_NAMES + ["delta"])
            cond = r.choice(["A.hasComponentClass('%s')" % c, "A.ComponentClass == '%s'" % c, "A.ComponentClass != '%s'" % c,
                             "A.ComponentClass == '*a,*'", "A.ComponentClass == ''", "A.ComponentClass == B.ComponentClass",
                             "A.ComponentClass != B.ComponentClass", "A.memberOfFootprint('${Class:%s}')" % c,
                             "A.hasComponentClass('%s') && B.Type == 'Track'" % c])
            kind = r.choice(["clearance", "clearance", "hole_clearance"])
            self.c.dru.append('(rule k%d (condition "%s") (constraint %s (min %smm)))' % (n, cond, kind, mm(r.choice(near))))

    def creepage_rules(self):
        """Creepage rules on about a third of the boards, each asking a distance that the board's
        gaps are placed around already (a clearance threshold), so pairs fall just either side
        of it. Drawn from a generator of their own, after the other rules, so the other boards
        are what they were before creepage was generated."""
        r = random.Random(self.c.seed * 2654435761 + 15)
        self.creepage = r.random() < 0.35
        if not self.creepage:
            return
        near = sorted({t for t in self.targets["clearance"] if t > 0})
        for _ in range(r.randint(1, 2)):
            n = len(self.c.dru) + 1
            v = r.choice(near + [1000000, 3000000])
            layer = r.choice(["", "", "", '(layer outer) ', '(layer inner) ', '(layer "F.Cu") ', '(layer "B.Cu") '])
            sev = r.choice(["", "", "", "(severity warning) "])
            net = r.choice([x for x in self.netnames if x])
            cond = r.choice(["", "", "A.NetClass == 'HV'", "A.NetClass == 'HV' || B.NetClass == 'HV'", "A.NetName == '%s'" % net,
                             "A.NetName == 'N*'", "A.NetClass == 'LV' && B.NetClass == 'LV'", "A.Net != B.Net",
                             "A.Type == 'Pad'", "A.Type == 'Track' && B.Type == 'Track'"])
            body = "(min %smm)" % mm(v) if r.random() < 0.9 else "(max %smm)" % mm(v)
            self.c.dru.append('(rule c%d %s%s%s(constraint creepage %s))' % (
                n, sev, layer, '(condition "%s") ' % cond if cond else "", body))

    # Angles that shape_rules() asks for, and lengths in nm.
    ANGLES = [30, 45, 60, 89, 90, 91, 120, 135, 150, 179, 180]
    LENGTHS = [300000, 500000, 1000000, 2000000, 2500000]

    def shape_rules(self):
        """Rules for the angle between tracks and the length of a track on about 40 % of the boards,
        and motifs for them (m_joint, m_length). Drawn from a generator of their own, after
        everything else, so the other items and rules are what they were before."""
        r = random.Random(self.c.seed * 2654435761 + 53)
        if r.random() >= 0.4:
            return
        self.shape = r
        nets = [x for x in self.netnames if x]
        for kind in ["track_angle"] * r.randint(1, 2) + ["track_segment_length"] * r.randint(1, 2):
            layer = r.choice(["", "", "", '(layer outer) ', '(layer "F.Cu") '])
            sev = r.choice(["", "", "", "", "(severity warning) ", "(severity ignore) "])
            cond = r.choice(["", "", "", "A.NetName == '%s'" % r.choice(nets), "A.NetClass == 'HV'", "A.Type == 'Track'",
                             "A.NetName == 'N*' && B.NetName == 'N*'" if kind == "track_angle" else "A.NetName == 'N*'"])
            if kind == "track_angle":
                lo, hi = "%d" % r.choice(self.ANGLES), "%d" % r.choice(self.ANGLES)
            else:
                lo, hi = "%smm" % mm(r.choice(self.LENGTHS)), "%smm" % mm(r.choice(self.LENGTHS))
            body = r.choice(["(min %s)" % lo, "(min %s)" % lo, "(max %s)" % hi, "(min %s) (max %s)" % (lo, hi)])
            self.c.dru.append('(rule s%d %s%s%s(constraint %s %s))' % (
                len(self.c.dru) + 1, sev, layer, '(condition "%s") ' % cond if cond else "", kind, body))
        for _ in range(r.randint(3, 8)):
            (self.m_joint if r.random() < 0.7 else self.m_length)()

    def m_joint(self):
        """Two tracks that meet: at their ends, at the end of one, or crossing; the angle is a multiple
        of 45 degrees to the nanometre, or near a limit, or any. An exact tie at another angle is
        left out: KiCad's own answer there depends on how its compiler rounds. The joint may be
        near the edge of a pad, on the pad's layer or not, for KiCad reports none in a pad."""
        r = self.shape
        x, y = self.cell()
        lay, net = r.choice(self.c.copper()), r.choice(self.netnames)
        other = net if r.random() < 0.9 else r.choice(self.netnames)
        # Keep one mixed joint (103941488). With two, KiCad must pick both
        # nets the same way in one run (104085100). A nearby pad can miss
        # the tracks, so count the joint even when we draw a pad later.
        if self.mixed_joint:
            other = self.padless_net2(net, other, True)
        elif net and other and net != other:
            self.mixed_joint = True
        grid = [(1, 0), (1, 1), (0, 1), (-1, 1), (-1, 0), (-1, -1), (0, -1), (1, -1)]
        how = r.choice(["grid", "grid", "near", "any"])
        L = r.choice([400000, 800000, 1500000])
        if how == "grid":
            u, v = r.choice(grid), r.choice(grid)
            a, b = (u[0] * L, u[1] * L), (v[0] * L, v[1] * L)
        else:
            t = r.uniform(-math.pi, math.pi)
            turn = math.radians(r.choice(self.ANGLES[:-2]) + r.choice([-0.01, 0.01])) if how == "near" else r.uniform(0.1, 3.0)
            t2 = t + r.choice([-1, 1]) * turn
            a, b = rot(L, 0, t), rot(L, 0, t2)
        kind = r.choice(["ends", "ends", "ends", "tee", "cross", "arc", "flat"])
        p = (x, y)
        ends = [((x + a[0], y + a[1]), p), (p, (x + b[0], y + b[1]))]
        if kind in ("tee", "cross"):    # the first track goes on past the joint, or both do
            k = r.choice([1, 0.5])
            ends[0] = (ends[0][0], (x - k * a[0], y - k * a[1]))
        if kind == "cross":
            ends[1] = ((x - b[0], y - b[1]), ends[1][1])
        w = r.choice([100000, 150000, 200000])
        for first, (s, e), n in zip((True, False), ends, (net, other)):
            if r.random() < 0.5:
                s, e = e, s
            if kind == "flat" and first:   # an arc of three points in a line: a straight track to KiCad
                self.arc(s, ((s[0] + e[0]) / 2, (s[1] + e[1]) / 2), e, w, lay, n)
            elif kind == "arc" and first:
                self.arc(s, ((s[0] + e[0]) / 2 + (e[1] - s[1]) / 5, (s[1] + e[1]) / 2 - (e[0] - s[0]) / 5), e, w, lay, n)
            else:
                self.track(s, e, w, lay, n)
        if r.random() < 0.5:
            self.pad_at_joint(p, lay, net)

    def pad_at_joint(self, p, lay, net):
        """A pad whose edge is near point p, inside or outside, or anywhere about it."""
        r = self.shape
        shape = r.choice(["circle", "oval", "rect", "roundrect", "trapezoid", "chamfer"])
        sx, sy = r.choice([800000, 1000000, 1500000]), r.choice([500000, 700000, 1000000])
        if shape == "circle":
            sy = sx
        side = r.choice(["F", "B"]) if lay.startswith("In") else r.choice([lay[0], lay[0], lay[0], "F", "B"])
        through = lay.startswith("In") or r.random() < 0.3
        body = "(size %s %s)" % (mm(sx), mm(sy))
        off = (0, 0)
        if through:
            body += " (drill %s)" % mm(200000)
        elif r.random() < 0.3:
            off = (r.choice([0, 300000, 1200000]), 100000)
            body += " (drill (offset %s %s))" % (mm(off[0]), mm(off[1]))
        body += ' (layers "*.Cu" "*.Mask")' if through else ' (layers "%s.Cu" "%s.Mask")' % (side, side)
        if shape == "roundrect":
            body += " (roundrect_rratio %s)" % r.choice(["0.1", "0.25", "0.5"])
        elif shape == "trapezoid":
            body += " (rect_delta %s %s)" % r.choice([("0.2", "0"), ("0", "0.2"), ("-0.15", "0")])
        elif shape == "chamfer":
            body += " (roundrect_rratio %s) (chamfer_ratio %s) (chamfer %s)" % (
                r.choice(["0", "0.2"]), r.choice(["0.2", "0.5"]), r.choice(["top_left", "top_left bottom_right", "bottom_left top_right bottom_right"]))
        if net:
            body += ' (net %d "%s")' % (self.c.net(net), net)
        angle = r.choice([0.0, 90.0, 45.0, round(r.uniform(-180, 180), 1)])
        # From the pad's centre to p, in the pad's own frame.
        depth = r.choice([0, 1, -1, 1000, -1000, 5000, -5000, 50000, -50000])
        where = r.choice(["side", "side", "end", "arc", "at"])
        if where == "side":
            q = (r.randint(-sx // 2, sx // 2), r.choice([-1, 1]) * (sy // 2 - depth))
        elif where == "end":
            q = (r.choice([-1, 1]) * (sx // 2 - depth), r.randint(-sy // 2, sy // 2))
        elif where == "arc":
            q = rot(sx / 2 - depth, 0, r.uniform(-math.pi, math.pi))
        else:
            q = (-off[0], -off[1])     # p is at the pad's position, off its copper when it has an offset
        dx, dy = rot(q[0] + off[0], q[1] + off[1], math.radians(-angle))
        self.footprint("J%d" % len(self.c.items), (round(p[0] - dx), round(p[1] - dy)), angle, side == "B",
                       [("1", "thru_hole" if through else "smd", {"chamfer": "roundrect"}.get(shape, shape), (0, 0), 0.0, body)])

    def m_length(self):
        """A track or an arc about as long as one of the lengths the rules ask for: a track to the
        nanometre, along an axis or on a 3-4-5 triangle; an arc a little off it, or any."""
        r = self.shape
        x, y = self.cell()
        lay, net, w = r.choice(self.c.copper()), r.choice(self.netnames), r.choice([100000, 200000])
        n = r.choice(self.LENGTHS)
        kind = r.choice(["axis", "345", "any", "arc", "arc"])
        if kind == "axis":
            self.track((x, y), (x + n + r.choice([-1, 0, 1, 1000, -1000]), y), w, lay, net)
        elif kind == "345":
            self.track((x, y), (x + n * 3 // 5, y - n * 4 // 5 - r.choice([-2, -1, 0, 1, 2])), w, lay, net)
        elif kind == "any":
            t = r.uniform(-math.pi, math.pi)
            self.track((x, y), (x + n * math.cos(t), y + n * math.sin(t)), w, lay, net)
        else:
            # The mid anywhere on the arc: KiCad gets another length when it is near an end.
            span = r.choice([math.pi / 2, math.pi, 3 * math.pi / 2, r.uniform(0.3, 6.0)])
            R, a0 = (n + r.choice([-1000, 1000, 100000])) / span, r.uniform(-math.pi, math.pi)
            mid = r.choice([0.5, 0.5, 0.2, 0.9])
            s, m, e = [(x + R * math.cos(a0 + f * span), y + R * math.sin(a0 + f * span)) for f in (0, mid, 1)]
            if r.random() < 0.5:
                s, e = e, s
            self.arc(s, m, e, min(w, int(R)), lay, net)

    GROUP_NAMES = ["Buck A", "Buck B", "boost", "", "a*b"]
    GROUP_PATTERNS = ["Buck A", "Buck*", "Buck ?", "*o*t", "*", "buck a", "B*?", "a*b"]
    SHEETS = ["/", "/power/", "/power/buck/", "/io/"]
    SHEET_PATTERNS = ["/", "/power", "/power/", "/power/*", "/p*/buck", "/io/", "*", "/Power"]

    def membership(self):
        """Groups, sheets and rules that ask for them, on about a third of the boards. Drawn from a
        generator of their own once the rest of the board is made, so the other boards are what
        they were before. The rules use distances that the board's gaps are placed around already."""
        r = random.Random(self.c.seed * 2654435761 + 65)
        if r.random() >= 0.35:
            return
        free = []                 # items that can go in a group of the board
        for i, item in enumerate(self.c.items):
            ids = re.findall(r'\(uuid "([^"]+)"\)', item)
            if item.startswith("\t(footprint "):
                extra = ""
                if r.random() < 0.8:
                    extra += '\t\t(sheetname "%s")\n' % r.choice(self.SHEETS)
                if r.random() < 0.3:        # a group inside the footprint: its last pad
                    extra += '\t\t(group "%s" (uuid "%s") (members "%s"))\n' % (
                        r.choice(self.GROUP_NAMES), self.c.uuid(), ids[-1])
                self.c.items[i] = item[:-len("\t)")] + extra + "\t)"
            free.append(ids[0])
        r.shuffle(free)
        for name in r.sample(self.GROUP_NAMES, r.randint(1, 4)):
            n = r.randint(1, max(1, len(free) // 3))
            members, free = free[:n], free[n:]
            uid = self.c.uuid()
            self.c.add('\t(group "%s" (uuid "%s") (members %s))' % (name, uid, " ".join('"%s"' % m for m in members)))
            if r.random() < 0.5:
                free.insert(0, uid)          # the next group has this one in it
        for _ in range(r.randint(1, 3)):
            call = lambda item: r.choice([
                "%s.memberOfGroup('%s')" % (item, r.choice(self.GROUP_PATTERNS)),
                "%s.memberOfGroup('%s')" % (item, r.choice(self.GROUP_PATTERNS)),
                "%s.memberOfSheet('%s')" % (item, r.choice(self.SHEET_PATTERNS)),
                "%s.memberOfSheetOrChildren('%s')" % (item, r.choice(self.SHEET_PATTERNS))])
            kind = r.choice(["clearance", "clearance", "hole_clearance", "edge_clearance", "track_width", "disallow"]
                            + (["creepage"] if self.creepage else []))
            cond = call("A")
            if kind in ("clearance", "hole_clearance", "creepage") and r.random() < 0.4:
                cond += r.choice([" && ", " && !"]) + call("B")
            if kind == "disallow":
                body = r.choice(["track", "via", "pad", "footprint", "track via pad"])
            else:
                near = sorted({t for t in self.targets["clearance" if kind == "creepage" else kind] if t > 0})
                body = "(min %smm)" % mm(r.choice(near or [200000]))
            if self.extended and (self.c.seed + len(self.c.dru)) % 3 == 0:
                cond = cond.replace("memberOfGroup(", "memberOf(")   # KiCad's old name
            self.c.dru.append('(rule m%d (condition "%s") (constraint %s %s))' % (len(self.c.dru) + 1, cond, kind, body))

    FIELDS = ["Voltage", "voltage", "Value", "Datasheet", "Tolerance", "Footprint", "ki_fp_filters", ""]
    TEXTS = ["230V", "12V", "10\u00b5F", "", "1%", "a*c"]
    FIELD_NAMES = ["Voltage", "Voltage", "voltage", "Value", "Datasheet", "Tolerance", "Reference", "Footprint",
                   "Field5", "Field42", "None"]
    TEXT_PATTERNS = ["230V", "230v", "2*", "*V", "10?F", "", "", "?*", "1%", "a*c", "abc"]

    def fields(self):
        """Fields of footprints and rules with getField(), on about a third of the boards. Drawn from
        a generator of their own once the rest of the board is made, so the other boards are what
        they were before. The rules use distances that the board's gaps are placed around already."""
        r = random.Random(self.c.seed * 2654435761 + 66)
        if r.random() >= 0.35:
            return
        for i, item in enumerate(self.c.items):
            if not item.startswith("\t(footprint "):
                continue
            extra = ""
            for _ in range(r.randint(0, 4)):
                extra += '\t\t(property "%s" "%s" (at 0 2 0) (layer "F.Fab") (hide yes) (uuid "%s") (effects (font (size 1 1))))\n' % (
                    r.choice(self.FIELDS), r.choice(self.TEXTS), self.c.uuid())
            if r.random() < 0.3:            # text of an older file: a field if it is hidden
                extra += '\t\t(fp_text user "%s" (at 0 3 0) (layer "F.Fab")%s (uuid "%s") (effects (font (size 1 1))))\n' % (
                    r.choice(self.TEXTS), r.choice([" hide", " (hide yes)", ""]), self.c.uuid())
            self.c.items[i] = item[:-len("\t)")] + extra + "\t)"
        for _ in range(r.randint(1, 3)):
            call = lambda item: "%s.getField('%s') %s '%s'" % (
                item, r.choice(self.FIELD_NAMES), r.choice(["==", "==", "!="]), r.choice(self.TEXT_PATTERNS))
            kind = r.choice(["disallow", "disallow", "disallow", "clearance", "edge_clearance", "track_width"])
            cond = call("A")
            if r.random() < 0.4:
                cond += r.choice([" && ", " || "]) + call(r.choice(["A", "B", "AB"]))
            if kind == "disallow":
                body = r.choice(["footprint", "footprint", "footprint", "pad footprint", "track"])
            else:
                near = sorted({t for t in self.targets[kind] if t > 0})
                body = "(min %smm)" % mm(r.choice(near or [200000]))
            self.c.dru.append('(rule f%d (condition "%s") (constraint %s %s))' % (len(self.c.dru) + 1, cond, kind, body))

    AREA_FNS = ["intersectsArea", "enclosedByArea", "intersectsKeepout", "insideArea"]
    COURTYARD_FNS = [a + b + "Courtyard" for a in ("intersects", "inside") for b in ("", "Front", "Back")]

    def pair_rules(self):
        """On about a third of the boards, rules with the 'A' and 'B' forms of the area and
        courtyard functions, and with KiCad's old names for these; pair_items() then places
        the items they are about. From a generator of their own once the rest of the board is
        made, as membership()."""
        r = self.pair_r = random.Random(self.c.seed * 2654435761 + 68)
        if r.random() >= 0.35:
            return
        self.pair = r.choice([300000, 400000, 500000])
        fn, self.pair_tight = r.choice(self.AREA_FNS), True
        cond = r.choice(["A.%s('B')", "A.%s('B')", "B.%s('A')", "A.%s('B') && B.NetName == 'N*'", "A.%s('B') || A.%s('A')"])
        cond = cond.replace("%s", fn)
        if fn == "enclosedByArea":
            self.pair_tight = False   # KiCad measures a round end on a polygon outside it
        elif fn != "intersectsArea":
            # KiCad keeps one answer per pour and area for both functions, though they look at
            # its outline and its fill: which one it keeps depends on the order it asks in.
            cond = "%s.Type != 'Zone' && (%s)" % (cond[0], cond)
        sev = r.choice(["", "", "", "(severity warning) "])
        self.c.dru.append('(rule p1 %s(condition "%s") (constraint clearance (min %smm)))' % (sev, cond, mm(self.pair)))
        fn = r.choice(self.COURTYARD_FNS)
        self.c.dru.append('(rule p2 (condition "A.%s(\'%s\')") (constraint disallow footprint))' % (fn, r.choice("AAAB")))

    def pour(self, net, layer, outline, fill, priority=0):
        """A pour with its fill given, not made by KiCad, so that it need not follow the outline."""
        pts = lambda ring: " ".join("(xy %s %s)" % (mm(x), mm(y)) for x, y in ring)
        self.c.add('\t(zone (net %d) (net_name "%s") (layer "%s") (uuid "%s") (hatch edge 0.5) (priority %d)'
                   ' (connect_pads (clearance 0.1)) (min_thickness 0.25) (filled_areas_thickness no) (fill yes)'
                   ' (polygon (pts %s)) (filled_polygon (layer "%s") (pts %s)))' % (
                       self.c.net(net), net, layer, self.c.uuid(), priority, pts(outline), layer, pts(fill)))

    def pair_items(self):
        """The items of pair_rules(): a track or a via beside a pour's fill, inside, across or
        outside its outline; two pours; and footprints with a courtyard."""
        r = self.pair_r
        box = lambda x0, y0, x1, y1: [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]
        for _ in range(r.randint(2, 4)):
            cx, cy = self.cell()
            net, lay = r.choice(["N1", "N2", "LV1"]), r.choice(self.c.copper())
            g, w = self.pair + r.choice(DELTAS_NM), r.choice([150000, 200000, 250000])
            left = [cx, cx - g - w // 2, cx - 2500000]            # outside, across, inside
            if self.pair_tight:
                left += [cx - g - d for d in (400, 600)]          # the DRC epsilon is 500 nm
            fill = box(cx, cy - 1500000, cx + 3000000, cy + 1500000)
            self.pour(net, lay, box(r.choice(left), cy - 2000000, cx + 3000000, cy + 2000000), fill)
            if r.random() < 0.6:
                self.track((cx - g - w // 2, cy - 1000000), (cx - g - w // 2, cy + 1000000), w, lay, "N3")
            else:
                other = r.choice(self.c.copper())
                if other != lay:                                  # the same fill, on another layer
                    self.pour(net, other, box(r.choice(left), cy - 2000000, cx + 3000000, cy + 2000000), fill)
                self.via((cx - g - 300000, cy), 600000, 300000, "N3")
        cx, cy = self.cell()
        g, e = self.pair + r.choice(DELTAS_NM), 1000000
        ell = [(cx, cy), (cx + 4 * e, cy), (cx + 4 * e, cy + e), (cx + e, cy + e), (cx + e, cy + 4 * e), (cx, cy + 4 * e)]
        lay = r.choice(self.c.copper())
        self.pour("N1", lay, r.choice([ell, box(cx, cy, cx + 4 * e, cy + 4 * e)]), ell)
        self.pour("N4", lay, box(cx + 2 * e, cy + 2 * e, cx + r.choice([3, 5]) * e, cy + 3 * e),
                  box(cx + e + g, cy + e + g, cx + 3 * e, cy + 3 * e), 1)
        for i in range(r.randint(1, 3)):
            back, side = r.random() < 0.4, r.choice(["F", "B", None])
            pads = [("1", "smd", "rect", (0, 0), 0, self.pad_body("rect", (800000, 500000), "B" if back else "F", "N1"))]
            extra = ('(fp_rect (start -1.5 -1.5) (end 1.5 1.5) (stroke (width 0.05) (type default)) (fill no) (layer "%s.CrtYd")'
                     ' (uuid "%s"))' % (side, self.c.uuid())) if side else ""
            self.footprint("C%d" % i, self.cell(), r.choice([0, 90, 180]), back, pads if r.random() < 0.7 else [], extra)

    def microvia_classes(self):
        """On three in five of the boards with inner layers: net classes with microvia sizes of their
        own (UA, UB), one without (UC), at times another diameter or none in Default, and
        microvias of each at those diameters and at the drills plus or minus the deltas. Drawn
        from a generator of their own, after everything else, so the other items of every seed
        are what they were before (seeds that failed earlier still show their difference)."""
        r = random.Random(self.c.seed * 2654435761 + 62)
        if self.c.inner == 0 or r.random() >= 0.6:
            return
        board = self.c.rules
        if r.random() < 0.5:
            self.c.default_class["microvia_diameter"] = r.choice([0.18, 0.28, 0.35, None])
        prio = r.sample([2, 3, 4], 3)
        ua, ub = r.sample([0.15, 0.22, 0.3, 0.4], 2)
        self.c.classes += [
            {"name": "UA", "priority": prio[0], "microvia_diameter": ua, "microvia_drill": r.choice([0.08, 0.15])},
            {"name": "UB", "priority": prio[1], "microvia_diameter": ub},
            {"name": "UC", "priority": prio[2], "clearance": 0.1}]
        self.c.patterns += [{"netclass": "UA", "pattern": "UA*"}, {"netclass": "UB", "pattern": "U*B1"},
                            {"netclass": "UC", "pattern": "U*C1"}]
        sizes = [ua, ub, board["min_microvia_diameter"], self.c.default_class["microvia_diameter"] or 0.3]
        drills = [board["min_microvia_drill"], self.c.classes[-3]["microvia_drill"]]
        for _ in range(2):
            cx, cy = self.cell()
            # U1 is in no class; UAB1 and UAC1 are in two.
            for i, net in enumerate(["UA1", "UB1", "UC1", "UAB1", "UAC1", "U1", ""]):
                size = nm(r.choice(sizes)) + r.choice(DELTAS_NM)
                drill = min(nm(r.choice(drills)) + r.choice(DELTAS_NM), size - 20000)
                self.via((cx - 3000000 + i * 1000000, cy), size, drill, net, "micro")

    def assertion_rules(self):
        """Assertion rules on about two boards in five, each about one type of item (or the items
        of a net or class), with sizes at the board's thresholds. Every condition leaves out what
        hyperdrc doesn't read (the footprints' Reference fields are text): a rule that can fail
        for one of those is not fully checked, which check_board() calls incomplete. Drawn from a
        generator of their own, after everything else, so the rest of the board is what it was
        before."""
        r = random.Random(self.c.seed * 2654435761 + 57)
        if r.random() >= 0.4:
            return

        def size(kind, other):
            return "%s %smm" % (r.choice([">", ">=", "<", "<=", "==", "!="]),
                                mm(max(1000, r.choice(sorted(set(self.targets[kind])) + other) + r.choice([0, 0] + DELTAS_NM))))
        net = r.choice([n for n in self.netnames if n])
        layer = r.choice(self.c.copper() + ["In*.Cu"])
        copper = ["A.NetName == '%s'" % net, "A.NetName != 'N*'", "A.NetClass != 'HV'", "A.Net == 0", "A.hasNetclass('LV')",
                  "A.inDiffPair('*')", "A.existsOnLayer('%s')" % layer, "L.Layer == '%s'" % layer]
        members = ["A.memberOfGroup('%s')" % r.choice(self.GROUP_PATTERNS), "A.memberOfSheet('%s')" % r.choice(self.SHEET_PATTERNS),
                   "A.memberOfSheetOrChildren('%s')" % r.choice(self.SHEET_PATTERNS)]
        areas = ["%sA.%s('%s')" % (r.choice(["", "!"]), r.choice(["intersectsArea", "enclosedByArea"]), a)
                 for a in self.areas + (["area*"] if self.areas else [])]
        kinds = {
            "Track": copper + areas + members[:1] + [
                "A.Width " + size("track_width", [200000, 250000]), "A.Layer == '%s'" % layer, "A.Width != null"],
            "Via": copper + areas + members[:1] + [
                "A.Diameter " + size("via_diameter", [500000, 600000]), "A.Hole " + size("hole_size", [200000]),
                "A.Via_Type == 'Through'", "A.Via_Type != 'Micro'", "A.Layer != 'F.Cu'"],
            "Pad": copper + areas + members + [
                "A.Pad_Type == 'SMD'", "A.Pad_Shape != 'Custom'", "A.Pad_Number == '1'", "A.Layer == 'F.Cu'",
                "A.memberOfFootprint('P*')", "A.Hole " + size("hole_size", [300000])],
            "Zone": copper + areas + members[:1] + ["A.Layer == '%s'" % layer, "A.Layer != '%s'" % layer],
            "Footprint": ["A.Layer == 'F.Cu'", "A.Reference == 'P*'", "A.memberOfFootprint('P*')", "A.NetName == ''"]
            + members + [a for a in areas if "intersects" in a],
            "Graphic": areas + members[:1] + ["A.Net == 0", "A.NetClass == 'Default'", "A.NetName != ''", "A.Layer == 'Edge*'"]}
        for _ in range(r.randint(1, 3)):
            kind = r.choice(sorted(kinds) + [""])
            if kind:
                cond = "A.Type == '%s'" % kind + (" && A.Layer == 'Edge.Cuts'" if kind == "Graphic" else "")
                tests = kinds[kind]
                if kind in ("Track", "Via", "Pad") and r.random() < 0.3:
                    cond += " && " + r.choice(copper[:3])
            else:
                cond, tests = r.choice(["A.NetClass == 'HV'", "A.NetName == '%s'" % net]), copper + areas + ["A.Type == 'Track'"]
            test = r.choice(tests)
            if r.random() < 0.3:
                test = "%s %s %s" % (test, r.choice(["&&", "||"]), r.choice(tests))
            self.c.dru.append('(rule a%d %s%s(condition "%s") (constraint assertion "%s"))' % (
                len(self.c.dru) + 1, r.choice(["", "", "", "(severity warning) ", "(severity exclusion) "]),
                r.choice(["", "", "", '(layer "F.Cu") ', "(layer inner) "]), cond, test))

    def joined_copper(self):
        """Joined copper and dangling severities, drawn from a generator of their own after all the
        rest, so the rest of each board is what it was before they were generated."""
        self.r = random.Random(self.c.seed * 2654435761 + 7)
        self.dangling_rules()
        for _ in range(self.r.randint(1, 4)):
            self.m_ends()
        for _ in range(self.r.randint(0, 3)):
            self.m_arc_pad()

    def split_net(self):
        """Add a split net and a single pad. Keep the earlier motifs for each seed."""
        self.r = random.Random(self.c.seed * 2654435761 + 8)
        cx, cy = self.cell()
        side = self.pick(["F", "B"])
        layer = side + ".Cu"
        for i, (x, y) in enumerate(((-2, -2), (2, -2), (-2, 2), (2, 2), (0, 0))):
            net = "SINGLE" if i == 4 else "SPLIT"
            pos = cx + x * 1000000, cy + y * 1000000
            body = self.pad_body("circle", (600000, 600000), side, net, "smd", None)
            self.footprint("S%d" % i, pos, 0, side == "B", [("1", "smd", "circle", (0, 0), 0, body)])
        if self.r.choice([False, True]):
            self.track((cx - 2000000, cy - 2000000), (cx - 2000000, cy + 2000000), 200000, layer, "SPLIT")
        self.track((cx + 3000000, cy), (cx + 3500000, cy), 200000, self.layer(), "SPLIT")
        if self.r.choice([False, True]) and not self.reserve_for_pads:
            self.c.add(self.zone_text("SPLIT", layer, [(cx + x, cy + y) for x, y in
                            [(1400000, -2600000), (2600000, -2600000), (2600000, 2600000), (1400000, 2600000)]]))
            self.c.zones = True
        if self.r.random() < 0.25:
            self.c.severities["unconnected_items"] = self.pick(["warning", "ignore"])

    def thermal_zone(self):
        """Cut off spokes at a zone edge. Keep a separate island on another layer."""
        self.r = random.Random(self.c.seed * 2654435761 + 9)
        cx, cy = self.cell()
        side = self.pick(["F", "B"])
        shape = self.pick(["circle", "rect", "roundrect"])
        body = self.pad_body(shape, (1600000, 1600000), side, "HEAT",
                             extra=self.pick(["", "(thermal_gap 0.4)", "(zone_connect 2)"]))
        self.footprint("TH1", (cx, cy), 0, side == "B", [("1", "smd", shape, (0, 0), 0, body)])
        edge = self.pick([300000, 3000000])
        for net, layer in (("HEAT", side + ".Cu"), ("FLOAT", "B.Cu" if side == "F" else "F.Cu")):
            pts = [(cx + x, cy + y) for x, y in [(-3000000, -3000000), (edge, -3000000),
                                                  (edge, 3000000), (-3000000, 3000000)]]
            self.c.add(self.zone_text(net, layer, pts).replace("(fill ", "(fill (island_removal_mode 1) "))
        self.c.zones = True
        self.c.rules["min_resolved_spokes"] = self.pick([2, 3, 4])
        if self.r.choice([True, False]):
            self.c.dru.append("""(rule hot (condition "A.NetName == 'HEAT'") (constraint min_resolved_spokes 4))""")
        self.c.severities["isolated_copper"] = self.pick(["warning", "error", "ignore"])
        self.c.severities["starved_thermal"] = self.pick(["warning", "error", "ignore"])

    def from_to(self):
        """Add a separate net after the other motifs. Use both orders of the pad patterns."""
        r = random.Random(self.c.seed * 2654435761 + 64)
        if r.random() >= 0.35 or not self.cells:
            return
        x, y = self.cell()
        back = r.choice([True, False])
        for ref, at, side in [("FT1", (x - 2000000, y), "F"), ("FT2", (x + 2000000, y), "B" if back else "F"),
                              ("FT3", (x, y + 2000000), "F")]:
            body = self.pad_body("circle", (600000, 600000), side, "PATH")
            self.footprint(ref, at, 0, side == "B", [("1", "smd", "circle", (0, 0), 0, body)])
            self.track(at, (x, y), 200000, side + ".Cu", "PATH")
        if back:
            self.via((x, y), 600000, 300000, "PATH")
        args = ["FT1-1", r.choice(["FT2", "ft2-?", "FT3-*", "FT?-1", "FT2*", "MISSING"])]
        if r.choice([True, False]):
            args.reverse()
        condition = "A.fromTo('%s', '%s')" % tuple(args)
        self.c.dru.append('(rule path (condition "%s") (constraint track_width (min 0.4mm)))' % condition)
        if back:
            self.c.dru.append('(rule path_via (condition "%s") (constraint via_diameter (min 0.8mm)))' % condition)

    def length_rule(self):
        """Select the split net, or only the path between two of its pads."""
        r = random.Random(self.c.seed * 2654435761 + 73)
        if r.random() >= 0.5:
            return
        path = r.choice([False, False, True])
        cond = "A.fromTo('S0-*','S2-1')" if path else "A.NetName == 'SPLIT'"
        target = 4000000 if path else r.choice([500000, 4500000])
        limit = mm(target + r.choice([-1, 0, 1]))
        bounds = r.choice(["(min %smm)", "(max %smm)", "(min %smm) (opt %smm) (max %smm)"])
        body = bounds.replace("%s", limit)
        self.c.dru.append('(rule length73 %s%s(condition "%s") (constraint length %s))' % (
            r.choice(["", "", "(severity warning) "]), r.choice(["", "", "(layer outer) "]), cond, body))

    def via_count(self):
        """Select vias by rule. Count each net separately, even when it has several islands."""
        if self.c.seed % 8:
            return
        r = random.Random(self.c.seed + 75)
        lo = r.choice([0, 1, 2])
        hi = lo + r.choice([0, 1])
        severity = r.choice(["error", "warning"])
        self.c.dru.append('''(rule count (condition "A.Type == 'Via'") (severity %s) '''
                          '(constraint via_count (min %d) (max %d)))' % (severity, lo, hi))

    def tuning(self):
        """Test profile width and both gap limits on a separate pair."""
        if self.c.seed % 8 != 3:
            return
        r = random.Random(self.c.seed + 78)
        x, y = self.cell()
        width = r.choice([180000, 200000, 220000])
        gap = 200000 + r.choice([-20000, -501, -500, 0, 500, 501, 20000])
        for name in ("TP_P", "TP_N"):
            self.track((x - 2000000, y), (x + 2000000, y), width, "F.Cu", name)
            y += gap + width
        self.c.classes.append(dict(name="Pair", priority=2, tuning_profile="Z90", clearance=0.3, diff_pair_gap=0.25))
        self.c.patterns.append(dict(pattern="TP_*", netclass="Pair"))
        self.c.severities["tuning_profile_track_geometries"] = r.choice(["ignore", "warning", "error"])
        layer = dict(signal_layer="F.Cu", top_reference_layer="F.Cu", bottom_reference_layer="B.Cu",
                     width=200000, diff_pair_gap=200000, delay=6000000)
        self.c.profiles.append(dict(profile_name="Z90", type=1, target_impedance=90, enable_time_domain_tuning=True,
                                    layer_entries=[layer], via_prop_delay=7000000, via_overrides=[]))
        if r.choice([True, False]):
            self.c.classes.append(dict(name="Unused", priority=3, tuning_profile="Missing"))

    def skew_rule(self):
        """Select nets for group skew or differential-pair skew near a 1 nm boundary."""
        r = random.Random(self.c.seed * 2654435761 + 74)
        if r.random() >= 0.5:
            return
        dp = self.c.seed % 8 == 0 and r.choice([True, True, False])
        if dp:
            cond = "A.inDiffPair('DP*')"
            target = 500000  # DP_P is 4 mm and DP_N is 3.5 mm
            opt_dp = " (within_diff_pairs)"
        else:
            cond = "A.NetName == 'SPLIT' || A.NetName == 'SINGLE'"
            target = r.choice([0, 500000, 4500000])
            opt_dp = ""
        limit = mm(target + r.choice([-1, 0, 1]))
        bounds = r.choice(["(min %smm)", "(max %smm)", "(min %smm) (opt %smm) (max %smm)", "(opt %smm)"])
        body = bounds.replace("%s", limit) + opt_dp
        extra = " (constraint length (max 10mm))" if r.random() < 0.2 else ""
        self.c.dru.append('(rule skew74 %s%s(condition "%s") (constraint skew %s)%s)' % (
            r.choice(["", "", "(severity warning) "]), r.choice(["", "", "(layer outer) "]), cond, body, extra))
        if r.random() < 0.25:
            self.c.severities["skew_out_of_range"] = r.choice(["error", "warning", "ignore"])

    def diff_pair(self):
        """Add a pair in a free cell. Test both sides of the 500 nm tolerance."""
        if self.c.seed % 8:
            return
        self.r = random.Random(self.c.seed * 2654435761 + 76)
        x, y = self.cell()
        layer = self.layer()
        a, b = self.pick([("DP_P", "DP_N"), ("DP+", "DP-"), ("DPP_2", "DPN_2")])
        limit = self.pick([350000, 650000])
        gap = limit + self.pick([-501, -500, 0, 500, 501, 20000, -20000])
        self.track((x - 2000000, y), (x + 2000000, y), 200000, layer, a)
        y += gap + 200000
        self.track((x + 2500000, y), (x - 1000000, y), 200000, layer, b)
        # The longer side is 4 mm. The common part is 3 mm if the gap passes.
        total = 1000000 if 350000 - EPS_NM <= gap <= 650000 + EPS_NM else 4000000
        maximum = total + self.pick([-1, 0, 1, -500000])
        self.c.dru.append("""(rule pair (condition "A.inDiffPair('DP*')")
    (constraint diff_pair_gap (min 0.35mm) (max 0.65mm))
    (constraint diff_pair_uncoupled (max %smm)))""" % mm(maximum))
        self.c.severities[bench.UNCOUPLED] = self.pick(["error", "warning"])
        self.c.severities["diff_pair_gap_out_of_range"] = self.pick(["error", "warning"])

    def dangling_rules(self):
        """Severities for dangling tracks and vias, in the project and by via_dangling rules."""
        r = self.r
        if r.random() < 0.25:
            for t in ("track_dangling", "via_dangling"):
                if r.random() < 0.6:
                    self.c.severities[t] = r.choice(["error", "warning", "ignore"])
        for _ in range(r.choice([0, 0, 0, 1, 2])):
            cond = r.choice(["", "A.NetName == '%s'" % r.choice([x for x in self.netnames if x]), "A.NetName == 'N*'",
                             "A.Via_Type != 'Through'", "A.NetClass == 'HV'", "A.existsOnLayer('B.Cu')"])
            self.c.dru.append('(rule d%d %s%s%s(constraint via_dangling))' % (
                len(self.c.dru) + 1, r.choice(["", "(severity ignore) ", "(severity ignore) ", "(severity error) "]),
                r.choice(["", "", "(layer outer) ", '(layer "B.Cu") ']), '(condition "%s") ' % cond if cond else ""))

    def custom_rule(self):
        r = self.r
        n = len(self.c.dru) + 1
        v = self.pick([0.05, 0.12, 0.25, 0.35, 0.5])
        vn = int(round(v * 1e6))
        net = self.pick([x for x in self.netnames if x])
        layer = self.pick(["", "", '(layer outer) ', '(layer inner) ', '(layer "F.Cu") ', '(layer "B.Cu") '])
        sev = self.pick(["", "", "", "(severity warning) "])
        conds = ["A.NetName == '%s'" % net, "A.NetClass == 'HV'", "A.Type == 'Via'", "A.Type == 'Track'",
                 "A.Type == 'Pad'", "A.Via_Type == 'Micro'", "A.Via_Type != 'Through'", "A.NetName == 'N*'",
                 "A.NetClass == 'LV' && B.NetClass == 'LV'", "AB.isCoupledDiffPair()", "A.Net != B.Net",
                 "A.Pad_Type == 'Through-hole'", "A.existsOnLayer('B.Cu')"]
        if self.areas:
            conds.append("A.intersectsArea('%s')" % self.pick(self.areas))
        cond = self.pick(conds)
        kind = self.pick(["clearance", "clearance", "clearance", "hole_clearance", "edge_clearance", "hole_to_hole",
                          "track_width", "via_diameter", "hole_size", "annular_width"])
        if kind in ("track_width", "via_diameter", "hole_size"):
            lo = {"track_width": [0.12, 0.2], "via_diameter": [0.45, 0.6], "hole_size": [0.2, 0.3]}[kind]
            lo = self.pick(lo)
            body = "(min %smm)" % lo
            self.targets[kind].append(int(round(lo * 1e6)))
            if r.random() < 0.5:
                hi = lo + self.pick([0.05, 0.1, 0.2])
                body += " (max %gmm)" % hi
                self.targets[kind].append(int(round(hi * 1e6)))
        else:
            body = "(min %gmm)" % v
            self.targets[kind].append(vn)
        self.c.dru.append('(rule r%d %s%s(condition "%s") (constraint %s %s))' % (n, sev, layer, cond, kind, body))

    def padless_net2(self, n1, n2, touching):
        """When two padless copper items touch, two distinct non-empty nets leave the
        propagated net to KiCad's heap pointer order (std::set<CN_ITEM*>). Use no-net
        on the second item so net propagation and boundary touch stay deterministic."""
        return "" if touching and n1 and n2 and n1 != n2 else n2

    # -- motifs: each places a few items in its own cell, near a threshold --
    def m_parallel(self):
        cx, cy = self.cell()
        a, w1, w2, (n1, n2), lay = self.angle(), self.width(), self.width(), self.nets2(), self.layer()
        g = self.gap(turned=not self.axis(a))
        n2 = self.padless_net2(n1, n2, g <= 1000)
        L = self.r.randint(1000000, 4000000)
        off = (w1 + w2) / 2 + g
        if abs(off) <= 1 and not self.axis(a):
            a = self.nearest_axis(a)
        for (y, w, n) in ((0, w1, n1), (off, w2, n2)):
            p = rot(-L / 2, y, a)
            q = rot(L / 2 + (self.r.randint(-500000, 500000) if y else 0), y, a)
            self.track((cx + p[0], cy + p[1]), (cx + q[0], cy + q[1]), w, lay, n)

    def m_end_to_end(self):
        cx, cy = self.cell()
        a, w1, w2, (n1, n2), lay = self.angle(), self.width(), self.width(), self.nets2(), self.layer()
        g = self.gap(turned=not self.axis(a))
        n2 = self.padless_net2(n1, n2, g <= 1000)
        d = (w1 + w2) / 2 + g
        if d <= 0 and not self.axis(a):
            a = self.nearest_axis(a)
        p0, p1 = rot(-3000000, 0, a), rot(0, 0, a)
        q0, q1 = rot(d, 0, a), rot(d + 2000000, 0, a)
        self.track((cx + p0[0], cy + p0[1]), (cx + p1[0], cy + p1[1]), w1, lay, n1)
        if self.r.random() < 0.2:
            q1 = q0                                  # zero length
        self.track((cx + q0[0], cy + q0[1]), (cx + q1[0], cy + q1[1]), w2, lay, n2)

    def m_cross(self):
        cx, cy = self.cell()
        a, (n1, n2), lay = self.angle(), self.nets2(), self.layer()
        n2 = self.padless_net2(n1, n2, True)
        b = a + self.pick([math.pi / 2, math.pi / 3, 0.0])     # 0: coincident
        if b == a and not self.axis(a):
            a = b = self.nearest_axis(a)
        for ang, n in ((a, n1), (b, n2)):
            p, q = rot(-2000000, 0, ang), rot(2000000 if self.r.random() < 0.8 else 0, 0, ang)
            self.track((cx + p[0], cy + p[1]), (cx + q[0], cy + q[1]), self.width(), lay, n)

    def arc_points(self, cx, cy, R, a0, span, ccw):
        """start, mid, end of an arc of radius R from angle a0 through span (radians)."""
        angs = [a0, a0 + span / 2, a0 + span]
        if not ccw:
            angs = angs[::-1]
        return [(cx + R * math.cos(t), cy + R * math.sin(t)) for t in angs]

    def arc_gap(self, kind="clearance"):
        """The parity run tests exact ties. Transformation tests can move the
        generated gap away from a tie without changing any random choices."""
        gap = self.boundary_gap(kind)
        for limit in [0] + self.targets[kind]:
            if abs(gap - limit) < self.arc_margin:
                return limit + (-self.arc_margin if gap < limit else self.arc_margin)
        return gap

    def m_arc_track(self):
        cx, cy = self.cell()
        R = self.r.randint(800000, 3000000)
        w1, w2, (n1, n2), lay = self.width(), self.width(), self.nets2(), self.layer()
        a0, span = self.r.uniform(-math.pi, math.pi), self.r.uniform(0.5, 4.5)
        s, m, e = self.arc_points(cx, cy, R, a0, span, self.r.random() < 0.5)
        self.arc(s, m, e, w1, lay, n1)
        g = self.arc_gap()
        n2 = self.padless_net2(n1, n2, g <= 1000)
        t = a0 + span * self.r.uniform(0.2, 0.8)
        inside = self.r.random() < 0.3 and R > 1500000
        d = R - (w1 + w2) / 2 - g if inside else R + (w1 + w2) / 2 + g
        L = self.r.randint(100000, 600000) if inside else self.r.randint(200000, 2000000)
        # Inside a circle, the two ends of a tangent segment are closest to the arc.
        if inside and d > L:
            d = math.sqrt(d * d - L * L)
        px, py = cx + d * math.cos(t), cy + d * math.sin(t)
        tx, ty = -math.sin(t), math.cos(t)
        self.track((px - tx * L, py - ty * L), (px + tx * L, py + ty * L), w2, lay, n2)

    def m_arc_arc(self):
        cx, cy = self.cell()
        R1 = self.r.randint(800000, 2500000)
        w1, w2, (n1, n2), lay = self.width(), self.width(), self.nets2(), self.layer()
        g = self.arc_gap()
        n2 = self.padless_net2(n1, n2, g <= 1000)
        R2 = R1 + (w1 + w2) / 2 + g
        a0, span = self.r.uniform(-math.pi, math.pi), self.r.uniform(0.5, 3.5)
        self.arc(*self.arc_points(cx, cy, R1, a0, span, self.r.random() < 0.5), w=w1, layer=lay, net=n1)
        b0 = a0 + self.r.uniform(-0.5, 0.5)
        self.arc(*self.arc_points(cx, cy, R2, b0, self.r.uniform(0.5, 3.5), self.r.random() < 0.5), w=w2, layer=lay,
                 net=n2)

    def m_via_track(self):
        cx, cy = self.cell()
        kind = self.via_kind()
        size, drill = self.via_dims(kind)
        (n1, n2), w = self.nets2(), self.width()
        a = self.angle()
        if self.r.random() < 0.5:
            d = size / 2 + w / 2 + self.gap(turned=not self.axis(a))
        else:
            d = drill / 2 + w / 2 + self.gap("hole_clearance", turned=not self.axis(a))
        n2 = self.padless_net2(n1, n2, d <= size / 2 + w / 2 + 1000)
        self.via((cx, cy), size, drill, n1, kind)
        p, q = rot(-1500000, d, a), rot(1500000, d, a)
        self.track((cx + p[0], cy + p[1]), (cx + q[0], cy + q[1]), w, self.layer(), n2)

    def m_via_via(self):
        cx, cy = self.cell()
        k1, k2 = self.via_kind(), self.via_kind()
        (s1, d1), (s2, d2) = self.via_dims(k1), self.via_dims(k2)
        n1, n2 = self.nets2()
        a = self.angle()
        roll = self.r.random()
        if roll < 0.4:
            d = (d1 + d2) / 2 + self.gap("hole_to_hole", turned=not self.axis(a))
        elif roll < 0.8:
            d = (s1 + s2) / 2 + self.gap(turned=not self.axis(a))
        else:
            d = self.pick([0, 100, 499, 500, 501, 1000])
        n2 = self.padless_net2(n1, n2, d <= (s1 + s2) / 2 + 1000)
        self.via((cx, cy), s1, d1, n1, k1)
        p = rot(d, 0, a)
        self.via((cx + p[0], cy + p[1]), s2, d2, n2, k2)

    def m_sizes(self):
        """Size rules: a track width, via diameter, drill and annular ring at a minimum (or a
        custom rule's maximum) plus or minus the deltas."""
        cx, cy = self.cell()
        net = self.pick(self.netnames)
        tw = max(10000, self.pick(self.targets["track_width"] or [150000]) + self.pick(DELTAS_NM))
        self.track((cx - 2000000, cy - 2000000), (cx + 2000000, cy - 2000000), tw, self.layer(), net)
        kind = self.via_kind()
        size, drill = self.via_dims(kind)
        which = self.pick(["via_diameter", "hole_size", "annular_width"])
        t = self.pick(self.targets[which] or [0]) + self.pick(DELTAS_NM)
        if which == "via_diameter":
            size = max(drill + 20000, t)
        elif which == "hole_size":
            drill = max(20000, min(t, size - 20000))
        else:
            drill = max(20000, size - 2 * max(t, 1000))
        self.via((cx, cy + 1000000), size, drill, net, kind)

    PAD_SHAPES = ["rect", "roundrect", "oval", "circle", "trapezoid", "chamfer", "custom"]

    def pad_spec(self, shape, side, net, kind):
        """(kicad shape word, body, distance to a flat side or the radius). A
        plated hole leaves a ring at the board's annular minimum plus or minus the deltas
        in nm."""
        sx, sy = self.pick([800000, 1000000, 1500000]), self.pick([500000, 700000, 1000000])
        drill = None
        if kind == "thru_hole":
            sy = max(sy, 800000)
            ring = self.pick(self.targets["annular_width"] or [100000]) + self.pick(DELTAS_NM)
            if self.r.random() < 0.3:
                ring = self.pick([100000, 150000])
            dmm = max(100000, min(sx, sy) - 2 * max(ring, 1000))
            drill = mm(dmm)
            if shape == "oval" and self.r.random() < 0.3:
                drill = "oval %s %s" % (mm(sx - 300000), mm(sy - 300000))
        if shape == "circle":
            sy = sx
        if shape == "chamfer":
            body = self.pad_body("rect", (sx, sy), side, net, kind, drill,
                                 extra="(chamfer_ratio %s) (chamfer %s)" % (
                                     self.pick(["0.2", "0.3"]), self.pick(["top_left", "top_left bottom_right",
                                                                           "top_right bottom_left bottom_right"])))
            return "rect", body, sy / 2
        if shape == "custom":
            # A box with an arched top, its outline run one way or the other (so the arc runs
            # clockwise or counter-clockwise), and a stroked arc drawn either way.
            if self.r.random() < 0.5:
                poly = "(xy -0.5 0.4) (xy 0.5 0.4) (arc (start 0.5 -0.3) (mid 0 -0.6) (end -0.5 -0.3))"
            else:
                poly = "(xy 0.5 0.4) (xy -0.5 0.4) (arc (start -0.5 -0.3) (mid 0 -0.6) (end 0.5 -0.3))"
            # (starting inside the box, so KiCad merges the primitives into one polygon)
            arc = self.pick(["(start 0.3 0.3) (mid 0.8 0.7) (end 1.2 0.4)", "(start 1.2 0.4) (mid 0.8 0.7) (end 0.3 0.3)"])
            prims = "(primitives (gr_poly (pts %s) (width 0) (fill yes)) (gr_arc %s (width 0.15)))" % (poly, arc)
            body = self.pad_body("custom", (400000, 400000), side, net, "smd", None,
                                 extra="(options (clearance outline) (anchor %s)) %s" % (
                                     self.pick(["circle", "rect"]), prims))
            return "custom", body, 400000
        body = self.pad_body(shape, (sx, sy), side, net, kind, drill)
        vertical = shape == "trapezoid" and "(rect_delta 0 " not in body
        flat = sx / 2 if vertical or shape == "circle" else sy / 2
        return shape, body, flat

    def m_pad_track(self):
        cx, cy = self.cell()
        back = self.r.random() < 0.3
        side = "B" if back else "F"
        shape = self.pick(self.PAD_SHAPES)
        kind = "thru_hole" if shape not in ("custom", "trapezoid", "chamfer") and self.r.random() < 0.35 else "smd"
        if kind == "smd" and shape not in ("custom",) and self.r.random() < 0.1:
            kind = "np_thru_hole" if shape in ("circle", "oval") else kind
        n1, n2 = self.nets2()
        if kind == "np_thru_hole":
            n1 = ""
        ang = self.pick([0, 90, 180, 270, 45, round(self.r.uniform(0, 360), 1)])
        word, body, flat = self.pad_spec(shape, side, n1, "smd" if kind == "np_thru_hole" else kind)
        if kind == "np_thru_hole":
            body = body.replace('"%s.Cu" "%s.Mask"' % (side, side), '"*.Cu" "*.Mask"')
            body = body.replace("(layers", "(drill %s) (layers" % mm(500000), 1)
        self.footprint("P%d" % len(self.c.items), (cx, cy), ang, back, [("1", kind, word, (0, 0), 0, body)])
        w = self.width()
        a = math.radians(-ang)          # KiCad's y axis points down: positive angles turn clockwise on screen
        target = "hole_clearance" if kind != "smd" and self.r.random() < 0.3 else "clearance"
        if shape in ("oval", "circle"):
            gap = self.gap(target, turned=ang % 90 != 0)
        else:
            gap = self.boundary_gap(target)
        d = flat + w / 2 + gap
        # Use the vertical side if the trapezoid slopes along x. On the custom pad,
        # use the left part of the flat side to keep clear of the stroked arc.
        if shape == "trapezoid" and "(rect_delta 0 " not in body:
            a -= math.pi / 2
        x = -300000 if shape == "custom" else 0
        L = self.r.randint(100000, 400000) if word in ("rect", "roundrect", "oval") else self.r.randint(0, 300000)
        if shape in ("custom", "chamfer", "trapezoid"):
            L = min(L, 100000)
        p, q = rot(x - L, d, a), rot(x + L, d, a)
        lay = (side + ".Cu") if kind == "smd" else self.layer()
        self.track((cx + p[0], cy + p[1]), (cx + q[0], cy + q[1]), w, lay, n2)

    def m_pad_pad(self):
        cx, cy = self.cell()
        back = self.r.random() < 0.3
        side = "B" if back else "F"
        n1, n2 = self.nets2()
        s1, s2 = self.pick(["rect", "roundrect", "oval", "circle"]), self.pick(["rect", "roundrect", "oval", "circle"])
        ang = self.pick([0, 90, 30, round(self.r.uniform(0, 360), 1)])
        w1, b1, f1 = self.pad_spec(s1, side, n1, "smd")
        w2, b2, f2 = self.pad_spec(s2, side, n2, "smd")
        if s1 in ("oval", "circle") and s2 in ("oval", "circle"):
            gap = self.gap(turned=ang % 90 != 0)
        else:
            gap = self.boundary_gap()
        d = f1 + f2 + gap
        self.footprint("Q%d" % len(self.c.items), (cx, cy), ang, back,
                       [("1", "smd", w1, (0, 0), 0, b1), ("2", "smd", w2, (0, d), 0, b2)])

    def m_edge(self):
        """A track or via near the outline: a straight edge, a rounded corner or the cutout."""
        w, net = self.width(), self.pick(self.netnames)
        where = self.pick(["side", "side", "corner", "hole"] if self.corner else ["side", "side", "hole"])
        a = self.angle()
        g = (self.gap("edge_clearance") if where == "side" or (where == "hole" and self.axis(a))
             else self.arc_gap("edge_clearance") if where == "corner" else self.boundary_gap("edge_clearance"))
        if where == "side":
            x = self.r.randint(10000000, self.W - 10000000)
            y = w / 2 + g
            self.track((x - 1000000, y), (x + 1000000, y), w, self.layer(), net)
        elif where == "corner":
            R = self.corner
            t = self.r.uniform(math.pi * 1.05, math.pi * 1.45)
            d = R - w / 2 - g
            if d > 200000:
                d = math.sqrt(d * d - 200000 ** 2)
            px, py = R + d * math.cos(t), R + d * math.sin(t)
            tx, ty = -math.sin(t), math.cos(t)
            self.track((px - tx * 200000, py - ty * 200000), (px + tx * 200000, py + ty * 200000), w, self.layer(), net)
        else:
            hx, hy, hr = self.hole
            # Disabled-layer blind vias share no copper layers with enabled through vias; placing
            # one beside a through+microvia pair triggers KiCad 10.0.9's hole-to-hole R-tree abort
            # (drc_test_provider_hole_to_hole.cpp:270 returns false instead of continuing).
            if self.off:
                a = a + math.pi / 4
            kind = self.via_kind()
            size, drill = self.via_dims(kind)
            d = hr + size / 2 + g
            self.via((hx + d * math.cos(a), hy + d * math.sin(a)), size, drill, net, kind)

    def zone_text(self, net, layer, pts, priority=0, clearance=0.2):
        body = " ".join("(xy %s %s)" % (mm(x), mm(y)) for x, y in pts)
        return ('\t(zone (net %d) (net_name "%s") (layer "%s") (uuid "%s") (hatch edge 0.5) (priority %d)'
                ' (connect_pads (clearance %g)) (min_thickness 0.25) (filled_areas_thickness no)'
                ' (fill (thermal_gap 0.5) (thermal_bridge_width 0.5)) (polygon (pts %s)))' % (
                    self.c.net(net), net, layer, self.c.uuid(), priority, clearance, body))

    def m_zone(self):
        cx, cy = self.cell()
        net = self.pick([n for n in self.netnames if n] + [""])
        lay = self.layer()
        h = self.r.randint(3000000, 4500000)
        pts = [(cx - h, cy - h), (cx + h, cy - h), (cx + h, cy + h), (cx - h, cy + h)]
        self.c.add(self.zone_text(net, lay, pts, self.r.randint(0, 3), self.pick([0.2, 0.3, 0.5])))
        self.c.zones = True
        # Something of another net inside it, which the fill must avoid.
        other = self.pick([n for n in self.netnames if n != net])
        if self.r.random() < 0.5:
            self.track((cx - 1000000, cy), (cx + 1000000, cy), self.width(), lay, other)
        else:
            kind = self.via_kind()
            s, d = self.via_dims(kind)
            self.via((cx, cy), s, d, other, kind)

    def connection_width(self):
        """Add a narrow track between pads after all earlier random choices.
        The two sides of a neck have a total allowance of 12 um."""
        r = random.Random(self.c.seed * 2654435761 + 180)
        # Custom pads here have stroked arcs. Their copper polygon is not yet supported.
        if r.random() >= 0.3 or any(" smd custom " in item for item in self.c.items):
            return
        x, y = self.cell()
        width = r.choice([100000, 150000, 200000])
        self.c.rules["min_connection"] = (width + 12000 + r.choice([-1, 0, 1, 10000])) / 1e6
        side = r.choice(["F", "B"])
        body = self.pad_body("rect", (1600000, 1600000), side, "NECK")
        self.footprint("JNECK", (x, y), 0, side == "B",
                       [(str(i), "smd", "rect", (dx, 0), 0, body)
                        for i, dx in enumerate([-2000000, 2000000], 1)])
        self.track((x-2000000, y), (x+2000000, y), width, side + ".Cu", "NECK")

    def zone_pairs(self):
        """Pairs of copper zones whose outlines overlap, touch or just miss each other, on about a
        third of the boards (zones_intersect). Mostly one net and one priority, which is what KiCad
        reports. Drawn from a generator of their own and added last, so the rest of the board is
        what it was before they were generated."""
        r = random.Random(self.c.seed * 2654435761 + 18)
        if r.random() >= 0.35:
            return
        self.c.zones = True
        for _ in range(r.randint(1, 3)):
            cx, cy = r.randint(8000000, self.W - 8000000), r.randint(8000000, self.H - 8000000)
            turn = r.choice([0.0, 0.0, math.pi / 2, r.uniform(-math.pi, math.pi)])
            h = r.randint(1500000, 3000000)
            # The first zone, with its right-hand side at x = h: straight, or an arc's middle.
            side = r.choice(["flat", "flat", "arc"])
            rings = [[(-h, -h), (h, -h), (h, h), (-h, h)]]
            if side == "arc":
                bulge = r.randint(h // 10, h - 1000)
                rings = [[(-h, -h), ((h - bulge, -h), (h, 0), (h - bulge, h)), (-h, h)]]
            q = r.randint(200000, h // 3)
            where = r.choice(["beside", "beside", "beside", "inside", "hole"])
            gap = r.choice([0, 0, -1, 1, -600, 600, -1200, 1200, r.randint(-300000, 300000)])
            if where == "beside":
                x = h + gap
            elif where == "inside":
                x = -h // 2
            else:                                       # in a hole, off its left-hand side by gap
                k = h // 2
                rings.append([(-k, -k), (-k, k), (k // 2, k), (k // 2, -k)])
                x = -k + gap
            other = [(x, -q), (x + 2 * q, -q), (x + 2 * q, q), (x, q)]
            if r.random() < 0.4:                        # a corner towards the first zone
                other = [(x, 0), (x + q, -q), (x + 2 * q, 0), (x + q, q)]
            net = r.choice(self.netnames)
            prio = r.randint(0, 3)
            net2 = net if r.random() < 0.85 else r.choice(self.netnames)
            prio2 = prio if r.random() < 0.85 else r.randint(0, 3)
            layers = r.sample(self.c.copper(), r.randint(1, 2))
            layers2 = r.choice([layers, layers, layers[:1], [r.choice(self.c.copper())]])
            for n, p, ls, rs in ((net, prio, layers, rings), (net2, prio2, layers2, [other])):
                body = ""
                for ring in rs:
                    pts = []
                    for v in ring:
                        arc = isinstance(v[0], tuple)
                        at = [(cx + a, cy + b) for a, b in (rot(t[0], t[1], turn) for t in (v if arc else (v,)))]
                        xy = ["%s %s" % (mm(a), mm(b)) for a, b in at]
                        pts.append("(arc (start %s) (mid %s) (end %s))" % tuple(xy) if arc else "(xy %s)" % xy[0])
                    body += " (polygon (pts %s))" % " ".join(pts)
                self.c.add('\t(zone (net %d) (net_name "%s") (layers %s) (uuid "%s") (hatch edge 0.5) (priority %d)'
                           ' (connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no)'
                           ' (fill (thermal_gap 0.5) (thermal_bridge_width 0.5))%s)' % (
                               self.c.net(n), n, " ".join('"%s"' % l for l in ls), self.c.uuid(), p, body))

    def m_area(self):
        """A rule area: a keepout barring some kinds of item, or a named area for custom rules,
        with an item crossing it or ending at its outline."""
        cx, cy = self.cell()
        h = self.r.randint(1500000, 3500000)
        keepout = self.r.random() < 0.7
        name = "area%d" % len(self.areas)
        self.areas.append(name)
        bar = {k: keepout and self.r.random() < 0.6 for k in ("tracks", "vias", "pads", "copperpour", "footprints")}
        # An area on disabled layers alone gets one: KiCad's --save-board keeps only the first of
        # them, and HyperDRC reads the saved board (the fixture disabled_layer has two).
        layers = self.pick([["F.Cu"], ["B.Cu"], self.c.copper(), [self.layer()]]
                           + ([["F.Cu"] + self.off, self.off[:1]] if self.off else []))
        flag = lambda b: "not_allowed" if b else "allowed"
        body = " ".join("(xy %s %s)" % (mm(x), mm(y)) for x, y in
                        [(cx - h, cy - h), (cx + h, cy - h), (cx + h, cy + h), (cx - h, cy + h)])
        self.c.add('\t(zone (net 0) (net_name "") (layers %s) (uuid "%s") (name "%s") (hatch edge 0.5)'
                   ' (connect_pads (clearance 0)) (min_thickness 0.25) (filled_areas_thickness no)'
                   ' (keepout (tracks %s) (vias %s) (pads %s) (copperpour %s) (footprints %s))'
                   ' (placement (enabled no) (sheetname "")) (fill (thermal_gap 0.5) (thermal_bridge_width 0.5))'
                   ' (polygon (pts %s)))' % (" ".join('"%s"' % l for l in layers), self.c.uuid(), name,
                                             flag(bar["tracks"]), flag(bar["vias"]), flag(bar["pads"]),
                                             flag(bar["copperpour"]), flag(bar["footprints"]), body))
        w, net = self.width(), self.pick(self.netnames)
        edge_x = cx + h + w / 2 + self.pick([-600, -400, 0, 400, 600, -300000])
        self.track((edge_x, cy - 500000), (edge_x + 2000000, cy - 500000), w, self.pick(layers), net)
        kind = self.via_kind()
        s, d = self.via_dims(kind)
        self.via((cx - h - s / 2 - self.pick([-600, 0, 600, 200000]), cy + 500000), s, d, net, kind)

    # -- the schematic --
    VALUES = ["1k", "100nF", "2k2 1%", 'a "b" \\c', "~{V}", "x, (y)"]
    FILTERS = ["", "", "P*", "q?* r*", "FUZZ:*", "fuzz*", "*:?1*", "R*", "x* *2", "other:* C_*"]

    def with_schematic(self):
        """A schematic for about a third of the boards. Each footprint gets a value, fields and
        attributes, and a symbol that agrees or differs in some of them; some footprints more are
        placed in free cells, doubled references and board-only ones among them, and some symbols
        have no footprint. Drawn from a generator of its own after everything else, so the other
        boards are what they were before schematics were generated, and the copper of these."""
        r = random.Random(self.c.seed * 2654435761 + 60)
        if r.random() >= 0.35:
            return
        c = self.c
        c.symbols = []
        c.severities.update({"footprint_filters_mismatch": r.choice(["warning", "warning", "error", "ignore"])})
        if r.random() < 0.3:
            c.severities[r.choice(bench.PARITY_TYPES)] = r.choice(["error", "warning", "ignore"])
        nets = [n for n in self.netnames if n]
        for k in range(r.randint(2, 6)):
            if not self.cells:
                break
            cx, cy = self.cell()
            refs = [ref for _, ref, _ in self.parts]
            ref = r.choice(refs) if refs and r.random() < 0.2 else "R%d" % (k + 1)
            pads = [(str(n), r.choice(nets + [""])) for n in range(1, r.randint(2, 5))]
            if r.random() < 0.3:                    # pads of an unconnected pin, as KiCad names their nets
                pads[0] = ("1", "unconnected-(%s-Pad1)" % ref)
                pads.append(("1", pads[0][1] + r.choice(["", "_1", "x"])))
            if r.random() < 0.2:
                pads.append(("", r.choice(nets)))
            self.parts.append((len(c.items), ref, pads))
            out = ['\t(footprint "fuzz:%s" (layer "F.Cu") (uuid "%s") (at %s %s 0)' % (
                ref, c.uuid(), mm(cx - 3000000), mm(cy)),
                '\t\t(property "Reference" "%s" (at 0 -3 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))' % (
                    ref if r.random() < 0.9 else ref.lower(), c.uuid())]
            for i, (number, net) in enumerate(pads):
                out.append('\t\t(pad "%s" smd rect (at %s 0 0) (size 0.6 0.6) (layers "F.Cu" "F.Mask")%s (uuid "%s"))' % (
                    number, mm(1500000 * i), ' (net %d "%s")' % (c.net(net), net) if net else "", c.uuid()))
            c.add("\n".join(out + ["\t)"]))
        done = set()
        for index, ref, pads in self.parts:
            symbol = self.symbol_for(r, index, ref, pads, nets)
            if r.random() < 0.88 and ref not in done:
                c.symbols.append(symbol)
                done.add(ref)
        for k in range(r.randint(0, 2)):
            c.symbols.append({"reference": "X%d" % (k + 1), "value": r.choice(self.VALUES),
                              "footprint": r.choice(["", "fuzz:X"]), "pins": [("1", r.choice(nets))]})

    def symbol_for(self, r, index, ref, pads, nets):
        """Gives the footprint at c.items[index] a value, fields and attributes, and returns a
        symbol that agrees with it but for some differences."""
        c = self.c
        differ = lambda p=0.15: r.random() < p
        value = r.choice(self.VALUES)
        fields = {}
        if differ(0.5):
            fields["MPN"] = r.choice(["LM317", 'q"uote', "a b"])
        if differ(0.3):
            fields["Datasheet"] = r.choice(["~", "", "https://example.com/a?b=c"])
        if differ(0.2):
            fields["Tolerance"] = "1%"
        flags = [f for f in ("dnp", "exclude_from_bom", "exclude_from_pos_files") if differ(0.25)]
        lines = ['\t\t(property %s %s (at 0 0 0) (layer "F.Fab") (hide yes) (uuid "%s") (effects (font (size 1 1))))' % (
            schematic.quote(k), schematic.quote(v), c.uuid()) for k, v in [("Value", value)] + sorted(fields.items())]
        if flags or differ(0.1):
            lines.append("\t\t(attr %s)" % " ".join(["smd"] + flags + (["board_only"] if differ(0.15) else [])))
        head, reference, rest = c.items[index].split("\n", 2)
        c.items[index] = "\n".join([head, reference] + lines + [rest])

        pins = {}
        for number, net in pads:
            if number:
                pins.setdefault(number, net if not net.startswith("unconnected-") else schematic.NO_CONNECT)
        for number in list(pins):
            if differ(0.12):
                pins[number] = r.choice(nets + [None, schematic.NO_CONNECT])
            elif differ(0.08):
                del pins[number]
        if differ():
            pins[str(len(pads) + 1)] = r.choice(nets + [None])
        if differ(0.1):
            pins = {"[1-%d]" % r.randint(2, 4): r.choice(nets)}
        symbol_fields = {k: v if not differ() else v + "x" for k, v in fields.items() if not differ(0.1)}
        if differ():
            symbol_fields["Extra"] = r.choice(["", "e"])
        lib_id = re.match(r'\t\(footprint "([^"]*)"', head).group(1)
        if differ():
            lib_id = r.choice(["", lib_id.upper(), "other:" + ref, "fuzz:other"])
        return {"reference": ref, "value": r.choice(self.VALUES) if differ() else value, "footprint": lib_id,
                "fields": symbol_fields, "filters": r.choice(self.FILTERS), "pins": list(pins.items()),
                "dnp": ("dnp" in flags) != differ(0.1), "in_bom": ("exclude_from_bom" in flags) == differ(0.1),
                "on_board": not differ(0.05)}

    # -- layers the board does not use --
    FONT = "(effects (font (size 1 1) (thickness 0.15)))"

    def drawing(self, kind, layer, x=0, y=0):
        """A graphic, text or text box on `layer` with its corner at (x, y) nm; kind without its
        gr_ or fp_ prefix, which the caller puts in the %s."""
        at = lambda dx, dy: "%s %s" % (mm(x + dx * 1000000), mm(y + dy * 1000000))
        body = {"line": "(start %s) (end %s)" % (at(0, 0), at(1, 1)),
                "arc": "(start %s) (mid %s) (end %s)" % (at(0, 1), at(1, 0), at(2, 1)),
                "circle": "(center %s) (end %s)" % (at(1, 1), at(2, 1)),
                "rect": "(start %s) (end %s)" % (at(0, 0), at(2, 1)),
                "poly": "(pts (xy %s) (xy %s) (xy %s))" % (at(0, 0), at(2, 0), at(1, 2)),
                "curve": "(pts (xy %s) (xy %s) (xy %s) (xy %s))" % (at(0, 0), at(1, 2), at(2, 0), at(3, 1)),
                "text": '"T" (at %s %s)' % (at(1, 1), self.pick(["0", "90"])),
                "text_box": '"T" (start %s) (end %s)' % (at(0, 0), at(4, 2))}[kind]
        tail = ' (layer "%s") (uuid "%s")' % (layer, self.c.uuid())
        if kind == "text":
            return "(%s_text " + body + tail + " " + self.FONT + ")"
        if kind == "text_box":
            return "(%s_text_box " + body + tail + " " + self.FONT + " (border yes) (stroke (width 0.1) (type solid)))"
        fill = "" if kind in ("line", "arc", "curve") else " (fill %s)" % self.pick(["yes", "no"])
        return "(%s_" + kind + " " + body + " (stroke (width 0.2) (type default))" + fill + tail + ")"

    DRAWINGS = ["line", "arc", "circle", "rect", "poly", "curve", "text", "text_box"]

    def m_off_drawing(self):
        cx, cy = self.cell()
        self.c.add("\t" + self.drawing(self.pick(self.DRAWINGS), self.pick(self.off), cx, cy) % "gr")

    def m_off_footprint(self):
        """A footprint with drawings and fields on such a layer (findings), and pads on it or on
        every copper layer (none), beside a track."""
        cx, cy = self.cell()
        off, extra = self.pick(self.off), []
        for kind in self.r.sample(self.DRAWINGS, self.r.randint(0, 3)):
            text = self.drawing(kind, off, 1000000, 1000000) % "fp"
            extra.append(text.replace("(fp_text ", "(fp_text user ", 1))
        for name in self.r.sample(["Value", "Datasheet", "Maker", "ki_fp_filters"], self.r.randint(0, 2)):
            extra.append('(property "%s" "%s" (at 0 3 0) (layer "%s")%s (uuid "%s") %s)' % (
                name, self.pick(["", "x"]), off, self.pick(["", " (hide yes)"]), self.c.uuid(), self.FONT))
        net = self.pick(self.netnames)
        pads = [("1", "thru_hole", "circle", (0, 0), 0, self.pad_body("circle", (1000000, 1000000), "F", net, "thru_hole", "0.5"))]
        if self.r.random() < 0.5:
            pads.append(("2", "smd", "rect", (2000000, 0), 0, '(size 1 1) (layers "%s")' % off))
        self.footprint("D%d" % len(self.c.items), (cx, cy), self.pick([0, 90, 45]), self.r.random() < 0.3, pads,
                       "\n\t\t".join(extra))
        self.track((cx - 2000000, cy + 700000), (cx + 2000000, cy + 700000), self.width(), self.layer(), self.pick(self.netnames))

    OFF_MOTIFS = ["m_parallel", "m_cross", "m_arc_track", "m_via_track", "m_via_track", "m_via_via", "m_via_via", "m_sizes",
                  "m_edge", "m_edge", "m_zone", "m_area", "m_area", "m_off_drawing", "m_off_drawing", "m_off_footprint"]

    def disabled_layers(self):
        """Items on copper layers the board does not use, on about one board in seven (item 55).
        Last, and drawn from a generator of its own, so the other boards are what they were."""
        r = random.Random(self.c.seed * 2246822519 + 55)
        if r.random() >= 0.15:
            return
        self.r = r
        self.off = ["In%d.Cu" % i for i in r.sample(range(self.c.inner + 1, 31), 2)]
        for _ in range(r.randint(4, 10)):
            getattr(self, self.pick(self.OFF_MOTIFS))()
        off, net = self.pick(self.off), self.pick([x for x in self.netnames if x])
        for _ in range(r.randint(0, 3)):
            layer = self.pick(["", "", '(layer inner) ', '(layer "In*.Cu") ', '(layer "%s") ' % off, '(layer "*.Cu") '])
            conds = ["A.Layer == '%s'" % off, "A.existsOnLayer('%s')" % off, "A.NetName == '%s'" % net, "A.Type == 'Via'"]
            if self.areas:
                conds.append("A.intersectsArea('%s')" % self.pick(self.areas))
            self.c.dru.append('(rule disabled%d %s(condition "%s") (constraint %s))' % (
                len(self.c.dru) + 1, layer, self.pick(conds),
                self.pick(["track_width (min 0.22mm)", "disallow track", "disallow via", "disallow buried_via micro_via",
                           "clearance (min 0.35mm)", "edge_clearance (min 0.6mm)", "hole_to_hole (min 0.35mm)"])))
        self.off = []

    # -- pads with a fault in their own definition, and net ties (item 58) --
    PAD_PROPERTIES = ["bga", "fiducial_glob", "fiducial_loc", "testpoint", "heatsink", "castellated", "mechanical", "pressfit"]
    ODD_LAYERS = ['"*.Cu" "*.Mask"', '"F.Cu" "F.Mask" "F.Paste"', '"F.Cu" "F.Mask" "F.Paste"', '"B.Cu" "B.Mask"', '"F.Cu" "B.Mask"',
                  '"In1.Cu"', '"F&B.Cu" "*.Mask"', '"B.Cu" "F.Paste"', '"*In.Cu"', '"F.Mask"']

    @staticmethod
    def odd(r, lo, hi):
        """A length between lo and hi (nm), often a round one, so sizes meet exactly."""
        step = r.choice([1, 10000, 50000, 100000, 100000])
        return round(r.uniform(lo, hi) / step) * step

    def odd_graphic(self, r, prefix="gr", tail="", kinds=("line", "line", "arc", "circle", "rect", "poly", "poly"), reach=1500000):
        """A pad primitive, or (prefix 'fp', with the layer in `tail`) a footprint's graphic."""
        k, w = r.choice(kinds), r.choice([0, 50000, 100000, 200000, self.odd(r, 0, 400000)])
        p = lambda: "%s %s" % (mm(self.odd(r, -reach, reach)), mm(self.odd(r, -reach, reach)))
        stroke = "(width %s)" % mm(w) if prefix == "gr" else "(stroke (width %s) (type solid))" % mm(w)
        fill = " (fill %s)" % r.choice(["yes", "no"]) if k in ("circle", "rect", "poly") else ""
        if self.creepage and k == "circle":  # a ring (unfilled or stroked) is an arc: see below
            w = 0
            stroke = "(width 0)" if prefix == "gr" else "(stroke (width 0) (type solid))"
            fill = " (fill yes)"
        end = " %s%s%s)" % (stroke, fill, tail)
        head = "(%s_%s " % (prefix, k)
        if k == "line":
            return head + "(start %s) (end %s)" % (p(), p()) + end
        if k == "arc":
            start, mid, stop = p(), p(), p()
            if self.creepage:  # creepage from an arc near a curved edge is not fully checked (a note says so)
                return "(%s_line (start %s) (end %s)" % (prefix, start, stop) + end
            return head + "(start %s) (mid %s) (end %s)" % (start, mid, stop) + end
        if k == "rect":
            start, stop = p(), p()
            if prefix == "fp" and any(a == b for a, b in zip(start.split(), stop.split())):
                self.flat_fp_rect = True
            return head + "(start %s) (end %s)" % (start, stop) + end
        if k == "circle":
            x, y = self.odd(r, -reach, reach), self.odd(r, -reach, reach)
            return head + "(center %s %s) (end %s %s)" % (mm(x), mm(y), mm(x + self.odd(r, 50000, 800000)), mm(y)) + end
        return head + "(pts %s)" % " ".join("(xy %s)" % p() for _ in range(r.choice([3, 4, 4, 5, 7]))) + end

    def odd_shape(self, r):
        """(shape word, (size x, y), the rest of its definition) for a pad or a padstack layer."""
        s = r.choice(["circle", "rect", "oval", "trapezoid", "roundrect", "chamfer", "custom", "custom", "custom"])
        size, more = (self.odd(r, 50000, 1600000), self.odd(r, 50000, 1600000)), ""
        if s == "trapezoid":
            d = self.odd(r, -1000000, 1000000)
            more = "(rect_delta %s %s)" % r.choice([(mm(d), "0"), ("0", mm(d))])
        elif s in ("roundrect", "chamfer"):
            more = "(roundrect_rratio %.4f)" % r.uniform(0, 0.5)
            if s == "chamfer":
                corners = r.sample(["top_left", "top_right", "bottom_left", "bottom_right"], r.randint(1, 4))
                more += " (chamfer_ratio %.4f) (chamfer %s)" % (r.uniform(-0.05, 0.6), " ".join(corners))
                s = "roundrect"
        elif s == "custom":
            more = "(options (clearance outline) (anchor %s)) (primitives %s)" % (
                r.choice(["circle", "rect"]), " ".join(self.odd_graphic(r) for _ in range(r.choice([1, 1, 2, 3]))))
        return s, size, more

    def odd_pad(self, r):
        """A pad for KiCad's padstack checks: any kind on any layers, with a hole, margins, a
        property and layers of its own that can be wrong. The last value is whether a side of the
        hole is equal to a side of the pad."""
        shape, size, more = self.odd_shape(r)
        equal = False
        kind = r.choice(["smd", "thru_hole", "thru_hole", "np_thru_hole", "np_thru_hole", "connect"])
        body = ["(size %s %s)" % (mm(size[0]), mm(size[1]))]
        if "thru" in kind and r.random() < 0.95:
            a, b = size if r.random() < 0.2 else (self.odd(r, 0, 1400000), self.odd(r, 0, 1400000))
            equal = a in size or b in size
            off = " (offset %s %s)" % (mm(self.odd(r, -600000, 600000)), mm(self.odd(r, -600000, 600000))) if r.random() < 0.3 else ""
            body.append("(drill %s%s)" % (r.choice([mm(a), "oval %s %s" % (mm(a), mm(b))]), off))
        body.append("(layers %s)" % r.choice(self.ODD_LAYERS))
        for word, chance, lo, hi in (("clearance", 0.2, -200000, 300000), ("solder_mask_margin", 0.25, -1500000, 300000),
                                     ("solder_paste_margin", 0.25, -1500000, 300000)):
            if r.random() < chance:
                body.append("(%s %s)" % (word, mm(self.odd(r, lo, hi))))
        if r.random() < 0.15:
            body.append("(solder_paste_margin_ratio %.4f)" % r.uniform(-1.2, 0.3))
        if r.random() < 0.3:
            body.append("(property pad_prop_%s)" % r.choice(self.PAD_PROPERTIES))
        body.append(more)
        if r.random() < 0.25:
            mode, names = r.choice([("front_inner_back", ["Inner", "B.Cu", "F.Cu"]), ("custom", ["In1.Cu", "B.Cu", "F.Cu", "In2.Cu", "In7.Cu"])])
            layers = []
            for n in r.sample(names, r.randint(1, 3)):
                s, z, m = self.odd_shape(r)
                layers.append('(layer "%s" (shape %s) (size %s %s) %s)' % (n, s, mm(z[0]), mm(z[1]), m))
            body.append("(padstack (mode %s) %s)" % (mode, " ".join(layers)))
        return kind, shape, " ".join(body), equal

    def m_odd_pads(self, r):
        for _ in range(r.randint(2, 6)):
            if not self.cells:
                return
            kind, shape, body, equal = self.odd_pad(r)
            angle = r.choice([0, 0, 90, 45, round(r.uniform(0, 360), 1)])
            if equal:  # turned, the rounded corners are less than 1 nm apart: HyperDRC doesn't decide those
                angle = round(angle / 90) % 4 * 90
            attr = "smd" if kind == "thru_hole" else "through_hole"
            self.footprint("D%d" % len(self.c.items), self.cell(), angle, r.random() < 0.3,
                           [("" if kind == "np_thru_hole" else "1", kind, shape, (0, 0), 0, body)], "(attr %s)" % attr)

    def m_net_tie(self, r):
        """A net-tie footprint: two or three pads, and copper drawn over some of them. Nothing in
        it is symmetrical: where two graphics are equally near, KiCad's choice is its own."""
        if not self.cells:
            return
        numbers = r.choice([("1", "2"), ("1", "2"), ("1", "3"), ("1", "2", "3"), ("3", "3")])
        groups = r.choice(['"1,2"', '"1" "2"', '"1" "2,3"', '"1, 2"'])
        layers = [r.choice(["F.Cu", "F.Cu", "F.Cu", "B.Cu"] + self.c.copper()) for _ in range(r.randint(1, 3))]
        # Drawn copper can block the gap of a differential pair. On boards
        # with a dedicated pair, test the pad groups without graphics.
        if self.c.profiles or bench.UNCOUPLED in self.c.severities:
            layers = []
        graphics = [self.odd_graphic(r, "fp", ' (layer "%s") (uuid "%s")' % (layer, self.c.uuid()), reach=1900000) for layer in layers]
        pads = []
        for i, n in enumerate(numbers):
            shape = r.choice(["rect", "oval", "circle", "roundrect"])
            size = (r.randrange(500000, 1100000), r.randrange(500000, 1100000))
            kind = r.choice(["smd", "smd", "thru_hole"])
            body = self.pad_body(shape, size, "F", r.choice(["", "N1", "N2"]), kind, mm(250001) if kind == "thru_hole" else None)
            pads.append((n, kind, shape, (1700000 * (i - 1) + r.randrange(200000), r.randrange(-400000, 400000)), 0, body))
        self.footprint("T%d" % len(self.c.items), self.cell(), r.choice([0, 90, 30, round(r.uniform(0, 360), 1)]), r.random() < 0.3,
                       pads, '(attr smd board_only exclude_from_bom) (net_tie_pad_groups %s "X,X") %s'
                       % (groups, " ".join(graphics)))

    def pad_generator(self):
        r = random.Random(self.c.seed * 2654435761 + 58)
        return r if r.random() >= 0.2 else None

    def pad_checks(self):
        """Faulty pads and net ties on most boards without zones, drawn from a generator of their own
        after everything else, so the other items are what they were before these came. With
        zones, hyperdrc reads the board that KiCad saved, and KiCad's writer changes such pads (a
        slot 0 wide loses that 0, a padstack gets the layers that it did not have), so the two
        would check different pads. No net ties with creepage rules: a path can run through
        drawn copper, which isn't read yet."""
        r = self.pad_generator()
        if self.c.zones or r is None:
            return
        self.c.paste = True
        self.c.severities.update({"footprint_type_mismatch": "warning" if self.c.seed % 2 else "error",
                                  "footprint": "error" if self.c.seed % 2 else "warning"})
        self.m_odd_pads(r)
        untyped_assertion = any("constraint assertion" in d and '(condition "A.Type ==' not in d for d in self.c.dru)
        if not self.creepage and not untyped_assertion:
            for _ in range(r.randint(1, 2)):
                self.m_net_tie(r)

    def m_ends(self):
        """One net's copper joined end to end, for the dangling tests: a pad, a via, a zone or
        nothing at the start, one to three tracks or arcs, and at the far end a pad, a via, a
        zone, a track's middle or nothing. Each joint is on the spot, or off by what its copper
        reaches plus or minus the deltas."""
        cx, cy = self.cell()
        net, lay, w = self.pick([n for n in self.netnames if n]), self.layer(), self.width()
        a = self.angle()
        exact = self.axis(a) or not self.creepage
        # Steps along the direction, all from the cell's middle: at() is a point on that line.
        at = lambda x, y=0: tuple(c + d for c, d in zip((cx, cy), rot(x, y, a)))

        def touch(*curved):
            """Keep the four original choices for arc and rotated creepage joints."""
            return self.pick(TOUCH_NM if exact and not any(curved) else [-5, 5, -EPS_NM, EPS_NM])

        def reach(r, curved):
            """How far a track end sits from the middle of something round of radius r."""
            return self.pick([0, 0, 0, r + w / 2 + touch(curved)])

        def anchor(x, toward, curved):
            """Something at x for the end of a track (or arc) to meet; returns that end."""
            kind = self.pick(["pad", "via", "zone", "track", "air"])
            r = 0
            if kind == "pad":
                pth = self.r.random() < 0.4
                r = 400000
                body = self.pad_body("circle", (2 * r, 2 * r), lay[0] if lay in ("F.Cu", "B.Cu") else "F", net,
                                     "thru_hole" if pth else "smd", mm(400000) if pth else None)
                self.footprint("J%d" % len(self.c.items), at(x), 0, False, [("1", "thru_hole" if pth else "smd", "circle", (0, 0), 0, body)])
            elif kind == "via":
                vk = self.via_kind()
                size, drill = self.via_dims(vk)
                r = size / 2
                self.via(at(x), size, drill, net, vk)
                # Two stubs on one layer must not form an off-axis straight
                # joint. KiCad can round its angle differently on ARM (seed 89).
                layers = set()
                for _ in range(self.r.randint(0, 2)):
                    d, layer = self.pick([-900000, 900000]), self.layer()
                    end = at(x, d)
                    if layer in layers and not self.axis(a):
                        end = (at(x)[0], at(x)[1] + d)
                    self.track(at(x), end, w, layer, net)
                    layers.add(layer)
            elif kind == "zone" and not self.reserve_for_pads:
                h = 900000
                x0, y0 = at(x)
                self.c.add(self.zone_text(net, self.pick([lay, lay, self.layer()]),
                                          [(x0 - h, y0 - h), (x0 + h, y0 - h), (x0 + h, y0 + h), (x0 - h, y0 + h)]))
                self.c.zones = True
            elif kind == "track":
                self.track(at(x, -900000), at(x, 900000), w, lay, net)
                r = w / 2
            return x + toward * reach(r, curved)

        stops = sorted(self.r.randint(-1500000, 1500000) for _ in range(self.r.randint(0, 2)))
        # Which pieces are arcs. The first and last pieces are always long enough for one.
        ends = [-1500000] + stops + [1500000]
        arcs = [self.r.random() < 0.25 and (i in (0, len(stops)) or ends[i + 1] - ends[i] > 1000000) for i in range(len(stops) + 1)]
        x0, x1 = anchor(-3000000, 1, arcs[0]), anchor(3000000, -1, arcs[-1])
        points = [x0] + stops + [x1]
        for i, (p, q) in enumerate(zip(points, points[1:])):
            if i < len(stops) and self.r.random() >= 0.7:
                q -= w + touch(arcs[i], arcs[i + 1])
            if arcs[i]:
                self.arc(at(p), at((p + q) / 2, (q - p) / 4), at(q), w, lay, net)
            else:
                self.track(at(p), at(q), w, lay, net)
        if self.r.random() < 0.3:                    # both its ends on whatever is there
            x = self.pick(points)
            self.track(at(x - 50000), at(x + self.pick([-50000, 50000, 60000])), 100000, lay, net)

    def m_arc_pad(self):
        """An arc that starts in or near a pad of its net and ends on a track: KiCad connects it to a
        rectangle on the axes only if its centre line crosses the outline."""
        r = self.r
        cx, cy = self.cell()
        net, side = self.pick([n for n in self.netnames if n]), self.pick(["F", "B"])
        shape = self.pick(["rect", "rect", "roundrect", "trapezoid", "oval", "circle"])
        sx, sy = r.randint(300000, 1500000), r.randint(300000, 1500000)
        if shape == "circle":
            sy = sx
        body = self.pad_body(shape, (sx, sy), side, net, "smd", None)
        self.footprint("J%d" % len(self.c.items), (cx, cy), self.pick([0, 0, 90, 37]), False,
                       [("1", "smd", shape, (0, 0), 0, body)])
        s = (cx + r.uniform(-0.7, 0.7) * sx, cy + r.uniform(-0.7, 0.7) * sy)
        R, a0 = r.randint(150000, 1200000), r.uniform(-math.pi, math.pi)
        pts = self.arc_points(s[0] - R * math.cos(a0), s[1] - R * math.sin(a0), R, a0, r.uniform(0.5, 4.5), True)
        e, w = pts[2], self.width()
        self.track(e, (e[0] + self.pick([-800000, 800000]), e[1]), w, side + ".Cu", net)
        self.arc(*(pts if r.random() < 0.5 else pts[::-1]), w=w, layer=side + ".Cu", net=net)

    def machining(self, width):
        """The fields of a bore `width` wide: a second drill from either side, one or two of them,
        or a counterbore or countersink of some depth."""
        cu = self.c.copper()
        k = self.r.randrange(len(cu))
        span = self.pick([(cu[-1], cu[k]), (cu[0], cu[k])])
        kind = self.pick(["backdrill", "backdrill", "tertiary_drill", "both", "counterbore", "countersink"])
        drill = ' (%s (size %s) (layers "%s" "%s"))'
        if kind == "both":
            return drill % ("backdrill", mm(width), cu[-1], cu[k]) + drill % ("tertiary_drill", mm(width), cu[0], cu[0])
        if kind in ("backdrill", "tertiary_drill"):
            return drill % ((kind, mm(width)) + span)
        text = " (%s_post_machining %s (size %s)" % (self.pick(["front", "back"]), kind, mm(width))
        if kind == "counterbore" or self.r.random() < 0.5:
            text += " (depth %s)" % mm(self.r.randint(10, 1700) * 1000)
        if kind == "countersink":
            text += " (angle %d)" % self.pick([60, 82, 90, 100, 120])
        return text + ")"

    def m_bored(self):
        """A backdrilled or post-machined via or pad, tracks of its net ending on it on some
        layers, and a track or a second via or pad near the bore. A bore narrower than its pad
        has no neighbour: KiCad doesn't look at the copper left round it, and hyperdrc then says
        that its check isn't complete."""
        free = bool(self.cells)
        cx, cy = self.cell()
        n1, n2 = self.nets2()
        a = self.angle()
        narrow = self.r.random() < 0.2
        if narrow and not free:
            # cell() now draws an arbitrary point, even on another track.
            # Put these bores (at most four) between the occupied cells.
            # Keep the draws above so later items retain their geometry.
            self.overflow_bores += 1
            cx, cy = self.overflow_bores * self.CELL, self.CELL

        def item(p, net):
            kind = self.via_kind()
            size, drill = self.via_dims(kind)
            width = size - 100000 if narrow else size + self.pick([0, 50000, 100000, 300000, 600000])
            fields = self.machining(width)
            if self.r.random() < 0.3:
                fields += " (remove_unused_layers yes) (keep_end_layers %s)" % self.pick(["yes", "no"])
            if self.r.random() < 0.6:
                self.via(p, size, drill, net, kind, fields)
            else:
                pad = "thru_hole"
                if not narrow and self.r.random() < 0.25:
                    # Not plated, so without a net, and in half of them all hole.
                    pad, net = "np_thru_hole", None
                    drill = self.pick([drill, size])
                body = self.pad_body("circle", (size, size), "F", net, pad, mm(drill), extra=fields.strip())
                self.footprint("B%d" % len(self.c.items), p, 0, False, [("1", pad, "circle", (0, 0), 0, body)])
            return width, drill, net

        # No pad then decides the net of tracks at an unplated pad: they have none either, for
        # KiCad picks one of two by memory layout where they touch the second item.
        width, drill, n1 = item((cx, cy), n1)
        for layer in self.r.sample(self.c.copper(), self.r.randint(1, len(self.c.copper()))):
            q = rot(-self.r.randint(1000000, 3000000), 0, a)
            self.track((cx, cy), (cx + q[0], cy + q[1]), self.width(), layer, n1)
        if narrow:
            return
        if self.r.random() < 0.7:
            w = self.width()
            g = self.gap(turned=not self.axis(a))
            d = width / 2 + w / 2 + g
            n2 = self.padless_net2(n1, n2, g <= 1000)
            p, q = rot(d, -1500000, a), rot(d, 1500000, a)
            self.track((cx + p[0], cy + p[1]), (cx + q[0], cy + q[1]), w, self.layer(), n2)
        else:
            # The second item's bore isn't known yet: a gap to a bore of the first one's size.
            d = width + abs(self.boundary_gap())
            p = rot(d, 0, a)
            item((cx + p[0], cy + p[1]), n2)

    MOTIFS = ["m_parallel", "m_parallel", "m_end_to_end", "m_cross", "m_arc_track", "m_arc_track", "m_arc_arc",
              "m_via_track", "m_via_via", "m_via_via", "m_sizes", "m_pad_track", "m_pad_track", "m_pad_pad",
              "m_edge", "m_edge", "m_zone", "m_area"]

    # -- courtyards (drawn from a generator of their own, after everything else, so the rest of
    # a board is what it was before courtyards were generated) --
    COURTYARDS = ["rect", "rect", "rect", "rect", "lines", "lines", "circle", "poly", "slot", "ring", "round", "bowtie", "open", "apart", "missing", "thin"]
    COURTYARD_GAPS_NM = [0, 5000, 15000, 19999, 20000, 20001, 25000]    # KiCad joins ends up to 20 um apart

    def courtyard_graphic(self, kind, body, side):
        return '(fp_%s %s (stroke (width 0.05) (type default))%s (layer "%s.CrtYd") (uuid "%s"))' % (
            kind, body, "" if kind in ("line", "arc") else " (fill no)", side, self.c.uuid())

    def courtyard_lines(self, r, pts, side, close=True):
        """Lines from point to point, in any order and direction."""
        out = []
        for p, q in zip(pts, pts[1:] + (pts[:1] if close else [])):
            if r.random() < 0.3:
                p, q = q, p
            out.append(self.courtyard_graphic("line", "(start %s %s) (end %s %s)" % tuple(mm(v) for v in p + q), side))
        r.shuffle(out)
        return out

    def courtyard(self, r, shape, hx, hy, side):
        """The graphics of one courtyard, reaching to x = hx on its right (thin ones apart)."""
        g, xy = self.courtyard_graphic, lambda pts: " ".join("(xy %s %s)" % (mm(x), mm(y)) for x, y in pts)
        box = [(-hx, -hy), (hx, -hy), (hx, hy), (-hx, hy)]
        rect = lambda x, y: g("rect", "(start %s %s) (end %s %s)" % (mm(-x), mm(-y), mm(x), mm(y)), side)
        if shape == "missing":
            return []
        if shape == "thin":
            # The 5 um shrink leaves nothing, too little for KiCad's triangles (10 and 24 nm), or
            # enough (80 and 200 nm). In between it depends on the order of the corners.
            return [rect(hx, r.choice([4000, 5000, 5005, 5012, 5040, 5100]))]
        if shape == "apart":                                    # lines with gaps: a finding for each
            return [g("line", "(start %s %s) (end %s %s)" % (mm(hx * x // 3), mm(hy * y // 3), mm(hx * x // 3 + hx // 9), mm(hy * (y + s) // 3)), side)
                    for x in (-3, 0, 2) for y in (-3, 0, 2)[:r.randint(1, 3)] for s in (r.choice((0, 1)),)]
        if shape == "lines":
            return self.courtyard_lines(r, box + [(-hx, -hy + r.choice(self.COURTYARD_GAPS_NM))], side, close=False)
        if shape == "open":
            return self.courtyard_lines(r, box, side, close=False) + ([rect(hx // 2, hy // 2)] if r.random() < 0.3 else [])
        if shape == "bowtie":
            # Unequal halves: of equal ones KiCad can keep either, by the order of the lines, which
            # it changes when it saves the board (the fixture `courtyards` has such a one).
            return self.courtyard_lines(r, [(-hx, -hy), (hx, hy), (hx, -hy), (-hx, hy // 2)], side)
        if shape == "circle":
            return [g("circle", "(center 0 0) (end %s 0)" % mm(hx), side)]
        if shape == "poly":
            n = r.randint(3, 9)
            turn = [(k + 0.7 * r.random()) * 2 * math.pi / n for k in range(1, n)]
            size = [hx * r.uniform(0.4, 1) for _ in turn]
            return [g("poly", "(pts %s)" % xy([(hx, 0)] + [(round(d * math.cos(a)), round(d * math.sin(a))) for a, d in zip(turn, size)]), side)]
        if shape == "ring":
            return [rect(hx, hy), rect(hx * 3 // 5, hy * 3 // 5)] + ([rect(hx // 5, hy // 5)] if r.random() < 0.3 else [])
        if shape == "round":                                    # a polygon with an arc for its right side
            return [g("poly", "(pts %s (arc (start 0 %s) (mid %s 0) (end 0 %s)))" % (
                xy([(-hx, hy), (-hx, -hy)]), mm(-hy), mm(hx), mm(hy)), side)]
        if shape == "slot":                                     # two lines and two arcs
            x = hx // 2
            bow = "(start %s %s) (mid %s 0) (end %s %s)"
            ends = [bow % tuple(mm(v) for v in ((sx * x, e * hy, sx * hx, sx * x, -e * hy)))
                    for sx, e in ((1, r.choice([-1, 1])), (-1, r.choice([-1, 1])))]
            return [g("arc", ends[0], side), g("arc", ends[1], side)] + [
                g("line", "(start %s %s) (end %s %s)" % (mm(-x), mm(y), mm(x), mm(y)), side) for y in (-hy, hy)]
        return [rect(hx, hy)]

    def courtyards(self):
        """Groups of footprints below the board, each with one in the middle, one placed by its
        courtyard's right edge and one whose hole is placed there: at the distance where KiCad's
        shrunk courtyards touch (or are at a rule's clearance), and a few nm either side."""
        r = random.Random(self.c.seed * 2654435761 + 17)
        if r.random() < 0.5:
            return
        self.c.severities.update({t: s for t, s in (
            ("missing_courtyard", r.choice(["warning", "error", ""])), ("malformed_courtyard", r.choice(["", "", "warning", "ignore"])),
            ("courtyards_overlap", r.choice(["", "", "", "warning", "ignore"])), ("pth_inside_courtyard", r.choice(["", "", "warning", "ignore"]))) if s})
        n, rules, near = r.randint(2, 6), [], [0]
        for k in range(r.choice([0, 1, 2])):
            v = r.choice([100000, 250000, 400001, 0, -100000])
            near.append(max(v, 0))
            cond = r.choice(["", "A.Reference == 'CA%d'" % r.randrange(n), "A.Reference == 'CB%d' && B.Reference == 'CA%d'" % ((r.randrange(n),) * 2),
                             "A.Layer == 'B.Cu'", "A.Type == 'Footprint'"])
            rules.append("(rule y%d %s%s%s(constraint courtyard_clearance (min %smm)))" % (
                k + 1, r.choice(["", "", "", "(severity warning) ", "(severity ignore) "]), r.choice(["", "", '(layer "F.Cu") ', '(layer "B.Cu") ', "(layer outer) "]),
                '(condition "%s") ' % cond if cond else "", mm(v)))
        self.c.dru[:0] = rules
        for k in range(n):
            cx, cy = 7000000 + k % 5 * 15000000, self.H + 15000000 + k // 5 * 15000000
            turn = r.choice([0, 0, 90, 180, 270, 45, round(r.uniform(0, 360), 1)])
            hx, hy = r.randint(1000000, 2500000), r.randint(600000, 2500000)
            wide = hx if turn % 180 == 0 else hy                # how far the middle one reaches to the right
            exact = turn % 90 == 0
            sides = lambda: r.choice(["F", "F", "F", "B", "FB"])

            def one(ref, p, angle, shape, x, y, pads=()):
                extra = [t for side in sides() for t in self.courtyard(r, shape, x, y, side)]
                if r.random() < 0.3 or shape == "missing" and r.random() < 0.6:
                    extra.insert(0, "(attr allow_missing_courtyard)")
                self.footprint(ref + str(k), p, angle, r.random() < 0.2, list(pads), "\n\t\t".join(extra))

            one("CA", (cx, cy), turn, r.choice(self.COURTYARDS), hx, hy)
            off = r.choice(near) - 10000 + r.choice([-600, -2, -1, 0, 1, 2, 600]) if r.random() < 0.7 else r.randint(-2000000, 500000)
            bx, by = r.randint(500000, 1500000), r.randint(500000, 1500000)
            one("CB", (cx + wide + bx + off, cy + r.randint(-300000, 300000)), 180 if r.random() < 0.8 else r.choice([0, 90, 33.3]),
                r.choice(self.COURTYARDS), bx, by)
            d = r.choice([600000, 800000, 1000000])
            slot = r.random() < 0.3
            at = wide - 5000 + d // 2 + r.choice([-600, -2, -1, 0, 1, 2, 600]) if exact and r.random() < 0.6 else r.randint(0, wide + 500000)
            plated = r.random() < 0.6
            body = "(size %s %s) (drill %s) (layers \"%s\" \"*.Mask\")%s%s" % (
                (mm(d + 400000 * plated), mm(d + 400000 * plated + 600000 * slot), "oval %s %s" % (mm(d), mm(d + 600000)) if slot else mm(d),
                 "*.Cu" if plated else "F&B.Cu", " (property pad_prop_heatsink)" if plated and r.random() < 0.2 else "",
                 ' (net %d "N1")' % self.c.net("N1") if plated else ""))
            # above the pair, so that its hole is not at theirs
            one("CH", (cx + at, cy - hy // 2), 0, "missing" if r.random() < 0.8 else "rect", 700000, 700000,
                [("1" if plated else "", "thru_hole" if plated else "np_thru_hole", "oval" if slot else "circle", (0, 0), 0, body)])

    def m_via_centre(self):
        """One to three tracks or arcs of one net with an end at the centre of a via, 1 nm or more
        from it, or at the edge of the via plus or minus 1 nm. Sometimes the other end of a track is
        in the same via, or near the centre of a second one."""
        cx, cy = self.cell()
        kind, net = self.via_kind(), self.pick(self.netnames)
        size, drill = self.via_dims(kind)
        # Without arcs, the via can lose its pad on unused layers. KiCad then connects a track to the
        # bare hole. That can be an exact tie, which hyperdrc decides as KiCad does for straight tracks only.
        removed = self.r.random() < 0.3 and not self.creepage
        extra = " (remove_unused_layers yes)" if removed else ""
        if self.c.inner and not self.creepage and not removed and kind is None:
            # Keep the same tracks and random choices. A larger inner pad changes
            # the hit test even for a track that connects to the front of the via.
            mode, layer = ("custom", "In1.Cu") if self.c.seed % 2 else ("front_inner_back", "Inner")
            extra = f' (padstack (mode {mode}) (layer "{layer}" (size {mm(size + 200001)})) (layer "B.Cu" (size {mm(size)})))'
        self.via((cx, cy), size, drill, net, kind, extra=extra)

        def off(size):
            d = self.pick([0, 0, 1, 100, 100000, size // 2 - 1, size // 2, size // 2 + 1, self.r.randint(0, size)])
            return rot(d, 0, self.angle())
        lay = self.layer()
        for _ in range(self.r.randint(1, 3)):
            x, y = off(size)
            p, w = (cx + x, cy + y), self.width()
            if self.r.random() < 0.3:
                lay = self.layer()
            if not removed and self.r.random() < 0.3:
                R, a = self.r.randint(500000, 1000000), self.r.uniform(-math.pi, math.pi)
                s, m, e = self.arc_points(p[0] - R * math.cos(a), p[1] - R * math.sin(a), R, a, self.r.uniform(0.5, 2.5), True)
                if self.r.random() < 0.5:
                    s, e = e, s
                self.arc(s, m, e, w, lay, net)
                continue
            roll = self.r.random()
            if roll < 0.1:
                x, y = off(size)
                q = (cx + x, cy + y)
            else:
                x, y = rot(self.r.randint(2000000, 3500000), 0, self.angle())
                q = (cx + x, cy + y)
                if roll < 0.25:
                    x, y = off(size)
                    self.via((q[0] + x, q[1] + y), size, drill, net, kind)
            if self.r.random() < 0.5:
                p, q = q, p
            self.track(p, q, w, lay, net)

    def outline(self):
        W, H = self.W, self.H
        stroke = '(stroke (width 0.05) (type default))'
        self.corner = 0
        if self.r.random() < 0.5:
            self.c.add('\t(gr_rect (start 0 0) (end %s %s) %s (fill no) (layer "Edge.Cuts") (uuid "%s"))' % (
                mm(W), mm(H), stroke, self.c.uuid()))
        else:
            R = self.corner = self.pick([2000000, 3000000])
            k = R * (1 - math.sqrt(0.5))
            lines = [((R, 0), (W - R, 0)), ((W, R), (W, H - R)), ((W - R, H), (R, H)), ((0, H - R), (0, R))]
            arcs = [((W - R, 0), (W - k, k), (W, R)), ((W, H - R), (W - k, H - k), (W - R, H)),
                    ((R, H), (k, H - k), (0, H - R)), ((0, R), (k, k), (R, 0))]
            pieces = []
            turned = [self.r.random() < 0.5 for _ in arcs]      # arcs drawn in either direction
            for (p, q) in lines:
                pieces.append('\t(gr_line (start %s %s) (end %s %s) %s (layer "Edge.Cuts") (uuid "%s"))' % (
                    mm(p[0]), mm(p[1]), mm(q[0]), mm(q[1]), stroke, self.c.uuid()))
            for (s, m, e), turn in zip(arcs, turned):
                if turn:
                    s, e = e, s
                pieces.append('\t(gr_arc (start %s %s) (mid %s %s) (end %s %s) %s (layer "Edge.Cuts") (uuid "%s"))' % (
                    mm(s[0]), mm(s[1]), mm(m[0]), mm(m[1]), mm(e[0]), mm(e[1]), stroke, self.c.uuid()))
            # Half of them as one rectangle with a corner radius: the same outline. Drawn from a
            # generator of its own, so the other items of each board stay what they were (the
            # numbers of the footprints change).
            # The groove check needs the separate sides and arcs.
            if self.extended and self.groove_rng() is None and random.Random(self.c.seed * 2654435761 + 101).random() < 0.5:
                pieces = ['\t(gr_rect (start 0 0) (end %s %s) (radius %s) %s (fill no) (layer "Edge.Cuts") (uuid "%s"))' % (
                    mm(W), mm(H), mm(R), stroke, uuid.uuid5(NAMESPACE, "%d/outline" % self.c.seed))]
            for piece in pieces:
                self.c.add(piece)
        self.c.fixed = len(self.c.items)
        cx, cy = self.cell()
        self.hole = (cx, cy, self.pick([1000000, 1500000]))
        self.c.add('\t(gr_circle (center %s %s) (end %s %s) %s (fill no) (layer "Edge.Cuts") (uuid "%s"))' % (
            mm(cx), mm(cy), mm(cx + self.hole[2]), mm(cy), stroke, self.c.uuid()))

    # -- graphics on copper layers (docs/PLAN.md, item 10) --
    GRAPHIC_SHAPES = ["line", "arc", "circle", "rect", "poly", "curve"]

    def graphic_shape(self, turned):
        """A graphic about the origin: (shape, points in nm, stroke width, fill, corner radius,
        how far its copper reaches along +y at x = 0, whether that side is straight). turned: it
        will not stay on the axes, so its fill is left to polygons."""
        r = self.r
        shape = self.pick(self.GRAPHIC_SHAPES)
        w = self.width()
        fill, radius = "no", 0
        if shape == "line":
            L = r.randint(500000, 2000000)
            return shape, [(-L, 0), (L, 0)], w, fill, radius, w / 2, True
        if shape == "arc":
            R, half = r.randint(600000, 2000000), r.uniform(0.3, 2.4)
            pts = [(R * math.sin(t), R * math.cos(t)) for t in (-half, 0, half)]
            return shape, pts if r.random() < 0.5 else pts[::-1], w, fill, radius, R + w / 2, False
        if shape == "curve":
            L, h = r.randint(500000, 2000000), r.randint(200000, 1500000)
            pts = [(-L, 0), (-L / 2, h), (L / 2, h), (L, 0)]
            return shape, pts, w, fill, radius, 0.75 * h + w / 2, False
        fill = self.pick(["no", "yes", "yes", "hatch"])
        if fill != "no" and r.random() < 0.4:
            w = 0
        if shape == "circle":
            R = r.randint(300000, 1500000)
            return shape, [(0, 0), (R, 0)], w, fill, radius, R + w / 2, False
        hx, hy = r.randint(400000, 1500000), r.randint(400000, 1500000)
        if shape == "rect":
            if r.random() < 0.4:
                radius = self.pick([100000, min(hx, hy) // 2, min(hx, hy)])
            return shape, [(-hx, -hy), (hx, hy)], w, fill, radius, hy + w / 2, radius == 0 and not turned
        pts = [(-hx, -hy), (hx, -hy), (hx, hy), (-hx, hy)]
        if r.random() < 0.3:                          # an arched side opposite the one tested
            pts = [(hx, hy), (-hx, hy), ("arc", (-hx, -hy), (0, -hy - 300000), (hx, -hy))]
        elif r.random() < 0.3:                        # a notch in it
            pts = [(-hx, -hy), (0, 0), (hx, -hy), (hx, hy), (-hx, hy)]
        return shape, pts, w, fill, radius, hy + w / 2, not turned

    def graphic_text(self, prefix, spec, layer, net="", place=lambda p: p):
        """The s-expression of a graphic from graphic_shape(), its points placed."""
        shape, pts, w, fill, radius = spec[:5]
        xy = lambda key, p: "(%s %s %s)" % ((key,) + tuple(mm(v) for v in place(p)))
        if shape == "line":
            body = xy("start", pts[0]) + " " + xy("end", pts[1])
        elif shape == "arc":
            self.graphic_arc = True
            body = " ".join(xy(k, p) for k, p in zip(("start", "mid", "end"), pts))
        elif shape == "circle":
            body = xy("center", pts[0]) + " " + xy("end", pts[1])
        elif shape == "rect":
            body = xy("start", pts[0]) + " " + xy("end", pts[1])
            if radius:
                body += " (radius %s)" % mm(radius)
        else:
            out = []
            for p in pts:
                if p[0] == "arc":
                    out.append("(arc %s)" % " ".join(xy(k, q) for k, q in zip(("start", "mid", "end"), p[1:])))
                else:
                    out.append(xy("xy", p))
            body = "(pts %s)" % " ".join(out)
        layers = '(layer "%s")' % layer
        if layer in ("F.Cu", "B.Cu") and self.r.random() < 0.2:
            layers = '(layers "%s" "%s.Mask")' % (layer, layer[0])
        return '(%s_%s %s (stroke (width %s) (type solid))%s %s%s (uuid "%s"))' % (
            prefix, shape, body, mm(w), "" if shape in ("line", "arc", "curve") else " (fill %s)" % fill, layers,
            " (net %d)" % self.c.net(net) if net and prefix == "gr" else "", self.c.uuid())

    def g_beside(self):
        """A graphic, on the board or in a footprint, with something a threshold away from it."""
        cx, cy = self.cell()
        on_board = self.r.random() < 0.55
        deg = self.pick([0, 0, 90, 180, 270, 45, round(self.r.uniform(0, 360), 1)])
        turned = deg % 90 != 0
        spec = self.graphic_shape(turned)
        while on_board and turned and spec[0] == "rect":     # a board's rectangles are on the axes
            spec = self.graphic_shape(turned)
        a = math.radians(-deg)
        place = lambda p: tuple(o + v for o, v in zip((cx, cy), rot(p[0], p[1], a)))
        reach, exact = spec[5], spec[6]
        n1, n2 = self.nets2()
        lay = self.layer()
        w = self.width()
        what = self.pick(["track", "track", "via", "graphic", "footprint graphic", "pad"])
        if what == "via":
            kind = self.via_kind()
            size, drill = self.via_dims(kind)
            hole = self.r.random() < 0.4
            far = (drill if hole else size) / 2
        else:
            hole, far = False, w / 2
        target = "hole_clearance" if hole else "clearance"
        g = self.gap(target) if exact else self.boundary_gap(target)
        d = reach + far + g
        if on_board and what in ("track", "via", "graphic"):
            n2 = self.padless_net2(n1, n2, g <= 1000)
        half = self.r.randint(100000, 400000)
        p, q = place((-half, d)), place((half, d))
        own = []                                              # what goes in the graphic's footprint
        if what == "track":
            self.track(p, q, w, lay, n2)
        elif what == "via":
            self.via(place((0, d)), size, drill, n2, kind)
        elif what == "graphic":
            self.c.add("\t" + self.graphic_text("gr", ("line", [p, q], w, "no", 0), lay, n2))
        elif what == "footprint graphic":
            line = self.graphic_text("fp", ("line", [(-half, 0), (half, 0)], w, "no", 0), lay)
            self.footprint("L%d" % len(self.c.items), place((0, d)), deg, False, [], line)
        else:
            shape = self.pick(["oval", "circle", "rect"] if exact else ["oval", "circle"])
            size = (2 * half + w, w) if shape != "circle" else (w, w)
            lay = self.pick(["F.Cu", "B.Cu"])
            pad = ("1", "smd", shape, 0, self.pad_body(shape, size, lay[0], n2))
            if not on_board and self.r.random() < 0.5:
                own = [pad[:3] + ((0, d),) + pad[3:]]
            else:
                self.footprint("G%d" % len(self.c.items), place((0, d)), deg, lay == "B.Cu", [pad[:3] + ((0, 0),) + pad[3:]])
        if on_board:
            self.c.add("\t" + self.graphic_text("gr", spec, lay, n1, place))
        else:
            self.footprint("F%d" % len(self.c.items), (cx, cy), deg, lay == "B.Cu", own, self.graphic_text("fp", spec, lay))

    def g_touching(self):
        """Graphics joining tracks and pads: they take the pads' net as tracks do."""
        cx, cy = self.cell()
        lay = self.pick(["F.Cu", "B.Cu"])
        n1, n2 = self.nets2()
        net = self.pick([n for n in self.netnames if n])
        self.footprint("T%d" % len(self.c.items), (cx - 1000000, cy), 0, lay == "B.Cu",
                       [("1", "smd", "rect", (0, 0), 0, self.pad_body("rect", (800000, 800000), lay[0], net))])
        spec = ("line", [(-1000000, 0), (1000000, 0)], 200000, "no", 0)
        if self.r.random() < 0.5:
            spec = ("rect", [(-1000000, -300000), (1000000, 300000)], self.pick([0, 100000]), "yes", 0)
        place = lambda p: (cx + p[0], cy + p[1])
        self.c.add("\t" + self.graphic_text("gr", spec, lay, n1, place))
        self.track((cx + 900000, cy), (cx + 2000000, cy), 200000, lay, n2)
        y = cy + 300000 + 50000 + 100000 + self.gap()
        self.track((cx - 200000, y), (cx + 2000000, y), 200000, lay, self.pick([net, n1, n2]))

    def g_net_tie(self):
        """A net-tie footprint whose graphic joins its two pads, with tracks on it and beside it."""
        cx, cy = self.cell()
        lay = self.pick(["F.Cu", "B.Cu"])
        n1, n2 = self.pick(self.netnames), self.pick(self.netnames)
        pad = lambda num, x, n: (num, "smd", "rect", (x, 0), 0, self.pad_body("rect", (600000, 600000), lay[0], n))
        bar = ("poly", [(-1000000, -150000), (1000000, -150000), (1000000, 150000), (-1000000, 150000)], 0, "yes", 0)
        deg = self.pick([0, 90, 30])
        group = '(net_tie_pad_groups "%s")' % self.pick(["1, 2", "1, 2", "1,2,3", "1"])
        self.footprint("NT%d" % len(self.c.items), (cx, cy), deg, lay == "B.Cu",
                       [pad("1", -1000000, n1), pad("2", 1000000, n2)], group + "\n\t\t" + self.graphic_text("fp", bar, lay))
        a = math.radians(-deg)
        place = lambda x, y: tuple(o + v for o, v in zip((cx, cy), rot(x, y, a)))
        w = self.width()
        other = self.pick(self.netnames)
        self.track(place(-1000000, 0), place(self.pick([-2500000, 0, 300000]), self.pick([0, 1200000])), w, lay, n1)
        y = 150000 + w / 2 + (self.boundary_gap() if deg == 30 else self.gap())
        self.track(place(-300000, y), place(300000, y), w, lay, other)
        if self.r.random() < 0.4:
            size, drill = self.via_dims(None)
            self.via(place(self.pick([-1000000, 0, 500000]), 0), size, drill, self.pick([n1, n2, other]))

    def g_edge(self):
        """A graphic near a straight side of the outline, or across it."""
        x = self.r.randint(10000000, self.W - 10000000)
        spec = self.graphic_shape(False)
        gap = self.gap if spec[6] else self.boundary_gap
        y = spec[5] + (gap("edge_clearance") if self.r.random() < 0.8 else -300000)
        place = lambda p: (x - p[0], y - p[1])              # its tested side towards the edge
        if self.r.random() < 0.5:
            self.c.add("\t" + self.graphic_text("gr", spec, self.layer(), self.pick(self.netnames), place))
        else:
            self.footprint("E%d" % len(self.c.items), (x, y), 180, False, [], self.graphic_text("fp", spec, self.layer()))

    def g_zone(self):
        """A graphic inside a pour, which the fill avoids unless they share a net."""
        cx, cy = self.cell()
        lay = self.layer()
        net = self.pick(self.netnames)
        h = 4000000
        self.c.add(self.zone_text(net, lay, [(cx - h, cy - h), (cx + h, cy - h), (cx + h, cy + h), (cx - h, cy + h)],
                                  0, self.pick([0.2, 0.3, 0.5])))
        self.c.zones = True
        spec = self.graphic_shape(False)
        if self.r.random() < 0.6:
            self.c.add("\t" + self.graphic_text("gr", spec, lay, self.pick([net, self.pick(self.netnames)]),
                                                lambda p: (cx + p[0], cy + p[1])))
        else:
            self.footprint("Z%d" % len(self.c.items), (cx, cy), self.pick([0, 90, 30]), False, [], self.graphic_text("fp", spec, lay))

    def graphic_rule(self):
        """A custom rule about graphics."""
        v = self.pick([0.05, 0.12, 0.25, 0.35, 0.5])
        kind = self.pick(["clearance", "clearance", "hole_clearance", "edge_clearance", "disallow"])
        n = len(self.c.dru) + 1
        if kind == "disallow":
            self.c.dru.append('(rule g%d (layer "%s") %s(constraint disallow graphic))' % (
                n, self.layer(), self.pick(["", "(condition \"A.NetName == 'N*'\") ", "(condition \"A.Width > 0.5mm\") "])))
            return
        cond = self.pick(["A.Type == 'Graphic'", "A.Type == 'Graphic' && B.Type == 'Graphic'", "A.Type == 'Graphic' && B.NetClass == 'HV'",
                          "A.Type == 'Graphic' && A.Net == B.Net", "A.Type == 'Graphic' && B.Type == 'Track'"])
        self.c.dru.append('(rule g%d (condition "%s") (constraint %s (min %gmm)))' % (n, cond, kind, v))
        self.targets[kind].append(int(round(v * 1e6)))

    GRAPHIC_MOTIFS = ["g_beside", "g_beside", "g_beside", "g_beside", "g_touching", "g_net_tie", "g_edge", "g_zone"]

    def creepage_graphics(self):
        """Place a floating line near a track on the same face in a free cell."""
        r = random.Random(self.c.seed * 2654435761 + 10)
        if not self.creepage or not self.cells or r.random() < 0.5:
            return
        self.r = r
        x, y = self.cell()
        layer = self.pick(["F.Cu", "B.Cu"])
        w = self.width()
        dy = w + self.pick([100000, 350000, 900000, 1250000])
        self.track((x - 1000000, y), (x + 1000000, y), w, layer, self.pick(self.netnames[:-1]))
        line = ("line", [(x - 1000000, y - dy), (x + 1000000, y - dy)], w, "no", 0)
        self.c.add("\t" + self.graphic_text("gr", line, layer))

    def graphics(self):
        """Generate the other graphic motifs on boards without creepage rules."""
        r = random.Random(self.c.seed * 2654435761 + 10)
        if self.creepage or self.groove_rng() is not None or r.random() < 0.5:
            return
        self.r = r
        for _ in range(r.choice([0, 0, 1, 2])):
            self.graphic_rule()
        first = len(self.c.items)
        for _ in range(r.randint(3, 10)):
            getattr(self, self.pick(self.GRAPHIC_MOTIFS))()
        if r.random() < 0.4:
            self.graphic_group(self.c.items[first:])
        # Hatched fills and rounded copper rectangles are intentionally left unchecked by copper_sliver.
        if any("(radius " in it or "(fill hatch" in it or "(fill reverse_hatch" in it or "(fill cross_hatch" in it
               for it in self.c.items[first:]):
            self.c.severities["copper_sliver"] = "ignore"

    def graphic_group(self, items):
        """Half of the graphics' motifs in a group, with a rule for its members."""
        ids = [re.search(r'\(uuid "([^"]+)"\)', item).group(1) for item in items]
        members = self.r.sample(ids, max(1, len(ids) // 2))
        self.c.add('\t(group "drawn" (uuid "%s") (members %s))' % (self.c.uuid(), " ".join('"%s"' % m for m in members)))
        kind = self.pick(["clearance", "clearance", "disallow"])
        body = "disallow graphic" if kind == "disallow" else "clearance (min %smm)" % mm(self.pick(self.targets["clearance"]))
        self.c.dru.append('(rule g%d %s(condition "%s") (constraint %s))' % (
            len(self.c.dru) + 1, '(layer "%s") ' % self.layer() if kind == "disallow" else "",
            self.pick(["A.memberOfGroup('drawn')", "A.Type == 'Graphic' && A.memberOfGroup('dr*')",
                       "A.Type == 'Graphic' && !A.memberOfGroup('drawn')"]), body))

    def texts(self):
        """Append text probes so earlier items keep their UUIDs."""
        c = self.c
        r = random.Random(c.seed * 2654435761 + 11)
        if r.random() < 0.5:
            return
        c.rules.update(min_text_height=0.8, min_text_thickness=0.1)

        def style(layer):
            height = mm(800000 + r.choice([-1, 0, 1]))
            width = r.choice(["0.32", "0.5", "0.8", "1"])
            pen = r.choice(["", "(thickness 0.099999)", "(thickness 0.1)", "(thickness 0.100001)", "(thickness 0.3)"])
            bold = r.choice(["", "(bold yes)"])
            mirror = r.choice(["", "(justify mirror)"])
            return (f'(layer "{layer}") (uuid "{c.uuid()}") '
                    f'(effects (font (size {height} {width}) {pen} {bold}) {mirror})')

        # A separate UUID keeps all later copper IDs stable.
        line_id = uuid.uuid5(NAMESPACE, "%d/drawing" % c.seed)
        c.add(f'\t(gr_text "A" (at 4 4) {style("B.SilkS")})')
        c.add(f'\t(gr_text_box "B" (start 10 4) (end 15 8) {style("F.SilkS")})')
        hide = r.choice(["", "(hide yes)"])
        c.add(f'\t(footprint "test:Text" (layer "F.Cu") (uuid "{c.uuid()}") (at 20 4 90)\n'
              f'\t\t(property "Reference" "TXT1" (at 0 0) {hide} {style("B.Fab")})\n'
              f'\t\t(fp_text user "C" (at 0 4) {style("F.SilkS")})\n'
              f'\t\t(fp_line (start 0 6) (end 6 6) (stroke (width 0.1) (type default)) '
              f'(layer "B.SilkS") (uuid "{line_id}"))\n'
              f'\t\t(fp_text_box "D" (start 0 8) (end 5 12) {style("B.SilkS")}))')
        if r.choice([False, True]):
            c.dru.append('(rule text (layer "B.Fab") (severity error) (constraint text_height (min 0.8mm)) '
                         '(constraint text_thickness (max 0.1mm)))')
        # Turning or reflecting strokes changes their justification and
        # upright orientation. Exercise those layouts in KiCad parity runs.
        if not self.extended:
            return
        # Keep the stroke and mask geometry and UUIDs of existing regression seeds.
        self.glyph_rng = copy.copy(r)

        if self.creepage or len(self.cells) < 3:
            return True  # Keep the drawing rules.
        for fp in (False, True):
            x, y = self.cell()
            layer = r.choice(["F.Cu", "B.Cu"])
            angle = r.choice([0, 30, 90, 135, 180])
            value = r.choice(["I", "g", "~{X}", "A\\nB", "1.0", "R_{1}"])
            align = r.choice(["left top", "right bottom", "", "mirror", "left mirror"])
            weight = r.choice(["(bold yes)", "(italic yes)", "(thickness 0.12)"])
            effects = f'(effects (font (size 1.2 1) {weight}) (justify {align}))'
            attrs = f'(layer "{layer}") (uuid "{c.uuid()}") {effects}'
            if fp:
                c.add(f'\t(footprint "test:Stroke" (layer "F.Cu") (uuid "{c.uuid()}") (at {mm(x)} {mm(y)} 90) '
                      '(property "Reference" "STROKE" (at 0 0) (layer "F.Fab") (hide yes)) '
                      f'(fp_text user "{value}" (at 0 0 {angle}) {attrs}))')
            else:
                c.add(f'\t(gr_text "{value}" (at {mm(x)} {mm(y)} {angle}) {attrs})')
            x += r.choice([-850000, -400000, 0, 250000, 550000])
            self.track((x, y - 1800000), (x, y + 1800000), 150000, layer, self.netnames[0])

        self.silk()
        return True

    def saved_glyph(self, r):
        c = self.c
        if r.random() < 0.25:
            # A saved outline glyph on either side of the 0.1 mm minimum.
            # The check needs only thickness. On silk, copper or mask the
            # missing outline contact geometry would make the run incomplete.
            c.dru.append('(rule text_glyph (layer "User.1") (severity warning) (constraint text_thickness (min 0.1mm)))')
            right = mm(31100000 + r.choice([-1, 0, 1, 10000]))
            uid = uuid.uuid5(NAMESPACE, f"{c.seed}/glyph")
            c.add(f'\t(gr_text_box "I" (start 30 4) (end 33 7) (layer "User.1") (uuid "{uid}") '
                  '(effects (font (face "FreeMono") (size 1 1))) '
                  f'(render_cache "I" 0 (polygon (pts (xy 31 5) (xy {right} 5) (xy {right} 6) (xy 31 6)))))')

    def drawing_rules(self):
        """Append variables and drawing rules after the older checks."""
        c = self.c
        r = random.Random(c.seed * 2654435761 + 71)
        markers = ["${MISSING}", "${LAYER} ${TITLE} ${PROJECTNAME}", "${DRC_ERROR stop}",
                   "${DRC_WARNING A}${DRC_WARNING A}", "${DRC_ERROR B}${DRC_WARNING C} ${MISSING}",
                   r"\\${DRC_ERROR escaped}", "${TXT1:REFERENCE}", "${DRC_WARNING}"]
        c.add(f'\t(gr_text "{r.choice(markers)}" (at 12 14) (layer "F.Fab") (uuid "{c.uuid()}"))')
        layer = r.choice(["F.SilkS", "B.SilkS", "F.Fab"])
        c.add(f'\t(gr_line (start 2 20) (end 8 20) (stroke (width 0.15) (type default)) '
              f'(layer "{layer}") (uuid "{c.uuid()}"))')
        severity = r.choice(["error", "warning", "ignore"])
        c.dru.append(f'(rule text_draw (layer "{layer}") (severity {severity}) (constraint disallow graphic))')
        target = r.choice(["B.SilkS", "B.Fab", "*.SilkS"])
        cond = r.choice(["A.Type == 'Text Box'", "A.memberOfFootprint('TXT1')", "A.Layer == 'B.SilkS'"])
        c.dru.append(f'(rule text_ban (layer "{target}") (condition "{cond}") (constraint disallow text))')

    def silk(self):
        """Check the silk gap at a stroke, a mask opening (at 0 and positive web width),
        extra target layers, area conditions and the top edge."""
        c = self.c
        r = random.Random(c.seed * 2654435761 + 19)
        face = r.choice(["F", "B"])
        layer = face + ".SilkS"
        gap = r.choice([0, 100000, 150000])
        c.rules["min_silk_clearance"] = gap / 1000000
        x, y = self.cell()
        offset = mm(gap + 100000 + r.choice([-1, 0, 1]))
        stroke = '(stroke (width 0.1) (type solid))'
        c.add(f'\t(gr_text "I" (at {mm(x)} {mm(y)}) (layer "{layer}") (uuid "{c.uuid()}") '
              '(effects (font (size 1 1) (thickness 0.1))))')
        c.add(f'\t(footprint "test:Silk" (layer "F.Cu") (uuid "{c.uuid()}") (at {mm(x)} {mm(y)}) '
              '(property "Reference" "SILK" (at 0 0) (layer "F.Fab") (hide yes)) '
              f'(fp_line (start {offset} -1) (end {offset} 1) {stroke} (layer "{layer}") (uuid "{c.uuid()}")) '
              f'(fp_line (start -1.5 -1) (end -1.5 1) {stroke} (layer "{face}.Fab") (uuid "{c.uuid()}")) '
              f'(fp_rect (start -2.2 -1.2) (end -0.8 1.2) (stroke (width 0.05) (type solid)) (fill no) '
              f'(layer "{face}.CrtYd") (uuid "{c.uuid()}")))')
        c.add(f'\t(gr_rect (start {mm(x-500000)} {mm(y-500000)}) (end {mm(x+500000)} {mm(y+500000)}) '
              f'{stroke} (fill yes) (layer "{face}.Mask") (uuid "{c.uuid()}"))')
        near = mm(50000 + r.choice([-10000, 0, gap - 10000, gap + 10000]))
        c.add(f'\t(gr_line (start 18 {near}) (end 21 {near}) {stroke} (layer "{layer}") (uuid "{c.uuid()}"))')
        c.add(f'\t(gr_line (start {mm(x-1350000)} {mm(y-1000000)}) (end {mm(x-1350000)} {mm(y+1000000)}) '
              f'{stroke} (layer "{layer}") (uuid "{c.uuid()}"))')
        web = r.choice([0, 0, 250000, 350000])
        # Faulty custom padstacks can have no usable mask polygon. Keep
        # those pad checks on unhealed masks and test healing on other boards.
        if web > 0 and self.cells and not self.reserve_for_pads:
            c.mask_min_width = web
            hx, hy = self.cell()
            net = self.netnames[0]
            # Two same-net SMD pads separated by web - 100 um: the mask web heals into one opening.
            pitch = 1000000 + web - 100000
            pbody = self.pad_body("rect", (1000000, 1000000), face, net)
            self.footprint("SHEAL", (hx, hy), 0, face == "B", [
                ("1", "smd", "rect", (0, 0), 0, pbody),
                ("2", "smd", "rect", (pitch, 0), 0, pbody),
            ])
            mx = hx + pitch // 2
            c.add(f'\t(gr_line (start {mm(mx)} {mm(hy-1500000)}) (end {mm(mx)} {mm(hy+1500000)}) '
                  f'(stroke (width 0.05) (type solid)) (layer "{layer}") (uuid "{c.uuid()}"))')
        mode = r.choice(["none", "silk", "mask", "fab", "crtyd", "area"])
        if mode == "silk":
            c.dru.append(f'(rule silk (layer "{layer}") (severity error) (constraint silk_clearance (min 0.1mm)))')
        elif mode == "mask":
            c.dru.append(f'(rule silk_mask (layer "{face}.Mask") (severity error) (constraint silk_clearance (min 0.15mm)))')
        elif mode == "fab":
            c.dru.append(f'(rule silk_fab (layer "{face}.Fab") (constraint silk_clearance (min 0.25mm)))')
        elif mode == "crtyd":
            c.dru.append(f'(rule silk_crtyd (layer "{face}.CrtYd") (constraint silk_clearance (min 0.25mm)))')
        elif mode == "area":
            # Place a silk rule area around the silk cell and gate a custom mask clearance rule on it.
            c.add(f'\t(zone (net 0) (net_name "") (layer "{layer}") (name "SILK_Z") (uuid "{c.uuid()}") (hatch edge 0.5) '
                  '(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed)) '
                  f'(polygon (pts (xy {mm(x-1200000)} {mm(y-1200000)}) (xy {mm(x+1200000)} {mm(y-1200000)}) '
                  f'(xy {mm(x+1200000)} {mm(y+1200000)}) (xy {mm(x-1200000)} {mm(y+1200000)}))))')
            c.dru.append(f'(rule silk_area (layer "{face}.Mask") (condition "A.intersectsArea(\'SILK_Z\')") '
                         '(severity error) (constraint silk_clearance (min 0.2mm)))')

    def mask(self):
        # Keep all earlier motifs and their UUIDs. Use an empty cell on either face.
        if self.creepage or not self.cells:
            return
        c = self.c
        x, y = self.cell()
        side = self.pick(["F", "B"])
        a, b = self.nets2()
        margin = self.pick([50000, 100000, 150000])
        body = self.pad_body("circle", (1000000, 1000000), side, a, extra=f"(solder_mask_margin {mm(margin)})")
        self.footprint("MASK", (x, y), 0, side == "B", [("1", "smd", "circle", (0, 0), 0, body)])
        vx = x + 900000 + margin + self.pick([-1, 0, 1])
        tent = self.pick(["yes", "no"])
        c.add(f'\t(via (at {mm(vx)} {mm(y)}) (size 0.8) (drill 0.4) (layers "F.Cu" "B.Cu") '
              f'(tenting (front {tent}) (back {tent})) (net {c.net(b)}) (uuid "{c.uuid()}"))')
        c.add(f'\t(gr_line (start {mm(x)} {mm(y)}) (end {mm(vx)} {mm(y)}) '
              f'(stroke (width 0.1) (type default)) (layer "{side}.Mask") (uuid "{c.uuid()}"))')
        if not self.cells:
            return
        nx, ny = self.cell()
        nside = self.pick(["F", "B"])
        na, nb = self.nets2()
        neg = self.pick([-200000, -150000, -100000])
        shape = self.pick(["rect", "roundrect", "circle"])
        rot = self.pick([0, 45]) if shape == "rect" else 0
        extra = f"(solder_mask_margin {mm(neg)})"
        if shape == "roundrect":
            extra = "(roundrect_rratio 0.25) " + extra
        dx, dy = self.pick([(1000000, 0), (100000, 0), (100000, 100000), (650000, 0)])
        p1 = self.pad_body(shape, (1000000, 1000000), nside, na, extra=extra)
        p2 = self.pad_body(shape, (1000000, 1000000), nside, nb, extra=extra)
        self.footprint("MASKNEG", (nx, ny), 0, nside == "B", [
            ("1", "smd", shape, (0, 0), rot, p1),
            ("2", "smd", shape, (dx, dy), rot, p2),
        ])
        self.mask_rules()

    def mask_rules(self):
        # Custom solder mask constraints (item 81), with their own RNG stream so earlier seeds stay stable.
        if not self.cells:
            return
        c = self.c
        r = random.Random(c.seed * 2654435761 + 12)
        rx, ry = self.cell()
        side = r.choice(["F", "B"])
        a, b = self.nets2()
        fp_margin = r.choice(["", "(solder_mask_margin 0.05)"])
        p2_margin = r.choice(["", "(solder_mask_margin 0)"])
        gap = r.choice([1050000, 1200000, 1350000])
        p1 = self.pad_body("rect", (1000000, 1000000), side, a)
        p2 = self.pad_body("rect", (1000000, 1000000), side, b, extra=p2_margin)
        self.footprint("MASKRULE", (rx, ry), 0, side == "B", [
            ("1", "smd", "rect", (0, 0), 0, p1),
            ("2", "smd", "rect", (gap, 0), 0, p2),
        ], extra=fp_margin)
        layer = r.choice(["", f'(layer "{side}.Mask") ', '(layer "*.Mask") ', f'(layer "{side}.Cu") '])
        conds = ("A.memberOfFootprint('MASKRULE')", "A.Type == 'Footprint' && A.Reference == 'MASKRULE'", "A.Type == 'Via'")
        cond = r.choice(conds)
        val = r.choice(["(opt 0.25mm)", "(opt -0.15mm)", "(min 0.05mm)"])
        c.dru.append(f'(rule mask_exp {layer}(condition "{cond}") (constraint solder_mask_expansion {val}))')
        sev = r.choice(["ignore", "warning", "error"])
        bcond = r.choice(["A.memberOfFootprint('MASKRULE')", "A.memberOfFootprint('MASKRULE') && A.Pad_Number == '1'"])
        c.dru.append(f'(rule mask_bridge {layer}(condition "{bcond}") (severity {sev}) (constraint bridged_mask))')
        if r.choice([False, True]):
            c.dru.append('(rule mask_sliver (constraint solder_mask_sliver (min 0.5mm)))')

    def property_rules(self):
        """Vary a property without changing the old stream of board geometry."""
        r = random.Random(self.c.seed * 2654435761 + 69)
        if r.random() < 0.5:
            condition, constraint = r.choice([
                ("A.Start_X < A.End_X", "track_width (min 0.21mm)"),
                ("A.Origin_Y >= 20mm && !A.Locked", "track_width (min 0.18mm)"),
                ("A.Layer_Top == 'F.Cu' && A.Automatically_Update_Net", "via_diameter (min 0.65mm)"),
                ("A.Size_X > A.Size_Y && A.Clearance_Override == null", "disallow pad"),
                ("A.Hole_Size_X > 0.3mm && A.Hole_Shape == 'Round'", "disallow pad"),
                ("A.Library_Link == '*' && A.Footprint_Type == 'Unspecified'", "disallow footprint"),
                ("A.Position_X > 30mm && A.Layer_Bottom == 'B.Cu'", "via_diameter (min 0.7mm)"),
            ])
            self.c.dru.append('(rule property (condition "%s") (constraint %s))' % (condition, constraint))

        if self.graphic_arc:
            axis = r.choice("XY")
            test = f"A.{r.choice(['Start', 'Center'])}_{axis} {r.choice('<>')} A.End_{axis}"
            self.c.dru.append(f'(rule arc_ends (layer outer) (condition "A.Type == \'Graphic\' && A.Shape == \'Arc\' && {test}") '
                              '(constraint disallow graphic))')

    def m_sliver(self):
        # A filled graphic in a free cell. Vary the base across 80 um or the angle across
        # 20 degrees. Use whole nm on both sides of each strict limit.
        r = random.Random(self.c.seed * 2654435761 + 179)
        if self.creepage or not self.cells or r.random() >= 0.5:
            return
        saved_r = self.r
        self.r = r
        x, y = self.cell()
        width = self.pick([79999, 80000, 80001, 400000])
        lo, hi = -(width // 2), width - width // 2
        reach = self.pick([1134255, 1134256, 1134257]) if width == 400000 else 500000
        points = [(-1000000, -500000), (0, -500000), (0, lo), (reach, 0), (0, hi), (0, 500000), (-1000000, 500000)]
        pts = " ".join("(xy %s %s)" % (mm(x + dx), mm(y + dy)) for dx, dy in points)
        self.c.add(f'\t(gr_poly (pts {pts}) (stroke (width 0) (type default)) (fill yes) '
                   f'(layer "{self.layer()}") (uuid "{self.c.uuid()}"))')
        self.r = saved_r

    def physical(self):
        """Put a track and a via on the same net. Both limits meet at the same offset."""
        x, y = self.cell()
        offset = 600000 + self.pick([-1, 0, 1, -1000, 1000])
        layer = self.layer()
        self.via((x, y), 600000, 300000, "PHYSICAL")
        self.track((x - 1000000, y + offset), (x + 1000000, y + offset), 200000, layer, "PHYSICAL")
        self.c.dru.append('(rule physical (layer "%s") (severity %s) '
                          '(condition "A.NetName == \'PHYSICAL\' && B.NetName == \'PHYSICAL\'") '
                          '(constraint physical_clearance (min 0.2mm)) '
                          '(constraint physical_hole_clearance (min 0.35mm)))' % (layer, self.pick(["warning", "error"])))

    def build(self):
        self.outline()
        n_areas = self.r.randint(0, 2)
        for _ in range(n_areas):
            self.m_area()
        self.project()
        if self.extended and not self.creepage and self.groove_rng() is None:  # creepage follows the outline: not over a broken one
            OutlineFaults(self).add()
        # Arc tracks on boards with creepage rules too: --creepage-kicad reproduces KiCad
        # 10.0.9's creepage from them (src/kicad_creep.cpp; docs/PLAN.md section 3).
        for _ in range(self.r.randint(6, 16)):
            getattr(self, self.pick(self.MOTIFS))()
        if self.extended:
            self.pair_rules()
            if self.pair:
                self.pair_items()
        self.membership()
        self.shape_rules()
        if self.extended:
            self.fields()
        # Keep the boards for faulty pads free of pours. Refilling one would
        # change those pads before either checker reads the saved file.
        self.reserve_for_pads = not self.c.zones and self.pad_generator() is not None
        self.joined_copper()
        self.split_net()
        if not self.reserve_for_pads:
            self.thermal_zone()
        self.from_to()
        self.length_rule()
        self.via_count()
        self.diff_pair()
        self.tuning()
        self.skew_rule()
        self.graphics()
        drawings = self.texts()
        self.property_rules()

        # Off-centre tracks on vias: drawn from a generator of their own after the rest.
        saved_r = self.r
        self.r = random.Random(self.c.seed * 2654435761 + 85)
        for _ in range(self.r.randint(0, 2)):
            self.m_via_centre()
        # Bores on about a third of the boards. They are drawn from a generator of their own,
        # after the rest, so everything else on a seed's board is what it was before them.
        self.r = random.Random(self.c.seed * 2654435761 + 84)
        if self.r.random() < 0.35:
            for _ in range(self.r.randint(1, 4)):
                self.m_bored()
        self.r = saved_r
        self.courtyards()
        self.microvia_classes()
        self.with_schematic()
        if self.extended:
            self.assertion_rules()
        self.disabled_layers()
        if self.extended:
            # Grooves add a creepage rule. Tell odd_graphic before it draws
            # arcs or stroked circles on a pad or one of its padstack layers.
            self.creepage = self.creepage or self.groove_rng() is not None
            self.pad_checks()
            self.grooves()
        # Keep earlier geometry stable.
        self.m_sliver()
        if not self.reserve_for_pads:
            self.zone_pairs()
        self.connection_width()
        if drawings:
            self.drawing_rules()
        # KiCad 10.0.9 crashes in the physical check for a rotated footprint
        # rectangle with no height (104084135). Keep the original copper test.
        if self.extended and not self.flat_fp_rect:
            self.r = random.Random(self.c.seed * 2654435761 + 61)
            self.physical()
        if self.extended:
            self.mask()
        if hasattr(self, "glyph_rng"):
            self.saved_glyph(self.glyph_rng)
        # Allocate the new line and track last. Earlier items must keep their
        # UUIDs and positions, including the courtyard pairs on seed 174.
        self.creepage_graphics()
        return self.c

    # -- the minimum groove width --
    def groove_rng(self):
        # Keep the two track-angle regressions outside the nightly seed range.
        # The groove generator can replace arcs and change the original track joints.
        if self.c.seed in (312, 1506) or self.c.seed in NO_GROOVES:
            return None
        r = random.Random(self.c.seed * 2654435761 + 98)
        return r if r.random() < 0.25 else None

    def grooves(self):
        """A minimum groove width on about a quarter of the boards, with cutouts, unplated holes and
        slots about that wide between copper of two nets, and a creepage rule for them. Drawn from
        a generator of its own after all the rest, so the other boards are what they were before.
        The seeds of the nightly runs before this was added keep their boards too
        (tools/parity_seeds.json)."""
        r = self.groove_rng()
        if r is None:
            return
        self.r = r      # the helpers draw from it: nothing else is generated after this
        # hyperdrc says that creepage is not fully checked where a copper arc is near a round wall:
        # a board has the one or the other.
        self.round_grooves = r.random() < 0.7
        if self.round_grooves or self.corner:
            self.c.items[self.c.fixed:] = [i for i in self.c.items[self.c.fixed:] if "(gr_arc " not in i and not i.startswith("\t(arc ")]
        g = r.choice(GROOVE_NM)
        self.c.rules["min_groove_width"] = float(mm(g))
        self.c.dru.append('(rule groove %s(constraint creepage (min %smm)))' % (
            r.choice(["", "", '(condition "A.Net != B.Net") ']), mm(r.choice([800000, 1500000, 2500000]))))
        for _ in range(r.randint(2, 5)):
            self.m_groove(g)

    def groove_size(self, g):
        """A size for a groove: near the width that KiCad lets a path cross, or plainly not."""
        passes = math.sqrt(g * g % 2 ** 32)     # KiCad compares with an int (kicad::groove_square)
        near = int(passes) + self.pick([-9000, -2000, -600, 600, 2000, 9000])
        return max(self.pick([near, near, near, 20000, g, 300000, 1000000]), 2000) // 2 * 2

    def m_groove(self, g):
        """One or two narrow openings, and copper of two nets on their two sides."""
        cx, cy = self.cell()
        stroke = '(stroke (width 0.05) (type default))'
        x, edges = cx, 0
        for _ in range(self.pick([1, 1, 2])):
            s, half = self.groove_size(g), self.pick([300000, 700000, 1500000])
            kind = self.pick(["rect", "circle", "stadium", "hole", "slot"]) if self.round_grooves else "rect"
            y = cy + self.pick([0, 0, 137000, -412000])
            # x after the first opening is its right edge plus the gap.
            # Reserve the incoming half-width too (including a turned slot).
            angle = self.pick([0, 0, 90, 33]) if kind in ("hole", "slot") else 0
            radius = s // 2 if kind == "rect" else max(s // 2, 10000)
            extent = radius + (round(half * math.sin(math.radians(angle))) if kind == "slot" else 0)
            if edges:
                x += extent
            edges += 4 if kind == "stadium" else 1
            if kind == "rect":
                self.c.add('\t(gr_rect (start %s %s) (end %s %s) %s (fill no) (layer "Edge.Cuts") (uuid "%s"))' % (
                    mm(x - s // 2), mm(y - half), mm(x + s // 2), mm(y + half), stroke, self.c.uuid()))
            elif kind == "circle":
                R = radius      # KiCad drops a circle that is smaller than its chord error
                self.c.add('\t(gr_circle (center %s %s) (end %s %s) %s (fill no) (layer "Edge.Cuts") (uuid "%s"))' % (
                    mm(x), mm(y), mm(x + R), mm(y), stroke, self.c.uuid()))
            elif kind == "stadium":
                R = radius
                parts = ['(gr_line (start %s %s) (end %s %s)' % (mm(x + d * R), mm(y - d * half), mm(x + d * R), mm(y + d * half)) for d in (1, -1)]
                parts += ['(gr_arc (start %s %s) (mid %s %s) (end %s %s)' % (
                    mm(x - d * R), mm(y + d * half), mm(x), mm(y + d * (half + R)), mm(x + d * R), mm(y + d * half)) for d in (1, -1)]
                # One item: a part of an outline is no outline, and the shrinker takes items out.
                self.c.add("\n".join('\t%s %s (layer "Edge.Cuts") (uuid "%s"))' % (p, stroke, self.c.uuid()) for p in parts))
            else:
                s = max(s, 20000)
                size = (s, s) if kind == "hole" else (s, s + 2 * half)
                shape, drill = ("circle", mm(s)) if kind == "hole" else ("oval", "oval %s %s" % (mm(size[0]), mm(size[1])))
                self.footprint("G%d" % len(self.c.items), (x, y), angle, False,
                               [("", "np_thru_hole", shape, (0, 0), 0, self.pad_body(shape, size, "F", None, "np", drill))])
            x += extent + self.pick([60000, 250000, 900000])
        a, b = self.r.sample([n for n in self.netnames if n], 2)
        layer = self.pick(["F.Cu", "F.Cu", "B.Cu"])
        for net, side in ((a, -1), (b, 1)):
            w = self.width()
            edge = (cx if side < 0 else x) + side * (self.pick([150000, 400000, 900000]) + w / 2 + 500000 * (side < 0))
            y = cy + self.pick([0, 0, 200000, -650000])
            what = self.pick(["track", "track", "slant", "via", "pad"] + ([] if self.round_grooves or self.corner else ["arc", "arc"]))
            # Of the edges too near a pad or a via KiCad tells one, the first of its index.
            if what in ("via", "pad") and edges > 1:
                edge += side * 900000
            if what == "via":
                self.via((edge + side * 200000, y), 450000, 200000, net)
            elif what == "pad":
                shape = self.pick(["rect", "circle", "roundrect", "oval"])
                self.footprint("P%d" % len(self.c.items), (edge + side * 300000, y), self.pick([0, 0, 45, 201]), layer == "B.Cu",
                               [("1", "smd", shape, (0, 0), 0, self.pad_body(shape, (500000, 500000 if shape == "circle" else 700000), layer[0], net))])
            elif what == "arc":
                R = 800000
                self.arc((edge + side * R, y - R), (edge, y), (edge + side * R, y + R), w, layer, net)
            else:
                lean = 0 if what == "track" else self.r.randint(-300000, 300000)
                self.track((edge, y - 500000), (edge + side * abs(lean), y + 500000), w, layer, net)


class OutlineFaults:
    """Outlines KiCad finds a fault in, near misses, and text on Edge.Cuts, on two boards in five
    (of those without creepage rules). Drawn from a generator of their own, so the other boards
    are what they were before these were generated. Each stands in a cell of its own, away from
    copper: which of several outline graphics near it KiCad names isn't what is tested here."""

    # Gaps at the joint of two graphics: KiCad joins ends up to 10 um apart.
    GAPS = [0, 0, 1, 5000, 9999, 10000, 10001, 20000, 1000000]
    # Sizes of small graphics: up to 1 um is a fault.
    SMALL = [0, 300, 999, 1000, 1001, 1500]

    def __init__(self, gen):
        self.gen, self.c = gen, gen.c
        self.r = random.Random(gen.c.seed * 2654435761 + 54)

    def add(self):
        r = self.r
        if r.random() >= 0.4:
            return
        if r.random() < 0.3:
            self.base()
        for _ in range(r.randint(1, 3)):
            r.choice([self.loose, self.loose, self.loose, self.footprint, self.footprint, self.texts, self.texts])()

    # -- graphics: each returns its text. k: "gr" or "fp" --
    def graphic(self, k, shape, body, fill=None):
        width = self.r.choice([50000, 50000, 100000, 1, 0])
        return '(%s_%s %s (stroke (width %s) (type default))%s (layer "Edge.Cuts") (uuid "%s"))' % (
            k, shape, body, mm(width), " (fill %s)" % fill if fill else "", self.c.uuid())

    def fill(self):
        return self.r.choice(["no", "no", "no", "yes"])

    def line(self, k, p, q):
        return self.graphic(k, "line", "(start %s) (end %s)" % (xy(p), xy(q)))

    def side(self, k, p, q):
        """A line, arc or curve from p to q, or the other way round."""
        r = self.r
        if r.random() < 0.5:
            p, q = q, p
        kind = r.random()
        dx, dy = q[0] - p[0], q[1] - p[1]

        def off(t, h):                         # a point beside the line p-q
            return (round(p[0] + dx * t - dy * h), round(p[1] + dy * t + dx * h))
        if kind < 0.6 or (dx == 0 and dy == 0):
            return self.line(k, p, q)
        h = r.choice([-0.4, -0.1, 0.1, 0.3, 0.5])
        if kind < 0.85:
            return self.graphic(k, "arc", "(start %s) (mid %s) (end %s)" % (xy(p), xy(off(0.5, h)), xy(q)))
        return self.graphic(k, "curve", "(pts %s)" % " ".join("(xy %s)" % xy(v) for v in (p, off(0.3, h), off(0.7, h), q)))

    def corners(self, n, size, at=(0, 0)):
        turn = self.r.uniform(0, 2 * math.pi)
        return [(round(at[0] + size * math.cos(turn + 2 * math.pi * i / n)),
                 round(at[1] + size * math.sin(turn + 2 * math.pi * i / n))) for i in range(n)]

    def ring(self, k, at, size, simple=False):
        """A loop of graphics joined end to end: whole, with a gap at a joint, with a graphic
        missing, or crossing itself (not with simple=True)."""
        r = self.r
        pts = self.corners(r.randint(3, 6), size, at)
        if not simple and r.random() < 0.3:
            r.shuffle(pts)
        first = pts[0]
        if r.random() < 0.6:
            a = r.uniform(0, 2 * math.pi)
            g = r.choice(self.GAPS)
            first = (round(first[0] + g * math.cos(a)), round(first[1] + g * math.sin(a)))
        sides = [self.side(k, p, q) for p, q in zip(pts, pts[1:] + [first])]
        if not simple and r.random() < 0.15:
            sides.pop(r.randrange(len(sides)))
        if r.random() < 0.5:
            r.shuffle(sides)
        return sides

    def closed(self, k, at, size):
        """One graphic that is closed by itself."""
        r = self.r
        # KiCad's --save-board turns a rotated rounded fp_rect into an fp_poly with arcs,
        # which HyperDRC marks incomplete (polygon chords). Keep rounded rects on the board.
        kind = r.choice(["rect", "circle", "poly", "poly"] if k == "fp" else ["rect", "round", "circle", "poly", "poly"])
        w, h = r.randint(size // 2, size), r.randint(size // 2, size)
        a, b = (at[0] - w, at[1] - h), (at[0] + w, at[1] + h)
        if kind == "circle":
            t = r.uniform(0, 2 * math.pi)
            e = (round(at[0] + w * math.cos(t)), round(at[1] + w * math.sin(t)))
            return self.graphic(k, "circle", "(center %s) (end %s)" % (xy(at), xy(e)), self.fill())
        if kind != "poly":
            extra = " (radius %s)" % mm(r.choice([100000, 400000, 5000000])) if kind == "round" else ""
            fill = self.fill()
            if kind == "round":
                # HyperDRC marks filled rounded Edge.Cuts rectangles incomplete (measured as a polygon).
                fill = "no"
            return self.graphic(k, "rect", "(start %s) (end %s)%s" % (xy(a), xy(b), extra), fill)
        pts = self.corners(r.randint(3, 7), size, at)
        if r.random() < 0.3:
            r.shuffle(pts)
        return self.graphic(k, "poly", "(pts %s)" % " ".join("(xy %s)" % xy(p) for p in pts), self.fill())

    def small(self, k, at):
        """A graphic about as small as KiCad accepts."""
        s = self.r.choice(self.SMALL)
        q = (at[0] + s, at[1])
        kind = self.r.choice(["line", "rect", "circle", "arc"])
        if kind == "line":
            return self.line(k, at, q)
        if kind == "rect":
            return self.graphic(k, "rect", "(start %s) (end %s)" % (xy(at), xy((q[0], at[1] + s))), "no")
        if kind == "circle":
            return self.graphic(k, "circle", "(center %s) (end %s)" % (xy(at), xy(q)), "no")
        return self.graphic(k, "arc", "(start %s) (mid %s) (end %s)" % (xy(at), xy((at[0] + s // 2, at[1] + s // 2)), xy(q)))

    # -- what goes on the board --
    def loose(self):
        """A loop, closed graphic or tiny graphic in its own cell inside the board. Two
        overlapping closed cutouts in one cell hit outline.cpp's documented not-checked path."""
        r = self.r
        at, size = self.gen.cell(), r.randint(300000, 2500000)
        kind = r.random()
        if kind < 0.5:
            items = self.ring("gr", at, size)
        elif kind < 0.85:
            items = [self.closed("gr", at, size)]
        else:
            items = [self.small("gr", at)]
        for t in items:
            self.c.add("\t" + t)
        if kind < 0.5 and items and r.random() < 0.1:  # the same edge graphic twice
            self.c.add("\t" + re.sub(r'\(uuid "[^"]*"\)', '(uuid "%s")' % self.c.uuid(), items[0]))

    def place(self, body):
        """A footprint with these children, in a cell of its own."""
        at = self.gen.cell()
        angle = self.r.choice([0, 90, 180, 270, 30, round(self.r.uniform(0, 360), 3)])
        n = len(self.c.items)
        ref = '(property "Reference" "O%d" (at 0 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1))))' % (n, self.c.uuid())
        self.c.add('\t(footprint "fuzz:o%d" (layer "%s") (uuid "%s") (at %s %s) (attr board_only exclude_from_bom)\n\t\t%s\n%s\n\t)' % (
            n, self.r.choice(["F.Cu", "F.Cu", "B.Cu"]), self.c.uuid(), xy(at), fmt_angle(angle), ref,
            "\n".join("\t\t" + t for t in body)))

    def footprint(self):
        """A footprint's own outline: with a pad outside it KiCad takes it as a cutout, apart from
        the board's outline."""
        r = self.r
        size = r.randint(2000000, 2800000)
        if r.random() < 0.6:
            body = self.ring("fp", (0, 0), size, simple=True)
        else:
            body = [self.closed("fp", (0, 0), size)]
        pads = r.choice([[], [], [(0, 0)], [(4600000, 0)], [(0, 0), (4600000, 0)]])
        side = r.choice(["F.Cu", "B.Cu"])
        for i, p in enumerate(pads):
            body.append('(pad "%d" smd %s (at %s) (size 0.4 0.4) (layers "%s") (uuid "%s"))' % (
                i + 1, r.choice(["rect", "circle"]), xy(p), side, self.c.uuid()))
        self.place(body)

    def base(self):
        """The board's own outline: gone, or four lines with a gap or without the last."""
        r, W, H = self.r, self.gen.W, self.gen.H
        kind = r.random()
        if kind < 0.2:                          # nothing on Edge.Cuts but what is added after
            base = []
            self.c.items = [t for t in self.c.items if '"Edge.Cuts"' not in t]
        else:
            g = r.choice(self.GAPS)
            pts = [(W, H), (0, H), (0, 0), (W, 0), (W, H - g)]
            base = ["\t" + self.line("gr", p, q) for p, q in zip(pts, pts[1:])]
            if kind < 0.4:
                base.pop()
            self.c.items = self.c.items[self.c.fixed:]
        self.gen.corner = 0                      # (m_edge)
        self.c.items = base + self.c.items
        self.c.fixed = len(base)

    EFFECTS = "(effects (font (size 1 1) (thickness 0.15))%s)"

    def texts(self):
        """Text of every kind on Edge.Cuts, hidden or not, on the board or in a footprint."""
        r = self.r
        tail = '(layer "Edge.Cuts") (uuid "%s")'
        turn = r.choice([0, 90, 180, 270, 45])

        def effects():
            return self.EFFECTS % r.choice(["", " (hide yes)"])

        def box(k, x, y):
            w, h = r.randint(1000000, 3000000), r.randint(1000000, 3000000)
            if turn == 45:
                where = "(pts %s)" % " ".join("(xy %s)" % xy((x + dx, y + dy)) for dx, dy in ((0, 0), (w, -w), (w + h, h - w), (h, h)))
            else:
                where = "(start %s) (end %s)" % (xy((x, y)), xy((x + w, y + h)))
            return ('(%s_text_box "b" %s (margins 0.1 0.1 0.1 0.1) (angle %d) ' % (k, where, turn) + tail % self.c.uuid() + " " +
                    self.EFFECTS % "" + ' (border no) (stroke (width 0.1) (type solid)))')
        if r.random() < 0.7:
            x, y = self.gen.cell()
            u = self.c.uuid
            cells = "".join('(table_cell "c" (start %s) (end %s) (margins 0.1 0.1 0.1 0.1) (span 1 1) (layer "Edge.Cuts") (uuid "%s") %s)' % (
                xy((x + i * 2000000, y)), xy((x + (i + 1) * 2000000, y + 1000000)), u(), self.EFFECTS % "") for i in range(2))
            line = "(stroke (width 0.1) (type solid))"
            what = r.choice([
                '(gr_text "t" (at %s %d) ' % (xy((x, y)), turn) + tail % u() + " " + effects() + ")",
                box("gr", x, y),
                '(dimension (type aligned) ' + tail % u() + ' (pts (xy %s) (xy %s)) (height 1) (format (prefix "") (suffix "") (units 3)'
                ' (units_format 1) (precision 4)) (style (thickness 0.1) (arrow_length 1) (text_position_mode 0)'
                ' (extension_height 0.5) (extension_offset 0.5) (keep_text_aligned yes)) (gr_text "d" (at %s 0) ' % (
                    xy((x, y)), xy((x + 3000000, y)), xy((x, y - 1000000))) + tail % u() + " " + self.EFFECTS % "" + "))",
                '(table (column_count 2) ' + tail % u() + ' (border (external yes) (header yes) %s) (separators (rows yes) (cols yes) %s)'
                ' (column_widths 2 2) (row_heights 1) (cells %s))' % (line, line, cells),
                '(barcode (at %s 0) (layer "Edge.Cuts") (size 3 3) (text "b") (text_height 1) (type qr) (ecc_level L) (hide no) (knockout no)'
                ' (margins 0 0) (uuid "%s"))' % (xy((x, y)), u())])
            self.c.add("\t" + what)
            return
        body = []
        for _ in range(r.randint(1, 3)):
            p = (r.randint(-2000000, 2000000), r.randint(-2000000, 2000000))
            hide = r.choice(["", " (hide yes)"])
            at = '(at %s %d) ' % (xy(p), turn) + tail % self.c.uuid() + hide + " " + self.EFFECTS % ""
            body.append(r.choice([lambda: '(fp_text user "u" %s)' % at, lambda: box("fp", *p),
                                  lambda: '(property "%s%d" "v" %s)' % (r.choice(["Extra", "Other"]), len(body), at),
                                  lambda: '(property "Reference" "R%d" %s)' % (len(self.c.items), at) if not any('"Reference"' in b for b in body)
                                  else '(fp_text user "w" %s)' % at])())
        self.place(body)


def xy(p):
    return "%s %s" % (mm(p[0]), mm(p[1]))


# Minimum groove widths (nm). KiCad compares squares in 32 bits (docs/USER_GUIDE.md), so a path
# crosses 37551, 36678, 29865 and 37222 nm at most with the last four. A width for which its Linux
# and macOS builds do not agree is not here: hyperdrc says that creepage is not fully checked then.
GROOVE_NM = [20000, 46340, 100000, 200000, 500000, 2000000]
# The seeds of the nightly runs before boards had a groove width.
NO_GROOVES = range(100000000, 104100000)


def fmt_angle(a):
    a = round(a, 3)
    return ("%g" % a) if a != int(a) else "%d" % int(a)


def generate(seed, *, arc_margin=0, generate_exclusions=True, extended=True):
    """The Case of a seed. Equal inputs give byte-identical boards, projects and rules."""
    gen = Gen(seed)
    gen.arc_margin = arc_margin
    gen.extended = extended
    gen.c.generate_exclusions = generate_exclusions
    return gen.build()


# ---------------------------------------------------------------------------------------------
# Boards for the reader's fuzz target

# Each kind of item that the generator draws, and what its text has. A board for each is in
# fuzz/corpus (generated-<kind>.kicad_pcb), where the fuzz target of the reader starts.
CORPUS_KINDS = {
    "track": r"^\t\(segment ",
    "arc": r"^\t\(arc ",
    "via": r"^\t\(via \(at ",
    "via-blind": r"^\t\(via blind ",
    "via-buried": r"^\t\(via buried ",
    "via-micro": r"^\t\(via micro ",
    "pad-rect": r'\(pad "1" smd rect (?!.*\(chamfer )',
    "pad-chamfer": r'\(pad "1" smd rect .*\(chamfer ',
    "pad-roundrect": r'\(pad "1" smd roundrect ',
    "pad-oval": r'\(pad "1" smd oval ',
    "pad-circle": r'\(pad "1" smd circle ',
    "pad-trapezoid": r'\(pad "1" smd trapezoid ',
    "pad-custom": r'\(pad "1" smd custom ',
    "pad-plated-hole": r'\(pad "1" thru_hole ',
    "pad-slot": r'\(pad "1" thru_hole .*\(drill oval ',
    "pad-hole": r'\(pad "1" np_thru_hole ',
    "zone": r"^\t\(zone (?!.*\(keepout )",
    "rule-area": r"^\t\(zone .*\(keepout ",
    "outline-rect": r"^\t\(gr_rect ",
    "outline-round": r"^\t\(gr_arc ",
    "text-outline": r"^\t\(gr_text_box .*\(render_cache ",
}
CORPUS_MAX = 8192                     # bytes: -max_len of the fuzz job; libFuzzer cuts a longer file


def corpus_board(kind):
    """The text of a small board with an item of this kind: the first that a seed gives, with the
    outline of its board and the item drawn after it, which is usually near it."""
    pattern = re.compile(CORPUS_KINDS[kind])
    for seed in range(1000):          # the rarest kind needs fewer than 10
        case = generate(seed)
        for i, item in enumerate(case.items):
            if pattern.search(item):
                first = max(i, case.fixed)
                return case.pcb(case.items[:case.fixed] + case.items[first:first + 2])
    raise ValueError("the generator does not draw %s" % kind)


def write_corpus(folder, cli, runner=subprocess.run):
    """Writes a board for each of CORPUS_KINDS into `folder` and returns their paths. KiCad fills
    the zone and saves that board, so the reader also gets a fill and a file of the KiCad in use."""
    os.makedirs(folder, exist_ok=True)
    paths = []
    for kind in CORPUS_KINDS:
        text = corpus_board(kind)
        if kind == "zone":
            with tempfile.TemporaryDirectory(prefix="hyperdrc-corpus-") as tmp:
                board = os.path.join(tmp, "zone.kicad_pcb")
                with open(board, "w", encoding="utf-8", newline="\n") as f:
                    f.write(text)
                bench.run_kicad(cli, board, os.path.join(tmp, "kicad.json"), runner, ("--refill-zones", "--save-board"))
                with open(board, encoding="utf-8") as f:
                    text = f.read()
        if len(text.encode("utf-8")) > CORPUS_MAX:
            raise ValueError("the board for %s has more than %d bytes" % (kind, CORPUS_MAX))
        paths.append(os.path.join(folder, "generated-%s.kicad_pcb" % kind))
        with open(paths[-1], "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    return paths


# ---------------------------------------------------------------------------------------------
# Checking one board

# Each retry changes the folder length and optionally glibc's allocator settings.
# Other allocators ignore GLIBC_TUNABLES and still get distinct paths (seed 125).
# Disabling the thread cache alone leaves fastbins active (104061128). For
# 104085100, two padless groups must agree at once. On glibc 2.39 a one-entry
# cache with different mapping thresholds gave full matches. Also vary when
# malloc releases heap space. Stop at the first full match.
# Ubuntu 26.04 also needs the original allocator at some of the same
# lengths (seed 0). Keep each distinct combination of length and settings.
VARIANTS = [
    (1, {"tcache_count": 0, "mxfast": 0}),
    (2, {}),
    (3, {"tcache_count": 2}),
    (4, {"top_pad": 0, "trim_threshold": 0}),
    (5, {"tcache_count": 1, "trim_threshold": 0}),
    (6, {}),
    (8, {"tcache_count": 1, "mmap_threshold": 16384}),
    (8, {}),
    (9, {}),
    (10, {"tcache_count": 1}),
    (12, {"tcache_count": 1, "mmap_threshold": 128}),
    (12, {}),
    (15, {"tcache_count": 0}),
    (17, {}),
    (21, {"tcache_count": 2}),
    (28, {}),
    (36, {"tcache_count": 1}),
    (38, {}),
    (40, {"tcache_count": 0, "mxfast": 0}),
    (45, {"tcache_count": 0, "mxfast": 0}),
    (49, {"tcache_count": 1, "mmap_threshold": 4096}),
    (49, {"tcache_count": 2}),
    (60, {"tcache_count": 2}),
    (62, {"tcache_count": 0, "mxfast": 0}),
    (80, {}),
    (110, {"tcache_count": 1}),
]


def load_ignore(path=IGNORE_FILE):
    """The ignore list, each entry a documented KiCad nondeterminism with its reason: {"side":
    "missed"|"extra", "type": KiCad type, "reason": why} sets aside a kind of difference, and
    {"kind": "kicad_varies", "reason": why} reruns KiCad on a seed that differs, in other
    memory layouts (VARIANTS), and sets the seed aside when one of KiCad's own answers is exactly
    hyperdrc's. A missing file is an empty list; an entry without a reason is refused."""
    if not os.path.exists(path):
        return []
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    entries = data.get("ignore", []) if isinstance(data, dict) else data
    for e in entries:
        if not e.get("reason"):
            raise ValueError("ignore entry needs a reason: %r" % (e,))
        if e.get("kind") == "kicad_varies":
            continue
        if e.get("side") not in ("missed", "extra") or not e.get("type"):
            raise ValueError("ignore entry needs side (missed/extra), type and reason, or kind kicad_varies: %r" % (e,))
    return entries


def signature(cmp):
    """The mismatch of a compare() result as a sorted list of (side, type)."""
    sig = {("severity", item[0]) for item in cmp.get("severity_diff_items", [])}
    for t, c in cmp.get("by_type", {}).items():
        for side in ("missed", "extra"):
            if c.get(side):
                sig.add((side, t))
    return sorted(sig)


def classify(cmp, ignore):
    """(unexplained signature, ignored signature)."""
    sig = signature(cmp)
    ign = {(e["side"], e["type"]) for e in ignore if "side" in e}
    return [s for s in sig if s not in ign], [s for s in sig if s in ign]


def check_board(board, hyperdrc, cli, refill, runner=subprocess.run):
    """Both checkers on `board`. With refill, KiCad first fills the zones and saves the board;
    its report of that run is not used. KiCad makes it from the board in memory, and a saved
    board is not always the same: a pad of a turned footprint can come back 1 nm away (seed
    104042263: a short in memory, a clearance finding in the file). Returns
    {"status": "ok"|"mismatch"|"error"|"incomplete", ...}."""
    folder = os.path.dirname(board)
    krep, hrep = os.path.join(folder, "kicad.json"), os.path.join(folder, "hyperdrc.json")
    netlist, sheet = [], bench.schematic_of(board)
    try:
        if refill:
            bench.run_kicad(cli, board, krep, runner, ("--refill-zones", "--save-board"))
        if sheet:
            original = bench.sheet_tree(board)
            # On the saved board, as hyperdrc: KiCad saves the footprints in another order, and
            # compares the first of those with one reference with the symbol.
            netlist = ["--netlist", os.path.join(folder, "schematic.net")]
            bench.export_netlist(cli, sheet, netlist[1], runner)
    except (OSError, RuntimeError, ValueError) as e:
        return {"status": "error", "error": "kicad: %s" % e, "signature": [["error", "kicad"]]}
    bench.fresh(hrep)
    # Creepage in KiCad's model, as bench.py compares it.
    p = runner([hyperdrc, "--input", board, "--report", hrep, "-q", "--all-track-errors", bench.creepage_model(board), "--threads", "1"] + netlist,
               capture_output=True, text=True)
    if p.returncode not in (0, 2, 3) or not os.path.exists(hrep):
        return {"status": "error", "error": "hyperdrc exit %s: %s" % (p.returncode, (p.stderr or "").strip()[-2000:]),
                "signature": [["error", "hyperdrc"]]}
    try:
        ours = bench.read_report(hrep)
    except (OSError, ValueError) as e:
        return {"status": "error", "error": "hyperdrc: %s" % e, "signature": [["error", "hyperdrc"]]}
    # Pass outline findings as exclusions so KiCad marks those at the same place (bench.exclude).
    project = os.path.splitext(board)[0] + ".kicad_pro"
    as_written = None
    if os.path.exists(project):
        with open(project, "rb") as f:
            as_written = f.read()
    given = ours if bench.exclude(project, ours) else None
    try:
        bench.run_kicad(cli, board, krep, runner, ("--schematic-parity",) if sheet else ())
        kicad = bench.read_report(krep, kicad_board=board)
        if sheet and original != bench.sheet_tree(board):
            raise RuntimeError("schematic changed after netlist export")
    except (OSError, RuntimeError, ValueError) as e:
        return {"status": "error", "error": "kicad: %s" % e, "signature": [["error", "kicad"]]}
    finally:
        if given:
            if as_written is not None:
                with open(project, "wb") as f:
                    f.write(as_written)
            elif os.path.exists(project):
                os.remove(project)
    with open(board, encoding="utf-8") as f:
        board_text = f.read()
    scope = bench.checked_uuids(board_text)
    cmp = bench.compare_reports(kicad, ours, scope, board_text=board_text, given=given)
    out = {"compare": cmp, "signature": [list(s) for s in signature(cmp)], "exit": p.returncode}
    # An ambiguous path gives exit 3 even with findings. Other incomplete checks
    # can give exit 2 with findings, so check the report fields too.
    stats = ours.get("stats") or {}
    unchecked = any(stats.get(key, 0) for key in ("zones_not_checked", "items_not_checked", "parity_unchecked",
                                                  "net_lengths_unchecked", "pair_gaps_unchecked", "pair_lengths_unchecked",
                                                  "mask_faces_unchecked", "text_thickness_unchecked", "text_variables_unchecked",
                                                  "disallow_unchecked", "physical_unchecked", "outline_unchecked",
                                                  "track_joints_unchecked", "track_lengths_unchecked",
                                                  "annular_widths_unchecked",
                                                  "connection_width_unchecked", "zone_pairs_unchecked",
                                                  "sliver_layers_unchecked",
                                                  "pads_not_checked", "net_ties_not_checked", "courtyards_not_checked"))
    notes = ours.get("notes") or []
    if (unchecked or p.returncode == 3 or ours.get("complete") is not True
            or (ours.get("custom_rules") or {}).get("complete") is False):
        out.update(status="incomplete", notes=notes)
        out["signature"].append(["incomplete", "hyperdrc"])
    else:
        out["status"] = "mismatch" if out["signature"] else "ok"
    return out


def ddmin(seq, test):
    """The shortest sublist of seq found by deleting chunks (halves, then quarters, down to
    single elements) while test(sublist) stays true. seq itself is assumed to pass."""
    seq, n = list(seq), 2
    while seq:
        chunk = max(1, math.ceil(len(seq) / n))
        for i in range(0, len(seq), chunk):
            cand = seq[:i] + seq[i + chunk:]
            if test(cand):
                seq, n = cand, max(2, n - 1)
                break
        else:
            if chunk == 1:
                break
            n = min(len(seq), n * 2)
    return seq


def shrink(items, rules, failing, keep=0):
    """Delete items, then custom rules, while failing(items, rules) stays true; the first `keep`
    items (the board's outline: without one KiCad checks less) are never deleted. Returns
    (items, rules, number of checks made)."""
    checks = [0]
    head = list(items[:keep])

    def test(it, ru):
        checks[0] += 1
        return failing(it, ru)

    items = head + ddmin(items[keep:], lambda c: test(head + c, rules))
    rules = ddmin(rules, lambda c: test(items, c))
    return items, rules, checks[0]


def kicad_variant(board, ours, cli, runner=subprocess.run, *, schematic=False):
    """The first of VARIANTS with which KiCad's report on a copy of `board`, its project and its
    rules agrees in full with `ours`, hyperdrc's report on `board` itself, or None. The files are
    copied with the same outline exclusions, without refilling. Only KiCad runs again: a hyperdrc whose own
    answer changed with the folder or the environment must not set a seed aside."""
    stem = os.path.splitext(board)[0]
    with open(board, encoding="utf-8") as f:
        board_text = f.read()
    scope = bench.checked_uuids(board_text)
    for n, settings in VARIANTS:
        env = dict(os.environ)
        if settings:
            env["GLIBC_TUNABLES"] = ":".join(f"glibc.malloc.{key}={value}" for key, value in settings.items())
        top = tempfile.mkdtemp(prefix="hd-")
        try:
            folder = os.path.join(top, "v" * n)
            os.mkdir(folder)
            if schematic:
                try:
                    folder = bench.copy_sheets(board, folder)
                except (OSError, ValueError):
                    return None  # An incomplete copy cannot establish agreement.
            for ext in (".kicad_pcb", ".kicad_pro", ".kicad_dru"):
                if os.path.exists(stem + ext):
                    shutil.copyfile(stem + ext, os.path.join(folder, os.path.basename(stem) + ext))
            krep = os.path.join(folder, "kicad.json")
            try:
                copy = os.path.join(folder, os.path.basename(board))
                given = ours if bench.exclude(os.path.splitext(copy)[0] + ".kicad_pro", ours) else None
                bench.run_kicad(cli, copy, krep, runner, ("--schematic-parity",) if schematic else (), env=env)
                kicad = bench.read_report(krep, kicad_board=board)
            except (OSError, RuntimeError, ValueError):
                continue        # no answer from KiCad is not one that agrees
        finally:
            shutil.rmtree(top, ignore_errors=True)
        if not signature(bench.compare_reports(kicad, ours, scope, board_text=board_text, given=given)):
            return {"folder_length": n, "tcache_count": None, **settings}
    return None


def run_seed(seed, hyperdrc, cli, out, ignore, do_shrink=True, runner=subprocess.run):
    """Generate, check and (on a failure) shrink one seed. Returns its summary row."""
    case = generate(seed)
    tmp = tempfile.mkdtemp(prefix="hd-fuzz-%d-" % seed)
    try:
        board = case.write(tmp)
        res = check_board(board, hyperdrc, cli, case.zones, runner)
        res["seed"] = seed
        want = {tuple(s) for s in res["signature"]}
        if res["status"] == "mismatch":
            unexplained, ignored = classify(res["compare"], ignore)
            res["ignored"] = [list(s) for s in ignored]
            if not unexplained:
                res["status"] = "ignored"
            want = set(unexplained)     # shrink towards what isn't explained
        if res["status"] == "mismatch" and any(e.get("kind") == "kicad_varies" for e in ignore):
            ours = bench.read_report(os.path.join(tmp, "hyperdrc.json"))
            matched = kicad_variant(board, ours, cli, runner, schematic=case.symbols is not None)
            if matched is not None:
                res["status"] = "kicad_varies"
                res["kicad_varies"] = matched
        if res["status"] in ("ok", "ignored", "kicad_varies"):
            return res
        dest = os.path.join(out, "seed-%d" % seed)
        case.write(os.path.join(dest, "original"))
        if do_shrink:
            tries = iter(range(1, 1 << 30))

            def failing(it, ru, sy):
                d = os.path.join(tmp, "s%d" % next(tries))
                r = check_board(case.write(d, it, ru, sy), hyperdrc, cli, case.zones, runner)
                shutil.rmtree(d, ignore_errors=True)
                return bool(want & {tuple(s) for s in r.get("signature", [])})
            symbols = case.symbols
            if symbols is not None and failing(case.items, case.dru, None):
                symbols = None          # nothing to do with the schematic
            items, rules, n = shrink(case.items, case.dru, lambda it, ru: failing(it, ru, symbols), case.fixed)
            if symbols is not None:
                symbols = ddmin(symbols, lambda sy: failing(items, rules, sy))
            minimal = case.write(os.path.join(dest, "minimal"), items, rules, symbols)
            res["shrunk"] = {"items": len(items), "from_items": len(case.items), "rules": len(rules),
                             "from_rules": len(case.dru), "checks": n}
            if case.symbols is not None:
                res["shrunk"].update(symbols=len(symbols or []), from_symbols=len(case.symbols))
            final = check_board(minimal, hyperdrc, cli, case.zones, runner)
            res["minimal"] = {k: final.get(k) for k in ("status", "signature", "compare", "error", "notes") if k in final}
        with open(os.path.join(dest, "result.json"), "w", encoding="utf-8") as f:
            json.dump(res, f, indent=2, sort_keys=True)
        return res
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def parse_seeds(text):
    """'0:200' (start:stop), '5' or '1,7,9'."""
    if ":" in text:
        a, b = text.split(":", 1)
        return list(range(int(a), int(b)))
    return [int(s) for s in text.split(",") if s.strip()]


def load_seeds(path):
    """Read a nonempty list of unique seed numbers with a UTC date and a cause."""
    with open(path, encoding="utf-8") as f:
        rows = json.load(f)
    if not isinstance(rows, list) or not rows:
        raise ValueError("expected a nonempty list of seeds")
    seeds = {}
    for i, row in enumerate(rows, 1):
        if (not isinstance(row, dict) or set(row) != {"seed", "date", "cause"}
                or type(row["seed"]) is not int or row["seed"] < 0
                or not isinstance(row["cause"], str) or not row["cause"].strip()
                or not isinstance(row["date"], str) or date.fromisoformat(row["date"]).isoformat() != row["date"]):
            raise ValueError("invalid seed record %d" % i)
        seed = row["seed"]
        if seed in seeds:
            raise ValueError("duplicate seed %d" % seed)
        seeds[seed] = row
    return list(seeds)


def run(seeds, hyperdrc, cli, out, jobs=1, time_limit=None, do_shrink=True, ignore=None, runner=subprocess.run,
        clock=time.monotonic, log=None):
    """Every seed (in parallel with jobs > 1). Returns the summary: counts, the failing rows
    and whether the time limit stopped the run early."""
    ignore = load_ignore() if ignore is None else ignore
    os.makedirs(out, exist_ok=True)
    started = datetime.now(timezone.utc).date().isoformat()
    start, rows, stopped = clock(), [], False
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        pending, it, seed_of = set(), iter(seeds), {}
        while True:
            while len(pending) < max(1, jobs) and not stopped:
                if time_limit is not None and clock() - start > time_limit:
                    stopped = True
                    break
                s = next(it, None)
                if s is None:
                    break
                f = pool.submit(run_seed, s, hyperdrc, cli, out, ignore, do_shrink, runner)
                seed_of[f] = s
                pending.add(f)
            if not pending:
                break
            done, pending = concurrent.futures.wait(pending, return_when=concurrent.futures.FIRST_COMPLETED)
            for f in done:
                try:
                    r = f.result()
                except Exception as e:  # noqa: BLE001 - one seed's failure must not end the run unreported
                    r = {"seed": seed_of[f], "status": "error", "error": "%s: %s" % (type(e).__name__, e),
                         "signature": [["error", "parity_fuzz"]]}
                rows.append(r)
                if log and r["status"] not in ("ok",):
                    log("seed %d: %s %s" % (r["seed"], r["status"], r.get("signature") or r.get("ignored")))
    rows.sort(key=lambda r: r["seed"])
    counts = {}
    for r in rows:
        counts[r["status"]] = counts.get(r["status"], 0) + 1
    failing = [r for r in rows if r["status"] not in ("ok", "ignored", "kicad_varies")]
    return {"date": started, "seeds_asked": len(seeds), "seeds_run": len(rows), "stopped_by_time_limit": stopped,
            "seconds": round(clock() - start, 1), "counts": counts,
            "failures": [{k: r.get(k) for k in ("seed", "status", "signature", "error", "notes", "shrunk", "minimal")
                          if r.get(k) is not None} for r in failing],
            "ignored": [{"seed": r["seed"], "status": r["status"], "signature": r.get("ignored") or r.get("signature")}
                        for r in rows if r["status"] in ("ignored", "kicad_varies")]}


def summary_markdown(summary, run_url=None):
    lines = ["Randomised parity against KiCad: %d of %d seeds run in %s s%s." % (
        summary["seeds_run"], summary["seeds_asked"], summary["seconds"],
        " (stopped by the time limit)" if summary["stopped_by_time_limit"] else "")]
    lines.append("")
    lines.append("| Outcome | Seeds |")
    lines.append("|---|---:|")
    for k in sorted(summary["counts"]):
        lines.append("| %s | %d |" % (k, summary["counts"][k]))
    if summary["failures"]:
        lines += ["", "| Seed | Status | Mismatch | Shrunk to |", "|---:|---|---|---|"]
        for f in summary["failures"][:50]:
            sh = f.get("shrunk")
            lines.append("| %d | %s | %s | %s |" % (
                f["seed"], f["status"], ", ".join("%s %s" % tuple(s) for s in f.get("signature") or [])[:300] or
                (f.get("error") or "")[:120],
                "%d of %d items, %d of %d rules" % (sh["items"], sh["from_items"], sh["rules"], sh["from_rules"])
                if sh else "-"))
        if len(summary["failures"]) > 50:
            lines.append("")
            lines.append("... and %d more." % (len(summary["failures"]) - 50))
    if run_url:
        lines += ["", "Run: %s (the boards are in its artifact)." % run_url]
    return "\n".join(lines)


# ---------------------------------------------------------------------------------------------
# The nightly issue

def github_api(token, base="https://api.github.com", opener=urllib.request.urlopen):
    """A function (method, path, body) -> decoded JSON, for the GitHub REST API."""
    def call(method, path, body=None):
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(base + path, data=data, method=method, headers={
            "Authorization": "Bearer " + token, "Accept": "application/vnd.github+json",
            "X-GitHub-Api-Version": "2022-11-28", "User-Agent": "hyperdrc-parity-fuzz"})
        with opener(req) as resp:
            text = resp.read().decode()
        return json.loads(text) if text else None
    return call


ISSUE_MARKER = "<!-- hyperdrc parity-fuzz -->"


def find_issue(repo, api):
    """The number of the open parity-fuzz issue, or None: by its label, else by the marker in
    its body (the label may have been dropped or renamed)."""
    for query in ("state=open&labels=%s&per_page=100" % ISSUE_LABEL, "state=open&per_page=100"):
        issues = [i for i in api("GET", "/repos/%s/issues?%s" % (repo, query)) or [] if "pull_request" not in i]
        if "labels=" not in query:
            issues = [i for i in issues if ISSUE_MARKER in (i.get("body") or "")]
        if issues:
            return min(i["number"] for i in issues)
    return None


def seed_comments(summary):
    """Include every failure, even when the summary table stops at 50 rows."""
    day = summary.get("date") or datetime.now(timezone.utc).date().isoformat()
    failed = {f["seed"]: f for f in summary["failures"]}
    # The issue holds the table. Keep the JSON in separate comments.
    seeds = sorted(failed)
    for start in range(0, len(seeds), 100):
        records = []
        for seed in seeds[start:start + 100]:
            failure = failed[seed]
            detail = ", ".join("%s %s" % tuple(s) for s in failure.get("signature") or [])
            cause = "Cause to investigate. " + (detail or failure["status"])[:120]
            records.append({"seed": seed, "date": day, "cause": cause})
        yield "Check the cause before adding these seeds to tools/parity_seeds.json.\n\n```json\n" + json.dumps(
            records, indent=2) + "\n```"


def report_issue(summary, repo, api, run_url=None):
    """Opens the one parity-fuzz issue, or updates the open one (title and body replaced, a
    comment added). Does nothing when the summary has no failures. Returns ("none" | "opened"
    | "updated", number)."""
    if not summary["failures"]:
        return "none", None
    if any(type(f.get("seed")) is not int or f["seed"] < 0 for f in summary["failures"]):
        raise ValueError("invalid failed seed")
    body = ISSUE_MARKER + "\n" + summary_markdown(summary, run_url)
    title = "Randomised parity: %d seed(s) differ from KiCad" % len(summary["failures"])
    n = find_issue(repo, api)
    if n is not None:
        api("PATCH", "/repos/%s/issues/%d" % (repo, n), {"title": title, "body": body})
        action = "updated"
    else:
        made = api("POST", "/repos/%s/issues" % repo, {"title": title, "body": body, "labels": [ISSUE_LABEL]})
        n, action = made["number"], "opened"
    for i, comment in enumerate(seed_comments(summary)):
        if i == 0 and run_url:
            comment = "Run: %s\n\n" % run_url + comment
        api("POST", "/repos/%s/issues/%d/comments" % (repo, n), {"body": comment})
    return action, n


# ---------------------------------------------------------------------------------------------

def main(argv=None, runner=subprocess.run, api=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("gen", help="write the board of a seed")
    g.add_argument("seed", type=int)
    g.add_argument("--out", required=True)
    c = sub.add_parser("corpus", help="write a small board for each kind of item, for the reader's fuzz target (needs kicad-cli)")
    c.add_argument("--out", required=True, help="folder for the boards (the repository's: fuzz/corpus)")
    r = sub.add_parser("run", help="check seeds with hyperdrc and kicad-cli")
    r.add_argument("--hyperdrc", required=True)
    source = r.add_mutually_exclusive_group()
    source.add_argument("--seed-file", help="JSON list of previous failures (seed, date and cause)")
    source.add_argument("--seeds", default="0:200", help="nonnegative seeds as start:stop or a comma-separated list (default 0:200)")
    r.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    r.add_argument("--out", default="fuzz-out", help="folder for failing seeds (default fuzz-out)")
    r.add_argument("--json", help="write the summary here")
    r.add_argument("--markdown", help="write the summary as Markdown here")
    r.add_argument("--time-limit", type=float, help="stop starting seeds after this many seconds (and fail)")
    r.add_argument("--no-shrink", action="store_true")
    i = sub.add_parser("issue", help="open or update the parity-fuzz issue from a summary")
    i.add_argument("--summary", required=True)
    i.add_argument("--repo", required=True)
    i.add_argument("--run-url")
    ru = sub.add_parser("rules", help="compare rule-file acceptance and rule selection with KiCad")
    ru.add_argument("--hyperdrc", required=True)
    ru.add_argument("--seeds", default="0:200", help="nonnegative seeds as start:stop or comma list (default 0:200)")
    ru.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    ru.add_argument("--out", default="rule-parity-out", help="folder for failing seeds")
    ru.add_argument("--json", help="write the summary here")
    ru.add_argument("--markdown", help="write the summary as Markdown here")
    ru.add_argument("--time-limit", type=float, help="stop starting seeds after this many seconds (and fail)")
    a = ap.parse_args(argv)
    if a.cmd == "rules":
        fwd = ["run", "--hyperdrc", a.hyperdrc, "--seeds", a.seeds, "--jobs", str(a.jobs), "--out", a.out]
        if a.json:
            fwd += ["--json", a.json]
        if a.markdown:
            fwd += ["--markdown", a.markdown]
        if a.time_limit is not None:
            fwd += ["--time-limit", str(a.time_limit)]
        return rule_parity.main(fwd, runner=runner)
    if a.cmd == "gen":
        path = generate(a.seed).write(a.out)
        print(path)
        return 0
    if a.cmd == "issue":
        with open(a.summary, encoding="utf-8") as f:
            summary = json.load(f)
        if api is None:
            token = os.environ.get("GITHUB_TOKEN")
            if not token:
                print("GITHUB_TOKEN is not set", file=sys.stderr)
                return 1
            api = github_api(token)
        what, n = report_issue(summary, a.repo, api, a.run_url)
        print("issue: %s%s" % (what, " #%d" % n if n else ""))
        return 0
    cli = bench.find_kicad_cli()
    if not cli:
        ap.error("kicad-cli not found: put it on the PATH or set KICAD_CLI")
    if a.cmd == "corpus":
        print("\n".join(write_corpus(a.out, cli, runner)))
        return 0
    try:
        seeds = load_seeds(a.seed_file) if a.seed_file is not None else parse_seeds(a.seeds)
    except (ValueError, OSError) as e:
        ap.error(str(e))
    if not seeds or any(n < 0 for n in seeds):
        ap.error("supply at least one seed, all nonnegative")
    summary = run(seeds, a.hyperdrc, cli, a.out, a.jobs, a.time_limit, not a.no_shrink,
                  runner=runner, log=lambda m: print(m, file=sys.stderr))
    md = summary_markdown(summary)
    print(md)
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump(summary, f, indent=2, sort_keys=True)
    if a.markdown:
        with open(a.markdown, "w", encoding="utf-8") as f:
            f.write(md + "\n")
    if summary["stopped_by_time_limit"]:
        print("the time limit stopped the run after %d of %d seeds" % (summary["seeds_run"], summary["seeds_asked"]),
              file=sys.stderr)
        return 1
    return 1 if summary["failures"] else 0


if __name__ == "__main__":
    sys.exit(main())
