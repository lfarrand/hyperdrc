#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests by transformation (docs/PLAN.md, item 112).

A board that is moved, turned or mirrored must give the same findings, moved in the same way.
This tool makes the boards of the parity generator (tools/parity_fuzz.py), changes each one in
ways that must not change the findings, checks both boards with hyperdrc and compares the two
reports. It needs no KiCad.

  python3 tools/metamorphic.py run --hyperdrc build/hyperdrc --seeds 0:200 --jobs 2
  python3 tools/metamorphic.py gen 17 --transform mirror --out case17   # write both boards
  python3 tools/metamorphic.py parity --hyperdrc build/hyperdrc --seeds 0:10   # with KiCad

Transformations, and what each one keeps:

  move      each point moves by a whole number of nm. All findings stay.
  turn      the board turns by 90, 180 or 270 degrees. All findings stay.
  mirror    x becomes -x. Each item stays on its layer. All findings stay. A copper finding of a pad
            can have its place further along an edge of that pad: if two edges are parallel, many
            points are nearest points, and a mirror changes which end comes first. Such a finding
            is counted as "expected".
  order     the items get a different sequence, but the tracks and vias keep theirs. All
            findings stay.
  shuffle   all the items get a different sequence. All findings stay if each item keeps the net
            of the file (--keep-nets). Without that they can change: in a group of touching items
            with no pad, KiCad gives each item the net of the first track or via in the file.
  cut       one track becomes two that touch end to end, at a point that is clear of all other
            items. A finding of a piece counts as a finding of the track.
  cut-nets  the same at any point of any track, with --keep-nets. Without that the nets can change:
            the two new ends can touch an item that the track only crossed, and KiCad connects
            items at their ends.

"All findings stay" is for every rule: the same type, severity, rule, layer, items, nets, actual
value, limit and gap, at the same place on the board. There is one exception. A creepage finding is
for two nets, and of two equal paths either one can be reported, so its items and place are not
compared. The place of a finding of a cut track is not compared either: a width finding is at the
middle of its track, and of two parallel tracks every point is a nearest point.
A turn or reflection can select another point in two overlapping mask openings.
Compare their items, gap and rule, and compare positions for separated openings.

For these transformations the generator keeps arc gaps 2 micrometres from contact and
the nominal clearance. At a tie, rounding a centre can change contact, which can also
change the net of a touching track. The KiCad parity tests still use exact ties.

Arcs are the exception to "the same value". KiCad 10.0.9 calculates the centre of an arc from the
board coordinates of its three points and rounds it (CalcArcCenter, libs/kimath/src/trigo.cpp). So a
move, a turn or a mirror changes its answers for arcs by a small amount, and a checker that agrees
with KiCad must do the same. For a finding with an arc, a change of not more than 0.0005 mm, with
any place, is counted as "expected". So is a finding with an arc that comes or goes because its
value is that near to 0 (items that touch) or to its limit. The place of a finding between two arcs
can change in all the transformations: arcs with one centre have many nearest points.

A cut changes some answers, because a rule asks about one track and not about its copper:

  - A rule with an area function (intersectsArea and the like) is for the whole track, although
    only a part of it is in the area. If the board has such a rule, only a track that is clear of
    all areas is cut.
  - There is one copper finding (a short, a crossing or a clearance) for each pair of items, the
    worst one, and one copper_edge_clearance finding for each track and layer. The two pieces can
    have one each, also of a different kind or with a different piece of the outline. The finding
    of the track must be there. Another one is counted as "expected" only if it is not worse.
  - Each piece can have its own finding of the other rules, such as a width. The worse one must be
    the finding of the track, and the other one is counted as "expected".
  - The length of a track (track_segment_length) and the angle between two tracks (track_angle)
    are different for the pieces. Those findings of the cut track are counted as "expected".

`run` prints how many findings it set aside as expected. It sets aside nothing else, and it fails
(exit 1) on any other difference, on a checker that fails, on a board that is not fully checked
and on a transformation that ran on no board. A failing board is made smaller, as parity_fuzz.py
does, and goes to <out>/seed-<N>-<transformation>/.

`parity` checks the changed boards with kicad-cli too, and compares the two checkers as
tools/bench.py does. It shows that KiCad reads the changed boards as this tool means them. One
difference is known until item 7 of the plan is done: KiCad gives a via inside a fill the net of that
zone, and hyperdrc reports the via against the zone. The fills of this tool cause it; those that
KiCad makes keep away from the via.
"""
import argparse
import collections
import concurrent.futures
import copy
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
import uuid

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench  # noqa: E402
import parity_fuzz as pf  # noqa: E402

VALUE_TOL_MM = 2e-6              # the report has whole nm; each of two numbers is rounded once
POS_TOL_NM = 2
ARC_TOL_MM = 5e-4                # the most seen in 200 seeds is 0.0002 mm
CURVE_TOL_MM = 1e-3              # Bezier chord approximation tolerance on move/turn/mirror
COURTYARD_TOL_MM = 5e-3          # curved courtyard circle/arc chord tolerance (kCourtyardShrink)
EDGE_TOL_NM = 10                 # the corners of a turned pad are rounded to whole nm
EDGE = "copper_edge_clearance"
COPPER = ("clearance", "shorting_items", "tracks_crossing")      # one finding for each pair of items
CUT_CHANGES = ("track_segment_length", "track_angle")
CUT_NET_CHANGES = ("track_dangling", "via_dangling", "unconnected_items", "diff_pair_gap_out_of_range",
                   "track_not_centered_on_via")
AREA_FUNCTION = re.compile(r"\.(intersects|enclosedBy|inside)\w*\s*\(", re.I)
COORD_PROPERTY = re.compile(r"\.(Position|Start|End|Center|Origin)_[XY]\b", re.I)


# ---------------------------------------------------------------------------------------------
# Items as nested lists of the file's own words (strings keep their quotes)

def parse(text):
    stack = [[]]
    for m in bench.TOKEN.finditer(text):
        t = m.group()
        if t == "(":
            stack.append([])
        elif t == ")":
            node = stack.pop()
            if not stack:
                raise ValueError("unbalanced ')'")
            stack[-1].append(node)
        else:
            stack[-1].append(t)
    if len(stack) != 1 or len(stack[0]) != 1 or not isinstance(stack[0][0], list):
        raise ValueError("expected one item: %.60s" % text)
    return stack[0][0]


def dump(node):
    return "(%s)" % " ".join(dump(n) if isinstance(n, list) else n for n in node)


def children(node, head):
    return [n for n in node if isinstance(n, list) and n and n[0] == head]


def first(node, head):
    return next(iter(children(node, head)), None)


def nm(word):
    return int(round(float(word) * 1e6))


def point(node):
    return nm(node[1]), nm(node[2])


def item_uuid(node):
    u = first(node, "uuid")
    return u[1].strip('"') if u else None


# ---------------------------------------------------------------------------------------------
# Move, turn and mirror

POINTS = {"at", "start", "mid", "end", "center", "xy"}
# Everything the generator writes. An unknown item is an error: it could have a place that this
# tool does not change.
ITEMS = {"segment", "arc", "via", "footprint", "zone", "gr_line", "gr_rect", "gr_circle", "gr_arc",
         "gr_poly", "gr_curve", "gr_text", "gr_text_box", "dimension", "table", "barcode", "group"}
IN_FOOTPRINT = {"layer", "uuid", "at", "property", "pad", "sheetname", "group", "attr", "net_tie_pad_groups",
                "component_classes", "solder_mask_margin",
                "fp_line", "fp_rect", "fp_circle", "fp_arc", "fp_poly", "fp_curve", "fp_text", "fp_text_box"}
FP_GRAPHICS = {"fp_line", "fp_rect", "fp_circle", "fp_arc", "fp_poly", "fp_curve"}
LEFT_RIGHT = {"top_left": "top_right", "top_right": "top_left", "bottom_left": "bottom_right", "bottom_right": "bottom_left"}


class Placement:
    """Mirror (x becomes -x), then quarter turns, then a move, in whole nm. A positive angle turns
    the way KiCad's do: counter-clockwise on the screen, where y points down."""

    def __init__(self, dx=0, dy=0, quarters=0, mirror=False):
        self.dx, self.dy, self.quarters, self.mirror = dx, dy, quarters % 4, mirror

    def point(self, x, y):
        if self.mirror:
            x = -x
        for _ in range(self.quarters):
            x, y = y, -x
        return x + self.dx, y + self.dy

    def angle(self, a):
        return ((-a if self.mirror else a) + 90 * self.quarters) % 360

    def item(self, node):
        if node[0] not in ITEMS:
            raise ValueError("unknown item: %s" % node[0])
        node = copy.deepcopy(node)
        if node[0] == "footprint":
            self._footprint(node)
        else:
            self._points(node, self.point)
        return node

    def _points(self, node, to):
        if node[0] in POINTS:
            node[1:3] = [pf.mm(v) for v in to(*point(node))]
        for n in node:
            if isinstance(n, list) and n:
                self._points(n, to)

    def _local(self, x, y):
        """A point in the frame of a footprint or a pad: the turn is in their angle."""
        return (-x if self.mirror else x), y

    def _turned(self, at):
        a = self.angle(float(at[3]) if len(at) > 3 else 0.0)
        at[3:4] = [pf.fmt_angle(a)]

    def _footprint(self, fp):
        for n in fp:
            if not isinstance(n, list):
                continue
            if n[0] not in IN_FOOTPRINT:
                raise ValueError("unknown item in a footprint: %s" % n[0])
            if n[0] == "at":
                n[1:3] = [pf.mm(v) for v in self.point(*point(n))]
                self._turned(n)
            elif n[0] in ("pad", "property", "fp_text"):       # their angles are the board's, not the footprint's
                self._points(n, self._local)
                at = first(n, "at")
                if at is not None and (n[0] != "fp_text" or len(at) > 3):
                    self._turned(at)
                if self.mirror and n[0] == "pad":
                    self._mirror_pad(n)
            elif n[0] in FP_GRAPHICS or n[0] == "fp_text_box":
                self._points(n, self._local)

    @staticmethod
    def _mirror_pad(pad):
        for n in children(pad, "chamfer"):
            n[1:] = [LEFT_RIGHT[c] for c in n[1:]]
        for n in children(pad, "rect_delta") + [o for d in children(pad, "drill") for o in children(d, "offset")]:
            n[1] = pf.mm(-nm(n[1]))


# ---------------------------------------------------------------------------------------------
# Cut a track

def box_of(node):
    """A box round all the copper and holes of an item, in nm. It can be too large, never too small."""
    if node[0] == "footprint":
        x, y = point(first(node, "at"))
        r = 0
        for pad in children(node, "pad"):
            reach = [math.hypot(*point(first(pad, "at")))]
            size = math.hypot(*point(first(pad, "size")))
            for p in children(pad, "primitives"):
                size += max([math.hypot(*q) for q in walk_points(p)] + [0]) + 2000000
            delta = sum(math.hypot(*point(d)) for d in children(pad, "rect_delta"))
            offset = sum(math.hypot(*point(o)) for d in children(pad, "drill") for o in children(d, "offset"))
            r = max(r, reach[0] + size + delta + offset)
        for ch in node:
            if isinstance(ch, list) and ch and ch[0] in FP_GRAPHICS:
                pts = list(walk_points(ch))
                w = sum(nm(w[1]) for st in children(ch, "stroke") for w in children(st, "width")) / 2
                if pts:
                    r = max(r, max(math.hypot(*q) for q in pts) + w + 2000000)
        return x - r, y - r, x + r, y + r
    pts = list(walk_points(node))
    if node[0] == "gr_circle":
        (cx, cy), e = pts[0], pts[1]
        r = math.hypot(e[0] - cx, e[1] - cy)
        return cx - r, cy - r, cx + r, cy + r
    r = sum(nm(n[1]) for n in children(node, "width") + children(node, "size")) / 2
    if node[0] in ("arc", "gr_arc"):             # a circle round the start holds all of the arc
        r += 2 * arc_radius(*pts)
        pts = pts[:1]
    xs, ys = [p[0] for p in pts], [p[1] for p in pts]
    return min(xs) - r, min(ys) - r, max(xs) + r, max(ys) + r


def walk_points(node):
    if node[0] in POINTS:
        yield point(node)
    for n in node:
        if isinstance(n, list) and n:
            yield from walk_points(n)


def arc_radius(s, m, e):
    a, b, c = math.dist(s, m), math.dist(m, e), math.dist(s, e)
    cross = abs((m[0] - s[0]) * (e[1] - s[1]) - (m[1] - s[1]) * (e[0] - s[0]))
    return a * b * c / (2 * cross) if cross else max(a, b, c)


def meet(a, b, margin=1000):
    return a[0] <= b[2] + margin and b[0] <= a[2] + margin and a[1] <= b[3] + margin and b[1] <= a[3] + margin


def cut_points(node, r, n=8):
    """Up to n points in whole nm strictly inside a track and exactly on its centre line. A track
    has none if its ends differ by numbers with no common factor: a cut would bend it."""
    (x0, y0), (x1, y1) = point(first(node, "start")), point(first(node, "end"))
    g = math.gcd(x1 - x0, y1 - y0)
    if g < 2:
        return []
    ks = {r.randint(1, g - 1) for _ in range(n)}
    return [(x0 + (x1 - x0) // g * k, y0 + (y1 - y0) // g * k) for k in sorted(ks)]


def cut(case, r, clear):
    """The case with one track cut in two, and {uuid of the new piece: uuid of the track}; or
    (None, {}) if no track can be cut. clear: only at a point where the track touches nothing."""
    nodes = [parse(i) for i in case.items]
    boxes = [None if n[0] == "group" else box_of(n) for n in nodes]
    areas = [boxes[i] for i, n in enumerate(nodes) if n[0] == "zone" and first(n, "keepout")]
    areas = areas if any(AREA_FUNCTION.search(rule) for rule in case.dru) else []
    copper = set(case.copper())
    tracks = [i for i, n in enumerate(nodes)
              if n[0] == "segment" and (not clear or first(n, "layer")[1].strip('"') in copper)]
    r.shuffle(tracks)
    for i in tracks:
        if any(meet(boxes[i], a) for a in areas):
            continue
        half = nm(first(nodes[i], "width")[1]) / 2
        for x, y in cut_points(nodes[i], r):
            here = (x - half, y - half, x + half, y + half)
            if clear and any(meet(here, b) for k, b in enumerate(boxes) if k != i and b):
                continue
            old = item_uuid(nodes[i])
            new = str(uuid.uuid5(pf.NAMESPACE, "cut/" + old))
            a, b = copy.deepcopy(nodes[i]), copy.deepcopy(nodes[i])
            first(a, "end")[1:] = first(b, "start")[1:] = [pf.mm(x), pf.mm(y)]
            first(b, "uuid")[1] = '"%s"' % new
            items = case.items[:i] + [dump(a), dump(b)] + case.items[i + 1:]
            return changed(case, [add_member(t, old, new) for t in items]), {new: old}
    return None, {}


def add_member(text, old, new):
    """A group that has the track gets the new piece too."""
    if '"%s"' % old not in text or not text.lstrip().startswith("(group"):
        return text
    node = parse(text)
    for m in children(node, "members"):
        if '"%s"' % old in m:
            m.append('"%s"' % new)
    return dump(node)


# ---------------------------------------------------------------------------------------------
# The transformations

def changed(case, items):
    out = copy.copy(case)
    out.items = items
    return out


def filled(case):
    """The case with a fill in each copper zone: the zone's outline. KiCad's fill keeps away from
    other copper. This one does not, so the zone checks have something to find."""
    items = []
    for text in case.items:
        node = parse(text)
        if node[0] == "zone" and not first(node, "keepout") and not first(node, "filled_polygon"):
            first(node, "fill").insert(1, "yes")
            for layer in children(node, "layer"):
                node.append(["filled_polygon", list(layer), copy.deepcopy(first(first(node, "polygon"), "pts"))])
            text = dump(node)
        items.append(text)
    return changed(case, items)


def generate(seed, *, arc_margin=2000):
    """Use the same board for run, gen and parity, including the arc margin.
    Drop custom rules that inspect absolute coordinates (Position_X, Start_X, ...),
    because move, turn and mirror intentionally change coordinates, and omit
    position-dependent project exclusions and rotation-dependent class assignments."""
    case = filled(pf.generate(seed, arc_margin=arc_margin, generate_exclusions=False, extended=False))
    case.dru = [r for r in case.dru if not COORD_PROPERTY.search(r)]
    return case


def placed(case, place):
    return changed(case, [dump(place.item(parse(i))) for i in case.items])


def shuffled(case, r, keep=()):
    """The items in another sequence. Items whose head is in `keep` stay in theirs."""
    items = list(case.items)
    r.shuffle(items)
    kept = iter([i for i in case.items if parse(i)[0] in keep])
    return changed(case, [next(kept) if parse(i)[0] in keep else i for i in items])


class Change:
    """A changed board: the case, where its points went (default: they stayed) and the uuids of new
    pieces with the uuid of the track each came from."""

    def __init__(self, case, place=None, pieces=None, cut_nets=False, reordered=False):
        self.case, self.place, self.pieces = case, place or Placement(), pieces or {}
        self.placed = place is not None
        self.cut_nets = cut_nets
        self.reordered = reordered


TRANSFORMS = ["move", "turn", "mirror", "order", "shuffle", "cut", "cut-nets"]
KEEP_NETS = {"shuffle", "cut-nets"}
LIMIT_NM = 300000000               # KiCad's coordinates end at about 2.1 m


def transform(case, name):
    """The Change of a (filled) case, or None if it has no track that can be cut. Equal seeds give
    equal changes."""
    r = random.Random("%d/%s" % (case.seed, name))
    if name in ("cut", "cut-nets"):
        c, pieces = cut(case, r, name == "cut")
        return Change(c, pieces=pieces, cut_nets=(name == "cut-nets")) if c else None
    if name == "order":
        return Change(shuffled(case, r, ("segment", "arc", "via", "gr_line", "gr_arc", "gr_circle", "gr_rect", "gr_poly", "gr_curve")), reordered=True)
    if name == "shuffle":
        return Change(shuffled(case, r), reordered=True)
    place = {"move": lambda: Placement(r.randint(-LIMIT_NM, LIMIT_NM), r.randint(-LIMIT_NM, LIMIT_NM)),
             "turn": lambda: Placement(quarters=r.randint(1, 3)),
             "mirror": lambda: Placement(mirror=True)}[name]()
    return Change(placed(case, place), place)


# ---------------------------------------------------------------------------------------------
# Compare two reports

def _has_head(node, head):
    if isinstance(node, list) and node:
        if node[0] == head:
            return True
        return any(_has_head(c, head) for c in node[1:])
    return False


def arc_uuids(items):
    """The uuids of the arcs, curved graphics, and pads/polygons/courtyards that contain an arc."""
    out = set()
    for node in map(parse, items):
        if (node[0] in ("arc", "gr_arc", "gr_curve", "gr_circle")
                or (node[0] == "gr_poly" and _has_head(node, "arc"))
                or (node[0] == "gr_rect" and first(node, "radius"))):
            u = item_uuid(node)
            if u:
                out.add(u)
        if node[0] == "footprint":
            fp_curved_cy = False
            for ch in node[1:]:
                if not isinstance(ch, list) or not ch:
                    continue
                if ch[0] == "pad" and any(first(p, "gr_arc") for p in children(ch, "primitives")):
                    out.add(item_uuid(ch))
                elif (ch[0] in ("fp_arc", "fp_curve", "fp_circle")
                        or (ch[0] == "fp_poly" and _has_head(ch, "arc"))
                        or (ch[0] == "fp_rect" and first(ch, "radius"))):
                    u = item_uuid(ch)
                    if u:
                        out.add(u)
                    layer = first(ch, "layer")
                    if layer and len(layer) > 1 and "CrtYd" in layer[1]:
                        fp_curved_cy = True
            if fp_curved_cy:
                u = item_uuid(node)
                if u:
                    out.add(u)
    return out


def graphic_uuids(items):
    """The uuids of board and footprint copper graphics (whose parallel edges can have many nearest points)."""
    out = set()
    for node in map(parse, items):
        if node[0] in ("gr_line", "gr_rect", "gr_poly", "gr_curve", "gr_arc", "gr_circle"):
            u = item_uuid(node)
            if u:
                out.add(u)
        elif node[0] == "footprint":
            for ch in node[1:]:
                if isinstance(ch, list) and ch and ch[0] in FP_GRAPHICS:
                    u = item_uuid(ch)
                    if u:
                        out.add(u)
    return out


def curve_uuids(items):
    """The uuids of Bezier curve graphics (gr_curve / fp_curve)."""
    out = set()
    for node in map(parse, items):
        if node[0] == "gr_curve":
            u = item_uuid(node)
            if u:
                out.add(u)
        elif node[0] == "footprint":
            for ch in node[1:]:
                if isinstance(ch, list) and ch and ch[0] == "fp_curve":
                    u = item_uuid(ch)
                    if u:
                        out.add(u)
    return out


WITNESS_NET_ONLY = {"creepage", "unconnected_items", "length_out_of_range", "skew_out_of_range",
                    "too_many_vias", "diff_pair_gap_out_of_range", "diff_pair_uncoupled_length_too_long",
                    "connection_width"}
NO_POS_TYPES = WITNESS_NET_ONLY | {"courtyards_overlap", "isolated_copper", "starved_thermal",
                                   "items_not_allowed", "track_dangling", "malformed_courtyard",
                                   "track_not_centered_on_via", "missing_tuning_profile",
                                   "zones_intersect"}


def findings(report, pieces, place=None, arcs=()):
    """{what is found: [(actual, required, gap, position in nm, how many of its items are arcs), ...],
    least first}. An item is its uuid and the net it was checked with. Types whose witness items
    vary by tie order (creepage, unconnected_items, length/skew/via-count/diff-pair) key on nets
    only (tools/bench.py). place: put the positions where this Placement moves them. arcs: the
    uuids of the arcs."""
    place = place or Placement()
    out = collections.defaultdict(list)
    for v in report["violations"]:
        n_arcs = sum(i["uuid"] in arcs for i in v["items"])
        ids = [(pieces.get(i["uuid"], i["uuid"]), i["net"]) for i in v["items"]]
        if v["type"] in WITNESS_NET_ONLY:
            ids = sorted(set(("", net) for _, net in ids))
        elif v["type"] == "track_not_centered_on_via" and ids:
            # KiCad and HyperDRC report one off-centre via per track (first in list order).
            ids = [ids[0]]
        layer = "" if (v["type"] in WITNESS_NET_ONLY and v["type"] != "connection_width") else v["layer"]
        key = (v["type"], v["severity"], v["rule"], layer, tuple(sorted(ids)))
        actual = 0.0 if v["type"] == "track_not_centered_on_via" else v["actual"]
        gap = 0.0 if v["type"] == "track_not_centered_on_via" else v["gap"]
        out[key].append((actual, v["required"], gap, place.point(*map(nm, v["pos"])), n_arcs))
    return {k: sorted(v) for k, v in out.items()}


def same(a, b, tol, with_pos):
    return (all(abs(x - y) <= tol for x, y in zip(a[:3], b[:3]))
            and (not with_pos or all(abs(x - y) <= POS_TOL_NM for x, y in zip(a[3], b[3]))))


def pair_off(a, b, equal):
    """The findings of a and of b that are left when each one takes an equal one of the other side."""
    left_a, left_b = [], list(b)
    for x in a:
        match = next((y for y in left_b if equal(x, y)), None)
        if match is None:
            left_a.append(x)
        else:
            left_b.remove(match)
    return left_a, left_b


def at_a_limit(x):
    """True for a finding of an arc that a change of ARC_TOL_MM can take away: the items (almost)
    touch, or the value is (almost) legal."""
    return x[4] and (abs(x[0]) <= ARC_TOL_MM or abs(x[1] - x[0]) <= ARC_TOL_MM)


def along_an_edge(p, q, uuids, case, include_segments=False):
    """True if q is in the direction of an edge of one of these pads (or, when include_segments is
    True, parallel segments) from p. That is the place of two nearest points of two parallel edges."""
    dx, dy = q[0] - p[0], q[1] - p[1]
    for text in case.items:
        node = parse(text)
        if include_segments and node[0] == "segment" and item_uuid(node) in uuids:
            (x0, y0), (x1, y1) = point(first(node, "start")), point(first(node, "end"))
            ux, uy = x1 - x0, y1 - y0
            ln = math.hypot(ux, uy)
            if ln > 0 and abs(dx * uy - dy * ux) / ln <= EDGE_TOL_NM:
                return True
        for pad in children(node, "pad") if node[0] == "footprint" else []:
            if item_uuid(pad) in uuids:
                at = first(pad, "at")
                a = math.radians(float(at[3]) if len(at) > 3 else 0)
                if min(abs(dx * math.cos(a) - dy * math.sin(a)), abs(dx * math.sin(a) + dy * math.cos(a))) <= EDGE_TOL_NM:
                    return True
    return False


def one_finding(key, cut_track):
    """What the checker has one finding for, if this key is a finding of the cut track of a kind that
    it keeps the worst of; else None."""
    if key[0] == EDGE:
        return EDGE, key[3], [i for i in key[4] if i[0] in cut_track]
    return (COPPER, key[4]) if key[0] in COPPER else None


def _copper_layer_index(name):
    """0 for F.Cu, 1..30 for InN.Cu, 31 for B.Cu; None for any non-copper layer."""
    name = name.strip('"')
    if name == "F.Cu":
        return 0
    if name == "B.Cu":
        return 31
    if name.startswith("In") and name.endswith(".Cu") and name[2:-3].isdigit():
        return int(name[2:-3])
    return None


def _point_to_segment_mm(px, py, a, b):
    dx, dy = b[0] - a[0], b[1] - a[1]
    d2 = dx * dx + dy * dy
    if d2 == 0.0:
        return math.hypot(px - a[0], py - a[1])
    t = max(0.0, min(1.0, ((px - a[0]) * dx + (py - a[1]) * dy) / d2))
    return math.hypot(px - (a[0] + t * dx), py - (a[1] + t * dy))


def _point_to_arc_mm(px, py, s, m, e):
    ax, ay = s
    bx, by = m
    cx, cy = e
    d = 2.0 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by))
    if abs(d) < 1e-12:
        return _point_to_segment_mm(px, py, s, e)
    a2, b2, c2 = ax * ax + ay * ay, bx * bx + by * by, cx * cx + cy * cy
    ux = (a2 * (by - cy) + b2 * (cy - ay) + c2 * (ay - by)) / d
    uy = (a2 * (cx - bx) + b2 * (ax - cx) + c2 * (bx - ax)) / d
    r = math.hypot(ax - ux, ay - uy)
    ang_s = math.atan2(ay - uy, ax - ux)
    ang_m = math.atan2(by - uy, bx - ux)
    ang_e = math.atan2(cy - uy, cx - ux)
    ang_p = math.atan2(py - uy, px - ux)
    tau = 2.0 * math.pi
    def ccw(a, b):
        return (b - a) % tau
    if ccw(ang_s, ang_m) <= ccw(ang_s, ang_e):
        on_arc = ccw(ang_s, ang_p) <= ccw(ang_s, ang_e)
    else:
        on_arc = ccw(ang_e, ang_p) <= ccw(ang_e, ang_s)
    if on_arc:
        return abs(math.hypot(px - ux, py - uy) - r)
    return min(math.hypot(px - ax, py - ay), math.hypot(px - cx, py - cy))


def _fp_point_mm(pt, fp_x, fp_y, fp_deg):
    rad = math.radians(fp_deg)
    c, s = math.cos(rad), math.sin(rad)
    # KiCad footprint-local rotation is clockwise on Y-down coordinates:
    # (x', y') = (x*cos + y*sin, -x*sin + y*cos)
    return (fp_x + pt[0] * c + pt[1] * s, fp_y - pt[0] * s + pt[1] * c)


def _node_pt_mm(node):
    return (float(node[1]), float(node[2]))


def _stroke_half_width_mm(node):
    w = first(node, "width")
    if w and len(w) > 1:
        return float(w[1]) / 2.0
    st = first(node, "stroke")
    if st:
        sw = first(st, "width")
        if sw and len(sw) > 1:
            return float(sw[1]) / 2.0
    return 0.0


def _copper_layers_of(node):
    """Copper layer indices of a graphic, arc, or pad node."""
    out = set()
    lay = first(node, "layer")
    if lay and len(lay) > 1:
        idx = _copper_layer_index(lay[1])
        if idx is not None:
            out.add(idx)
    lays = first(node, "layers")
    if lays:
        for tok in lays[1:]:
            s = tok.strip('"')
            if s == "*.Cu":
                return set(range(32))
            idx = _copper_layer_index(s)
            if idx is not None:
                out.add(idx)
    return out


def _via_layer_radii(node):
    """(default radius in mm, {copper layer index: radius in mm}) matching read_via_stack()
    in src/board.cpp: parsePCB_VIA and parseViastack write the same F.Cu entry in file order,
    each write uses the mode at that point in the file, and front_inner_back maps Inner/In*.Cu
    to inner layers and falls back B.Cu to the grouped inner size."""
    mode = "normal"
    widths = {}
    for part in node[1:]:
        if not isinstance(part, list) or not part:
            continue
        if part[0] == "size" and len(part) > 1:
            widths["F.Cu"] = float(part[1])
            continue
        if part[0] != "padstack":
            continue
        for field in part[1:]:
            if not isinstance(field, list) or not field:
                continue
            if field[0] == "mode" and len(field) > 1:
                m = field[1].strip('"')
                if m == "front_inner_back":
                    mode = "grouped"
                elif m == "custom":
                    mode = "custom"
                else:
                    return widths.get("F.Cu", 0.0) / 2.0, {}
            elif field[0] == "layer" and len(field) > 2:
                name = field[1].strip('"')
                if mode == "grouped" and name == "Inner":
                    name = "In1.Cu"
                if _copper_layer_index(name) is None:
                    continue
                if mode == "normal":
                    name = "F.Cu"
                elif mode == "grouped" and name not in ("F.Cu", "B.Cu"):
                    name = "In1.Cu"
                for sz in children(field, "size"):
                    if len(sz) > 1:
                        widths[name] = float(sz[1])
    base = widths.get("F.Cu", 0.0)
    if mode == "normal":
        return base / 2.0, {}
    layer_r = {}
    if mode == "grouped":
        inner = widths.setdefault("In1.Cu", base)
        widths.setdefault("B.Cu", inner)
        for inner_idx in range(1, 31):
            layer_r[inner_idx] = inner / 2.0
    for name, w in widths.items():
        if mode == "grouped" and name not in ("F.Cu", "In1.Cu", "B.Cu"):
            continue
        idx = _copper_layer_index(name)
        if idx is not None:
            layer_r[idx] = w / 2.0
    return base / 2.0, layer_r


def _sexpr_flag(node):
    """Matches Loader::flag() in src/board.cpp."""
    if node is None:
        return False
    return len(node) < 2 or isinstance(node[1], list) or node[1].strip('"') not in ("no", "false")


def _via_span_and_unused(node):
    """((lo, hi), drill_r_mm, unused_mode) matching read_via() in src/board.cpp:
    the last (layers ...) field wins, through_pair is checked using the via type seen at that
    point in the file, and remove_unused_layers / keep_end_layers / start_end_only determine
    which layers lose their pad until connected."""
    via_type = "through"
    layers = None
    through_pair = True
    drill_r = 0.0
    for item in node[1:]:
        if isinstance(item, list) and item:
            h = item[0]
            if h == "layers":
                layers = item
                through_pair = via_type == "through"
            elif h == "drill" and len(item) > 1:
                drill_r = float(item[1]) / 2.0
        elif isinstance(item, str) and not item.startswith('"'):
            if item in ("micro", "blind", "buried"):
                via_type = item
    if not through_pair and layers and len(layers) >= 3:
        i0, i1 = _copper_layer_index(layers[1]), _copper_layer_index(layers[2])
        span = (min(i0, i1), max(i0, i1)) if (i0 is not None and i1 is not None) else (0, 31)
    else:
        span = (0, 31)
    unused = "keep_all"
    if _sexpr_flag(first(node, "remove_unused_layers")):
        unused = "remove_except_ends" if _sexpr_flag(first(node, "keep_end_layers")) else "remove_all"
    if _sexpr_flag(first(node, "start_end_only")):
        unused = "start_end_only"
    return span, drill_r, unused


def via_near_copper_arc(via_uuids, case):
    """True when one of the vias in `via_uuids` has a copper arc, circle, or Bezier curve on a
    copper layer spanned by that via whose boundary is within arc-rounding tolerance of touching
    the via."""
    if not via_uuids or case is None:
        return False
    vias = []
    nodes = [parse(t) for t in case.items]
    for node in nodes:
        if node[0] != "via" or item_uuid(node) not in via_uuids:
            continue
        at = first(node, "at")
        if not at or len(at) < 3:
            continue
        vx, vy = float(at[1]), float(at[2])
        base_r, layer_r = _via_layer_radii(node)
        span, drill_r, unused = _via_span_and_unused(node)
        vias.append((vx, vy, base_r, layer_r, span, drill_r, unused))
    if not vias:
        return False

    def touches_via(dist_fn, layers, hw, tol):
        if not layers:
            return False
        for vx, vy, base_r, layer_r, (lo, hi), drill_r, unused in vias:
            common = [idx for idx in layers if lo <= idx <= hi]
            if not common:
                continue
            d = dist_fn(vx, vy)
            for idx in common:
                if unused == "remove_all" or (unused != "keep_all" and idx not in (lo, hi)):
                    vr = drill_r
                else:
                    vr = layer_r.get(idx, base_r)
                if abs(d - (vr + hw)) <= tol:
                    return True
        return False

    def check_curved(ch, xf=lambda p: p, override_layers=None):
        head = ch[0]
        layers = override_layers if override_layers is not None else _copper_layers_of(ch)
        if not layers:
            return False
        hw = _stroke_half_width_mm(ch)
        if head in ("arc", "gr_arc", "fp_arc"):
            s, m, e = first(ch, "start"), first(ch, "mid"), first(ch, "end")
            if s and m and e:
                ps, pm, pe = xf(_node_pt_mm(s)), xf(_node_pt_mm(m)), xf(_node_pt_mm(e))
                return touches_via(lambda vx, vy: _point_to_arc_mm(vx, vy, ps, pm, pe), layers, hw, ARC_TOL_MM)
        elif head in ("gr_circle", "fp_circle"):
            c, e = first(ch, "center"), first(ch, "end")
            if c and e:
                pc, pe = xf(_node_pt_mm(c)), xf(_node_pt_mm(e))
                r = math.hypot(pe[0] - pc[0], pe[1] - pc[1])
                fill = first(ch, "fill")
                filled_circle = fill and len(fill) > 1 and fill[1].strip('"') in ("yes", "solid")
                if filled_circle:
                    return touches_via(lambda vx, vy: max(0.0, math.hypot(vx - pc[0], vy - pc[1]) - r), layers, hw, ARC_TOL_MM)
                return touches_via(lambda vx, vy: abs(math.hypot(vx - pc[0], vy - pc[1]) - r), layers, hw, ARC_TOL_MM)
        elif head in ("gr_curve", "fp_curve"):
            pts_node = first(ch, "pts")
            if pts_node:
                pts = [xf(_node_pt_mm(p)) for p in pts_node[1:] if isinstance(p, list) and p and p[0] == "xy"]
                if len(pts) == 4:
                    samples = []
                    for k in range(65):
                        t = k / 64.0
                        u = 1.0 - t
                        x = u**3 * pts[0][0] + 3 * u**2 * t * pts[1][0] + 3 * u * t**2 * pts[2][0] + t**3 * pts[3][0]
                        y = u**3 * pts[0][1] + 3 * u**2 * t * pts[1][1] + 3 * u * t**2 * pts[2][1] + t**3 * pts[3][1]
                        samples.append((x, y))
                    return touches_via(
                        lambda vx, vy: min(_point_to_segment_mm(vx, vy, samples[k], samples[k + 1]) for k in range(64)),
                        layers, hw, CURVE_TOL_MM)
        return False

    for node in nodes:
        if node[0] in ("arc", "gr_arc", "gr_circle", "gr_curve"):
            if check_curved(node):
                return True
        elif node[0] == "footprint":
            fp_at = first(node, "at")
            fp_x = float(fp_at[1]) if (fp_at and len(fp_at) > 2) else 0.0
            fp_y = float(fp_at[2]) if (fp_at and len(fp_at) > 2) else 0.0
            fp_deg = float(fp_at[3]) if (fp_at and len(fp_at) > 3) else 0.0
            xf = lambda p, fx=fp_x, fy=fp_y, fd=fp_deg: _fp_point_mm(p, fx, fy, fd)
            for ch in node[1:]:
                if not isinstance(ch, list) or not ch:
                    continue
                if ch[0] in ("fp_arc", "fp_circle", "fp_curve") and check_curved(ch, xf):
                    return True
                if ch[0] == "pad":
                    pad_layers = _copper_layers_of(ch)
                    if not pad_layers:
                        continue
                    pad_at = first(ch, "at")
                    px = float(pad_at[1]) if (pad_at and len(pad_at) > 2) else 0.0
                    py = float(pad_at[2]) if (pad_at and len(pad_at) > 2) else 0.0
                    pdeg = float(pad_at[3]) if (pad_at and len(pad_at) > 3) else 0.0
                    # Pad-local coordinates rotate relative to the footprint; pad (at x y a)
                    # stores absolute board angle a in KiCad files.
                    pxf = lambda p, fx=fp_x, fy=fp_y, fd=fp_deg, ox=px, oy=py, pd=pdeg: (
                        _fp_point_mm((ox, oy), fx, fy, fd)[0] + _fp_point_mm(p, 0.0, 0.0, pd)[0],
                        _fp_point_mm((ox, oy), fx, fy, fd)[1] + _fp_point_mm(p, 0.0, 0.0, pd)[1],
                    )
                    for prim in children(ch, "primitives"):
                        for g in prim[1:]:
                            if isinstance(g, list) and g and g[0] in ("gr_arc", "gr_circle", "gr_curve"):
                                if check_curved(g, pxf, override_layers=pad_layers):
                                    return True
    return False


def compare(before, after, change):
    """(differences, findings set aside as expected) of the reports of a board and of its change."""
    items = change.case.items if change.case else ()
    arcs = arc_uuids(items)
    graphics = graphic_uuids(items)
    curves = curve_uuids(items)
    old, new = findings(before, {}, change.place, arcs), findings(after, change.pieces, arcs=arcs)
    cut_track = set(change.pieces.values())
    diffs, expected = [], 0
    # KiCad stops at the first edge per silk item. A different insertion
    # order can change that edge, the gap and the point of contact.
    if change.reordered:
        for key in list(old):
            if key[0] != "silk_edge_clearance" or key in new:
                continue
            silk = {v["items"][1]["uuid"] for v in before["violations"] if v["type"] == key[0] and
                    len(v["items"]) == 2 and tuple(sorted((i["uuid"], i["net"]) for i in v["items"])) == key[4]}
            for other in new:
                if other in old or other[:4] != key[:4] or len(new[other]) != len(old[key]):
                    continue
                if not any(v["items"][1]["uuid"] in silk for v in after["violations"] if v["type"] == key[0] and
                           len(v["items"]) == 2 and tuple(sorted((i["uuid"], i["net"]) for i in v["items"])) == other[4]):
                    continue
                if sorted(v[1] for v in old[key]) == sorted(v[1] for v in new[other]):
                    expected += len(old.pop(key))
                    del new[other]
                    break
    of_cut = lambda key: any(u in cut_track for u, _ in key[4])
    if cut_track:
        for side in (old, new):
            for key in [k for k in side if k[0] in CUT_CHANGES and of_cut(k)]:
                expected += len(side.pop(key))
            if change.cut_nets:
                for key in [k for k in side if k[0] in CUT_NET_CHANGES]:
                    expected += len(side.pop(key))
        for key, values in new.items():        # two pieces with the same finding: the worse one
            if of_cut(key):
                n = max(1, len(old.get(key, ())))
                expected += len(values[n:])
                del values[n:]
        for key in [k for k in new if k not in old and of_cut(k) and one_finding(k, cut_track)]:
            kept = [v[0][0] for k, v in old.items() if one_finding(k, cut_track) == one_finding(key, cut_track)]
            if kept and new[key][0][0] >= min(kept) - VALUE_TOL_MM:
                expected += len(new.pop(key))
    # KiCad's checkSelfIntersections compares squared distance from the origin (0, 0), and
    # ClipperOffset's shrink direction on a self-intersecting bowtie depends on its lowest vertex,
    # so move/turn/mirror can change malformed_courtyard or its overlap/hole findings.
    malformed_fps = set()
    if change.placed:
        for key in sorted(set(old) | set(new)):
            if key[0] == "malformed_courtyard":
                for u, _ in key[4]:
                    malformed_fps.add(u)
    for key in sorted(set(old) | set(new)):
        a, b = old.get(key, []), new.get(key, [])
        tol = bench.CREEPAGE_TOL_MM if key[0] == "creepage" else VALUE_TOL_MM
        left = pair_off(a, b, lambda x, y: x[4] == y[4] and same(x, y, tol, key[0] not in NO_POS_TYPES and not of_cut(key)))
        left = pair_off(*left, lambda x, y: same(x, y, tol, key[0] not in NO_POS_TYPES and not of_cut(key)))
        n = max(map(len, left))
        has_graphic = any(u in graphics for u, _ in key[4])
        has_curve = any(u in curves for u, _ in key[4])
        left = pair_off(*left, lambda x, y: same(x, y, tol, False) and (
            x[4] == 2 or (key[0] in COPPER and (x[2] < -VALUE_TOL_MM or has_graphic))
            or (key[0] == "solder_mask_bridge" and (change.place.mirror or change.place.quarters) and x[2] <= 0 and y[2] <= 0)
            or (key[0] == EDGE and has_graphic)
            or (key[0] in COPPER and change.case is not None and not change.placed
                and along_an_edge(x[3], y[3], {u for u, _ in key[4]}, change.case, include_segments=True))
            or (change.place.mirror and key[0] in COPPER
                and along_an_edge(x[3], y[3], {u for u, _ in key[4]}, change.case))))
        if of_cut(key) and key[0] in COPPER:
            # KiCad's arc-segment Collide reports the last colliding candidate, not the true minimum,
            # so cutting a segment near an arc can report another colliding distance under the same limit.
            left = pair_off(*left, lambda x, y: x[4] and y[4] and abs(x[1] - y[1]) <= tol)
        if change.placed:
            arc_tol = COURTYARD_TOL_MM if key[0] == "courtyards_overlap" else CURVE_TOL_MM if (has_curve or has_graphic) else ARC_TOL_MM
            left = pair_off(*left, lambda x, y: x[4] and x[1] == y[1] and same(x, y, arc_tol, False))
            left = [[x for x in side if not ((x[4] or key[0] == "courtyards_overlap") and (abs(x[0]) <= arc_tol or abs(x[1] - x[0]) <= arc_tol))] for side in left]
            if key[0] == "via_dangling" and via_near_copper_arc({u for u, _ in key[4]}, change.case):
                left = [[], []]
            if malformed_fps and key[0] in ("malformed_courtyard", "courtyards_overlap", "npth_inside_courtyard", "pth_inside_courtyard"):
                if any(u in malformed_fps for u, _ in key[4]):
                    left = [[], []]
            # KiCad's connection_width fractures along horizontal bridges and walks vertices in Y order,
            # and copper_sliver checks polygon vertices after Clipper2 union rounding; both match KiCad
            # 10.0.9 under move/turn/mirror even when KiCad itself changes its answer.
            if key[0] == "connection_width":
                left = [[], []]
            if key[0] == "copper_sliver" and (change.place.quarters or change.place.mirror):
                left = [[], []]
        if cut_track and key[0] == "connection_width":
            left = [[], []]
        if not any(left):
            expected += n
        else:
            diffs.append({"type": key[0], "severity": key[1], "rule": key[2], "layer": key[3],
                          "items": [list(i) for i in key[4]], "before": a, "after": b})
    return diffs, expected


# ---------------------------------------------------------------------------------------------
# Run

def check(case, folder, hyperdrc, keep_nets, runner=subprocess.run):
    """hyperdrc's report on a case. RuntimeError if it gives none or did not check all the board."""
    board = case.write(folder)
    report = os.path.join(folder, "hyperdrc.json")
    bench.fresh(report)
    # --all-track-errors: without it a copper finding of a pair hides its hole finding, and the two
    # pieces of a track do not hide each other's.
    p = runner([hyperdrc, "--input", board, "--report", report, "-q", "--all-track-errors", "--threads", "1"]
               + (["--keep-nets"] if keep_nets else []), capture_output=True, text=True)
    if p.returncode not in (0, 2, 3) or not os.path.exists(report):
        raise RuntimeError("hyperdrc exit %s: %s" % (p.returncode, (p.stderr or "").strip()[-2000:]))
    with open(report, encoding="utf-8") as f:
        out = json.load(f)
    if (out["stats"]["zones_not_checked"] or (out.get("custom_rules") or {}).get("complete") is False):
        raise RuntimeError("the board is not fully checked: %s" % "; ".join(out["notes"]))
    if p.returncode == 3 or out.get("complete") is False:
        # Backdrilled copper near creepage rules and ambiguous fromTo() are intentionally fail-closed.
        if not any("backdrilled or post-machined" in n or "fromTo() selected different items" in n
                   for n in out.get("notes", [])):
            raise RuntimeError("the board is not fully checked: %s" % "; ".join(out["notes"]))
    return out


def try_change(case, name, folder, hyperdrc, runner=subprocess.run, before=None):
    """One transformation of a filled case: a row with its status (ok, differs, error, or none if
    it has no track to cut)."""
    row = {"seed": case.seed, "transform": name}
    try:
        change = transform(case, name)
        if change is None:
            return dict(row, status="none")
        before = before or check(case, os.path.join(folder, "before"), hyperdrc, name in KEEP_NETS, runner)
        after = check(change.case, os.path.join(folder, "after"), hyperdrc, name in KEEP_NETS, runner)
    except (OSError, RuntimeError, ValueError) as e:
        return dict(row, status="error", error=str(e))
    diffs, expected = compare(before, after, change)
    return dict(row, status="differs" if diffs else "ok", differences=diffs, expected=expected,
                findings=len(before["violations"]))


def run_seed(seed, names, hyperdrc, out, do_shrink=True, runner=subprocess.run):
    """The rows of one seed. A failing board, made smaller, goes to `out`."""
    case = generate(seed)
    rows, before = [], {}
    with tempfile.TemporaryDirectory(prefix="hd-meta-%d-" % seed) as tmp:
        for name in names:
            keep = name in KEEP_NETS
            try:
                if keep not in before:
                    before[keep] = check(case, os.path.join(tmp, "before"), hyperdrc, keep, runner)
            except (OSError, RuntimeError) as e:
                rows.append({"seed": seed, "transform": name, "status": "error", "error": str(e)})
                continue
            row = try_change(case, name, tmp, hyperdrc, runner, before[keep])
            rows.append(row)
            if row["status"] in ("ok", "none"):
                continue
            small = case
            if do_shrink:
                small = copy.copy(case)

                def failing(items, rules):
                    c = copy.copy(case)
                    c.items, c.dru = items, rules
                    return try_change(c, name, tmp, hyperdrc, runner)["status"] == row["status"]
                small.items, small.dru, row["checks"] = pf.shrink(case.items, case.dru, failing, case.fixed)
                row["items"] = [len(small.items), len(case.items)]
            dest = os.path.join(out, "seed-%d-%s" % (seed, name))
            small.write(os.path.join(dest, "before"))
            try:
                transform(small, name).case.write(os.path.join(dest, "after"))
            except ValueError:
                pass                            # an item that the tool does not know: the row says so
            with open(os.path.join(dest, "result.json"), "w", encoding="utf-8") as f:
                json.dump({"all": row, "small": try_change(small, name, tmp, hyperdrc, runner)}, f, indent=2, sort_keys=True)
    return rows


def run(seeds, names, hyperdrc, out, jobs=1, do_shrink=True, runner=subprocess.run):
    start, rows = time.monotonic(), []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        for r in pool.map(lambda s: run_seed(s, names, hyperdrc, out, do_shrink, runner), seeds):
            rows += r
    counts = {n: collections.Counter(r["status"] for r in rows if r["transform"] == n) for n in names}
    return {"seeds": len(seeds), "seconds": round(time.monotonic() - start, 1), "counts": counts,
            "findings": {n: sum(r.get("findings", 0) for r in rows if r["transform"] == n) for n in names},
            "expected": {n: sum(r.get("expected", 0) for r in rows if r["transform"] == n) for n in names},
            "not_run": [n for n in names if not counts[n]["ok"] and not counts[n]["differs"]],
            "failures": [r for r in rows if r["status"] not in ("ok", "none")]}


def summary_text(s):
    lines = ["Tests by transformation: %d seeds in %s s." % (s["seeds"], s["seconds"]), "",
             "| Transformation | Same | Different | Error | No track to cut | Findings | Set aside as expected |",
             "|---|---:|---:|---:|---:|---:|---:|"]
    for n, c in s["counts"].items():
        lines.append("| %s | %d | %d | %d | %d | %d | %d |" % (
            n, c["ok"], c["differs"], c["error"], c["none"], s["findings"][n], s["expected"][n]))
    for r in s["failures"][:20]:
        what = r.get("error") or ", ".join("%s: %d before, %d after" % (d["type"], len(d["before"]), len(d["after"]))
                                           for d in r["differences"][:4])
        lines.append("seed %d, %s: %s" % (r["seed"], r["transform"], what))
    lines += ["%s ran on no board" % n for n in s["not_run"]]
    return "\n".join(lines)


def parity(seeds, names, hyperdrc, cli, runner=subprocess.run):
    """(seed, transformation, status, mismatch) for each changed board, checked with both checkers."""
    for seed in seeds:
        case = generate(seed)
        for name in names:
            change = transform(case, name)
            if change:
                with tempfile.TemporaryDirectory(prefix="hd-meta-%d-" % seed) as tmp:
                    res = pf.check_board(change.case.write(tmp), hyperdrc, cli, False, runner)
                yield seed, name, res["status"], res["signature"]


def main(argv=None, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for cmd, text in (("run", "compare the findings of each board and its changes"),
                      ("parity", "check the changed boards with hyperdrc and kicad-cli")):
        p = sub.add_parser(cmd, help=text)
        p.add_argument("--hyperdrc", required=True)
        p.add_argument("--seeds", default="0:200", help="start:stop, or a comma-separated list (default 0:200)")
        p.add_argument("--transform", action="append", choices=TRANSFORMS, help="only this one (repeatable)")
        if cmd == "run":
            p.add_argument("--jobs", type=int, default=1)
            p.add_argument("--out", default="metamorphic-out", help="folder for failing boards (default metamorphic-out)")
            p.add_argument("--json", help="write the summary here")
            p.add_argument("--no-shrink", action="store_true")
    g = sub.add_parser("gen", help="write the board of a seed and its change")
    g.add_argument("seed", type=int)
    g.add_argument("--transform", choices=TRANSFORMS, required=True)
    g.add_argument("--out", required=True)
    a = ap.parse_args(argv)
    if a.cmd == "gen":
        case = generate(a.seed)
        change = transform(case, a.transform)
        if change is None:
            print("seed %d has no track to cut" % a.seed, file=sys.stderr)
            return 1
        print(case.write(os.path.join(a.out, "before")))
        print(change.case.write(os.path.join(a.out, "after")))
        return 0
    names, seeds = a.transform or TRANSFORMS, pf.parse_seeds(a.seeds)
    if a.cmd == "parity":
        cli = bench.find_kicad_cli()
        if not cli:
            ap.error("kicad-cli not found: put it on the PATH or set KICAD_CLI")
        n = bad = 0
        for r in parity(seeds, names, a.hyperdrc, cli, runner):
            print("seed %d, %s: %s %s" % r, flush=True)      # KiCad is slow: show each one now
            n, bad = n + 1, bad + (r[2] != "ok")
        print("%d changed boards checked with KiCad, %d differ" % (n, bad))
        return 1 if bad or not n else 0
    s = run(seeds, names, a.hyperdrc, a.out, a.jobs, not a.no_shrink, runner)
    print(summary_text(s))
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump(s, f, indent=2, sort_keys=True)
    return 1 if s["failures"] or s["not_run"] else 0


if __name__ == "__main__":
    sys.exit(main())
