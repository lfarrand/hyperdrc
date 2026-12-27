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
EDGE_TOL_NM = 10                 # the corners of a turned pad are rounded to whole nm
EDGE = "copper_edge_clearance"
COPPER = ("clearance", "shorting_items", "tracks_crossing")      # one finding for each pair of items
CUT_CHANGES = ("track_segment_length", "track_angle")
AREA_FUNCTION = re.compile(r"\.(intersects|enclosedBy|inside)\w*\s*\(", re.I)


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
ITEMS = {"segment", "arc", "via", "footprint", "zone", "gr_line", "gr_rect", "gr_circle", "gr_arc", "group"}
IN_FOOTPRINT = {"layer", "uuid", "at", "property", "pad", "sheetname", "group"}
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
            elif n[0] in ("pad", "property"):       # their angles are the board's, not the footprint's
                self._points(n, self._local)
                self._turned(first(n, "at"))
                if self.mirror:
                    self._mirror_pad(n)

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
    tracks = [i for i, n in enumerate(nodes) if n[0] == "segment"]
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


def generate(seed):
    """Use the same board for run, gen and parity, including the arc margin."""
    return filled(pf.generate(seed, arc_margin=2000))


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

    def __init__(self, case, place=None, pieces=None):
        self.case, self.place, self.pieces = case, place or Placement(), pieces or {}
        self.placed = place is not None


TRANSFORMS = ["move", "turn", "mirror", "order", "shuffle", "cut", "cut-nets"]
KEEP_NETS = {"shuffle", "cut-nets"}
LIMIT_NM = 300000000               # KiCad's coordinates end at about 2.1 m


def transform(case, name):
    """The Change of a (filled) case, or None if it has no track that can be cut. Equal seeds give
    equal changes."""
    r = random.Random("%d/%s" % (case.seed, name))
    if name in ("cut", "cut-nets"):
        c, pieces = cut(case, r, name == "cut")
        return Change(c, pieces=pieces) if c else None
    if name == "order":
        return Change(shuffled(case, r, ("segment", "arc", "via")))
    if name == "shuffle":
        return Change(shuffled(case, r))
    place = {"move": lambda: Placement(r.randint(-LIMIT_NM, LIMIT_NM), r.randint(-LIMIT_NM, LIMIT_NM)),
             "turn": lambda: Placement(quarters=r.randint(1, 3)),
             "mirror": lambda: Placement(mirror=True)}[name]()
    return Change(placed(case, place), place)


# ---------------------------------------------------------------------------------------------
# Compare two reports

def arc_uuids(items):
    """The uuids of the arcs, and of the pads that have an arc in their shape."""
    out = set()
    for node in map(parse, items):
        if node[0] in ("arc", "gr_arc"):
            out.add(item_uuid(node))
        for pad in children(node, "pad"):
            if any(first(p, "gr_arc") for p in children(pad, "primitives")):
                out.add(item_uuid(pad))
    return out


def findings(report, pieces, place=None, arcs=()):
    """{what is found: [(actual, required, gap, position in nm, how many of its items are arcs), ...],
    least first}. An item is its uuid and the net it was checked with. Creepage has the nets only: of
    equal paths any can be the witness (tools/bench.py). place: put the positions where this
    Placement moves them. arcs: the uuids of the arcs."""
    place = place or Placement()
    out = collections.defaultdict(list)
    for v in report["violations"]:
        n_arcs = sum(i["uuid"] in arcs for i in v["items"])
        ids = [(pieces.get(i["uuid"], i["uuid"]), i["net"]) for i in v["items"]]
        if v["type"] == "creepage":
            ids = [("", net) for _, net in ids]
        key = (v["type"], v["severity"], v["rule"], "" if v["type"] == "creepage" else v["layer"], tuple(sorted(ids)))
        out[key].append((v["actual"], v["required"], v["gap"], place.point(*map(nm, v["pos"])), n_arcs))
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


def along_an_edge(p, q, uuids, case):
    """True if q is in the direction of an edge of one of these pads from p. That is the place of two
    nearest points of two parallel edges."""
    dx, dy = q[0] - p[0], q[1] - p[1]
    for text in case.items:
        node = parse(text)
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


def compare(before, after, change):
    """(differences, findings set aside as expected) of the reports of a board and of its change."""
    arcs = arc_uuids(change.case.items) if change.case else set()
    old, new = findings(before, {}, change.place, arcs), findings(after, change.pieces, arcs=arcs)
    cut_track = set(change.pieces.values())
    diffs, expected = [], 0
    of_cut = lambda key: any(u in cut_track for u, _ in key[4])
    if cut_track:
        for side in (old, new):
            for key in [k for k in side if k[0] in CUT_CHANGES and of_cut(k)]:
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
    for key in sorted(set(old) | set(new)):
        a, b = old.get(key, []), new.get(key, [])
        tol = bench.CREEPAGE_TOL_MM if key[0] == "creepage" else VALUE_TOL_MM
        left = pair_off(a, b, lambda x, y: same(x, y, tol, key[0] != "creepage" and not of_cut(key)))
        n = max(map(len, left))
        left = pair_off(*left, lambda x, y: same(x, y, tol, False) and (
            x[4] == 2 or change.place.mirror and key[0] in COPPER
            and along_an_edge(x[3], y[3], {u for u, _ in key[4]}, change.case)))
        if change.placed:
            left = pair_off(*left, lambda x, y: x[4] and x[1] == y[1] and same(x, y, ARC_TOL_MM, False))
            left = [[x for x in side if not at_a_limit(x)] for side in left]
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
    if (p.returncode == 3 or out["stats"]["zones_not_checked"] or out.get("complete") is False
            or (out.get("custom_rules") or {}).get("complete") is False):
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
