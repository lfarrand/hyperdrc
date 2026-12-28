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
  python3 tools/parity_fuzz.py run --hyperdrc build/hyperdrc --seeds 0:200 --jobs 4 \\
      --out fuzz-out --json fuzz.json                        # check seeds 0 to 199
  python3 tools/parity_fuzz.py run --hyperdrc build/hyperdrc --seed-file tools/parity_seeds.json
  python3 tools/parity_fuzz.py issue --summary fuzz.json --repo lfarrand/hyperdrc \\
      --run-url URL                                          # open or update the mismatch issue

A board is 2, 4 or 6 copper layers with a rectangular or round-cornered outline and a round
cutout or not, tracks, arcs drawn both ways, through, blind, buried and micro vias, footprints
with every pad shape at any rotation on either side (custom pads with arcs among them), graphics
of every shape on copper layers (on the board and in footprints, net ties among them), copper
pours that KiCad fills and saves first (kicad-cli --refill-zones --save-board; both checkers
then read the saved board), rule areas, groups, sheets, net classes and board minimums in the
project, and custom rules
drawn from the grammar hyperdrc supports.
Silkscreen probes test text and graphics, the board edge and a mask opening on either face.
The generator also tests track angles and segment lengths on about 40% of the boards.

`run` fails (exit 1) on a missed or extra finding, a severity difference, a checker failure,
or an incomplete check. HyperDRC must report a complete check even with findings and exit 2.
Each failing seed is shrunk: items, then
custom rules, are deleted while the same mismatch persists, and the original and the minimal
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
from datetime import date, datetime, timezone
import functools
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

NAMESPACE = uuid.UUID("2b7d8a52-55f1-4d0c-9c1e-5a3f8f0d4e61")
EPS_NM = 500                                   # KiCad's DRCEpsilon
DELTAS_NM = [-600, -400, 0, 400, 600]          # around a threshold: either side of the epsilon
# Exact ties (a gap of exactly 0 or 1 nm, or exactly at a limit) where HyperDRC decides them as
# KiCad's integer arithmetic does: straight, axis-aligned geometry, and tracks, vias and round or
# oval pads at any angle (src/kicad_int.hpp ports KiCad's SEG and circle collisions), except on
# boards with creepage rules. Polygons (rectangular and round-rect pads turned off the axes),
# arcs, curved board edges, hole to hole and creepage are not ported yet, so they keep a few nm
# away from every tie.
INEXACT_DELTAS_NM = [-600, -400, 400, 600]
TOUCH_NM = [0, 0, -1, 1, -EPS_NM, EPS_NM]
INEXACT_TOUCH_NM = [-5, 5, -EPS_NM, EPS_NM]
# KiCad rounds the distance between two hole centres to whole nm before it compares the hole gap
# with the limit (drc_test_provider_hole_to_hole.cpp); HyperDRC doesn't yet (docs/PLAN.md, item
# 28). A turned pair of vias whose hole gap comes within HOLE_TIE_NM of a limit, even when the
# gap was chosen for the copper, is moved to HOLE_OFF_TIE_NM inside it.
HOLE_TIE_NM = 4
HOLE_OFF_TIE_NM = 6
HERE = os.path.dirname(os.path.abspath(__file__))
IGNORE_FILE = os.path.join(HERE, "parity_fuzz_ignore.json")
ISSUE_LABEL = "parity-fuzz"


def mm(nm):
    """nm (int) as a millimetre string, exact to the nanometre (KiCad's internal unit)."""
    nm = int(round(nm))
    s = "-" if nm < 0 else ""
    nm = abs(nm)
    whole, frac = divmod(nm, 1000000)
    return "%s%d" % (s, whole) if frac == 0 else ("%s%d.%06d" % (s, whole, frac)).rstrip("0")


def rot(x, y, a):
    """(x, y) turned by a radians about the origin."""
    c, s = math.cos(a), math.sin(a)
    return x * c - y * s, x * s + y * c


# ---------------------------------------------------------------------------------------------
# The board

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
        self.dru = []
        self.mask_min_width = 0                 # custom rules, one string each
        self.n = 0
        self.rules = {}
        self.classes = []
        self.patterns = []
        self.default_class = {}
        self.zones = False
        self.fixed = 0                # leading items (the board's outline) the shrinker keeps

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
        ns = {"classes": [default] + self.classes, "meta": {"version": 4}}
        if self.patterns:
            ns["netclass_patterns"] = self.patterns
        return {"board": {"design_settings": {"rules": self.rules}}, "meta": {"filename": self.name + ".kicad_pro",
                                                                               "version": 3},
                "net_settings": ns}

    def dru_text(self, rules=None):
        rules = self.dru if rules is None else rules
        return "(version 1)\n" + "".join(r + "\n" for r in rules) if rules else ""

    def write(self, folder, items=None, rules=None):
        """Writes <name>.kicad_pcb, .kicad_pro and (if there are custom rules) .kicad_dru into
        folder; returns the board's path."""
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
        self.shape = None         # a generator of its own when the board has track shape rules (shape_rules())
        self.cells = [(x, y) for x in range(self.W // self.CELL) for y in range(self.H // self.CELL)]
        self.r.shuffle(self.cells)

    # -- helpers --
    def pick(self, seq):
        return self.r.choice(seq)

    def layer(self):
        return self.pick(self.c.copper())

    def nets2(self):
        """Two net names, usually different; sometimes the same or without a net."""
        a = self.pick(self.netnames)
        b = self.pick([n for n in self.netnames if n != a]) if self.r.random() < 0.85 else a
        return a, b

    def width(self):
        return self.pick([100000, 120000, 150000, 200000, 250000, 300000])

    def gap(self, kind="clearance", exact=True):
        """A gap near one of the board's thresholds of this kind, touching, or a plain one.
        exact: the geometry is straight and axis-aligned, so exact ties are allowed."""
        t = self.targets.get(kind) or [200000]
        roll = self.r.random()
        if roll < 0.7:
            return self.pick(t) + self.pick(DELTAS_NM if exact else INEXACT_DELTAS_NM)
        if roll < 0.85:
            return self.pick(TOUCH_NM if exact else INEXACT_TOUCH_NM)
        g = self.r.randint(-200000, 400000)
        return g if exact or abs(g) > 5 else 6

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

    def turned_ties(self, on_axes):
        """Whether straight shapes (tracks, vias, round and oval pads) may sit exactly at a tie:
        on the axes always; turned, only on boards without creepage rules (the checker decides
        such a tie with KiCad's integer collisions, the creepage engine doesn't yet)."""
        return on_axes or not self.creepage

    def off_hole_ties(self, d, radii):
        """The distance d between two hole centres, moved when the gap between the holes (d less
        both radii) is at a hole to hole limit of the board (a rule's value less the epsilon):
        nearer, so that both checkers report the pair. Uses no random number, so the rest of
        the board stays what it was."""
        for t in self.targets["hole_to_hole"]:
            tie = radii + t - EPS_NM
            if t > EPS_NM and abs(d - tie) <= HOLE_TIE_NM:
                return tie - HOLE_OFF_TIE_NM
        return d

    # -- items --
    def track(self, p, q, w, layer, net):
        self.c.add('\t(segment (start %s %s) (end %s %s) (width %s) (layer "%s") (net %d) (uuid "%s"))' % (
            mm(p[0]), mm(p[1]), mm(q[0]), mm(q[1]), mm(w), layer, self.c.net(net), self.c.uuid()))

    def arc(self, s, m, e, w, layer, net):
        self.c.add('\t(arc (start %s %s) (mid %s %s) (end %s %s) (width %s) (layer "%s") (net %d) (uuid "%s"))' % (
            mm(s[0]), mm(s[1]), mm(m[0]), mm(m[1]), mm(e[0]), mm(e[1]), mm(w), layer, self.c.net(net), self.c.uuid()))

    def via(self, p, size, drill, net, kind=None):
        """kind: None (through), 'blind', 'buried' or 'micro', with layers to suit."""
        cu = self.c.copper()
        if kind is None or self.c.inner == 0:
            layers, word = (cu[0], cu[-1]), ""
        elif kind == "micro":
            layers, word = self.pick([(cu[0], cu[1]), (cu[-2], cu[-1])]), " micro"
        elif kind == "blind":
            k = self.r.randint(1, len(cu) - 2)
            layers, word = self.pick([(cu[0], cu[k]), (cu[k], cu[-1])]), " blind"
        else:
            a = self.r.randint(1, len(cu) - 3)
            layers, word = (cu[a], cu[self.r.randint(a + 1, len(cu) - 2)]), " buried"
        self.c.add('\t(via%s (at %s %s) (size %s) (drill %s) (layers "%s" "%s") (net %d) (uuid "%s"))' % (
            word, mm(p[0]), mm(p[1]), mm(size), mm(drill), layers[0], layers[1], self.c.net(net), self.c.uuid()))

    def via_kind(self):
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
        if extra:
            out.append("\t\t" + extra)
        for number, kind, shape, (px, py), local, body in pads:
            out.append('\t\t(pad "%s" %s %s (at %s %s %s) %s (uuid "%s"))' % (
                number, kind, shape, mm(px), mm(py), fmt_angle((angle_deg + local) % 360), body, self.c.uuid()))
        out.append("\t)")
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
        nm = lambda v: int(round(v * 1e6))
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
        self.creepage_rules()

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
            self.c.dru.append('(rule m%d (condition "%s") (constraint %s %s))' % (len(self.c.dru) + 1, cond, kind, body))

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

    # -- motifs: each places a few items in its own cell, near a threshold --
    def m_parallel(self):
        cx, cy = self.cell()
        a, w1, w2, (n1, n2), lay = self.angle(), self.width(), self.width(), self.nets2(), self.layer()
        g = self.gap(exact=self.turned_ties(self.axis(a)))
        L = self.r.randint(1000000, 4000000)
        off = (w1 + w2) / 2 + g
        for (y, w, n) in ((0, w1, n1), (off, w2, n2)):
            p = rot(-L / 2, y, a)
            q = rot(L / 2 + (self.r.randint(-500000, 500000) if y else 0), y, a)
            self.track((cx + p[0], cy + p[1]), (cx + q[0], cy + q[1]), w, lay, n)

    def m_end_to_end(self):
        cx, cy = self.cell()
        a, w1, w2, (n1, n2), lay = self.angle(), self.width(), self.width(), self.nets2(), self.layer()
        g = self.gap(exact=self.turned_ties(self.axis(a)))
        d = (w1 + w2) / 2 + g
        p0, p1 = rot(-3000000, 0, a), rot(0, 0, a)
        q0, q1 = rot(d, 0, a), rot(d + 2000000, 0, a)
        self.track((cx + p0[0], cy + p0[1]), (cx + p1[0], cy + p1[1]), w1, lay, n1)
        if self.r.random() < 0.2:
            q1 = q0                                  # zero length
        self.track((cx + q0[0], cy + q0[1]), (cx + q1[0], cy + q1[1]), w2, lay, n2)

    def m_cross(self):
        cx, cy = self.cell()
        a, (n1, n2), lay = self.angle(), self.nets2(), self.layer()
        b = a + self.pick([math.pi / 2, math.pi / 3, 0.0])     # 0: coincident
        for ang, n in ((a, n1), (b, n2)):
            p, q = rot(-2000000, 0, ang), rot(2000000 if self.r.random() < 0.8 else 0, 0, ang)
            self.track((cx + p[0], cy + p[1]), (cx + q[0], cy + q[1]), self.width(), lay, n)

    def arc_points(self, cx, cy, R, a0, span, ccw):
        """start, mid, end of an arc of radius R from angle a0 through span (radians)."""
        angs = [a0, a0 + span / 2, a0 + span]
        if not ccw:
            angs = angs[::-1]
        return [(cx + R * math.cos(t), cy + R * math.sin(t)) for t in angs]

    def m_arc_track(self):
        cx, cy = self.cell()
        R = self.r.randint(800000, 3000000)
        w1, w2, (n1, n2), lay = self.width(), self.width(), self.nets2(), self.layer()
        a0, span = self.r.uniform(-math.pi, math.pi), self.r.uniform(0.5, 4.5)
        s, m, e = self.arc_points(cx, cy, R, a0, span, self.r.random() < 0.5)
        self.arc(s, m, e, w1, lay, n1)
        g = self.gap(exact=False)
        t = a0 + span * self.r.uniform(0.2, 0.8)
        inside = self.r.random() < 0.3 and R > 1500000
        d = R - (w1 + w2) / 2 - g if inside else R + (w1 + w2) / 2 + g
        px, py = cx + d * math.cos(t), cy + d * math.sin(t)
        tx, ty = -math.sin(t), math.cos(t)
        L = self.r.randint(100000, 600000) if inside else self.r.randint(200000, 2000000)
        self.track((px - tx * L, py - ty * L), (px + tx * L, py + ty * L), w2, lay, n2)

    def m_arc_arc(self):
        cx, cy = self.cell()
        R1 = self.r.randint(800000, 2500000)
        w1, w2, (n1, n2), lay = self.width(), self.width(), self.nets2(), self.layer()
        R2 = R1 + (w1 + w2) / 2 + self.gap(exact=False)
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
            d = size / 2 + w / 2 + self.gap(exact=self.turned_ties(self.axis(a)))
        else:
            d = drill / 2 + w / 2 + self.gap("hole_clearance", exact=self.turned_ties(self.axis(a)))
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
            d = (d1 + d2) / 2 + self.gap("hole_to_hole", exact=self.axis(a))
        elif roll < 0.8:
            d = (s1 + s2) / 2 + self.gap(exact=self.turned_ties(self.axis(a)))
        else:
            d = self.pick([0, 100, 200, 499, 501, 1000] if self.axis(a) else [0, 100, 200, 490, 510, 1000])
        if not self.axis(a):
            d = self.off_hole_ties(d, (d1 + d2) / 2)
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

    def pad_spec(self, shape, side, net, kind, exact=True):
        """(kicad shape word, body, half extent along local y for the flat side or None). A
        plated hole leaves a ring at the board's annular minimum plus or minus the deltas
        (exactly at it only when exact: KiCad measures other shapes' rings on a polygon)."""
        sx, sy = self.pick([800000, 1000000, 1500000]), self.pick([500000, 700000, 1000000])
        drill = None
        if kind == "thru_hole":
            sy = max(sy, 800000)
            ring = self.pick(self.targets["annular_width"] or [100000]) + self.pick(
                DELTAS_NM if exact else INEXACT_DELTAS_NM)
            if self.r.random() < 0.3:
                ring = self.pick([100000, 150000]) + (0 if exact else self.pick(INEXACT_DELTAS_NM))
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
            return "rect", body, None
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
            return "custom", body, None
        body = self.pad_body(shape, (sx, sy), side, net, kind, drill)
        flat = None if shape == "trapezoid" else (sx / 2 if shape == "circle" else sy / 2)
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
        # The track beside the pad is turned with it: exact only on the axes. The ring is
        # measured the way KiCad does (turned points, rounded) for the shapes of its fast path.
        exact = (ang % 90 == 0 and shape in ("rect", "oval", "circle")) or (shape in ("oval", "circle") and self.turned_ties(False))
        ring_exact = shape in ("rect", "oval", "circle", "roundrect")
        word, body, flat = self.pad_spec(shape, side, n1, "smd" if kind == "np_thru_hole" else kind, ring_exact)
        if kind == "np_thru_hole":
            body = body.replace('"%s.Cu" "%s.Mask"' % (side, side), '"*.Cu" "*.Mask"')
            body = body.replace("(layers", "(drill %s) (layers" % mm(500000), 1)
        self.footprint("P%d" % len(self.c.items), (cx, cy), ang, back, [("1", kind, word, (0, 0), 0, body)])
        w = self.width()
        a = math.radians(-ang)          # KiCad's y axis points down: positive angles turn clockwise on screen
        if flat is not None:
            d = flat + w / 2 + self.gap("hole_clearance" if kind != "smd" and self.r.random() < 0.3 else "clearance",
                                        exact=exact)
        else:
            d = self.r.randint(500000, 1500000)
        L = self.r.randint(100000, 400000) if word in ("rect", "roundrect", "oval") else self.r.randint(0, 300000)
        p, q = rot(-L, d, a), rot(L, d, a)
        lay = (side + ".Cu") if kind == "smd" else self.layer()
        self.track((cx + p[0], cy + p[1]), (cx + q[0], cy + q[1]), w, lay, n2)

    def m_pad_pad(self):
        cx, cy = self.cell()
        back = self.r.random() < 0.3
        side = "B" if back else "F"
        n1, n2 = self.nets2()
        s1, s2 = self.pick(["rect", "roundrect", "oval", "circle"]), self.pick(["rect", "roundrect", "oval", "circle"])
        ang = self.pick([0, 90, 30, round(self.r.uniform(0, 360), 1)])
        exact = (ang % 90 == 0 and "roundrect" not in (s1, s2)) or (
            s1 in ("oval", "circle") and s2 in ("oval", "circle") and self.turned_ties(False))
        w1, b1, f1 = self.pad_spec(s1, side, n1, "smd", exact)
        w2, b2, f2 = self.pad_spec(s2, side, n2, "smd", exact)
        d = f1 + f2 + self.gap(exact=exact)
        self.footprint("Q%d" % len(self.c.items), (cx, cy), ang, back,
                       [("1", "smd", w1, (0, 0), 0, b1), ("2", "smd", w2, (0, d), 0, b2)])

    def m_edge(self):
        """A track or via near the outline: a straight edge, a rounded corner or the cutout."""
        w, net = self.width(), self.pick(self.netnames)
        where = self.pick(["side", "side", "corner", "hole"] if self.corner else ["side", "side", "hole"])
        a = self.angle()
        g = self.gap("edge_clearance", exact=where == "side" or (where == "hole" and self.axis(a)))
        if where == "side":
            x = self.r.randint(10000000, self.W - 10000000)
            y = w / 2 + g
            self.track((x - 1000000, y), (x + 1000000, y), w, self.layer(), net)
        elif where == "corner":
            R = self.corner
            t = self.r.uniform(math.pi * 1.05, math.pi * 1.45)
            d = R - w / 2 - g
            px, py = R + d * math.cos(t), R + d * math.sin(t)
            tx, ty = -math.sin(t), math.cos(t)
            self.track((px - tx * 200000, py - ty * 200000), (px + tx * 200000, py + ty * 200000), w, self.layer(), net)
        else:
            hx, hy, hr = self.hole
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

    def m_area(self):
        """A rule area: a keepout barring some kinds of item, or a named area for custom rules,
        with an item crossing it or ending at its outline."""
        cx, cy = self.cell()
        h = self.r.randint(1500000, 3500000)
        keepout = self.r.random() < 0.7
        name = "area%d" % len(self.areas)
        self.areas.append(name)
        bar = {k: keepout and self.r.random() < 0.6 for k in ("tracks", "vias", "pads", "copperpour", "footprints")}
        layers = self.pick([["F.Cu"], ["B.Cu"], self.c.copper(), [self.layer()]])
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

    MOTIFS = ["m_parallel", "m_parallel", "m_end_to_end", "m_cross", "m_arc_track", "m_arc_track", "m_arc_arc",
              "m_via_track", "m_via_via", "m_via_via", "m_sizes", "m_pad_track", "m_pad_track", "m_pad_pad",
              "m_edge", "m_edge", "m_zone", "m_area"]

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
            for (p, q) in lines:
                self.c.add('\t(gr_line (start %s %s) (end %s %s) %s (layer "Edge.Cuts") (uuid "%s"))' % (
                    mm(p[0]), mm(p[1]), mm(q[0]), mm(q[1]), stroke, self.c.uuid()))
            for (s, m, e) in arcs:
                if self.r.random() < 0.5:      # either direction
                    s, e = e, s
                self.c.add('\t(gr_arc (start %s %s) (mid %s %s) (end %s %s) %s (layer "Edge.Cuts") (uuid "%s"))' % (
                    mm(s[0]), mm(s[1]), mm(m[0]), mm(m[1]), mm(e[0]), mm(e[1]), stroke, self.c.uuid()))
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
        d = reach + far + self.gap("hole_clearance" if hole else "clearance", exact=exact)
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
        y = 150000 + w / 2 + self.gap(exact=deg != 30)
        self.track(place(-300000, y), place(300000, y), w, lay, other)
        if self.r.random() < 0.4:
            size, drill = self.via_dims(None)
            self.via(place(self.pick([-1000000, 0, 500000]), 0), size, drill, self.pick([n1, n2, other]))

    def g_edge(self):
        """A graphic near a straight side of the outline, or across it."""
        x = self.r.randint(10000000, self.W - 10000000)
        spec = self.graphic_shape(False)
        y = spec[5] + (self.gap("edge_clearance", exact=spec[6]) if self.r.random() < 0.8 else -300000)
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

    def graphics(self):
        """Copper graphics on about half of the boards. Not on those with creepage rules: HyperDRC
        leaves graphics out of the creepage search and says so (docs/PLAN.md, item 102). Drawn
        from a generator of their own, after everything else, so the other boards, and the other
        items on these, are what they were before graphics were generated."""
        r = random.Random(self.c.seed * 2654435761 + 10)
        if self.creepage or r.random() < 0.5:
            return
        self.r = r
        for _ in range(r.choice([0, 0, 1, 2])):
            self.graphic_rule()
        first = len(self.c.items)
        for _ in range(r.randint(3, 10)):
            getattr(self, self.pick(self.GRAPHIC_MOTIFS))()
        if r.random() < 0.4:
            self.graphic_group(self.c.items[first:])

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

        c.add(f'\t(gr_text "A" (at 4 4) {style("B.SilkS")})')
        c.add(f'\t(gr_text_box "B" (start 10 4) (end 15 8) {style("F.SilkS")})')
        hide = r.choice(["", "(hide yes)"])
        c.add(f'\t(footprint "test:Text" (layer "F.Cu") (uuid "{c.uuid()}") (at 20 4 90)\n'
              f'\t\t(property "Reference" "TXT1" (at 0 0) {hide} {style("B.Fab")})\n'
              f'\t\t(fp_text user "C" (at 0 4) {style("F.SilkS")})\n'
              f'\t\t(fp_text_box "D" (start 0 8) (end 5 12) {style("B.SilkS")}))')
        if r.choice([False, True]):
            c.dru.append('(rule text (layer "B.Fab") (severity error) (constraint text_height (min 0.8mm)) '
                         '(constraint text_thickness (max 0.1mm)))')

        if self.creepage:
            return  # item 102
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
                      f'(fp_text user "{value}" (at 0 0 {angle}) {attrs}))')
            else:
                c.add(f'\t(gr_text "{value}" (at {mm(x)} {mm(y)} {angle}) {attrs})')
            x += r.choice([-850000, -400000, 0, 250000, 550000])
            self.track((x, y - 1800000), (x, y + 1800000), 150000, layer, self.netnames[0])

        self.silk()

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
        if web > 0 and self.cells:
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

    def build(self):
        self.outline()
        n_areas = self.r.randint(0, 2)
        for _ in range(n_areas):
            self.m_area()
        self.project()
        # Arc tracks on boards with creepage rules too: --creepage-kicad reproduces KiCad
        # 10.0.8's creepage from them (src/kicad_creep.cpp; docs/PLAN.md section 3).
        for _ in range(self.r.randint(6, 16)):
            getattr(self, self.pick(self.MOTIFS))()
        self.membership()
        self.shape_rules()
        self.graphics()
        self.texts()
        self.mask()
        return self.c


def fmt_angle(a):
    a = round(a, 3)
    return ("%g" % a) if a != int(a) else "%d" % int(a)


def generate(seed):
    """The Case of a seed. Equal seeds give byte-identical boards, projects and rules."""
    return Gen(seed).build()


# ---------------------------------------------------------------------------------------------
# Checking one board

# How KiCad is run again on a seed that differs (the "kicad_varies" ignore entry): the length of
# the board's folder name, and how many freed blocks of a size glibc's allocator keeps for reuse
# (GLIBC_TUNABLES; macOS has no such setting and ignores it). Both change KiCad's heap layout, and
# with it any answer that depends on memory order. Neither can change an answer that the file
# decides. One answer can hold for many lengths (seed 125 on macOS), or for all the lengths tried
# with the normal allocator (seed 103941488 on Linux, 1 to 15), so both change together.
VARIANTS = list(zip([1, 3, 6, 10, 15, 21, 28, 36, 45, 60, 80, 110], [0, 2, None, 1] * 3))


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
    try:
        if refill:
            bench.run_kicad(cli, board, krep, runner, ("--refill-zones", "--save-board"))
        bench.run_kicad(cli, board, krep, runner)
        kicad = bench.read_report(krep, kicad_board=board)
    except (OSError, RuntimeError, ValueError) as e:
        return {"status": "error", "error": "kicad: %s" % e, "signature": [["error", "kicad"]]}
    bench.fresh(hrep)
    # Creepage in KiCad's model, as bench.py compares it.
    p = runner([hyperdrc, "--input", board, "--report", hrep, "-q", "--all-track-errors", "--creepage-kicad", "--threads", "1"],
               capture_output=True, text=True)
    if p.returncode not in (0, 2, 3) or not os.path.exists(hrep):
        return {"status": "error", "error": "hyperdrc exit %s: %s" % (p.returncode, (p.stderr or "").strip()[-2000:]),
                "signature": [["error", "hyperdrc"]]}
    try:
        ours = bench.read_report(hrep)
    except (OSError, ValueError) as e:
        return {"status": "error", "error": "hyperdrc: %s" % e, "signature": [["error", "hyperdrc"]]}
    with open(board, encoding="utf-8") as f:
        board_text = f.read()
    scope = bench.checked_uuids(board_text)
    cmp = bench.compare_reports(kicad, ours, scope, board_text=board_text)
    out = {"compare": cmp, "signature": [list(s) for s in signature(cmp)], "exit": p.returncode}
    # Not fully checked: exit 3 says so only when nothing was found (with findings hyperdrc exits
    # 2), so the report's own fields decide too.
    stats = ours.get("stats") or {}
    if (p.returncode == 3 or ours.get("complete") is not True
            or any(stats.get(key, 0) for key in ("zones_not_checked", "items_not_checked", "parity_unchecked",
                                                 "track_joints_unchecked", "track_lengths_unchecked"))
            or (ours.get("custom_rules") or {}).get("complete") is False):
        out.update(status="incomplete", notes=ours.get("notes", []))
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


def kicad_variant(board, ours, cli, runner=subprocess.run):
    """The first of VARIANTS with which KiCad's report on a copy of `board`, its project and its
    rules agrees in full with `ours`, hyperdrc's report on `board` itself, or None. The files are
    copied as they are, not filled or saved again, and only KiCad runs again: a hyperdrc whose own
    answer changed with the folder or the environment must not set a seed aside."""
    stem = os.path.splitext(board)[0]
    with open(board, encoding="utf-8") as f:
        board_text = f.read()
    scope = bench.checked_uuids(board_text)
    for n, tcache in VARIANTS:
        env = dict(os.environ)
        if tcache is not None:
            env["GLIBC_TUNABLES"] = "glibc.malloc.tcache_count=%d" % tcache
        top = tempfile.mkdtemp(prefix="hd-")
        try:
            folder = os.path.join(top, "v" * n)
            os.mkdir(folder)
            for ext in (".kicad_pcb", ".kicad_pro", ".kicad_dru"):
                if os.path.exists(stem + ext):
                    shutil.copyfile(stem + ext, os.path.join(folder, os.path.basename(stem) + ext))
            krep = os.path.join(folder, "kicad.json")
            try:
                bench.run_kicad(cli, os.path.join(folder, os.path.basename(board)), krep,
                                functools.partial(runner, env=env))
                kicad = bench.read_report(krep, kicad_board=board)
            except (OSError, RuntimeError, ValueError):
                continue        # no answer from KiCad is not one that agrees
        finally:
            shutil.rmtree(top, ignore_errors=True)
        if not signature(bench.compare_reports(kicad, ours, scope, board_text=board_text)):
            return {"folder_length": n, "tcache_count": tcache}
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
            matched = kicad_variant(board, ours, cli, runner)
            if matched is not None:
                res["status"] = "kicad_varies"
                res["kicad_varies"] = matched
        if res["status"] in ("ok", "ignored", "kicad_varies"):
            return res
        dest = os.path.join(out, "seed-%d" % seed)
        case.write(os.path.join(dest, "original"))
        if do_shrink:
            tries = iter(range(1, 1 << 30))

            def failing(it, ru):
                d = os.path.join(tmp, "s%d" % next(tries))
                r = check_board(case.write(d, it, ru), hyperdrc, cli, case.zones, runner)
                shutil.rmtree(d, ignore_errors=True)
                return bool(want & {tuple(s) for s in r.get("signature", [])})
            items, rules, n = shrink(case.items, case.dru, failing, case.fixed)
            minimal = case.write(os.path.join(dest, "minimal"), items, rules)
            res["shrunk"] = {"items": len(items), "from_items": len(case.items), "rules": len(rules),
                             "from_rules": len(case.dru), "checks": n}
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
    a = ap.parse_args(argv)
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
