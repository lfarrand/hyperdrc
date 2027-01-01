#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Check KiCad boards with hyperdrc and with KiCad's own DRC, and compare speed and findings.

Usage:
  python3 tools/bench.py --hyperdrc build/hyperdrc BOARD.kicad_pcb...
  python3 tools/bench.py --hyperdrc build/hyperdrc --demos          # KiCad's bundled demo boards
  python3 tools/bench.py --hyperdrc build/hyperdrc --demos --json bench.json --out bench-out
  python3 tools/bench.py --hyperdrc build/hyperdrc --no-kicad BOARD...   # hyperdrc timing only

For each board both checkers run on the file as saved, with the rules in its project, and
both with --all-track-errors: without it KiCad stops at the first finding for each track and
layer, in an order that can't be reproduced. KiCad checks far more than hyperdrc does today
(library checks, ...). The comparison includes only the types and board items
that HyperDRC checks. It matches findings by type and UUIDs. UUID case has no effect. The findings
about a pad or footprint definition use the item and KiCad's message. Findings about a net tie's
drawn copper use the first two items. The comparison counts repeated findings.
KiCad gives no UUIDs or coordinates for a copper sliver. Match each one by layer and severity.
For too_many_vias it checks the rule, limit, count and membership of the witness in the selected set.
For uncoupled lengths, the witnesses can change. Compare the nets, rule and both lengths.
For unconnected_items it checks each tree against the copper clusters and compares
counts and severity by net. Different witnesses can give the same minimum tree weight.
For length_out_of_range it compares the rule, net, violated bound and witness count.
It also compares the length except when fromTo can select different paths.
Each courtyard finding counts, including repeated findings with the same items.
  both      found by both
  missed    found by KiCad only (hyperdrc should have found it)
  extra     found by hyperdrc only (a false positive, or a KiCad finding we failed to match)
  capped    found by hyperdrc only, of a type KiCad stopped reporting: KiCad reports at most
            199 findings of each type (499 clearance or unconnected findings), so beyond that its report can't
            confirm or refute ours. After 199 matching shorts, KiCad can report additional
            pad contacts or track contacts with board text boxes as zero-gap clearances.
            A box needs a second KiCad short at the reported contact. With
            --kicad-reports this requires the matching .box-check.json file.
            The table counts these pairs. The JSON lists their UUIDs in
            clearances_after_short_limit. Each pair stays in the capped count.
            It adds no exact match.
  overlap   found by hyperdrc only: copper of two tracks, arcs or vias of different nets that
            overlaps (a negative gap in hyperdrc's report; or a hole cutting into it), which
            KiCad 10.0.8 doesn't report (exact touching it does; tests/kicad/arc_touch and
            via_over_via reproduce it). Not counted as extra.
Matched findings whose severities differ are counted too (severity_diff). That includes a finding
that only one checker excludes, or excludes with another comment (KiCad's --severity-all includes
--severity-exclusions). There is one known limit, counted as exclusion_unconfirmed and not as a
difference: KiCad excludes the finding, and hyperdrc reports that it can't confirm the position
of KiCad's marker. The input boards are never modified.
Needs kicad-cli on the PATH (or $KICAD_CLI) unless --no-kicad is given, or
--kicad-reports names a folder of KiCad reports made earlier (<board>.kicad.json).
Use DRC JSON v1 reports for the same board and the KiCad release in tests/kicad/expect.json.
Generate the reports in mm with --severity-all and --all-track-errors.

--expected-extras FILE (JSON: {"boards": {"board name": allowed extras}}, or just the inner
object) fails the run when a board has more extra findings than its entry allows (none if it
has no entry); --max-extra N fails it when all the boards together have more than N extra
findings (CI: 0, an exact match on every board), and --max-missed N when more than N KiCad
findings are missed. --max-severity-diff N limits the number of matched findings with different severities.

Schematic parity: for a board with a schematic beside it (<board>.kicad_sch),
kicad-cli writes the schematic's netlist (<out>/<board>.net, its time in `netlist_s`), KiCad's
DRC gets --schematic-parity and hyperdrc gets --netlist. The findings (KiCad's report lists them
apart, as schematic_parity) are matched by type, items and KiCad's whole message, which names
the pins, nets and fields: a finding with other words is missed and extra. A board without a
schematic is checked without parity on both sides. --kicad-reports uses <board>.net from the
same folder. A schematic beside the board requires a saved netlist even when KiCad
reported no differences. A new KiCad run without a schematic clears the previous output netlist.
For a live comparison, the number of schematic findings in KiCad's output must agree with its report.
Temporary copies follow relative Sheetfile references, including hidden and sibling folders.
A missing child, unresolved reference or legacy sheet prevents schematic comparison.

Items on a disabled copper layer (item_on_disabled_layer) are compared whatever the item is:
text and graphics too. KiCad's report names no item for some of them; those are matched by layer
and number (disabled_keys).

Findings about the board's outline (invalid_outline, text_on_edge_cuts) are also matched by
position when this script runs KiCad: KiCad's report has none, so KiCad then checks a temporary
copy whose project excludes hyperdrc's findings, and marks those that are the same in type,
position and items. One found at another place counts as missed and extra. KiCad can report the
same items twice there, and every finding counts.

Every KiCad finding outside that scope (a type hyperdrc doesn't check, or an item it doesn't
read) goes into the board's ledger: counts by type and severity, in
the JSON (`ledger`) and as the table "What KiCad finds that HyperDRC doesn't check", grouped by
family. A type whose count reached KiCad's per-type limit is marked: its count is a floor.
hyperdrc runs with --timing, and its stage times go into the JSON (`hyperdrc_timing`).
On Linux and macOS, the table shows the peak resident set size of each hyperdrc process
in decimal MB. The JSON gives bytes (`hyperdrc_peak_rss_bytes`). A dash or JSON null
means the measurement is unavailable. With --max-peak-rss-mb, a missing measurement
or a peak above the limit fails the run.

Creepage: hyperdrc runs with --creepage-kicad (KiCad's model of it; --creepage-kicad-groove, and
KiCad with EnableCreepageSlot, where the project has a minimum groove width), and findings are matched
tie-aware: by rule, net pair and distance (within CREEPAGE_TOL_MM), because for equal paths
KiCad's witness items vary from run to run. Within a rule and pair, distances are paired in
ascending order (as many as can be); the rest are missed or extra.

Assertions: each rule reports an item that fails it, so assertion_failure findings are matched
by rule and item, and a second one of the same rule and item has a number.
track_not_centered_on_via: KiCad reports one via for each track. When a track is off the centre of
more than one via, KiCad takes the one that comes first in memory, which varies from run to run. So
these findings are matched by the track. `other_via` counts the matched findings that name
different vias.

--no-creepage runs both checkers on a temporary copy whose custom rules (.kicad_dru) have their
creepage constraints removed: KiCad's creepage engine can run out of memory on large boards
(it did on the 12-layer MPS Switching Cell board), and the comparison shouldn't wait on a check
KiCad didn't make (tools/creepage_summary.py times creepage on its own, under a timeout). Both
on the same copy, so a rule with creepage and another constraint keeps the other for both. Any
creepage findings in hyperdrc's report are left out of the comparison and counted on their own
(`creepage_unchecked`). Every report is deleted before its checker runs, so a report left by
an earlier run can never stand in for a failed one.
"""
import argparse
from decimal import Decimal
from collections import Counter, deque
import hashlib
import json
import math
import os
from pathlib import Path, PureWindowsPath
import re
import shutil
import subprocess
import sys
import tempfile
import time

if __package__:
    from . import kicad_version
else:
    import kicad_version

# The schematic parity types (KiCad's drc_test_provider_schematic_parity.cpp). KiCad reports them
# in a list of their own.
PARITY_TYPES = ["duplicate_footprints", "missing_footprint", "extra_footprint", "net_conflict",
                "footprint_symbol_mismatch", "footprint_filters_mismatch", "footprint_symbol_field_mismatch"]

# Use KiCad's names. Keep this list equal to the checked types in tools/kicad_types.json.
SILK_TYPES = ["silk_overlap", "silk_over_copper", "silk_edge_clearance"]
UNCOUPLED = "diff_pair_uncoupled_length_too_long"
# KiCad reports physical constraints under the electrical finding types.
PHYSICAL_TYPES = {"physical_clearance": "clearance", "physical_hole_clearance": "hole_clearance"}
VARIABLE_TYPES = ("unresolved_variable", "generic_warning", "generic_error")
TEXT_TYPES = list(VARIABLE_TYPES) + ["text_height", "text_thickness", "nonmirrored_text_on_back_layer", "mirrored_text_on_front_layer"]
TYPES = [*PHYSICAL_TYPES.values(), "shorting_items", "tracks_crossing", "hole_to_hole", "holes_co_located",
         "copper_edge_clearance", "track_width", "via_diameter", "drill_out_of_range", "microvia_drill_out_of_range",
         "annular_width", "items_not_allowed", "creepage", "track_angle", "track_segment_length", "track_dangling",
         "via_dangling", "unconnected_items", "isolated_copper", "starved_thermal", "length_out_of_range",
         "skew_out_of_range", "too_many_vias", "diff_pair_gap_out_of_range", UNCOUPLED,
         "missing_tuning_profile",
         "courtyards_overlap", "pth_inside_courtyard", "npth_inside_courtyard", "malformed_courtyard",
         "missing_courtyard", "track_on_post_machined_layer", "track_not_centered_on_via",
         "assertion_failure", "item_on_disabled_layer", "invalid_outline", "text_on_edge_cuts",
         "padstack", "padstack_invalid", "through_hole_pad_without_hole", "footprint",
         "footprint_type_mismatch", "copper_sliver", "zones_intersect", "connection_width", "solder_mask_bridge"] + PARITY_TYPES + TEXT_TYPES + SILK_TYPES

# The type that hyperdrc checks for every item of a board, text and graphics included: all of
# KiCad's findings of it are compared, whatever item they name (disabled_keys).
DISABLED = "item_on_disabled_layer"

# Findings about the board's outline: KiCad can report the same items more than once, and every
# finding counts (keyed).
EDGE_TYPES = {"invalid_outline", "text_on_edge_cuts"}

# One item can have several faults of the same type. Compare the messages too.
DEFINITION_TYPES = {"padstack", "padstack_invalid", "through_hole_pad_without_hole", "footprint", "footprint_type_mismatch"}
# KiCad's description when the copper drawn in a net-tie footprint joins two pads. (A short
# between two nets gives the nets in brackets after it.)
NET_TIE_SHORT = "Items shorting two nets"

# Creepage findings are matched by rule, net pair and distance, not by item: for equal paths
# KiCad's witness items vary from run to run. Distances within this much (mm) are the same
# (KiCad prints four decimals; HyperDRC chords arcs on the side that shortens a path, by at
# most 0.1 um).
CREEPAGE_TOL_MM = 0.001

# KiCad stops reporting a violation type after this many findings (pcbnew/drc/drc_engine.cpp:
# ERROR_LIMIT 199, EXTENDED_ERROR_LIMIT 499 for clearance and unconnected items).
KICAD_LIMIT = 199
KICAD_LIMITS = {"clearance": 499, "unconnected_items": 499}

DEMOS = ["ecc83/ecc83-pp", "interf_u/interf_u", "pic_programmer/pic_programmer", "stickhub/StickHub",
         "complex_hierarchy/complex_hierarchy", "kit-dev-coldfire-xilinx_5213/kit-dev-coldfire-xilinx_5213",
         "video/video", "cm5_minima/CM5_MINIMA_3", "tiny_tapeout/tinytapeout-demo",
         "royalblue54L_feather/RoyalBlue54L-Feather", "openair-max/One-Air-Max", "vme-wren/vme-wren",
         "jetson-agx-thor-baseboard/jetson-agx-thor-baseboard"]

DEMO_ROOTS = ["/usr/share/kicad/demos", "/usr/local/share/kicad/demos",
              "C:/Program Files/KiCad/10.0/share/kicad/demos", "C:/Program Files/KiCad/9.0/share/kicad/demos",
              "/Applications/KiCad/KiCad.app/Contents/SharedSupport/demos"]


def demo_boards(roots=None):
    for root in roots or DEMO_ROOTS:
        if os.path.isdir(root):
            return [os.path.join(root, d + ".kicad_pcb") for d in DEMOS
                    if os.path.exists(os.path.join(root, d + ".kicad_pcb"))]
    return []


# ---------------------------------------------------------------------------------------------
# Board scan: DSNLEXER decodes escapes as bytes before reading UTF-8.

TOKEN = re.compile(r'\(|\)|"(?:\\.|[^"\\])*"?|[^\s()"]+')
UNESCAPE = re.compile(rb"\\(x[0-9a-fA-F]{0,2}|[0-7]{1,3}|.)", re.S)
_STRING_ESCAPES = {b'"': b'"', b"\\": b"\\", b"a": b"\a", b"b": b"\b", b"f": b"\f",
                   b"n": b"\n", b"r": b"\r", b"t": b"\t", b"v": b"\v", b"x": b"x"}


def _escaped_byte(match):
    code = match[1]
    if code.startswith(b"x") and len(code) > 1:
        return bytes([int(code[1:], 16)])
    if code.isdigit() and code[:1] < b"8":
        return bytes([int(code, 8) & 255])
    return _STRING_ESCAPES.get(code, match[0])


# KiCad 9 wrote these without their '(' in some files: "(curved_edges no)filter_ratio 0.9)".
# KiCad reads them all the same (parseTEARDROP_PARAMETERS), and so does HyperDRC.
TEARDROP_VALUES = {"best_length_ratio", "max_length", "best_width_ratio", "max_width", "curve_points", "filter_ratio"}


def tokens(text):
    """'(' and ')', ("str", value) for quoted strings (KiCad escapes undone), atoms as str."""
    if "#" in text:
        text = re.sub(r"(?m)^[ \t\r]*#.*", "", text)
    last = None
    for m in TOKEN.finditer(text):
        t = m.group()
        if last == ")" and t in TEARDROP_VALUES:
            yield "("
        last = t
        if t[0] == '"':
            value = t[1:-1] if len(t) > 1 and t.endswith('"') else t[1:]
            if "\\" in value:
                value = UNESCAPE.sub(_escaped_byte, value.encode("utf-8")).decode("utf-8")
            yield ("str", value)
        else:
            yield t


def parse_sexpr(text):
    stack, root = [[]], None
    for t in tokens(text):
        if t == "(":
            stack.append([])
        elif t == ")":
            if len(stack) < 2:
                raise ValueError("unbalanced ')'")
            node = stack.pop()
            stack[-1].append(node)
        else:
            stack[-1].append(t[1] if isinstance(t, tuple) else t)
    if len(stack) != 1 or len(stack[0]) != 1:
        raise ValueError("expected one top-level list")
    root = stack[0][0]
    return root


def child(node, key):
    for c in node[1:]:
        if isinstance(c, list) and c and c[0] == key:
            return c
    return None


class Scope(set):
    """The uuids of the items hyperdrc checks. `edge`: those of items on Edge.Cuts that only the
    findings about the outline can name (text, fields and dimensions)."""

    def __init__(self, items=(), edge=()):
        super().__init__(items)
        self.edge = set(edge)

    def covers(self, finding_type, uuids):
        if finding_type in EDGE_TYPES:
            return all((u in self and u not in getattr(self, "text", ())) or u in self.edge for u in uuids)
        return items_in_scope(self, finding_type, uuids)


CHECKED = {"segment", "arc", "via", "gr_line", "gr_arc", "gr_circle", "gr_rect", "gr_poly", "gr_curve", "zone",
           "gr_text", "gr_text_box", "dimension", "table", "barcode"}
FOOTPRINT_CHECKED = {"pad", "zone", "fp_line", "fp_arc", "fp_circle", "fp_rect", "fp_poly", "fp_curve",
                     "fp_text", "fp_text_box", "property", "dimension"}
# Checked only by the outline tests, when on Edge.Cuts.
EDGE_CHECKED = {"gr_text", "gr_text_box", "dimension", "table", "barcode"}
FOOTPRINT_EDGE_CHECKED = {"fp_text", "fp_text_box", "property", "dimension"}


class CheckedUUIDs(Scope):
    """Keep item IDs for connectivity, length/via-count witnesses and differential pair tracks."""
    def __init__(self):
        super().__init__()
        self.disallow = set()
        self.unmapped_fields = set()
        self.text = set()
        self.anonymous_text = set()  # BOARD::FillItemMap omits user fields and table cells
        self.no_creepage = set()
        self.outline_fonts = set()
        self.non_copper_text = set()
        self.no_geometry = set()
        self.edge_knockouts = set()
        self.surface = set()
        self.no_silk = set()
        self.mask_text = set()
        self.mask_graphics = set()
        self.layer_names = {}  # KiCad prints the user name in thermal findings.
        self.copper_layers = {}  # copper layer canonical name -> stackup index
        self.length_items = set()
        self.count_items = set()
        self.tracks = set()
        self.vias = set()
        self.track_geom = {}       # track uuid -> ((ax, ay), (bx, by), layer, net_id) in integer nm
        self.via_geom = {}         # via uuid -> ((x, y), widest_nm_or_None, layers_tuple, net_id)
        self.centered_points = {}  # (layer, (x, y)) -> set of net_ids of tracks ending there


def items_in_scope(scope, kind, uuids):
    if kind in ("length_out_of_range", "skew_out_of_range"):
        return all(u in getattr(scope, "length_items", scope) for u in uuids)
    if kind == "too_many_vias":
        return all(u in getattr(scope, "count_items", scope) for u in uuids)
    if kind == "items_not_allowed":
        return all(u in scope or u in getattr(scope, "disallow", ()) for u in uuids)
    excluded = ()
    if kind in PHYSICAL_TYPES.values():
        # KiCad reports physical gaps on technical layers under the copper finding types.
        return all(u in scope and u not in getattr(scope, "no_geometry", ()) for u in uuids)
    if kind in SILK_TYPES:
        excluded = getattr(scope, "no_silk", ())
    elif kind == "text_thickness":
        excluded = getattr(scope, "outline_fonts", ())
    elif kind == "creepage":
        excluded = getattr(scope, "no_creepage", ())
    elif kind == "copper_edge_clearance" and isinstance(scope, CheckedUUIDs):
        return all(u in scope and (u not in scope.no_geometry or u in scope.edge_knockouts)
                   and u not in scope.surface and u not in scope.mask_graphics for u in uuids)
    elif kind == "solder_mask_bridge" and isinstance(scope, CheckedUUIDs):
        return all(u in scope and (u not in scope.no_geometry or u in scope.mask_text) for u in uuids)
    elif kind not in TEXT_TYPES:
        excluded = getattr(scope, "no_geometry", ())
    mask_only = getattr(scope, "mask_graphics", ())
    return all(u in scope and u not in excluded
               and (kind in SILK_TYPES or (u not in getattr(scope, "surface", ()) and u not in mask_only))
               for u in uuids)


def layer_names(layers):
    names = {}
    for row in layers[1:]:
        if isinstance(row, list) and len(row) >= 3:
            label = row[3] if len(row) > 3 and isinstance(row[3], str) and row[3] else row[1]
            names[row[1]] = label if row[1] not in names else None
    return names


def _scan_checked_items(board_text):
    """Scan board_text once and yield each checked top-level/footprint item node and footprint UUID."""
    footprint_heads = {"footprint", "module"}
    heads = []      # head of each open list (None until read)
    stack = None    # lists being built, inside a wanted item
    want = 0        # depth of the wanted item
    for t in tokens(board_text):
        if t == "(":
            heads.append(None)
            if stack is not None:
                stack.append([])
            continue
        if t == ")":
            if not heads:
                continue
            if stack is not None:
                node = stack.pop()
                if len(heads) == want:
                    yield ("item", node)
                    stack = None
                else:
                    stack[-1].append(node)
            heads.pop()
            continue
        value = t[1] if isinstance(t, tuple) else t
        if (stack is None and len(heads) == 3 and heads[1] in footprint_heads
                and heads[2] in ("uuid", "tstamp")):
            yield ("uuid", item_id((heads[2], value)))  # the footprint's own uuid
            continue
        if heads and heads[-1] is None:
            heads[-1] = value if isinstance(t, str) else ""
            d = len(heads)
            if stack is None and isinstance(t, str) and (
                    (d == 2 and (t in CHECKED or t in EDGE_CHECKED or t == "layers")) or
                    (d == 3 and heads[1] in footprint_heads and (t in FOOTPRINT_CHECKED or t in FOOTPRINT_EDGE_CHECKED))):
                stack = [[t]]
                want = d
                continue
        if stack is not None:
            stack[-1].append(value)


def checked_uuids(board_text):
    """uuids of the items hyperdrc checks: top-level tracks, arcs, vias, zones and graphics on
    copper and technical layers, footprints themselves (keepouts), and the pads, zones and such
    graphics of footprints. Include text on all layers for the text checks."""
    out = CheckedUUIDs()
    for kind, val in _scan_checked_items(board_text):
        if kind == "uuid":
            out.add(val)
        else:
            finish_item(val, out)
    out.update(out.text)
    return out


def _is_npth_slot(pad):
    """True when a pad node is a milled NPTH slot (drill x != drill y), which KiCad puts in
    m_edgesTree as a board outline piece (drc_test_provider_edge_clearance.cpp:391)."""
    if len(pad) < 3 or pad[2] != "np_thru_hole":
        return False
    drill = child(pad, "drill")
    if not drill:
        return False
    nums = []
    for a in drill[1:]:
        if isinstance(a, str) and a != "oval":
            try:
                nums.append(float(a))
            except ValueError:
                pass
    return len(nums) >= 2 and nums[0] != nums[1]


def edge_clearance_roles(board_text):
    """(track_uuids, edge_layer_by_uuid) for matching copper_edge_clearance findings.

    In KiCad 10.0.9 (pcbnew/drc/drc_test_provider_edge_clearance.cpp:226-229, 475-481),
    testAgainstEdge() returns GetReportAllTrackErrors() for tracks and arcs (so every
    violating edge segment is reported under --all-track-errors), but always returns false
    for pads, vias and zones ("don't report violations with multiple edges; one is enough").
    Because m_edgesTree.QueryColliding() traverses KiCad's internal R-tree (drc_rtree.h:318),
    KiCad stops at the first collision in each of two searches, Edge.Cuts and Margin.
    Match non-track findings by copper UUID and search layer. Track and arc findings
    keep exact (edge, track) pair keys."""
    tracks, edges = set(), {}
    for kind, val in _scan_checked_items(board_text):
        if kind != "item":
            continue
        head = val[0]
        u = child(val, "uuid") or child(val, "tstamp")
        if not u or len(u) < 2:
            continue
        uid = item_id(u)
        if head in ("segment", "arc"):
            tracks.add(uid)
        elif head.startswith("gr_") or head.startswith("fp_"):
            layer = child(val, "layer")
            if layer and len(layer) >= 2 and layer[1] in ("Edge.Cuts", "Margin"):
                edges[uid] = layer[1]
        elif head == "pad" and _is_npth_slot(val):
            edges[uid] = "Edge.Cuts"
    return tracks, edges


def _finding_key(v, edge_roles=None, is_kicad=False):
    """Canonical (type, ids) key for a finding. Non-track copper_edge_clearance findings key
    on the copper item UUID and search layer when edge_roles is provided (see edge_clearance_roles)."""
    t = v.get("type")
    items = v.get("items", [])
    raw = [i.get("uuid", "") for i in items]
    if t == "copper_edge_clearance" and edge_roles is not None and len(raw) == 2:
        tracks, edges = edge_roles
        if raw[0] not in tracks and raw[1] not in tracks:
            for i, uid in enumerate(raw):
                if edges.get(uid) == "Margin":
                    return (t, (raw[1 - i], "Margin"))
            non_edges = [u for u in raw if u not in edges]
            if len(non_edges) == 1:
                return (t, (non_edges[0],))
            if is_kicad:
                return (t, (raw[1],))  # drc_test_provider_edge_clearance.cpp:219 SetItems(edge, item)
            non_edge_items = [i.get("uuid", "") for i in items if i.get("kind") != "edge"]
            if len(non_edge_items) == 1:
                return (t, (non_edge_items[0],))
    return (t, finding_uuids(v))


def is_hidden_fp_text(item):
    """True when an fp_text node is hidden directly or inside (effects ...)."""
    hide = False

    def apply(node):
        nonlocal hide
        if node == "hide":
            hide = True
        elif isinstance(node, list) and node and node[0] == "hide":
            hide = len(node) < 2 or node[1] == "yes"

    for c in item[3:]:
        if isinstance(c, list) and c and c[0] == "effects":
            for eff in c[1:]:
                apply(eff)
        else:
            apply(c)
    return hide


def cached_box(item):
    """The literal, unwrapped board text that KiCad checks from the saved glyphs."""
    if item[0] != "gr_text_box" or len(item) < 3 or not isinstance(item[1], str):
        return False
    text = item[1]
    if not text or any(ch in text for ch in " \t\r{}\\") or "<<<ESC_DOLLAR:" in text or "<<<ESC_AT:" in text:
        return False
    cache = child(item, "render_cache")
    if not cache or cache is not item[-1] or len(cache) < 4 or cache[1] != text:
        return False
    angle = child(item, "angle")
    if not isinstance(cache[2], str) or (angle and (len(angle) != 2 or not isinstance(angle[1], str))):
        raise ValueError("invalid text box angle")
    return float(cache[2]) == (float(angle[1]) if angle else 0)


def _nm_point(node):
    if not node or len(node) < 3:
        return None
    try:
        return (round(float(node[1]) * 1e6), round(float(node[2]) * 1e6))
    except (TypeError, ValueError):
        return None


def _item_net(item):
    net = child(item, "net")
    if net and len(net) > 1:
        try:
            return int(net[1])
        except (TypeError, ValueError):
            pass
    return 0


def _via_widest_nm(item):
    widest = None
    def take(size_node):
        nonlocal widest
        if not size_node or len(size_node) < 2:
            return
        for raw in size_node[1:]:
            try:
                val = round(float(raw) * 1e6)
            except (TypeError, ValueError):
                continue
            if widest is None or val > widest:
                widest = val
    take(child(item, "size"))
    ps = child(item, "padstack")
    if ps:
        for entry in ps[1:]:
            if isinstance(entry, list) and entry and entry[0] == "layer":
                take(child(entry, "size"))
    return widest
def finish_item(item, out):
    head = item[0]
    if head == "layers":
        for row in item[1:]:
            if isinstance(row, list) and len(row) >= 2 and isinstance(row[1], str):
                if row[1].endswith(".Cu"):
                    out.copper_layers[row[1]] = len(out.copper_layers)
                if len(row) >= 4 and row[3]:
                    out.layer_names[row[1]] = row[3]
        return
    edge = head in EDGE_CHECKED or head in FOOTPRINT_EDGE_CHECKED
    if head == "dimension":
        # KiCad's dimension is its own text: the layer and uuid read last are the ones it has.
        flat = [c for part in item[1:] if isinstance(part, list)
                for c in (part[1:] if part and part[0] == "gr_text" else [part]) if isinstance(c, list)]
        item = [head] + flat[::-1]
    if edge:
        layer = child(item, "layer")
        u = child(item, "uuid") or child(item, "tstamp")
        if layer and len(layer) > 1 and layer[1] == "Edge.Cuts" and u and len(u) > 1:
            out.edge.add(item_id(u))
    if head in ("table", "barcode") or head.startswith(("gr_", "fp_")):
        u = child(item, "uuid") or child(item, "tstamp")
        if u and len(u) > 1:
            out.disallow.add(item_id(u))
        if head == "barcode":
            return
    if head == "table":
        for cell in (child(item, "cells") or [])[1:]:
            if isinstance(cell, list) and cell and cell[0] == "table_cell":
                finish_item(cell, out)
        return
    if head in ("gr_text", "gr_text_box", "fp_text", "fp_text_box", "property", "dimension", "table_cell"):
        text = child(item, "gr_text") or item
        u = child(text, "uuid") or child(text, "tstamp") or child(item, "uuid") or child(item, "tstamp")
        if u and len(u) > 1:
            uid = item_id(u)
            out.text.add(uid)
            if head == "table_cell" or (head == "property" and item[1] not in ("Reference", "Value")):
                out.anonymous_text.add(uid)
            if head == "property" and item[1] not in ("Reference", "Value"):
                out.unmapped_fields.add(uid)
            elif head == "fp_text" and len(item) > 1 and item[1] == "user" and is_hidden_fp_text(item):
                out.unmapped_fields.add(uid)
            font = child(child(text, "effects") or [], "font")
            face = child(font or [], "face")
            outline = face and len(face) > 1 and face[1] and not face[1].startswith("KiCad Font")
            if outline and not cached_box(text):
                out.outline_fonts.add(uid)
            # Rectangular board boxes can supply a border or saved glyphs.
            if (head != "gr_text_box" or not child(item, "start") or not child(item, "end")
                    or child(item, "pts") or (not child(item, "stroke") and not cached_box(item))):
                out.no_creepage.add(uid)
            layer = child(text, "layer") or ["layer", "" if head in ("fp_text", "property") else "F.Cu"]
            knockout = child(text, "knockout")
            if (head not in ("dimension", "table_cell") and len(layer) > 1 and layer[1] in ("F.Mask", "B.Mask")
                    and not outline and "knockout" not in layer
                    and (not knockout or knockout[1:] == ["no"])):
                out.mask_text.add(uid)
            if head in ("dimension", "table_cell") or len(layer) < 2 or not str(layer[1]).endswith(".Cu"):
                out.non_copper_text.add(uid)
            # Include stroke-font knockout frames in the silk comparison.
            if head in ("dimension", "table_cell") or outline:
                out.no_silk.add(uid)
            if (uid in out.non_copper_text or uid in out.no_silk or "knockout" in layer
                    or (knockout and knockout[1:] != ["no"])):
                out.no_geometry.add(uid)
                # Only edge clearance uses the stroke knockout on a disabled copper layer.
                if (head in ("gr_text", "fp_text", "property") and not outline and len(layer) > 1
                        and re.fullmatch(r"In[0-9]+[.]Cu", str(layer[1])) and layer[1] not in out.copper_layers):
                    at = child(text, "at") or []
                    angle = next((a for a in reversed(at[3:]) if a != "unlocked"), "0")
                    if float(angle) % 90 == 0:
                        out.edge_knockouts.add(uid)
        return
    mask_only = False
    surface = False
    if head.startswith("gr_") or head.startswith("fp_"):
        # parsePCB_SHAPE starts on F.Cu. A list without copper keeps the current layer.
        for field in item[1:]:
            if not isinstance(field, list) or not field:
                continue
            if field[0] == "layer":
                layer = field[1] if len(field) > 1 and isinstance(field[1], str) else ""
                mask_only = layer in ("F.Mask", "B.Mask")
                surface = layer in ("F.SilkS", "B.SilkS", "F.Adhes", "B.Adhes",
                                    "F.Paste", "B.Paste", "F.CrtYd", "B.CrtYd", "F.Fab", "B.Fab")
            elif field[0] == "layers" and any(isinstance(n, str) and n.endswith(".Cu") for n in field[1:]):
                mask_only = False
                surface = False
    u = child(item, "uuid") or child(item, "tstamp")
    if u and len(u) > 1:
        uid = item_id(u)
        out.add(uid)
        if head in ("segment", "arc", "via", "pad"):
            out.length_items.add(uid)
            out.count_items.add(uid)
        if head in ("segment", "arc"):
            out.tracks.add(uid)
            a, b = _nm_point(child(item, "start")), _nm_point(child(item, "end"))
            layer = child(item, "layer")
            layer_name = layer[1] if layer and len(layer) > 1 and isinstance(layer[1], str) else ""
            net_id = _item_net(item)
            if a is not None and b is not None:
                out.track_geom[uid] = (a, b, layer_name, net_id)
                if layer_name:
                    out.centered_points.setdefault((layer_name, a), set()).add(net_id)
                    out.centered_points.setdefault((layer_name, b), set()).add(net_id)
        elif head == "via":
            out.vias.add(uid)
            at = _nm_point(child(item, "at"))
            layers = child(item, "layers")
            via_layers = tuple(x for x in (layers[1:] if layers else ()) if isinstance(x, str))
            if at is not None:
                out.via_geom[uid] = (at, _via_widest_nm(item), via_layers, _item_net(item))
        if mask_only:
            out.mask_graphics.add(uid)
        if surface:
            out.surface.add(uid)


# ---------------------------------------------------------------------------------------------
# Reports

# A missing item can put a finding outside checked_uuids and hide a miss.
KICAD_UUID = re.compile(r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}", re.IGNORECASE)
KICAD_5_TIME = re.compile(r"[0-9a-f]{1,8}", re.IGNORECASE)
PAIR_TYPES = {"silk_overlap", "silk_edge_clearance", "silk_over_copper", "solder_mask_bridge", "clearance", "shorting_items", "tracks_crossing", "hole_clearance",
              "hole_to_hole", "holes_co_located", "copper_edge_clearance", "creepage", "track_angle", "unconnected_items",
              "starved_thermal", "diff_pair_gap_out_of_range", "zones_intersect",
              "courtyards_overlap", "pth_inside_courtyard", "npth_inside_courtyard",
              "track_on_post_machined_layer", "track_not_centered_on_via"}
# Types whose repeated findings are each compared: a courtyard can be malformed in many places,
# and two courtyards can overlap on both sides of the board. In the other types KiCad repeats a
# finding for each layer or hole of the same two items. HyperDRC gives one finding for the items.
REPEATED_TYPES = {"courtyards_overlap", "pth_inside_courtyard", "npth_inside_courtyard", "malformed_courtyard",
                  "missing_courtyard"}


def canonical_uuid(value):
    """KiCad writes UUIDs in lower case. Preserve other identifiers."""
    return value.lower() if KICAD_UUID.fullmatch(value) else value


def item_id(field):
    """The id KiCad gives an item, from its (uuid x) or (tstamp x). KiCad 5 wrote a time, which
    KiCad puts in the last 8 digits (KIID::KIID)."""
    if field[0] == "tstamp" and KICAD_5_TIME.fullmatch(field[1]):
        return "00000000-0000-0000-0000-" + field[1].lower().zfill(12)
    return canonical_uuid(field[1])


DISALLOW_RULE = re.compile(r"Items not allowed \(rule '(.*)'\)")


def read_report(path, *, kicad_board=None):
    """Check the report before using it. A partial report can hide a missed finding."""
    with open(path, encoding="utf-8") as f:
        report = json.load(f)
    if not isinstance(report, dict):
        raise ValueError("%s is not a report object" % path)
    if kicad_board is not None:
        # DRC_REPORT::WriteJsonReport and RC_JSON::DRC_REPORT in KiCad 10.0.9.
        # Even a board without findings has all three arrays and the report header.
        expected = kicad_version.recorded()
        if report.get("kicad_version") != expected:
            raise ValueError("%s requires a KiCad %s report, got %r" % (path, expected, report.get("kicad_version")))
        severities = report.get("included_severities")
        if (report.get("$schema") != "https://schemas.kicad.org/drc.v1.json"
                or report.get("source") != os.path.basename(kicad_board)
                or report.get("coordinate_units") != "mm"
                or not isinstance(report.get("date"), str) or not report["date"]
                or not isinstance(report.get("ignored_checks"), list)
                or not isinstance(severities, list) or len(severities) != 3
                or not all(s in severities for s in ("error", "warning", "exclusion"))):
            raise ValueError("%s lacks a complete KiCad DRC header for %s in mm with all severities"
                             % (path, kicad_board))
    for key in KICAD_LISTS if kicad_board is not None else ("violations",):
        if not isinstance(report.get(key), list):
            raise ValueError("%s lacks a valid %s list" % (path, key))
        for i, finding in enumerate(report[key]):
            if (not isinstance(finding, dict) or not isinstance(finding.get("type"), str)
                    or not finding["type"] or not isinstance(finding.get("items"), list)
                    or not isinstance(finding.get("severity"), str) or not finding["severity"]
                    or any(not isinstance(item, dict) or not isinstance(item.get("uuid"), str)
                           or (not item["uuid"] and not (kicad_board is None and item.get("kind") == "board"))
                           for item in finding["items"])):
                raise ValueError("%s has an invalid finding at %s[%d]" % (path, key, i))
            if kicad_board is not None:
                items = finding["items"]
                kind = finding["type"]
                if kind in VARIABLE_TYPES and not items:
                    continue  # A drawing sheet, a table cell or a field absent from BOARD::FillItemMap.
                # BOARD::FillItemMap omits all fields except Reference and Value.
                # Count these findings by rule below. Do not discard them.
                if (key == "violations" and kind == "items_not_allowed" and not items
                        and DISALLOW_RULE.fullmatch(finding.get("description", ""))):
                    continue
                # KiCad gives a single item for an internal gap. Between two
                # islands of one zone it uses the ordinary clearance message.
                message = str(finding.get("description", ""))
                internal = kind == "clearance" and len(items) == 1 and (
                    message.startswith("Internal clearance violation (") or
                    (message.startswith("Clearance violation (rule '") and
                     str(items[0].get("description", "")).startswith("Zone ")))
                counts = ((0,) if kind in ("missing_tuning_profile", "missing_footprint", "copper_sliver")
                          else (1, 2) if kind in ("length_out_of_range", UNCOUPLED, "silk_over_copper")
                          else (0, 1, 2) if kind in ("zones_intersect", "connection_width")
                          else (2,) if (kind in PAIR_TYPES and not internal) or kind == "duplicate_footprints" else (1,))
                ok_edge = (kind == "invalid_outline" and len(items) <= 2) or (kind == "text_on_edge_cuts" and len(items) <= 1)
                if (kind in TYPES and len(items) not in counts and not ok_edge
                        and not (kind in ("assertion_failure", DISABLED) and not items)):
                    raise ValueError("%s has the wrong item count at %s[%d]" % (path, key, i))
                if any(not KICAD_UUID.fullmatch(item["uuid"]) for item in items):
                    raise ValueError("%s has an invalid UUID at %s[%d]" % (path, key, i))
            for item in finding["items"]:
                item["uuid"] = canonical_uuid(item["uuid"])
    return report


SPECIAL_KEYS = {"assertion_failure", DISABLED, "creepage", "track_angle", "isolated_copper", "starved_thermal", "length_out_of_range",
                 "skew_out_of_range", "too_many_vias", "diff_pair_gap_out_of_range", UNCOUPLED,
                 "missing_tuning_profile", "unconnected_items", "copper_sliver", "zones_intersect", "connection_width", *VARIABLE_TYPES}


def finding_uuids(v):
    """The sorted uuids of a finding's items, in either report. A finding that there is no outline
    is about the board, which has a new uuid in each KiCad run and none in ours: BOARD_ITEM."""
    items = v.get("items", [])
    if v.get("type") == "invalid_outline" and NO_OUTLINE in v.get("description", ""):
        return (BOARD_ITEM,)
    return tuple(sorted(i.get("uuid", "") for i in items))


BOARD_ITEM = "<board>"
NO_OUTLINE = "no edges found on Edge.Cuts"


def net_tie_short(v):
    """Whether a violation (KiCad's or hyperdrc's) is about a net tie's drawn copper."""
    if v.get("type") != "shorting_items":
        return False
    return bool(v.get("message")) or v.get("description") == NET_TIE_SHORT


def definition_message(v):
    """What a DEFINITION_TYPES violation says is wrong, in brackets: hyperdrc's "message", or the end of
    KiCad's description. (A pad without a hole has no more to say.)"""
    if v["type"] == "through_hole_pad_without_hole":
        return ""
    text = v.get("message") or v.get("description", "")
    return text[text.index("("):] if "(" in text else ""


def keyed(report, edge_roles=None, is_kicad=False):
    """[(key, violation)] for every violation in a report (KiCad's or hyperdrc's). The key is
    (type, uuids), with three exceptions. A pad or footprint definition uses the item and the
    message. A net-tie short has its first two items (KiCad's JSON gives no more) after the
    words "net tie". Equal keys of DEFINITION_TYPES, net-tie shorts, EDGE_TYPES and REPEATED_TYPES
    are numbered: "#2" and so on."""
    out, seen = [], {}
    # Number repeated markers by severity and exclusion status, independently of report order.
    def order(v):
        t = v.get("type") or ""
        if t in REPEATED_TYPES or t in EDGE_TYPES or t in DEFINITION_TYPES or net_tie_short(v):
            return (t, severity_label(v) or "", bool(v.get("excluded")), v.get("severity") or "")
        return ("", "", False, "")
    for v in sorted(report.get("violations", []), key=order):
        t, uu = v.get("type"), [i.get("uuid", "") for i in v.get("items", [])]
        if t in DEFINITION_TYPES:
            key = tuple(uu) + (definition_message(v),)
        elif net_tie_short(v):
            key = ("net tie",) + tuple(sorted(uu[:2]))
        elif t in EDGE_TYPES or t in REPEATED_TYPES:
            key = finding_uuids(v)
        else:
            out.append((_finding_key(v, edge_roles=edge_roles, is_kicad=is_kicad), v))
            continue
        n = seen[(t, key)] = seen.get((t, key), 0) + 1
        out.append(((t, key if n == 1 else key + ("#%d" % n,)), v))
    return out


def finding_keys(report, edge_roles=None, is_kicad=False):
    """[((type, uuids), severity_label, excluded, raw_severity)] for every violation of a report."""
    return [(key, severity_label(v), bool(v.get("excluded")), v.get("severity"))
            for key, v in keyed(report, edge_roles=edge_roles, is_kicad=is_kicad)]


def count_keys(violations):
    return keyed({"violations": violations})


def in_scope(v, scope):
    """Whether hyperdrc checks what this KiCad finding is about. KiCad names no item for a text on
    Edge.Cuts that is a footprint's own field (BOARD::FillItemMap has only the reference and the
    value): those are matched by number (fieldless_texts). An invalid outline with no item
    is still checked by position. For a net tie the pads must be in
    `scope`, and the graphic can be anything that is not text."""
    t, uu = v.get("type"), finding_uuids(v)
    if t == DISABLED:
        return True
    if t not in TYPES:
        return False
    if uu == (BOARD_ITEM,) or (t in EDGE_TYPES and not uu):
        return True
    if t == "copper_sliver":
        return not uu
    if t in ("zones_intersect", "connection_width"):
        return all(scope.covers(t, (u,)) if isinstance(scope, Scope) else items_in_scope(scope, t, (u,)) for u in uu)
    if net_tie_short(v):
        items = v.get("items", [])
        return (bool(items) and items[-1].get("uuid", "") in scope
                and not re.match(r"(Footprint )?[Tt]ext|PCB [Tt]ext", items[0].get("description", "")))
    return bool(uu) and (scope.covers(t, uu) if isinstance(scope, Scope) else items_in_scope(scope, t, uu))


def kicad_findings(report, scope, edge_roles=None):
    """Set of finding keys (keyed) from a kicad-cli JSON report, limited to hyperdrc's types
    and to violations whose items are all in `scope`. Creepage, track angles, assertions and items
    on disabled layers are matched apart."""
    return {k for k, v in keyed(report, edge_roles=edge_roles, is_kicad=True)
            if k[0] not in SPECIAL_KEYS and in_scope(v, scope)}


FIELD_TEXT = re.compile(r": (?:property|fp_text) \(line \d+\)$")
LEGACY_TEXT = re.compile(r": fp_text \(line \d+\)$")


def fieldless_texts(kicad, report, given=None, synthetic_exclusions=None):
    """KiCad's text_on_edge_cuts findings that name no item, given the keys of our findings about
    footprint texts that it doesn't name, as many as there are: {key: new key}. The findings KiCad
    could exclude (placed(given)) take the ones it did."""
    known = placed(given, synthetic_exclusions)
    k = kicad_findings(kicad, Scope())
    nameless = sorted((not v.get("excluded"), key) for key, v in count_keys(kicad.get("violations", []))
                      if key in k and key[0] == "text_on_edge_cuts" and (not key[1] or key[1][0].startswith("#")))
    named = {key for key, _ in count_keys(kicad.get("violations", []))}
    free = sorted((key not in known, key) for key, v in count_keys(report.get("violations", []))
                  if key[0] == "text_on_edge_cuts" and key not in named and FIELD_TEXT.search(v.get("description", "")))
    return {old: new for (_, old), (_, new) in zip(nameless, free)}


def _is_synthetic_edge(v, synthetic_exclusions=None):
    """True when `v` is an EDGE_TYPES finding for which exclude() added a synthetic exclusion."""
    if v.get("type") not in EDGE_TYPES or v.get("excluded") or v.get("exclusion_unconfirmed"):
        return False
    if synthetic_exclusions is None:
        return True
    uu = [i.get("uuid", "") for i in v.get("items", [])]
    return (v["type"], frozenset((uu[0] if uu else NO_UUID, uu[1] if len(uu) > 1 else NO_UUID))) in synthetic_exclusions


def placed(given, synthetic_exclusions=None):
    """The keys of the findings of `given` (a hyperdrc report made into exclusions, or None) that
    KiCad can exclude. Not those of a hidden fp_text: KiCad makes it a field with a new uuid in
    each run (and saves that one), so its position can't be compared."""
    return {key for key, v in count_keys((given or {}).get("violations", []))
            if _is_synthetic_edge(v, synthetic_exclusions) and key[1] != (BOARD_ITEM,) and not LEGACY_TEXT.search(v.get("description", ""))}


# Families of KiCad violation types, for the ledger table (docs/PLAN.md, section 1.1). A type not
# listed here is shown under "Other".
FAMILIES = {
    "Library parity": ["lib_footprint_issues", "lib_footprint_mismatch"],
}
FAMILY_OF = {t: f for f, ts in FAMILIES.items() for t in ts}

# The lists of findings in a kicad-cli JSON report. Unconnected items and schematic parity (only
# with --schematic-parity) are reported apart from the violations.
KICAD_LISTS = ["violations", "unconnected_items", "schematic_parity"]


def kicad_field(v, scope):
    """A disallow field witness with no stable UUID in the KiCad report."""
    if v.get("type") != "items_not_allowed":
        return None
    match = DISALLOW_RULE.fullmatch(v.get("description", ""))
    if not match:
        return None
    items = v.get("items", [])
    if not items:
        return match[1], ""
    if in_scope(v, scope):
        return None
    field = re.match(r"(Reference|Value) field of ", items[0].get("description", ""))
    return (match[1], field[1]) if field else None


def ledger(report, scope):
    """KiCad findings outside hyperdrc's scope: those of a type it doesn't check, with no items
    (except slivers, zone intersections and connection widths),
    or naming an item it doesn't read (the complement of kicad_findings),
    and a schematic parity finding of a type it doesn't check. {"total": n, "by_type": {type: {severity: n}},
    "floor_types": [types whose count reached KiCad's limit: a floor]}."""
    by_type, counts = {}, {}
    for key in KICAD_LISTS:
        for v in report.get(key, []) or []:
            t = v.get("type") or ("unconnected_items" if key == "unconnected_items" else "unknown")
            counts[t] = counts.get(t, 0) + 1
            if key == "violations" and ((t in VARIABLE_TYPES and not v.get("items")) or t == "missing_tuning_profile" or in_scope(v, scope) or kicad_field(v, scope)):
                continue
            uu = [i.get("uuid", "") for i in v.get("items", [])]
            if key == "unconnected_items" and uu and items_in_scope(scope, t, uu):
                continue  # in scope: compared, not in the ledger
            if key == "schematic_parity" and t in PARITY_TYPES:
                continue  # compared (kicad_parity), whatever its items
            sev = v.get("severity") or "unknown"
            by_type.setdefault(t, {})
            by_type[t][sev] = by_type[t].get(sev, 0) + 1
    total = sum(n for sevs in by_type.values() for n in sevs.values())
    floors = sorted(t for t in by_type if counts[t] >= KICAD_LIMITS.get(t, KICAD_LIMIT))
    return {"total": total, "by_type": {t: by_type[t] for t in sorted(by_type)}, "floor_types": floors}


def ledger_table(rows):
    """The ledger of every board, summed by family: the types with their counts, the total and
    how many boards have any. A count that includes a board at KiCad's limit is a floor (≥)."""
    fam = {}
    for r in rows:
        led = r.get("ledger")
        if not led:
            continue
        for t, sevs in led["by_type"].items():
            f = fam.setdefault(FAMILY_OF.get(t, "Other"), {"types": {}, "floor": set(), "boards": set()})
            f["types"][t] = f["types"].get(t, 0) + sum(sevs.values())
            f["boards"].add(r["board"])
            if t in led["floor_types"]:
                f["floor"].add(t)
    lines = ["| Family | KiCad types (count) | Total | Boards |", "|---|---|---:|---:|"]
    if not fam:
        return "\n".join(lines + ["| (none) | | 0 | 0 |"])
    order = sorted(fam.items(), key=lambda kv: (-sum(kv[1]["types"].values()), kv[0]))
    for name, f in order:
        types = sorted(f["types"].items(), key=lambda kv: (-kv[1], kv[0]))
        cells = ", ".join("`%s` %s%s" % (t, "≥" if t in f["floor"] else "", "{:,}".format(n)) for t, n in types)
        total = sum(f["types"].values())
        lines.append("| %s | %s | %s%s | %d |" % (name, cells, "≥" if f["floor"] else "", "{:,}".format(total),
                                                   len(f["boards"])))
    return "\n".join(lines)


def name_kicads_end(kicad, ours):
    """hyperdrc's report with the item KiCad names in each track_on_post_machined_layer finding.
    A track that connects to several bored vias and pads is one finding in both. hyperdrc names
    them all; KiCad names the one it comes to first, which varies from run to run. Such a finding
    is reduced to KiCad's two items if hyperdrc names both; if not it stays as it is, and the two
    count as one missed and one extra."""
    named = {}
    for v in kicad.get("violations", []):
        if v.get("type") == "track_on_post_machined_layer":
            for i in v.get("items", []):
                named.setdefault(i.get("uuid", ""), []).append({j.get("uuid", "") for j in v["items"]})
    out = []
    for v in ours.get("violations", []):
        if v["type"] == "track_on_post_machined_layer" and len(v["items"]) > 2:
            # The track is hyperdrc's first item.
            all_of = {i.get("uuid", "") for i in v["items"]}
            theirs = [t for t in named.get(v["items"][0].get("uuid", ""), []) if t <= all_of]
            if len(theirs) == 1:
                v = dict(v, items=[i for i in v["items"] if i.get("uuid", "") in theirs[0]])
        out.append(v)
    return dict(ours, violations=out)


def hyperdrc_findings(report, edge_roles=None):
    return {k for k, _ in keyed(report, edge_roles=edge_roles, is_kicad=False)
            if k[0] not in SPECIAL_KEYS and k[0] not in PARITY_TYPES}


def kicad_parity(report):
    """[(type, uuids, message, severity)] for KiCad's schematic parity findings."""
    return [(v.get("type"), tuple(sorted(i.get("uuid", "") for i in v.get("items", []))), v.get("description", ""),
             severity_label(v)) for v in report.get("schematic_parity") or [] if v.get("type") in PARITY_TYPES]


def hyperdrc_parity(report):
    """The same for a hyperdrc report, which has them among the violations."""
    return [(v["type"], tuple(sorted(i.get("uuid", "") for i in v["items"])), v.get("message", ""), severity_label(v))
            for v in report.get("violations", []) if v["type"] in PARITY_TYPES]


def parity_keys(records):
    """{finding key: severity} for a list of parity records. The message is in the key: a missing
    footprint has no items, and one footprint can have many findings of a type (a field each).
    Equal records are numbered, so a finding made twice must be found twice."""
    out, seen = {}, {}
    for t, uuids, message, sev in sorted(records, key=lambda rec: (rec[:3], rec[3] or "")):
        n = seen[(t, uuids, message)] = seen.get((t, uuids, message), 0) + 1
        out[(t, uuids + (message if n == 1 else "%s #%d" % (message, n),))] = sev
    return out


KICAD_ASSERTION = re.compile(r"\(rule '(.*)'\)", re.S)


def assertion_keys(report, scope=None):
    """{key: severity} for the assertion findings of a report: KiCad's when `scope` is given
    (those whose items are all in it), else hyperdrc's. The rule is part of the key, because two
    rules can fail for one item. A repeated key (two rules of one name) is numbered. Raises
    RuntimeError for a KiCad finding whose description doesn't give its rule."""
    return {key: severity_label(v) for key, v in keyed_assertions(report, scope)}


def keyed_assertions(report, scope=None):
    """Keep the original finding alongside its numbered rule key for exclusion matching."""
    seen = {}
    for v in report.get("violations", []):
        if v.get("type") != "assertion_failure":
            continue
        uu = tuple(sorted(i.get("uuid", "") for i in v.get("items", [])))
        if scope is None:
            rule = v.get("rule", "")
        else:
            if not uu or not all(u in scope for u in uu):
                continue
            m = KICAD_ASSERTION.search(v.get("description", ""))
            if not m:
                raise RuntimeError("KiCad assertion finding not understood: %r" % v.get("description", ""))
            rule = m.group(1)
        n = seen[uu, rule] = seen.get((uu, rule), 0) + 1
        label = "rule " + rule if n == 1 else "rule %s #%d" % (rule, n)
        yield ("assertion_failure", uu + (label,)), v


KICAD_LAYER = re.compile(r"\(layer (.+)\)$")
# The kinds of item that KiCad's report can leave out of a finding (see disabled_keys).
NAMELESS_KINDS = {"property", "fp_text", "table_cell"}


def disabled_keys(kicad, ours):
    """Finding keys for the items on disabled copper layers in the two reports, equal where they
    match. Returns (kicad keys, our keys, {key: kicad severity}, {key: our severity}).

    KiCad 10.0.9 finds a table's cells, a footprint's fields other than Reference and Value, and
    its hidden texts, but its report has no items for them (BOARD::FillItemMap does not know
    them), only the layer in the description. Such findings are matched by layer and number: one
    of our findings for an item that the reader marked kicad_unnamed, which no KiCad finding
    names, pairs with a KiCad finding with no items for the same layer. Raises RuntimeError for
    one that gives no layer."""
    ks, os_, nameless = {}, {}, {}
    for v in kicad.get("violations", []):
        if v.get("type") != DISABLED:
            continue
        uu = tuple(sorted(i.get("uuid", "") for i in v.get("items", [])))
        if not uu:
            m = KICAD_LAYER.search(v.get("description", ""))
            if not m:
                raise RuntimeError("KiCad finding not understood: %r" % v.get("description", ""))
            slots = nameless.setdefault(m.group(1), [])
            uu = ("not named by KiCad, on %s #%d" % (m.group(1), len(slots) + 1),)
            slots.append((DISABLED, uu))
        ks[(DISABLED, uu)] = severity_label(v)
    for v in ours.get("violations", []):
        if v["type"] != DISABLED:
            continue
        key = (DISABLED, tuple(sorted(i.get("uuid", "") for i in v["items"])))
        slots = nameless.get(v.get("layer"))
        if (key not in ks and slots and len(v["items"]) == 1
                and v["items"][0].get("kind") in NAMELESS_KINDS
                and v["items"][0].get("kicad_unnamed") is True):
            key = slots.pop(0)
        os_[key] = severity_label(v)
    return set(ks), set(os_), ks, os_


# KiCad writes very small distances in exponent form ("actual 1.000e-06 mm").
KICAD_CREEPAGE = re.compile(r"\(rule '(.*)' creepage ([-+\d.eE]+) mm; actual ([-+\d.eE]+) mm\)")
NO_NET = "<no net>"


def creepage_net(description):
    """Read KiCad's displayed net, including brackets inside names such as DATA[0]/EN."""
    if description.startswith(("PCB text box ", "NPTH pad")):
        return NO_NET
    # A zone name or pad number can contain brackets too. The net precedes
    # the layer or footprint, which can itself have a bracketed name.
    text = re.sub(r"^(?:Zone '.*'|(?:PTH p|P)ad \S+) (?=\[)", "", description, flags=re.DOTALL)
    suffix = " of " if description.startswith(("Pad ", "PTH pad ")) else " on "
    name = re.search(r"\[(.*)\]" + suffix, text, re.DOTALL) or re.search(r"\[(.*)\]\Z", text, re.DOTALL)
    if not name:
        raise RuntimeError("KiCad creepage net not understood: %r" % description)
    return name[1]


def kicad_creepage(report, scope):
    """[(nets, rule, distance mm, severity)] for KiCad's creepage findings whose items are in
    `scope`. Nets from the items' descriptions ("Track [HV] on F.Cu"; "<no net>", which is also an
    unplated pad's, described with no net). Raises
    RuntimeError if the rule, distance or either net cannot be read."""
    out = []
    for v in report.get("violations", []):
        if v.get("type") != "creepage":
            continue
        items = v.get("items", [])
        if len(items) != 2 or any(not item.get("uuid") for item in items):
            raise RuntimeError("KiCad creepage witnesses not understood")
        if not items_in_scope(scope, "creepage", (i["uuid"] for i in items)):
            continue
        m = KICAD_CREEPAGE.search(v.get("description", ""))
        if not m:
            # A finding that can't be read must not drop out of the comparison unnoticed.
            raise RuntimeError("KiCad creepage finding not understood: %r" % v.get("description", ""))
        nets = [creepage_net(i.get("description", "")) for i in items]
        out.append((tuple(sorted(nets)), m.group(1), float(m.group(3)), severity_label(v)))
    return out


def hyperdrc_creepage(report, *, with_status=False):
    """Keep the confirmation status with its severity when matching paths by distance."""
    out = []
    for v in report.get("violations", []):
        if v["type"] != "creepage":
            continue
        items = v["items"]
        if len(items) != 2 or any(not isinstance(i.get("net"), str) for i in items):
            raise ValueError("cannot read HyperDRC creepage nets")
        nets = tuple(sorted(display_net(i["net"]) or NO_NET for i in items))
        severity = severity_label(v)
        label = (severity, bool(v.get("exclusion_unconfirmed"))) if with_status else severity
        out.append((nets, v.get("rule", ""), float(v["actual"]), label))
    return out


def creepage_keys(kicad, ours, tol=CREEPAGE_TOL_MM):
    """Finding keys for the two lists of creepage records, equal where they match: same rule and
    net pair, distances within `tol`. Returns (kicad keys, our keys, {key: kicad severity},
    {key: our severity}).

    Within a rule and net pair both lists are taken in ascending order of distance and paired
    as they come, which pairs as many as can be paired (taking the nearest first can leave two
    unpaired that an ordered pairing matches). Every finding has a key of its own: equal
    distances between the same nets under the same rule (two item pairs equally far apart) are
    numbered, and a pair shares its number. The same tolerance applies at zero."""
    # Compare the printed decimal distances. Binary subtraction can put a
    # difference of exactly 1 um just outside the tolerance (4.801 - 4.8).
    tol = Decimal(str(tol))
    groups = {}
    for side, recs in ((0, kicad), (1, ours)):
        for nets, rule, dist, sev in recs:
            if not 0 <= dist < float("inf"):
                raise ValueError("invalid creepage distance")
            groups.setdefault((nets, rule), ([], []))[side].append((Decimal(str(dist)), sev))
    kk, ok, ks, os_ = set(), set(), {}, {}
    for (nets, rule), (ka, oa) in sorted(groups.items()):
        ka, oa = sorted(ka), sorted(oa)
        match = [None] * len(ka)         # KiCad's i with ours match[i]
        used = [False] * len(oa)
        i = j = 0
        while i < len(ka) and j < len(oa):
            if abs(oa[j][0] - ka[i][0]) <= tol:
                match[i], used[j] = j, True
                i, j = i + 1, j + 1
            elif oa[j][0] < ka[i][0]:
                j += 1
            else:
                i += 1
        seen = {}

        def key_of(label):
            seen[label] = seen.get(label, 0) + 1
            return ("creepage", nets + (rule, label if seen[label] == 1 else "%s #%d" % (label, seen[label])))
        for i, (dist, sev) in enumerate(ka):
            if match[i] is None:
                key = key_of("kicad %.4f" % dist)
            else:
                key = key_of("%.4f" % dist)
                ok.add(key)
                os_[key] = oa[match[i]][1]
            kk.add(key)
            ks[key] = sev
        for j, (dist, sev) in enumerate(oa):
            if not used[j]:
                key = key_of("hyperdrc %.4f" % dist)
                ok.add(key)
                os_[key] = sev
    return kk, ok, ks, os_


def unconnected_keys(kicad, ours, scope):
    """Check both ratsnests against the copper clusters of each split net.

    KiCad sorts edges by weight only. When edges tie, different trees are valid.
    Each pair must join two disjoint components of one net. With N-1 edges this
    checks that the tree reaches all N clusters. At 499 KiCad can leave a forest.
    """
    kind = "unconnected_items"
    clusters = ours.get("split_clusters", [])
    members, zone_links = {}, {}
    for index, cluster in enumerate(clusters):
        for uid in cluster["items"]:
            members.setdefault(canonical_uuid(uid), set()).add(index)
        for uid in cluster.get("zone_links", []):
            zone_links.setdefault(canonical_uuid(uid), set()).add(index)

    def keys(findings, reference):
        edges = []
        choices = {}
        uses = Counter()
        for finding in findings:
            if finding.get("type") != kind:
                continue
            a, b = (canonical_uuid(item["uuid"]) for item in finding["items"])
            if reference and not items_in_scope(scope, kind, (a, b)):
                continue
            # OptimizeRNEdges can replace both endpoints by zones that touch
            # them, even a zone of another net (the dangling fixture).
            lookup = zone_links if reference and a in zone_links and b in zone_links else members
            key = min(a, b), max(a, b)
            if key not in choices:
                # All pairs between the two sets on one net form a connected graph.
                # A spanning tree of these choices crosses every cut they can cross.
                # This keeps a large zone with N islands at O(N) pairs, even when
                # both endpoints have the same UUID on all N-1 edges.
                left, right = lookup.get(a, ()), lookup.get(b, ())
                pairs = set()
                for first, second in ((left, right), (right, left)):
                    by_net = {clusters[x]["net"]: x for x in sorted(first)}
                    for y in second:
                        x = by_net.get(clusters[y]["net"])
                        if x is not None and x != y:
                            pairs.add((min(x, y), max(x, y)))
                choices[key] = sorted(pairs)
            # Repeating a witness more often than the number of available
            # links forces a cycle. Reject it before trying permutations.
            uses[key] += 1
            edges.append((choices[key] if uses[key] <= len(choices[key]) else [], a, b, finding["severity"]))
        edges.sort(key=lambda e: len(e[0]))
        parent = list(range(len(clusters)))

        def root(i):
            while parent[i] != i:
                i = parent[i]
            return i

        # One UUID can name several islands. Try unambiguous pairs first.
        # Backtrack only at a choice. A stack also works for large unrouted boards.
        chosen = []
        retry = 0
        while len(chosen) < len(edges):
            pairs, a, b, severity = edges[len(chosen)]
            for j in range(retry, len(pairs)):
                x, y = pairs[j]
                u, v = root(x), root(y)
                if u != v:
                    # Keep the first cluster as the root for a star of islands.
                    if u < v:
                        u, v = v, u
                    parent[u] = v
                    chosen.append((u, j))
                    retry = 0
                    break
            else:
                while chosen:
                    u, j = chosen.pop()
                    parent[u] = u
                    if j + 1 < len(edges[len(chosen)][0]):
                        retry = j + 1
                        break
                else:
                    if reference:
                        # Preserve a mismatch for the fuzzer and its KiCad reruns.
                        return {(kind, ("invalid pair", a, b)): severity}
                    raise ValueError("invalid HyperDRC ratsnest at %s, %s" % (a, b))
        result = {}
        counts = Counter()
        for (u, _), (_, _, _, severity) in zip(chosen, edges):
            net = clusters[u]["net"]
            counts[net] += 1
            result[kind, (net, str(counts[net]))] = severity
        if not reference:
            for net, n in Counter(c["net"] for c in clusters).items():
                if counts[net] != n - 1:
                    raise ValueError("incomplete HyperDRC ratsnest on %s" % net)
        return result

    return keys(kicad.get(kind, []), True), keys(ours.get("violations", []), False)


def via_count_keys(kicad, ours, scope):
    """KiCad keeps one witness in pointer order. Match it to one selected set."""
    kind = "too_many_vias"
    allowed = getattr(scope, "count_items", scope)
    remaining = {}
    for v in ours.get("violations", []):
        if v["type"] != kind:
            continue
        ids = tuple(i["uuid"] for i in v["items"])
        actual, limit = v["actual"], v["required"]
        if (not ids or len(set(ids)) != len(ids) or not all(u in allowed for u in ids)
                or type(actual) is not int or type(limit) is not int or actual < 0 or actual == limit):
            raise ValueError("invalid via count or witness set")
        signature = (v["rule"], str(limit), str(actual))
        remaining[len(remaining)] = (signature, ids, v["severity"])

    left, right = {}, {}
    for v in kicad.get("violations", []):
        if v["type"] != kind:
            continue
        ids = tuple(i["uuid"] for i in v["items"])
        match = re.fullmatch(r"Too (many|few) vias on a connection \(rule '(.*)' (max|min) count (-?\d+); actual (\d+)\)",
                             v.get("description", ""), re.DOTALL)
        if len(ids) != 1 or ids[0] not in allowed or not match:
            raise ValueError("cannot read KiCad via count or witness")
        direction, rule, bound, limit, actual = match.groups()
        if (direction, bound) != (("many", "max") if int(actual) > int(limit) else ("few", "min")) or actual == limit:
            raise ValueError("invalid KiCad via count bounds")
        signature = (rule, limit, actual)
        key = (kind, ids + signature + (str(len(left)),))
        left[key] = v["severity"]
        candidates = [n for n, (sig, members, _) in remaining.items() if sig == signature and ids[0] in members]
        if candidates:
            n = min(candidates, key=lambda j: remaining[j][2] != v["severity"])
            right[key] = remaining.pop(n)[2]
    for n, (signature, ids, severity) in remaining.items():
        right[(kind, (ids[0],) + signature + ("extra", str(n)))] = severity
    return left, right


def angle_keys(kicad, ours, scope):
    """Match each angle by ordered track IDs and the precision KiCad prints.
    Pair equal severities first. Number repeated occurrences so a set cannot hide them."""
    def groups(report, reference):
        out = {}
        for v in report.get("violations", []):
            if v.get("type") != "track_angle":
                continue
            ids = tuple(i["uuid"] for i in v["items"])
            if len(ids) != 2 or not all(ids):
                raise ValueError("track_angle requires two track IDs")
            if reference:
                if not all(u in scope for u in ids):
                    continue
                match = re.search(r"; actual (\d+(?:\.\d{1,4})?(?:[eE][+-]?\d+)?)°\)$", v.get("description", ""))
                if not match:
                    raise ValueError("cannot read KiCad track angle")
                shown = float(match[1])
                if not 0 <= shown <= 180 or (shown == 0 and any(c in "123456789" for c in match[1].lower().split("e")[0])):
                    raise ValueError("invalid KiCad track angle")
            else:
                actual, limit = v.get("actual"), v.get("required")
                if (type(actual) not in (int, float) or not 0 <= actual <= 180
                        or type(limit) not in (int, float) or not -2147483648 <= limit <= 2147483647):
                    raise ValueError("invalid track angle")
                # DRC_TEST_PROVIDER::formatMsg switches to four places if the
                # normal strings agree. A tiny positive angle uses %.3e.
                shown = float("%.3f" % actual)
                if actual and not shown:
                    shown = float("%.3e" % actual)
                elif shown == float("%.3f" % limit):
                    shown = float("%.4f" % actual)
            key = ids + (str(shown),)
            out.setdefault(key, Counter())[severity_label(v)] += 1
        return out

    return occurrence_keys("track_angle", groups(kicad, True), groups(ours, False))


def variable_keys(kind, kicad, ours, scope):
    """Check the message and the number of occurrences, including identical markers."""
    def groups(report, reference):
        out = {}
        for v in report.get("violations", []):
            if v.get("type") != kind:
                continue
            ids = tuple(item["uuid"] for item in v["items"])
            if reference and ids and not in_scope(v, scope):
                continue
            if ids and ids[0] in getattr(scope, "anonymous_text", ()):
                ids = ()
            if kind != "unresolved_variable":
                ids += (v.get("description" if reference else "message", ""),)
            out.setdefault(ids, Counter())[severity_label(v)] += 1
        return out

    return occurrence_keys(kind, groups(kicad, True), groups(ours, False))


def length_keys(kicad, ours, scope):
    """KiCad orders the two witnesses and visits fromTo neighbours by address.
    Match the net, rule, violated bound and witness count. tests/length/check.py
    compares measurements on identical selections down to 1 nm."""
    kind = "length_out_of_range"
    rules = (ours.get("custom_rules") or {}).get("rules", [])
    paths = {r["name"] for r in rules if r.get("from_to") and r["status"] == "applied"}

    def groups(report, reference):
        out = {}
        for v in report.get("violations", []):
            if v["type"] != kind:
                continue
            items = v["items"]
            ids = {i["uuid"] for i in items}
            if len(items) not in (1, 2) or len(ids) != len(items) or not items_in_scope(scope, kind, ids):
                raise ValueError("invalid length witnesses")
            if reference:
                match = re.search(r"\(rule '(.*)' (min|max) length ([-+\d.eE]+) mm; actual ([-+\d.eE]+) mm\)$",
                                  v.get("description", ""))
                if not match:
                    raise ValueError("cannot read KiCad length")
                rule, bound, limit, actual = match.groups()
                limit, actual = float(limit), float(actual)
                nets = set()
                for item in items:
                    desc = item.get("description", "")
                    name = re.search(r"\[(.*)\]", desc)
                    if not name and not desc.startswith("NPTH pad"):
                        raise ValueError("cannot read KiCad length net")
                    nets.add(name[1] if name else NO_NET)
            else:
                rule, limit, actual = v["rule"], v["required"], v["actual"]
                bound = "min" if actual < limit else "max"
                nets = {display_net(i["net"]) or NO_NET for i in items}
            if len(nets) != 1 or not 0 <= actual < float("inf") or not -2147.4837 <= limit <= 2147.4837:
                raise ValueError("invalid length or net")
            if not (actual < limit if bound == "min" else actual > limit):
                raise ValueError("length does not violate the stated bound")
            # formatMsg prints more digits if both values round to the same
            # string. Preserve the 1 nm difference in this case.
            digits = 6 if rule not in paths and "%.4f" % limit == "%.4f" % actual else 4
            shown = "" if rule in paths else "%.*f" % (digits, actual)
            witness = items[0]["uuid"] if len(items) == 1 else "pair"
            key = (rule, nets.pop(), bound, "%.*f" % (digits, limit), witness, shown)
            out.setdefault(key, Counter())[severity_label(v)] += 1
        return out

    return occurrence_keys(kind, groups(kicad, True), groups(ours, False))


def profile_keys(kicad, ours, scope):
    """A missing tuning profile belongs to a class. KiCad gives it no board UUID."""
    kind = "missing_tuning_profile"

    def groups(report, field):
        out = {}
        for v in report.get("violations", []):
            if v.get("type") != kind:
                continue
            detail = v.get(field, "")
            if v.get("items") != [] or not re.fullmatch(r"Missing tuning profile \(Net Class: .+, Tuning Profile: .+\)", detail, re.S):
                raise ValueError("invalid missing tuning profile finding")
            out.setdefault((detail,), Counter())[v["severity"]] += 1
        return out

    return occurrence_keys(kind, groups(kicad, "description"), groups(ours, "rule"))


def kicad_mm(val):
    """Format mm as KiCad's MessageTextFromValue: 4 decimals, or %.3e if nonzero rounds to zero."""
    text = "%.4f" % val
    if val != 0 and not any(ch in "123456789" for ch in text):
        return "%.3e" % val
    return "0.0000" if text == "-0.0000" else text


def skew_keys(kicad, ours, scope):
    """KiCad calls SetItems in a loop over a pointer-ordered set, keeping one witness.
    Match the rule, net, bound, limit, skew value (at KiCad's precision), count and severity."""
    kind = "skew_out_of_range"
    rules = (ours.get("custom_rules") or {}).get("rules", [])
    paths = {r["name"] for r in rules if r.get("from_to") and r["status"] == "applied"}

    def groups(report, reference):
        out = {}
        for v in report.get("violations", []):
            if v["type"] != kind:
                continue
            items = v["items"]
            if len(items) != 1 or not items_in_scope(scope, kind, (items[0]["uuid"],)):
                raise ValueError("invalid skew witness")
            if reference:
                match = re.search(
                    r"\(rule '(.*)' (min|max) skew ([-+\d.eE]+) mm; actual ([-+\d.eE]+) mm; "
                    r"target net length [-+\d.eE]+ mm \(from .*\); actual [-+\d.eE]+ mm\)$",
                    v.get("description", ""),
                )
                if not match:
                    raise ValueError("cannot read KiCad skew")
                rule, bound, limit, actual = match.groups()
                limit, actual = float(limit), float(actual)
                desc = items[0].get("description", "")
                name = re.search(r"\[(.*)\]", desc)
                if not name and not desc.startswith("NPTH pad"):
                    raise ValueError("cannot read KiCad skew net")
                net = name[1] if name else NO_NET
            else:
                rule, limit, actual = v["rule"], v["required"], v["actual"]
                bound = "min" if abs(actual) < limit else "max"
                net = display_net(items[0]["net"]) or NO_NET
            if not -2147.4837 <= actual <= 0 or not -2147.4837 <= limit <= 2147.4837:
                raise ValueError("invalid skew value")
            # KiCad's checkSkews prints 4 decimals via MessageTextFromValue, so a 1 nm violation
            # can round both limit and actual to the same printed value; monotonicity still holds.
            ok = ((abs(actual) <= limit if bound == "min" else abs(actual) >= limit) if reference
                  else (abs(actual) < limit if bound == "min" else abs(actual) > limit))
            if not ok:
                raise ValueError("skew does not violate the stated bound")
            shown = "" if rule in paths else kicad_mm(actual)
            key = (rule, net, bound, kicad_mm(limit), shown)
            out.setdefault(key, Counter())[severity_label(v)] += 1
        return out

    return occurrence_keys(kind, groups(kicad, True), groups(ours, False))


def gap_keys(kicad, ours, scope):
    """KiCad can check a gap twice. Keep both occurrences and the P, N order."""
    kind = "diff_pair_gap_out_of_range"

    def groups(report, reference):
        out = {}
        for v in report.get("violations", []):
            if v.get("type") != kind:
                continue
            ids = tuple(i["uuid"] for i in v["items"])
            if len(ids) != 2 or not all(ids):
                raise ValueError("diff_pair_gap_out_of_range requires two track IDs")
            if reference and not all(u in getattr(scope, "tracks", scope) for u in ids):
                raise ValueError("unknown differential pair track")
            out.setdefault(ids, Counter())[v["severity"]] += 1
        return out

    return occurrence_keys(kind, groups(kicad, True), groups(ours, False))


def uncoupled_keys(kicad, ours, scope):
    """KiCad selects the first track, arc or via by address. Compare the ordered
    witness nets, rule, maximum and measured length at KiCad's print precision."""
    def shown(value):
        rounded = float("%.4f" % value)
        return float("%.3e" % value) if value and not rounded else rounded

    def groups(report, reference):
        out = {}
        for v in report.get("violations", []):
            if v.get("type") != UNCOUPLED:
                continue
            items = v["items"]
            if len(items) not in (1, 2) or any(i["uuid"] not in getattr(scope, "tracks", scope)
                                              and i["uuid"] not in getattr(scope, "vias", ()) for i in items):
                raise ValueError("expected one or two differential pair tracks or vias")
            if reference:
                m = re.search(r"\((.*) maximum uncoupled length ([\d.eE+-]+) mm; actual ([\d.eE+-]+) mm\)$",
                              v.get("description", ""))
                matches = [re.search(r"\[(.+)\] on ", i.get("description", "")) for i in items]
                if not m or not all(matches):
                    raise ValueError("cannot read KiCad uncoupled length or net")
                nets = tuple(match[1] for match in matches)
                rule, limit, actual = m[1], float(m[2]), float(m[3])
            else:
                nets = tuple(display_net(i["net"]) for i in items)
                rule, limit, actual = v["rule"], v["required"], v["actual"]
                # DRC_TEST_PROVIDER::formatMsg uses more places when the
                # ordinary message would show two equal values.
                if shown(limit) != shown(actual):
                    limit, actual = shown(limit), shown(actual)
            if not 0 <= limit < actual <= 2147.4837 or not all(nets):
                raise ValueError("invalid uncoupled length or net")
            key = nets + (rule, str(float(limit)), str(float(actual)))
            out.setdefault(key, Counter())[severity_label(v)] += 1
        return out

    return occurrence_keys(UNCOUPLED, groups(kicad, True), groups(ours, False))


def sliver_keys(kicad, ours, scope):
    """KiCad gives the layer and severity only. Count every occurrence on a layer."""
    def groups(report, reference):
        out = {}
        for v in report.get("violations", []):
            if v.get("type") != "copper_sliver":
                continue
            if v.get("items") != []:
                raise ValueError("copper_sliver requires an empty item list")
            if reference:
                match = re.fullmatch(r"Copper sliver \((.+)\)", v.get("description", ""))
                layer = match[1] if match else None
            else:
                layer = v.get("layer")
                if isinstance(layer, str):
                    layer = getattr(scope, "layer_names", {}).get(layer, layer)
            if not isinstance(layer, str) or not layer:
                raise ValueError("cannot read copper_sliver layer")
            out.setdefault((layer,), Counter())[severity_label(v)] += 1
        return out

    return occurrence_keys("copper_sliver", groups(kicad, True), groups(ours, False))


def occurrence_keys(kind, left, right):
    """Pair equal severities first, then number the occurrences for each key."""
    ks, os_ = {}, {}
    for key in left.keys() | right.keys():
        a, b = left.get(key, Counter()), right.get(key, Counter())
        common = a & b
        for counts, result in ((a, ks), (b, os_)):
            values = sorted(common.elements()) + sorted((counts - common).elements())
            for n, severity in enumerate(values, 1):
                result[(kind, key + (str(n),))] = severity
    return ks, os_


def zone_keys(kicad, ours, scope):
    """KiCad gives the zone UUID for every isolated polygon, without a polygon ID.
    For a thermal it also gives the pad UUID and either the spoke counts or the
    number of spokes to an isolated island."""
    def groups(report, kind, reference):
        out = {}
        for v in report.get("violations", []):
            if v["type"] != kind:
                continue
            key = tuple(i["uuid"] for i in v["items"])
            if reference and not all(u in scope for u in key):
                continue
            if kind == "starved_thermal":
                if reference:
                    layer = re.search(r"\(layer (.+?); ", v["description"])
                    counts = re.search(r"spoke count (\d+); actual (\d+)\)$", v["description"])
                    ignored = re.search(r"; (\d+) spokes connected to isolated island\)$", v["description"])
                    if not layer or not (counts or ignored):
                        raise ValueError("cannot read KiCad thermal spoke count")
                    key += (layer[1],) + (counts.groups() if counts else ignored.groups())
                else:
                    key += (getattr(scope, "layer_names", {}).get(v["layer"], v["layer"]),)
                    fields = ("ignored_spokes",) if v.get("ignored_spokes") else ("required", "actual")
                    if any(type(v[n]) not in (int, float) or v[n] < 0 or int(v[n]) != v[n] for n in fields):
                        raise ValueError("invalid thermal spoke count")
                    key += tuple(str(int(v[n])) for n in fields)
            out.setdefault(key, Counter())[severity_label(v)] += 1
        return out

    left, right = {}, {}
    for kind in ("isolated_copper", "starved_thermal"):
        a, b = occurrence_keys(kind, groups(kicad, kind, True), groups(ours, kind, False))
        left.update(a)
        right.update(b)
    return left, right


SEVERITY_RANK = {"error": 2, "warning": 1}


def severity_label(finding):
    """The severity, with the exclusion and its comment as KiCad's text report shows them."""
    label = finding.get("severity")
    if finding.get("excluded"):
        label = "%s (excluded)" % label
        if finding.get("comment"):
            label += ": " + finding["comment"]
    return label


def finding_key(v):
    return v.get("type"), tuple(sorted(i.get("uuid", "") for i in v.get("items", [])))


def severities(report, edge_roles=None, is_kicad=False):
    """Select the highest severity for each pair across layers. Prefer active findings."""
    out, ranks = {}, {}
    for key, label, excl, raw in finding_keys(report, edge_roles=edge_roles, is_kicad=is_kicad):
        rank = (not excl, SEVERITY_RANK.get(raw, 0))
        if key not in ranks or rank > ranks[key]:
            out[key] = label
            ranks[key] = rank
    return out


def match_exclusions(kicad, ours, ksev, osev, uncertain_paths, edge_roles=None):
    """Compare the exclusions of matched findings, after severity_label() put them in the labels.
    Changes `osev` where a different label is not an error, and returns the number of findings
    that KiCad excludes and hyperdrc reports as not confirmed (a known limit: the finding stays
    visible and in the count). Creepage keys identify paths by net pair, rule and distance.
    Every other difference stays, and compare() counts it as a severity difference."""
    unconfirmed = {key for key, v in keyed(ours, edge_roles=edge_roles) if v.get("exclusion_unconfirmed")}
    unconfirmed.update(key for key, v in keyed_assertions(ours) if v.get("exclusion_unconfirmed"))
    for key, status in parity_keys(
            [(v["type"], tuple(sorted(i.get("uuid", "") for i in v["items"])), v.get("message", ""),
              "unconfirmed" if v.get("exclusion_unconfirmed") else "")
             for v in ours.get("violations", []) if v["type"] in PARITY_TYPES]).items():
        if status == "unconfirmed":
            unconfirmed.add(key)
    labels = {}  # one pair can have more than one excluded finding, each with its own comment
    for key, label, excl, _ in finding_keys(kicad, edge_roles=edge_roles, is_kicad=True):
        if excl:
            labels.setdefault(key, set()).add(label)
    count = 0
    for key in ksev.keys() & osev.keys():
        k, o = ksev[key] or "", osev[key] or ""
        if " (excluded)" not in k:
            continue
        if " (excluded)" in o:
            if o in labels.get(key, ()):
                osev[key] = ksev[key]
        elif (key in unconfirmed or key in uncertain_paths) and k.split(" (excluded)")[0] == o:
            osev[key] = ksev[key]
            count += 1
    return count


def kicad_capped(report):
    """Violation types KiCad stopped reporting because it hit its per-type limit. The limit
    counts every finding of the type, in scope or not."""
    counts = {}
    for v in (list(report.get("violations") or ()) + list(report.get("schematic_parity") or ())
              + list(report.get("unconnected_items") or ())):
        counts[v.get("type")] = counts.get(v.get("type"), 0) + 1
    return {t for t, n in counts.items() if n >= KICAD_LIMITS.get(t, KICAD_LIMIT)}


ROUTING_KINDS = {"track", "arc", "via"}


def capped_graphic_shorts(report, capped):
    """KiCad 10.0.9 skips testGraphicClearances when both clearance limits are reached.
    The earlier track pass still checks tracks, arcs and vias against graphics."""
    if not {"clearance", "hole_clearance"} <= capped:
        return set()
    return {_finding_key(v) for v in report.get("violations", [])
            if v["type"] == "shorting_items" and not net_tie_short(v) and len(v["items"]) == 2
            and any(i.get("kind") == "graphic" for i in v["items"])
            and all(i.get("kind") in ("pad", "graphic") for i in v["items"])}


def overlaps(report):
    """Findings in a hyperdrc report where two tracks, arcs or vias of different nets overlap
    (a negative gap; exactly touching is 0 and KiCad reports it): the case KiCad 10.0.8's
    track check doesn't report."""
    return {(v["type"], tuple(sorted(i.get("uuid", "") for i in v["items"])))
            for v in report.get("violations", [])
            if v.get("gap", 0) < 0 and v["type"] in ("shorting_items", "tracks_crossing", "hole_clearance")
            and len(v["items"]) == 2 and all(i.get("kind") in ROUTING_KINDS for i in v["items"])}


def load_allowed(path):
    """The allowed extras per board: {"boards": {...}} or the board object itself."""
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    boards = data.get("boards", data) if isinstance(data, dict) else {}
    return {k: v for k, v in boards.items() if isinstance(v, int)}


def compare(kicad, ours, capped=frozenset(), kicad_sev=None, our_sev=None, overlap=frozenset(),
            capped_pairs=frozenset()):
    both, missed, extra = kicad & ours, kicad - ours, ours - kicad
    beyond = {f for f in extra if f[0] in capped}
    beyond.update(extra & capped_pairs)
    extra -= beyond
    unreported = extra & set(overlap)
    extra -= unreported
    sev_diff = sorted(f for f in both if kicad_sev is not None and our_sev is not None
                      and kicad_sev.get(f) != our_sev.get(f))
    by_type = {}
    for name, s in (("both", both), ("missed", missed), ("extra", extra), ("capped", beyond),
                    ("overlap", unreported)):
        for t, _ in s:
            by_type.setdefault(t, {"both": 0, "missed": 0, "extra": 0, "capped": 0, "overlap": 0})[name] += 1
    return {"both": len(both), "missed": len(missed), "extra": len(extra), "capped": len(beyond),
            "overlap": len(unreported),
            "severity_diff": len(sev_diff), "by_type": by_type, "capped_types": sorted(capped),
            "missed_items": sorted(missed)[:50], "extra_items": sorted(extra)[:50],
            "severity_diff_items": [[t, list(u), kicad_sev.get((t, u)), our_sev.get((t, u))]
                                    for t, u in sev_diff[:50]]}


# ---------------------------------------------------------------------------------------------
# Running the checkers

def find_kicad_cli(env=None, which=shutil.which):
    env = os.environ if env is None else env
    return env.get("KICAD_CLI") or which("kicad-cli")


# ---------------------------------------------------------------------------------------------
# Custom rules without creepage

def _skip_comment(text, j):
    """text[j] is '#'. If it starts a comment (first non-blank character on its line, as in
    KiCad's lexer), the index of the line's end; otherwise j."""
    k = j - 1
    while k >= 0 and text[k] in " \t":
        k -= 1
    if k >= 0 and text[k] != "\n":
        return j
    nl = text.find("\n", j)
    return len(text) if nl < 0 else nl


def balanced_end(text, i):
    """Index just past the S-expression that starts at text[i] == '(' (strings, escapes and
    '#' comment lines respected)."""
    depth, in_str, j = 0, False, i
    while j < len(text):
        c = text[j]
        if in_str:
            if c == "\\":
                j += 2
                continue
            if c == '"':
                in_str = False
        elif c == '"':
            in_str = True
        elif c == "#" and _skip_comment(text, j) != j:
            j = _skip_comment(text, j)
            continue
        elif c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return j + 1
        j += 1
    raise ValueError("unbalanced s-expression")


def _head(text, j, n=2):
    """The first n atoms of the list starting at text[j] == '(' (fewer if a nested list or the
    end comes first). Whitespace and '#' comment lines between tokens are skipped, as KiCad's
    lexer does."""
    out, k = [], j + 1
    while len(out) < n and k < len(text):
        c = text[k]
        if c in " \t\r\n":
            k += 1
        elif c == "#" and _skip_comment(text, k) != k:
            k = _skip_comment(text, k)
        elif c in "()\"":
            break
        else:
            e = k
            while e < len(text) and text[e] not in " \t\r\n()\"":
                e += 1
            out.append(text[k:e])
            k = e
    return out


def _constraints(rule):
    """(start, end) of each constraint list directly inside a rule."""
    out, j = [], 1
    while j < len(rule):
        c = rule[j]
        if c == '"':
            j = _string_end(rule, j)
            continue
        if c == "#" and _skip_comment(rule, j) != j:
            j = _skip_comment(rule, j)
            continue
        if c == "(":
            e = balanced_end(rule, j)
            if _head(rule, j, 1) == ["constraint"]:
                out.append((j, e))
            j = e
            continue
        j += 1
    return out


def _string_end(text, j):
    """Index just past the quoted string starting at text[j] == '"'."""
    k = j + 1
    while k < len(text):
        if text[k] == "\\":
            k += 2
            continue
        if text[k] == '"':
            return k + 1
        k += 1
    raise ValueError("unterminated string")


def strip_creepage(dru):
    """A .kicad_dru text without its creepage constraints; a rule left with no constraint at all
    is removed whole. Comments and every other rule are kept as written."""
    out, i, j = [], 0, 0
    while j < len(dru):
        c = dru[j]
        if c == "#" and _skip_comment(dru, j) != j:
            j = _skip_comment(dru, j)
        elif c == '"':
            j = _string_end(dru, j)
        elif c == "(":
            e = balanced_end(dru, j)
            if _head(dru, j, 1) == ["rule"]:
                rule = dru[j:e]
                spans = _constraints(rule)
                kept = [(a, b) for a, b in spans if _head(rule, a) != ["constraint", "creepage"]]
                if len(kept) != len(spans):
                    out.append(dru[i:j])
                    if kept:
                        for a, b in reversed([sp for sp in spans if sp not in kept]):
                            rule = rule[:a] + rule[b:]
                        out.append(rule)
                    i = e
            j = e
        else:
            j += 1
    out.append(dru[i:])
    return "".join(out)


def sheet_tree(board):
    """Read every referenced sheet. KiCad can report success with missing children."""
    source = schematic_of(board)
    if not source or not source.endswith(".kicad_sch"):
        raise ValueError("cannot copy a missing or legacy schematic")
    top = Path(os.path.abspath(source))
    if not top.samefile(source):
        raise ValueError("cannot preserve the schematic path")
    sheets = {}
    pending = [top]
    # KiCad 10.0.9 SCH_IO_KICAD_SEXPR::loadHierarchy resolves a relative path
    # from the containing sheet. Keep the same layout below a common ancestor.
    ancestor = top.parent
    while pending:
        path = pending.pop()
        if path in sheets:
            continue
        data = path.read_bytes()
        root = parse_sexpr(data.decode("utf-8-sig"))
        if not isinstance(root, list) or root[:1] != ["kicad_sch"]:
            raise ValueError("invalid schematic")
        sheets[path] = data
        for sheet in root[1:]:
            if not isinstance(sheet, list) or sheet[:1] != ["sheet"]:
                continue
            names = [prop[2] for prop in sheet if isinstance(prop, list) and len(prop) >= 3
                     and prop[0] == "property" and isinstance(prop[1], str)
                     and prop[1].casefold() in ("sheetfile", "sheet file")]
            if len(names) != 1 or not isinstance(names[0], str):
                raise ValueError("missing or ambiguous Sheetfile")
            name = names[0]
            if (not name.endswith(".kicad_sch") or PureWindowsPath(name).anchor
                    or any(c in name for c in ("$", "\\", ":", "\x00")) or name.startswith("~")):
                raise ValueError("cannot reproduce this Sheetfile in a temporary copy")
            folder = path.parent
            for part in Path(name).parts[:-1]:
                if part == "..":
                    if folder == folder.parent:
                        raise ValueError("Sheetfile escapes the file system root")
                    folder = folder.parent
                    ancestor = Path(os.path.commonpath([ancestor, folder]))
                else:
                    folder /= part
                    if folder.is_symlink() or not folder.is_dir():
                        raise ValueError("cannot reproduce the sheet folder")
            pending.append(folder / Path(name).name)

    return top, ancestor, sheets


def copy_sheets(board, tmp):
    """Copy the referenced hierarchy. Return the folder for the board in the copy."""
    top, ancestor, sheets = sheet_tree(board)
    for path, data in sheets.items():
        dest = Path(tmp) / path.relative_to(ancestor)
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
    return os.fspath(Path(tmp) / top.parent.relative_to(ancestor))


def copy_board(board, tmp, creepage=True):
    """Copy the board, its project, its custom rules (creepage=False: their creepage removed) and
    its schematic sheets into `tmp`; returns the copied board's path."""
    stem = os.path.splitext(board)[0]
    name = os.path.basename(stem)
    if schematic_of(board):
        tmp = copy_sheets(board, tmp)
    shutil.copyfile(board, os.path.join(tmp, name + ".kicad_pcb"))
    if os.path.exists(stem + ".kicad_pro"):
        shutil.copyfile(stem + ".kicad_pro", os.path.join(tmp, name + ".kicad_pro"))
    if os.path.exists(stem + ".kicad_dru"):
        with open(stem + ".kicad_dru", encoding="utf-8") as f:
            text = f.read()
        if not creepage:
            text = strip_creepage(text)
        with open(os.path.join(tmp, name + ".kicad_dru"), "w", encoding="utf-8") as f:
            f.write(text)
    return os.path.join(tmp, name + ".kicad_pcb")


def without_creepage(board, tmp):
    return copy_board(board, tmp, creepage=False)


def fresh(report):
    """Delete a report left by an earlier run: a checker that fails must not leave it standing."""
    if os.path.exists(report):
        os.remove(report)


def peak_rss_bytes(value, platform):
    """wait4 reports bytes on macOS and KiB on Linux. Zero means no measurement."""
    if value <= 0:
        return None
    return value * 1024 if platform == "linux" else value


def run_measured(cmd, runner):
    # RUSAGE_CHILDREN would include earlier boards and KiCad. Wait for this PID
    # only. A file for diagnostics avoids blocking on a full pipe during wait4.
    if (runner is not subprocess.run or sys.platform not in ("linux", "darwin")
            or not hasattr(os, "wait4") or not hasattr(os, "waitstatus_to_exitcode")):
        return runner(cmd, capture_output=True, text=True), None
    with tempfile.TemporaryFile(mode="w+t", encoding="utf-8", errors="replace") as errors:
        with subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=errors) as proc:
            _, status, usage = os.wait4(proc.pid, 0)
            # wait4 has reaped this child. Tell Popen it need not wait again.
            proc.returncode = os.waitstatus_to_exitcode(status)
        errors.seek(0)
        result = subprocess.CompletedProcess(cmd, proc.returncode, stderr=errors.read())
    return result, peak_rss_bytes(usage.ru_maxrss, sys.platform)


def groove_width(board):
    """The minimum groove width (mm) of the project next to `board`, 0 without one. KiCad uses the
    value only when its advanced option EnableCreepageSlot is on, so a board with a width above 0
    is compared with that option on (run_kicad) and --creepage-kicad-groove (run_hyperdrc)."""
    try:
        with open(os.path.splitext(board)[0] + ".kicad_pro", encoding="utf-8") as f:
            width = json.load(f)["board"]["design_settings"]["rules"]["min_groove_width"]
    except (OSError, ValueError, KeyError, TypeError):
        return 0
    return width if type(width) in (int, float) and 0 < width <= 25 else 0


def creepage_model(board):
    """hyperdrc's option for the creepage model that run_kicad's KiCad uses on `board`."""
    return "--creepage-kicad-groove" if groove_width(board) else "--creepage-kicad"


# The report and severity comparisons also run in compared_coverage.py.
def kicad_report_options(board, report=None):
    options = ["--format", "kicad-json", "--all-track-errors", creepage_model(board), "--severity-all"]
    return options + (["--creepage-table", report + ".csv"] if report else [])


# A sliver and a footprint zone can lack an item ID. A neck can have many.
# Check how a baseline identifies these findings in the SARIF report.
BASELINE_BOARDS = ("curved_slivers", "zone_footprints", "neck_graphics")
BASELINE_OPTIONS = ["--format", "sarif", "--all-track-errors", "--creepage-kicad", "--baseline"]
SEVERITY_BOARDS = ["severities", "severity_exclusion"]
SEVERITY_OPTIONS = [[], ["--severity-error"], ["--severity-warning"], ["--severity-exclusions"],
                    ["--severity-error", "--severity-warning"], ["--severity-warning", "--severity-exclusions"], ["--severity-all"]]


# These fixtures use supported geometry and stay below KiCad's report limits.
# Also compare the selected checks in SARIF with KiCad's full run.
SURFACE_BOARDS = {"silk", "silk_area_bounds", "mask", "mask_inset_shapes", "text_copper",
                  "mask_arc_pads", "silk_circle_inside", "silk_cutout",
                  "creep_graphics", "creep_text_box", "creep_text_graphics", "creep_table_labels"}
SURFACE_TYPES = SILK_TYPES + ["solder_mask_bridge", "clearance", "shorting_items", "copper_edge_clearance", "creepage"]
SURFACE_OPTIONS = ["--format", "sarif", "--only", ",".join(SURFACE_TYPES),
                   "--all-track-errors", "--creepage-kicad", "--severity-all"]


SILK_TEXT_BOARDS = {"silk_mask_curves", "silk_dimensions"}


def silk_text_report(binary, board, runner):
    """Get the KiCad text report for silk clipped by a healed mask."""
    project = os.path.splitext(board)[0] + ".kicad_pro"
    p = runner([binary, "--input", board, "--report", "-", "-q", "--project", project,
                "--format", "kicad-report", "--only", "silk_over_copper"], capture_output=True, text=True)
    if p.returncode not in (2, 3) or not p.stdout:
        raise RuntimeError(f"missing silk report for {board} (exit {p.returncode}): {p.stderr}")
    return p.stdout


# Replay text_copper from standard input. Supply the project distances in
# micrometres and assign both signal nets the same clearance as Default.
TEXT_PAIR_TYPES = ("clearance", "shorting_items", "copper_edge_clearance", "hole_clearance")


def limited_text_reports(binary, board, report, baseline, runner):
    cmd = [binary, "--input", "-", "--report", report, "--no-project",
           "--rules", os.path.splitext(board)[0] + ".kicad_dru",
           "--netclass", "Default=200", "--netclass", "Signal=200",
           "--net-class", "A=Signal", "--netclass-pattern", "B=Signal",
           "--edge-clearance-um", "400", "--hole-clearance-um", "500", "--hole-to-hole-um", "0",
           "--all-track-errors", "--creepage-kicad", "--severity-all", "--threads", "2",
           "--only", ",".join(TEXT_PAIR_TYPES), "--max-per-type", "1", "--max-print", "2", "-v"]
    with open(board, encoding="utf-8") as f:
        text = f.read()
    reports = []
    for options, code in (([], 2), (["--baseline", baseline], 3)):
        fresh(report)
        p = runner(cmd + options, input=text, capture_output=True, text=True)
        if p.returncode != code:
            raise RuntimeError(f"limited text report failed (exit {p.returncode}): {p.stderr}")
        with open(report, encoding="utf-8") as f:
            reports.append((json.load(f), p.stdout))
    return reports


def run_hyperdrc(binary, board, report, extra=(), runner=subprocess.run, *, metrics=None):
    fresh(report)
    cmd = [binary, "--input", board, "--report", report, "-q", "--all-track-errors", creepage_model(board), "--timing"] + list(extra)
    t0 = time.perf_counter()
    p, peak = run_measured(cmd, runner)
    secs = time.perf_counter() - t0
    if p.returncode not in (0, 2, 3, 5) or not os.path.exists(report):  # 5: --exit-code-violations
        raise RuntimeError("hyperdrc failed on %s: %s" % (board, (p.stderr or "no report").strip()))
    if metrics is not None:
        metrics["hyperdrc_peak_rss_bytes"] = peak
        metrics["hyperdrc_exit_code"] = p.returncode
    return secs


def run_kicad(cli, board, report, runner=subprocess.run, extra=(), env=None):
    """kicad-cli's DRC of `board` into `report`; `extra` adds options (tools/parity_fuzz.py passes
    --refill-zones --save-board), `env` replaces the environment. Use a temporary configuration
    for zone fills and for boards with a minimum groove width. Keep the user's settings intact."""
    fresh(report)
    original = sheet_tree(board) if "--schematic-parity" in extra else None
    settings = []
    if groove_width(board):
        settings.append("EnableCreepageSlot=1\n")
    if "--refill-zones" in extra:
        # KiCad 10.0.9 zone workers can replace the same component class while
        # another worker reads it (seed 104093288). Use one worker for the fill.
        settings.append("MaximumThreads=1\n")
    config = tempfile.mkdtemp(prefix="hyperdrc-kicad-") if settings else None
    try:
        if config:
            os.mkdir(os.path.join(config, "10.0"))
            with open(os.path.join(config, "10.0", "kicad_advanced"), "w", encoding="utf-8") as f:
                f.writelines(settings)
            env = dict(os.environ if env is None else env, KICAD_CONFIG_HOME=config)
        t0 = time.perf_counter()
        p = runner([cli, "pcb", "drc", "--format", "json", "--units", "mm", "--severity-all", "--all-track-errors"]
                   + list(extra) + ["--output", report, board], capture_output=True, text=True,
                   **({} if env is None else {"env": env}))
        secs = time.perf_counter() - t0
    finally:
        if config:
            shutil.rmtree(config, ignore_errors=True)
    # We do not request --exit-code-violations. KiCad must return zero even with findings.
    # A failed job can leave a report behind, for example if --save-board failed.
    if p.returncode != 0 or not os.path.exists(report):
        raise RuntimeError("kicad-cli failed on %s (exit %s): %s" % (board, p.returncode, (p.stderr or p.stdout or "").strip()))
    # When KiCad can't get the netlist it says so, writes a report without parity findings and goes
    # on. That is not a board without any.
    if "--schematic-parity" in extra:
        # pcbnew_jobs_handler.cpp prints this line only after the parity check.
        # A report path in another line can contain the same words.
        counts = re.findall(r"^Found ([0-9]+) schematic parity issues$", p.stdout or "", re.MULTILINE)
        if counts != [str(len(read_report(report, kicad_board=board)["schematic_parity"]))]:
            raise RuntimeError("kicad-cli did not check the schematic parity or the count differs for %s" % board)
        if original != sheet_tree(board):
            raise RuntimeError("schematic changed during DRC")
    return secs


def schematic_of(board):
    """The schematic KiCad's DRC compares the board with (pcbnew_jobs_handler.cpp: the board's own
    name, .kicad_sch and then .sch), or None."""
    stem = os.path.splitext(board)[0]
    return next((stem + ext for ext in (".kicad_sch", ".sch") if os.path.exists(stem + ext)), None)


def export_netlist(cli, schematic, netlist, runner=subprocess.run):
    """Write the schematic's netlist (KiCad's S-expression form) with kicad-cli."""
    fresh(netlist)
    t0 = time.perf_counter()
    p = runner([cli, "sch", "export", "netlist", "--output", netlist, schematic], capture_output=True, text=True)
    secs = time.perf_counter() - t0
    if p.returncode != 0 or not os.path.exists(netlist):
        raise RuntimeError("kicad-cli wrote no netlist of %s: %s" % (schematic, (p.stderr or p.stdout or "").strip()))
    return secs


def bench_board(board, binary, out, cli=None, extra=(), runner=subprocess.run, no_creepage=False, kicad_reports=None):
    name = os.path.splitext(os.path.basename(board))[0]
    row = {"board": name, "path": board}
    hrep = os.path.join(out, name + ".hyperdrc.json")
    # Without creepage: both checkers read one copy with those constraints taken out, so they
    # are given the same rules (hyperdrc's own --no-creepage would set a whole rule aside for
    # its creepage constraint, the rule's other constraints with it).
    tmp = tempfile.mkdtemp(prefix="hyperdrc-bench-")
    given = None
    # The schematic parity: both checkers do it, or neither.
    netlist, schematic = None, schematic_of(board)
    try:
        target = copy_board(board, tmp, creepage=False) if no_creepage else board
        if kicad_reports:
            made = os.path.join(kicad_reports, name + ".net")
            netlist = made if os.path.isfile(made) else None
            if schematic and not netlist:
                raise RuntimeError("missing netlist %s for schematic parity" % made)
            if schematic:
                sheet_tree(board)
        elif cli:
            # Invalidate the previous pair before replacing either file. Otherwise an
            # interrupted export can leave a new netlist with an old report.
            made = os.path.join(out, name + ".net")
            if os.path.lexists(made) and os.path.samefile(out, os.path.dirname(os.path.abspath(board))):
                raise RuntimeError("use a separate output directory to protect %s" % made)
            fresh(os.path.join(out, name + ".kicad.json"))
            if schematic:
                netlist = made
                original = sheet_tree(board)
                row["netlist_s"] = export_netlist(cli, schematic, netlist, runner)
            else:
                fresh(made)
        row["schematic_parity"] = netlist is not None
        row["hyperdrc_s"] = run_hyperdrc(binary, target, hrep, list(extra) + (["--netlist", netlist] if netlist else []),
                                         runner, metrics=row)
        ours = read_report(hrep)
        row["hyperdrc_internal_s"] = ours.get("seconds")
        row["hyperdrc_counts"] = ours.get("counts", {})
        row["hyperdrc_timing"] = ours.get("timing")
        krep, synthetic = None, None
        if kicad_reports:
            krep = os.path.join(kicad_reports, name + ".kicad.json")
            if not os.path.exists(krep):
                raise RuntimeError("no KiCad report %s" % krep)
            row["kicad_rules"] = "report made earlier"
        elif cli:
            krep = os.path.join(out, name + ".kicad.json")
            if exclusions(ours):
                if target == board:
                    target = copy_board(board, tmp)
                added = set()
                if exclude(os.path.splitext(target)[0] + ".kicad_pro", ours, added=added):
                    given = ours
                    synthetic = added
            # KiCad can write a report even when it could not check the schematic.
            # Publish only a successful result, in one rename on the same file system.
            with tempfile.TemporaryDirectory(dir=out) as stage:
                pending = os.path.join(stage, name + ".kicad.json")
                row["kicad_s"] = run_kicad(cli, target, pending, runner, ("--schematic-parity",) if netlist else ())
                if netlist and original != sheet_tree(board):
                    raise RuntimeError("schematic changed after netlist export")
                os.replace(pending, krep)
            if no_creepage:
                row["kicad_rules"] = "custom rules without creepage"
        if krep:
            kicad = read_report(krep, kicad_board=target)
            if kicad.get("schematic_parity") and not netlist:
                raise RuntimeError("missing netlist for schematic parity on %s" % name)
            with open(target, encoding="utf-8") as f:
                board_text = f.read()
            scope = checked_uuids(board_text)

            font_flags = ("--font", "--font-file", "--font-dir", "--fontconfig")
            if any(a in font_flags for a in extra):
                stats = ours.get("stats", {})
                count = stats.get("text_thickness_unchecked")
                if "text_thickness_unchecked_uuids" in stats or count == 0:
                    unchecked = stats.get("text_thickness_unchecked_uuids", [])
                    if (not isinstance(unchecked, list) or len(unchecked) != count
                            or not all(isinstance(uid, str) for uid in unchecked)):
                        raise ValueError("inconsistent text_thickness_unchecked_uuids in %s" % hrep)
                    scope.outline_fonts = {canonical_uuid(uid) for uid in unchecked}
                else:
                    # Older reports give only a count. A thickness finding still
                    # proves that its item was checked, even on a partially resolved board.
                    for finding in ours["violations"]:
                        if finding["type"] == "text_thickness":
                            scope.outline_fonts.difference_update(finding_uuids(finding))

            def check_boxes(probe):
                return check_box_probe(target, board_text, probe, krep, None if kicad_reports else cli, runner)

            row["compare"] = compare_reports(kicad, ours, scope, creepage=not no_creepage, board_text=board_text,
                                             given=given, synthetic_exclusions=synthetic, check_boxes=check_boxes)
            row["ledger"] = ledger(kicad, scope)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return row


# KiCad 10.0.9 common/string_utils.cpp, UnescapeString. A token inside a
# formatting expression is expanded, but the formatting braces stay intact.
_ESCAPES = {"dblquote": '"', "quote": "'", "lt": "<", "gt": ">", "backslash": "\\",
            "slash": "/", "bar": "|", "comma": ",", "colon": ":", "space": " ",
            "dollar": "$", "tab": "\t", "return": "\n", "brace": "{"}


def display_net(net):
    return re.sub(r"(?<![$~^_])\{([a-z]+)\}", lambda m: _ESCAPES.get(m[1], m[0]), net)


def board_pads(board_text):
    """Index pad numbers, types and references by UUID. Do not guess missing identities."""
    pads = {}
    board = parse_sexpr(board_text)
    names = layer_names(child(board, "layers") or [])
    for fp in board[1:]:
        if not isinstance(fp, list) or not fp or fp[0] not in ("footprint", "module"):
            continue
        fields = [c for c in fp if isinstance(c, list)]
        refs = [c[2] for c in fields if len(c) >= 3 and c[:2] in (["property", "Reference"], ["fp_text", "reference"])]
        for pad in fields:
            if len(pad) < 3 or pad[0] != "pad":
                continue
            ids = [item_id(c) for c in pad if isinstance(c, list) and len(c) == 2
                   and c[0] in ("uuid", "tstamp") and isinstance(c[1], str)]
            for uid in ids:
                if uid in pads or len(ids) != 1 or len(refs) != 1 or not refs[0]:
                    pads[uid] = None
                else:
                    pads[uid] = (pad[1], pad[2], refs[0])
    return pads, names


def describes_pad(description, pad, layer, identity, names):
    """Rebuild PAD::GetItemDescription. The pad number can contain spaces and brackets."""
    if not identity or not layer or description.count("] of ") != 1:
        return False
    number, kind, reference = identity
    net = display_net(pad["net"])
    # A net with this separator can mimic a different pad number and net.
    if "] [" in net:
        return False
    label = (" " + number if number else "") + " [" + net + "] of " + reference
    if kind == "thru_hole":
        return pad.get("layer") == "F.Cu-B.Cu" and description == "PTH pad" + label
    shown = names.get(layer, layer)
    return (kind in ("smd", "connect") and pad.get("layer") == layer and shown is not None
            and description == "Pad" + label + " on " + shown)


def box_contact_index(board_text):
    """Only unique board items can identify the two shapes in the KiCad report."""
    board = parse_sexpr(board_text)
    items, nets = {}, {}
    counts = Counter()
    stack = [board]
    while stack:
        node = stack.pop()
        if len(node) == 2 and node[0] in ("uuid", "tstamp") and isinstance(node[1], str):
            counts[item_id(node)] += 1
        stack.extend(c for c in node if isinstance(c, list))
    for node in board[1:]:
        if not isinstance(node, list) or not node:
            continue
        if node[0] == "net" and len(node) == 3 and isinstance(node[1], str):
            nets[node[1]] = node[2] if node[1] not in nets else None
        if node[0] not in ("segment", "gr_text_box"):
            continue
        fields = [f for f in node if isinstance(f, list)]
        ids = [f for f in fields if f and f[0] in ("uuid", "tstamp")]
        if len(ids) != 1 or len(ids[0]) != 2 or not isinstance(ids[0][1], str):
            continue
        uid = item_id(ids[0])
        if counts[uid] == 1 and KICAD_UUID.fullmatch(uid):
            items[uid] = node
    return items, nets


def box_probe_track(short, clearance, names, items, nets):
    """Validate a possible fallback and return a probe on the original track.
    This is only a candidate. KiCad must find a short at that point."""
    def field(node, key, size=None):
        rows = [f[1:] for f in node if isinstance(f, list) and f and f[0] == key]
        if len(rows) != 1 or (size is not None and len(rows[0]) != size):
            raise ValueError(key)
        return rows[0]

    def nm(value):
        # JSON numbers can stringify as -2e-06. Keep the board grammar
        # strict and require whole nanometres for both sources.
        if type(value) is float:
            if not math.isfinite(value):
                raise ValueError("invalid dimension")
        elif type(value) not in (int, str) or not re.fullmatch(r"-?\d{1,4}(?:\.\d{1,6})?", str(value)):
            raise ValueError("invalid dimension")
        scaled = Decimal(str(value)) * 1000000
        if scaled != scaled.to_integral_value():
            raise ValueError("fractional nanometre")
        n = int(scaled)
        if abs(n) > 2147483647:
            raise ValueError("outside board range")
        return n

    def position(node, key):
        return tuple(map(nm, field(node, key, 2)))

    def at(item, xy):
        pos = item.get("pos")
        return isinstance(pos, dict) and (nm(pos.get("x")), nm(pos.get("y"))) == xy

    try:
        pair = {i["kind"]: i for i in short["items"]}
        track, text = pair["track"], pair["text"]
        segment, box = items[track["uuid"]], items[text["uuid"]]
        ref = {i["uuid"]: i for i in clearance["items"]}
        kt, kb = ref[track["uuid"]], ref[text["uuid"]]
        layer = short["layer"]
        if (segment[0] != "segment" or box[0] != "gr_text_box" or layer not in ("F.Cu", "B.Cu")
                or names.get(layer) != layer or list(names.values()).count(layer) != 1
                or any(i.get("layer") != layer for i in pair.values())
                or any(field(n, "layer", 1) != [layer] for n in (segment, box))
                or text["net"] or child(box, "net") or short.get("rule") != ""
                or short["severity"] not in SEVERITY_RANK or clearance.get("rule")
                or any(v.get("excluded", False) is not False for v in (short, clearance))
                or not re.fullmatch(r"Clearance violation \( clearance [0-9.e+-]+ mm; actual 0\.0000 mm\)",
                                    clearance["description"])):
            return None
        code, = field(segment, "net", 1)
        net = nets[code]
        if (not re.fullmatch(r"[1-9]\d*", code) or not re.fullmatch(r"[A-Za-z0-9_.+-]+", net)
                or track["net"] != net or list(nets.values()).count(net) != 1):
            return None
        a, b = position(segment, "start"), position(segment, "end")
        lo, hi = position(box, "start"), position(box, "end")
        if (not at(kt, a) or not at(kb, lo) or lo[0] >= hi[0] or lo[1] >= hi[1]
                or (child(box, "angle") and field(box, "angle", 1) != ["0"])
                or (a[0] == b[0]) == (a[1] == b[1])):
            return None
        length = abs(a[0] - b[0]) + abs(a[1] - b[1])
        if length % 100 or kt["description"] != f"Track [{net}] on {layer}, length {length / 1e6:.4f} mm":
            return None
        # Line wrapping can replace a run of spaces with one newline.
        label = box[1]
        if not re.fullmatch(r" *[A-Za-z0-9]+(?:[ \n]+[A-Za-z0-9]+)* *", label):
            return None
        # KiCad drops unconsumed spaces at the end of the line.
        shown = re.sub(r"(?<=\S) +", lambda m: "(?:" + m[0] + "|\n)", label.rstrip(" "))
        if not re.fullmatch("PCB text box '" + shown + "' on " + re.escape(layer), kb["description"]):
            return None
        font = field(field(box, "effects"), "font")
        if (any(isinstance(f, list) and f and f[0] not in ("size", "thickness") for f in font)
                or child(box, "render_cache") or child(box, "knockout") or child(box, "pts")):
            return None
        width = nm(field(segment, "width", 1)[0])
        pen = nm(field(font, "thickness", 1)[0])
        if width <= 0 or pen <= 1 or 4 * pen > min(position(font, "size")):
            return None
        radii = [pen // 2]
        # PCB_TEXTBOX::GetEffectiveShape uses the stroke width even
        # with (border no). TransformShapeToPolygon uses the flag.
        if child(box, "stroke"):
            radii.append(nm(field(field(box, "stroke"), "width", 1)[0]) // 2)
        # The report gives the midpoint of the nearest centre-line points.
        # Rounding the two coordinates and the gap costs at most 2 nm.
        if not isinstance(short["pos"], list) or any(type(p) not in (int, float) for p in short["pos"]):
            return None
        x, y = map(nm, short["pos"])
        dx, dy = [max(min(u, v) - p, p - max(u, v), 0) for p, u, v in zip((x, y), a, b)]
        separation = 2 * math.hypot(dx, dy)
        gap = nm(short["gap"])
        if not any(r > 0 and 0 <= gap + width // 2 + r <= width // 2 + r
                   and abs(separation - (gap + width // 2 + r)) <= 2 for r in radii):
            return None
        # For an axis-aligned segment, the projection of the midpoint is
        # the nearest point on the track. Clamp it at either end. The disk
        # with the original width at that point is a subset of the track.
        point = [min(max(p, min(u, v)), max(u, v)) for p, u, v in zip((x, y), a, b)]
        pos = " ".join(f"{p / 1e6:.6f}" for p in point)
        uid = track["uuid"]
        probe = (f'(segment (start {pos}) (end {pos}) (width {width / 1e6:.6f}) '
                 f'(layer "{layer}") (net {code}) (uuid "{uid}"))')
        expected = {"uuid": uid, "pos": dict(zip(("x", "y"), (p / 1e6 for p in point))),
                    "description": f"Track [{net}] on {layer}, length 0.0000 mm"}
        return uid, probe, expected, kb, short["severity"]
    except (KeyError, IndexError, TypeError, ValueError):
        return None


def check_box_probe(board, source, probe, krep, cli, runner=subprocess.run):
    """Bind the KiCad probe report to the exact source, rules, original
    report and probe. KiCad's item descriptions omit the far box corner,
    margins and justification. Never infer these from a saved description."""
    digest = hashlib.sha256()
    with tempfile.TemporaryDirectory(prefix="hd-box-") as tmp:
        files = {}
        for ext in (".kicad_pro", ".kicad_dru"):
            path = os.path.splitext(board)[0] + ext
            if os.path.isfile(path):
                with open(path, "rb") as f:
                    files[ext] = f.read()
        with open(krep, "rb") as f:
            files["report"] = f.read()
        files["source"] = source.encode()
        files["probe"] = probe.encode()
        for tag, data in files.items():
            digest.update(f"{tag} {len(data)}\n".encode())
            digest.update(data)
        stem = os.path.join(tmp, digest.hexdigest())
        target = stem + ".kicad_pcb"
        report = os.fspath(krep) + ".box-check.json"
        if cli:
            for ext in (".kicad_pro", ".kicad_dru"):
                if ext in files:
                    with open(stem + ext, "wb") as f:
                        f.write(files[ext])
            with open(target, "wb") as f:
                f.write(files["probe"])
            run_kicad(cli, target, report, runner)
        try:
            return read_report(report, kicad_board=target)["violations"]
        except (FileNotFoundError, ValueError):
            if cli:
                raise
            # A missing, invalid or stale saved probe proves no contact.
            return []


def confirmed_box_contacts(board_text, candidates, check_boxes):
    """Replace the top-level tracks with point probes. Keep the original
    boxes verbatim. A glyph may extend past either end of its rectangle."""
    if not candidates or check_boxes is None:
        return set()
    counts = Counter(c[0] for c in candidates.values())
    probes = {ids: c for ids, c in candidates.items() if counts[c[0]] == 1}
    if not probes:
        return set()
    # DSNLEXER ignores whole comment lines. Keep character offsets so the
    # test board retains the original boxes, comments and quoted strings.
    scan = board_text
    if "#" in scan:
        scan = re.sub(r"(?m)^[ \t\r]*#.*", lambda m: " " * len(m[0]), scan)
    parts, depth, last = [], 0, 0
    for match in TOKEN.finditer(scan):
        if match.group() == "(":
            if depth == 1 and _head(scan, match.start(), 1) == ["segment"]:
                parts.append(board_text[last:match.start()])
                last = balanced_end(scan, match.start())
            depth += 1
        elif match.group() == ")":
            depth -= 1
            if depth == 0:
                if scan[match.end():].strip():
                    return set()
                parts.append(board_text[last:match.start()])
                break
    else:
        return set()
    parts.extend(probes[ids][1] for ids in sorted(probes))
    rows = check_boxes("\n".join(parts) + board_text[match.start():])
    found = {}
    for v in rows:
        ids = tuple(sorted(i["uuid"] for i in v["items"]))
        if ids not in probes:
            continue
        _, _, track, box, severity = probes[ids]
        found[ids] = (ids not in found and v["type"] == "shorting_items"
                      and v.get("excluded", False) is False and v["severity"] == severity
                      and v["items"] in ([track, box], [box, track]))
    return {ids for ids, ok in found.items() if ok}


def clearances_after_short_limit(kicad, ours, k, o, board_text, check_boxes=None):
    """KiCad 10.0.9 can fall through to clearance in testPadAgainstItem
    and testSingleLayerItemAgainstItem. Require all 199 short pairs and independent evidence
    of the same contact. Keep the additional shorts in the capped count."""
    if (sum(v["type"] == "shorting_items" for v in kicad["violations"]) != KICAD_LIMIT
            or sum(t == "shorting_items" for t, _ in k & o) != KICAD_LIMIT):
        return set()
    beyond = o - k
    candidates = {ids for t, ids in k - o if t == "clearance" and ("shorting_items", ids) in beyond}
    if not candidates or not board_text:
        return set()
    identities, names = board_pads(board_text)

    def unique_pairs(report, kind):
        pairs = {}
        for v in report["violations"]:
            if v["type"] == kind:
                ids = tuple(sorted(i["uuid"] for i in v["items"]))
                if ids in candidates:
                    pairs[ids] = v if ids not in pairs else None
        return pairs

    shorts = unique_pairs(ours, "shorting_items")
    clearances = unique_pairs(kicad, "clearance")
    verified = set()
    probes = {}
    box_index = None
    matched = {ids for kind, ids in k & o if kind == "shorting_items"}
    counts = Counter(tuple(sorted(i["uuid"] for i in v["items"])) for v in ours["violations"]
                     if v["type"] == "shorting_items")
    ks, hs = severities(kicad), severities(ours)
    cap_ok = all(len(ids) == len(set(ids)) == 2 and counts[ids] == 1
                 and ks["shorting_items", ids] == hs["shorting_items", ids] for ids in matched)
    cap_ok = cap_ok and all(v.get("excluded", False) is False and v["severity"] in SEVERITY_RANK
                            for report in (kicad, ours) for v in report["violations"]
                            if v["type"] == "shorting_items"
                            and tuple(sorted(i["uuid"] for i in v["items"])) in matched)
    for ids in candidates:
        short, clearance = shorts[ids], clearances[ids]
        if len(ids) != 2 or ids[0] == ids[1] or not short or not clearance or short["severity"] != clearance["severity"]:
            continue
        if (type(short.get("actual")) not in (float, int) or short["actual"] != 0
                or type(short.get("gap")) not in (float, int) or not short["gap"] <= 0):
            continue
        pads = {i["uuid"]: i for i in short["items"] if i.get("kind") == "pad"}
        nets = {i.get("net") for i in pads.values()}
        # In KiCad 10.0.9 MessageTextFromValue prints nonzero distances
        # that would round to zero in scientific notation, even at 1 nm.
        m = re.fullmatch(r"Clearance violation \(.* clearance (\d+\.\d{4}|\d\.\d{3}e[+-]\d{2}) mm; actual 0\.0000 mm\)",
                         clearance.get("description", ""))
        # Half a unit in the last printed place. KiCad switches to scientific
        # notation for small distances, where 0.00005 mm is much too large.
        required = short.get("required", 0)
        if not m or type(required) not in (float, int) or not required > 0:
            continue
        shown = Decimal(m[1])
        if shown <= 0 or abs(shown - Decimal(str(required))) > Decimal(5).scaleb(shown.as_tuple().exponent - 1):
            continue
        if not pads and cap_ok:
            if box_index is None:
                box_index = box_contact_index(board_text)
            track = box_probe_track(short, clearance, names, *box_index)
            if track is not None:
                probes[ids] = track
            continue
        if len(nets) != 2 or not all(nets) or len({display_net(n) for n in nets}) != 2:
            continue
        if all(describes_pad(i.get("description", ""), pads[i["uuid"]], short.get("layer"),
                             identities.get(i["uuid"]), names)
               for i in clearance["items"]):
            verified.add(ids)
    return verified | confirmed_box_contacts(board_text, probes, check_boxes)


def repeated_text_limits(report, findings, severity):
    """KiCad can report both limits for the same text. Keep each occurrence.
    Both have the severity of the same resolved constraint."""
    seen = Counter()
    for v in report.get("violations", []):
        kind = v.get("type")
        if kind not in ("text_height", "text_thickness"):
            continue
        ids = tuple(i["uuid"] for i in v["items"])
        key = (kind, ids)
        if key not in findings:
            continue
        seen[key] += 1
        if seen[key] > 1:
            duplicate = (kind, ids + (str(seen[key]),))
            findings.add(duplicate)
            severity[duplicate] = severity[key]


def field_keys(report, scope, findings, severity, kicad):
    """KiCad omits some field witnesses and assigns random UUIDs to
    built-in fields absent from the file. Compare their counts for each
    rule and severity. Keep UUID matching for all other items."""
    groups = {}
    for v in report.get("violations", []):
        if v.get("type") != "items_not_allowed":
            continue
        if kicad:
            witness = kicad_field(v, scope)
            if witness is None:
                continue
            rule, field = witness
        else:
            uid = v["items"][0]["uuid"]
            field = ""
            if uid not in getattr(scope, "unmapped_fields", ()):
                _, slash, name = uid.rpartition("/")
                if not slash or name not in ("Reference", "Value", "Datasheet", "Description"):
                    continue
                if name in ("Reference", "Value"):
                    field = name
            rule = v["rule"]
            findings.discard(("items_not_allowed", (uid,)))
        groups.setdefault((rule, field), []).append(severity_label(v))
    for (rule, field), levels in groups.items():
        for i, level in enumerate(sorted(levels)):
            key = ("items_not_allowed", ("field", rule, field, str(i)))
            findings.add(key)
            severity[key] = level


def _via_spans_layer(via_layers, track_layer, copper_layers):
    if not via_layers or not track_layer or not copper_layers or track_layer not in copper_layers:
        return True
    if "*.Cu" in via_layers or track_layer in via_layers:
        return True
    indices = [copper_layers[name] for name in via_layers if name in copper_layers]
    if len(indices) >= 2:
        return min(indices) <= copper_layers[track_layer] <= max(indices)
    return False


def _eligible_via_centre(scope, track_uid, via_uid):
    t_geom = getattr(scope, "track_geom", None)
    v_geom = getattr(scope, "via_geom", None)
    if not t_geom or not v_geom or track_uid not in t_geom or via_uid not in v_geom:
        return True
    (ax, ay), (bx, by), t_layer, t_net = t_geom[track_uid]
    (vx, vy), widest_nm, via_layers, via_net = v_geom[via_uid]
    if not _via_spans_layer(via_layers, t_layer, getattr(scope, "copper_layers", {})):
        return False
    if (ax == vx and ay == vy) or (bx == vx and by == vy):
        return False
    # KiCad excludes a via when any connected track ends at its centre on the same layer.
    centered = getattr(scope, "centered_points", {}).get((t_layer, (vx, vy)), ())
    if any(n == via_net or n == t_net or n == 0 or via_net == 0 for n in centered):
        return False
    if widest_nm is None:
        return True
    r = widest_nm // 2
    r2 = r * r
    return ((ax - vx) ** 2 + (ay - vy) ** 2 <= r2) or ((bx - vx) ** 2 + (by - vy) ** 2 <= r2)


def same_track_other_via(kicad, ours, k, o, scope=None):
    """{KiCad's finding: hyperdrc's} for the track_not_centered_on_via findings of `k` and `o` that
    are for the same track but name different eligible vias in `scope`. Both reports give the track
    first, and have one finding of this type for each track."""
    tracks = getattr(scope, "tracks", None) if scope is not None else None
    vias = getattr(scope, "vias", None) if scope is not None else None

    def by_track(report, keys, check_witness=False):
        out, dup = {}, set()
        for v in report.get("violations", []):
            if v.get("type") != "track_not_centered_on_via":
                continue
            uu = [i.get("uuid", "") for i in v.get("items", [])]
            if len(uu) != 2:
                continue
            key = ("track_not_centered_on_via", tuple(sorted(uu)))
            if key not in keys:
                continue
            track_uid, via_uid = uu
            if scope is not None and (track_uid not in scope or via_uid not in scope):
                continue
            if tracks is not None and track_uid not in tracks:
                continue
            if vias is not None and via_uid not in vias:
                continue
            if check_witness and scope is not None and not _eligible_via_centre(scope, track_uid, via_uid):
                continue
            if track_uid in out:
                dup.add(track_uid)
            else:
                out[track_uid] = key
        for track_uid in dup:
            out.pop(track_uid, None)
        return out

    theirs, mine = by_track(kicad, k), by_track(ours, o, check_witness=True)
    return {key: mine[t] for t, key in theirs.items() if t in mine and mine[t] != key}


NO_UUID = "00000000-0000-0000-0000-000000000000"


def exclusions(ours):
    """Our findings of EDGE_TYPES as KiCad writes the exclusions in a project: type, position in
    nm, and the two items' uuids in order (PCB_MARKER::SerializeToString). KiCad's report has no
    position for a finding, but with these in the project it marks the findings that are the same
    in every field. Findings that already have a project exclusion are left alone."""
    out = []
    for v in ours.get("violations", []):
        if v.get("excluded") or v.get("exclusion_unconfirmed"):
            continue
        uu = [i.get("uuid", "") for i in v.get("items", [])]
        if v.get("type") in EDGE_TYPES and ((uu and uu[0]) or (v.get("type") == "invalid_outline" and not uu)):
            out.append("%s|%d|%d|%s|%s" % (v["type"], round(v["pos"][0] * 1e6), round(v["pos"][1] * 1e6),
                                           uu[0] if uu else NO_UUID, uu[1] if len(uu) > 1 else NO_UUID))
    return out


def _exclusion_pair(entry):
    raw = entry[0] if isinstance(entry, list) and entry else entry
    if not isinstance(raw, str):
        return None
    parts = raw.split("|")
    return (parts[0], frozenset((parts[3], parts[4]))) if len(parts) >= 5 else None


def exclude(project, ours, added=None):
    """Puts synthetic exclusions(ours) in the project file (made if there is none), skipping any
    finding whose (type, items) already has an exclusion in the project. Returns whether any
    synthetic exclusion was added; the file is then changed, so it must be a copy."""
    found = exclusions(ours)
    if not found:
        return False
    data = {"meta": {"filename": os.path.basename(project), "version": 3}}
    if os.path.exists(project):
        with open(project, encoding="utf-8") as f:
            data = json.load(f)
    settings = data.setdefault("board", {}).setdefault("design_settings", {})
    existing = list(settings.get("drc_exclusions") or [])
    existing_pairs = {p for e in existing if (p := _exclusion_pair(e)) is not None}
    new_entries = [e for e in found if e not in existing and _exclusion_pair(e) not in existing_pairs]
    if not new_entries:
        return False
    settings["drc_exclusions"] = existing + new_entries
    with open(project, "w", encoding="utf-8", newline="\n") as f:
        json.dump(data, f, indent=2)
    if added is not None:
        added.update(_exclusion_pair(e) for e in new_entries)
    return True


def zone_layers(board_text, wanted=None):
    """Return the enabled copper layers of each zone and the footprint zone IDs."""
    root = parse_sexpr(board_text)
    enabled = {row[1] for row in (child(root, "layers") or [])[1:]
               if isinstance(row, list) and len(row) >= 2 and row[1].endswith(".Cu")}
    outer = {"F.Cu", "B.Cu"}
    enabled = enabled or outer
    masks = {"*.Cu": enabled, "F&B.Cu": outer, "*In.Cu": enabled - outer}
    layers, footprint = {}, set()

    def add(zone, inside):
        uid = child(zone, "uuid") or child(zone, "tstamp")
        if not uid or len(uid) < 2:
            return
        key = item_id(uid)
        # Unrelated zones (including keepouts) cannot make a witness
        # ambiguous. Fail closed if an ID in the finding is duplicated.
        if wanted is not None and key not in wanted:
            return
        if key in layers:
            raise ValueError("duplicate zone identifier")
        if inside:
            footprint.add(key)
        selected = set()
        for field in ("layer", "layers"):
            for name in (child(zone, field) or [])[1:]:
                if isinstance(name, str):
                    selected.update(masks.get(name, {name}))
        layers[key] = selected & enabled

    for node in root[1:]:
        if isinstance(node, list) and node[:1] == ["zone"]:
            add(node, False)
        elif isinstance(node, list) and node and node[0] in ("footprint", "module"):
            for part in node:
                if isinstance(part, list) and part[:1] == ["zone"]:
                    add(part, True)
    return layers, footprint


def zone_intersect_keys(kicad, ours, scope, board_text):
    """KiCad can omit the layer and the ID of each zone inside a footprint.
    Reserve full pairs before matching a finding with one or both IDs missing."""
    kind = "zones_intersect"
    actual = [v for v in ours.get("violations", []) if v["type"] == kind]
    wanted = {i["uuid"] for v in actual for i in v["items"]}
    layers, footprint = zone_layers(board_text, wanted) if actual and board_text else ({}, set())
    os_, ks, pairs = {}, {}, {}
    for v in actual:
        ids = tuple(sorted(i["uuid"] for i in v["items"]))
        if len(ids) != 2 or ids[0] == ids[1]:
            raise ValueError("invalid zone intersection pair")
        layer = v.get("layer")
        if not layer or (board_text and any(layer not in layers.get(u, ()) for u in ids)):
            raise ValueError("zone intersection outside shared enabled layers")
        key = kind, ids + (layer,)
        if key in os_:
            raise ValueError("duplicate zone intersection on the same layer")
        os_[key] = severity_label(v)
        pairs.setdefault(ids, []).append(key)

    expected = {}
    for v in kicad.get("violations", []):
        if v.get("type") == kind:
            ids = tuple(sorted(i["uuid"] for i in v["items"]))
            if all(u in scope for u in ids):
                expected.setdefault(ids, []).append(severity_label(v))

    # Prefer equal severities regardless of marker order. Unmatched occurrences
    # stay visible even when KiCad supplies no identifiers.
    def match(ids, available):
        remaining = []
        for sev in expected.pop(ids, []):
            key = next((k for k in available if os_[k] == sev), None)
            if key is None:
                remaining.append(sev)
            else:
                available.remove(key)
                ks[key] = sev
        for i, sev in enumerate(remaining):
            key = available.pop() if available else (kind, ids + ("missing %d" % i,))
            ks[key] = sev

    partial = {}
    for ids, available in sorted(pairs.items()):
        match(ids, available)
        visible = tuple(u for u in ids if u not in footprint)
        if len(visible) < 2:
            partial.setdefault(visible, []).extend(available)
    for ids in list(expected):
        match(ids, partial.get(ids, []))
    return ks, os_


def connection_keys(kicad, ours, scope, board_text):
    """Match each neck once. KiCad prints at most two of the contributors,
    in hash table order. Compare the layer, rule and both printed distances."""
    kind = "connection_width"
    actual = [v for v in ours.get("violations", []) if v["type"] == kind]
    expected = [v for v in kicad.get("violations", []) if v["type"] == kind
                and all(i["uuid"] in scope for i in v["items"])]
    aliases = {}
    if board_text and (expected or actual):
        # Read the layer table only. A large board can have millions of fill points.
        depth, row, in_layers = 0, [], False
        for token in tokens(board_text):
            if token == "(":
                depth += 1
                row = []
            elif token == ")":
                if in_layers and depth == 3 and len(row) >= 4 and row[1].endswith(".Cu"):
                    aliases[row[1]] = row[3]
                depth -= 1
                if depth == 1 and in_layers:
                    break
            else:
                if depth == 2 and not row and token == "layers":
                    in_layers = True
                row.append(token[1] if isinstance(token, tuple) else token)
    # KiCad selects the first two items before it drops footprint zones
    # from the JSON report. It visits non-zone items before any zones.
    wanted = {i["uuid"] for v in actual for i in v["items"]}
    zones, footprint = zone_layers(board_text, wanted) if actual and board_text else ({}, set())
    os_, ks = {}, {}
    available = []
    for i, v in enumerate(actual):
        ids = tuple(sorted(item["uuid"] for item in v["items"]))
        if not ids or len(set(ids)) != len(ids) or not all(ids):
            raise ValueError("invalid connection width contributors")
        layer = aliases.get(v["layer"]) or v["layer"]
        key = kind, ids + (layer, str(v["actual"]), str(i))
        os_[key] = severity_label(v)
        visible = set(ids) - footprint
        nonzones = min(2, sum(u not in zones for u in ids))
        # Each selected footprint zone can hide one ID, but it cannot
        # take the place of a track, pad, via or graphic.
        minimum = min(2, len(ids)) - (len(ids) - len(visible))
        available.append((key, v, layer, visible, nonzones, minimum))

    def agrees(shown, value):
        d = Decimal(shown)
        return abs(d - Decimal(str(value))) <= Decimal(5).scaleb(d.as_tuple().exponent - 1)

    candidates = []
    missing = []
    for i, v in enumerate(expected):
        ids = tuple(sorted(item["uuid"] for item in v["items"]))
        m = re.search(r"\((board setup constraints|rule '.*') minimum connection width ([0-9.eE+-]+) mm; "
                      r"actual ([0-9.eE+-]+) mm\) \((.+)\)$", v.get("description", ""))
        if not m or len(ids) > 2 or len(set(ids)) != len(ids):
            raise ValueError("cannot read KiCad connection width")
        rule = m[1][6:-1] if m[1].startswith("rule '") else m[1]
        shown = sum(u not in zones for u in ids)
        candidates.append([j for j, (_, a, layer, items, nonzones, minimum) in enumerate(available)
                           if layer == m[4] and shown == nonzones and len(ids) >= minimum and items.issuperset(ids)
                           and a["rule"] == rule and agrees(m[2], a["required"]) and agrees(m[3], a["actual"])])
        missing.append((kind, ids + (m[4], m[3], "KiCad " + str(i))))

    # Two necks can have the same printed width and two common items. Reassign
    # an earlier match if it took the only candidate for a later finding.
    owner = {}

    def assign(i, seen, same_severity):
        for j in candidates[i]:
            if j in seen or (same_severity and severity_label(expected[i]) != severity_label(available[j][1])):
                continue
            seen.add(j)
            if j not in owner or assign(owner[j], seen, same_severity):
                owner[j] = i
                return True
        return False

    for same_severity in (True, False):
        for i in sorted(set(range(len(expected))) - set(owner.values())):
            assign(i, set(), same_severity)
    matched = {i: available[j][0] for j, i in owner.items()}
    for i, v in enumerate(expected):
        ks[matched.get(i, missing[i])] = severity_label(v)
    return ks, os_


def mask_witnesses(kicad, ours, findings, severity, ours_severity):
    """KiCad 10.0.9 RC_ITEM::GetJsonViolation writes only the first two IDs.
    A simple opening has three. Worker order decides which exposed item is
    visible in JSON. Match each occurrence to one triple with that opening
    and that witness. Keep unmatched occurrences and their severities."""
    kind = "solder_mask_bridge"
    choices = {}
    for v in ours.get("violations", []):
        if v["type"] == kind and len(v["items"]) == 3:
            opening, a, b = (i["uuid"] for i in v["items"])
            triple = (kind, tuple(sorted((opening, a, b))))
            for item in (a, b):
                choices.setdefault((opening, item), []).append(triple)
    if not choices:
        return
    rows = []
    for v in kicad.get("violations", []):
        if v.get("type") != kind:
            continue
        ids = tuple(i["uuid"] for i in v["items"])
        key = (kind, tuple(sorted(ids)))
        if ids in choices and key in findings:
            rows.append((key, severity_label(v), choices[ids]))
    # Start with free exact matches. Then take the cheapest augmenting path
    # from any unmatched row. Each new label mismatch costs one, and replacing
    # a mismatched assignment refunds one. This maximises the number matched
    # first, then minimises severity differences even when reassignment is needed.
    keys, owner = {}, {}
    for i, (key, label, candidates) in enumerate(rows):
        findings.discard(key)
        for triple in candidates:
            if triple not in owner and ours_severity[triple] == label:
                keys[i], owner[triple] = triple, i
                break
    while len(keys) < len(rows):
        cost = {i: 0 for i in range(len(rows)) if i not in keys}
        queue = deque(cost)
        previous = {}
        best = None
        while queue:
            i = queue.popleft()
            for triple in rows[i][2]:
                label = ours_severity[triple]
                total = cost[i] + (rows[i][1] != label)
                j = owner.get(triple)
                if j is None:
                    if best is None or total < best[0]:
                        best = total, i, triple
                else:
                    total -= rows[j][1] != label
                    if j not in cost or total < cost[j]:
                        cost[j], previous[j] = total, i
                        queue.append(j)
        if best is None:
            break
        _, i, triple = best
        while i in keys:
            owner[triple] = i
            keys[i], triple = triple, keys[i]
            i = previous[i]
        keys[i], owner[triple] = triple, i
    for i, (key, level, _) in enumerate(rows):
        result = keys.get(i, key)
        if result in findings:
            result = (kind, result[1] + (str(i),))
        findings.add(result)
        severity[result] = level


def compare_reports(kicad, ours, scope, creepage=True, board_text=None, given=None, synthetic_exclusions=None, check_boxes=None):
    """compare() of a KiCad report and a hyperdrc report of the same board, whose checked items
    are `scope` (checked_uuids of the board's text). creepage=False: KiCad didn't check it, so
    hyperdrc's creepage findings are counted apart (creepage_unchecked), not as extra.
    given: the hyperdrc report KiCad ran with the exclusions of (exclude()), when it did: a finding
    about the outline in it must also be at the same place."""
    if "included_severities" in ours and sum(ours["severity_counts"].values()) != sum(ours["counts"].values()):
        raise ValueError("KiCad comparison needs all HyperDRC findings. Remove the --severity options.")
    edge_roles = edge_clearance_roles(board_text) if board_text is not None else None
    ours = name_kicads_end(kicad, ours)
    k = kicad_findings(kicad, scope, edge_roles=edge_roles)
    o = hyperdrc_findings(ours, edge_roles=edge_roles)
    ksev = severities(kicad, edge_roles=edge_roles, is_kicad=True)
    osev = severities(ours, edge_roles=edge_roles, is_kicad=False)
    field_keys(kicad, scope, k, ksev, True)
    field_keys(ours, scope, o, osev, False)
    mask_witnesses(kicad, ours, k, ksev, osev)
    repeated_text_limits(kicad, k, ksev)
    repeated_text_limits(ours, o, osev)
    for make_keys in (angle_keys, sliver_keys, length_keys, skew_keys, via_count_keys, gap_keys, uncoupled_keys, profile_keys, unconnected_keys, zone_keys):
        left, right = make_keys(kicad, ours, scope)
        k.update(left)
        o.update(right)
        ksev.update(left)
        osev.update(right)
    nk, no = connection_keys(kicad, ours, scope, board_text)
    k.update(nk)
    o.update(no)
    ksev.update(nk)
    osev.update(no)
    zk, zo = zone_intersect_keys(kicad, ours, scope, board_text)
    k.update(zk)
    o.update(zo)
    ksev.update(zk)
    osev.update(zo)
    other_via = same_track_other_via(kicad, ours, k, o, scope)
    for theirs, mine in other_via.items():
        k.remove(theirs)
        k.add(mine)
        ksev[mine] = ksev[theirs]
    uncertain_paths = set()
    ka, oa = assertion_keys(kicad, scope), assertion_keys(ours)
    k.update(ka)
    o.update(oa)
    ksev.update(ka)
    osev.update(oa)
    dk, do, dks, dos = disabled_keys(kicad, ours)
    k |= dk
    o |= do
    ksev.update(dks)
    osev.update(dos)
    renamed = fieldless_texts(kicad, ours, given, synthetic_exclusions)
    if given:
        # One of ours that KiCad found at another place is no match: missed and extra.
        compared = placed(given, synthetic_exclusions) & o
        for key, v in count_keys(kicad.get("violations", [])):
            now = renamed.get(key, key)
            if key in k and now in compared and not v.get("excluded"):
                renamed[key] = (now[0], now[1] + ("elsewhere",))
    for old, new in renamed.items():
        k.remove(old)
        ksev[new] = ksev.pop(old)
    k.update(renamed.values())
    if given:
        # exclude() added synthetic outline exclusions only for KiCad's position check.
        given_edge = {key for key, v in count_keys(given.get("violations", [])) if _is_synthetic_edge(v, synthetic_exclusions)}
        for key in given_edge & k & o:
            if ksev.get(key) == (osev.get(key) or "") + " (excluded)":
                ksev[key] = osev[key]
    for kind in VARIABLE_TYPES:
        ka, oa = variable_keys(kind, kicad, ours, scope)
        k.update(ka)
        o.update(oa)
        ksev.update(ka)
        osev.update(oa)
    if creepage:
        ck, co, cks, cos = creepage_keys(kicad_creepage(kicad, scope), hyperdrc_creepage(ours, with_status=True))
        k |= ck
        o |= co
        ksev.update(cks)
        for key, (severity, uncertain) in cos.items():
            osev[key] = severity
            if uncertain:
                uncertain_paths.add(key)
    kp, op = parity_keys(kicad_parity(kicad)), parity_keys(hyperdrc_parity(ours))
    k |= set(kp)
    o |= set(op)
    ksev.update(kp)
    osev.update(op)
    unconfirmed = match_exclusions(kicad, ours, {f: ksev.get(f) for f in k}, osev, uncertain_paths, edge_roles)
    capped = kicad_capped(kicad)
    fallback = clearances_after_short_limit(kicad, ours, k, o, board_text, check_boxes) if "shorting_items" in capped else set()
    k.difference_update(("clearance", ids) for ids in fallback)
    result = compare(k, o, capped, ksev, osev, overlaps(ours), capped_graphic_shorts(ours, capped))
    result["other_via"] = len(other_via)
    result["excluded"] = sum(" (excluded)" in (ksev.get(f) or "") for f in k & o) - unconfirmed
    result["exclusion_unconfirmed"] = unconfirmed
    if fallback:
        result["clearances_after_short_limit"] = sorted(fallback)
    if not creepage:
        result["creepage_unchecked"] = len(hyperdrc_creepage(ours))
    return result


def check_extras(rows, allowed):
    """Boards with more extra findings than `allowed` lets them have, as messages; plus notes for
    boards that now have fewer (their entry can be lowered)."""
    errors, notes = [], []
    for r in rows:
        c = r.get("compare")
        if not c:
            continue
        limit = allowed.get(r["board"], 0)
        if c["extra"] > limit:
            errors.append("%s: %d extra findings (allowed %d)" % (r["board"], c["extra"], limit))
        elif c["extra"] < limit:
            notes.append("%s: %d extra findings, fewer than the %d allowed: lower its entry" % (
                r["board"], c["extra"], limit))
    return errors, notes


def table(rows):
    lines = ["| Board | hyperdrc (s) | KiCad DRC (s) | Speed-up | Both | Missed | Extra | Beyond KiCad's limit | "
             "Overlaps KiCad misses | hyperdrc peak RSS (MB) |",
             "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|"]
    for r in rows:
        if "error" in r:
            lines.append("| %s | error: %s | | | | | | | | - |" % (r["board"], r["error"]))
            continue
        k = r.get("kicad_s")
        c = r.get("compare")
        peak = r.get("hyperdrc_peak_rss_bytes")
        lines.append("| %s | %.3f | %s | %s | %s | %s | %s | %s | %s | %s |" % (
            r["board"], r["hyperdrc_s"], "%.2f" % k if k is not None else "-",
            "%.0fx" % (k / r["hyperdrc_s"]) if k is not None and r["hyperdrc_s"] > 0 else "-",
            c["both"] if c else "-", c["missed"] if c else "-", c["extra"] if c else "-",
            c.get("capped", 0) if c else "-", c.get("overlap", 0) if c else "-",
            "%.2f" % (peak / 1e6) if peak is not None else "-"))
    for r in rows:
        c = r.get("compare") or {}
        if c.get("excluded") or c.get("exclusion_unconfirmed"):
            text = "\n%s: %d matched findings are excluded in the project." % (r["board"], c.get("excluded", 0))
            if c.get("exclusion_unconfirmed"):
                text += (" KiCad excludes %d more, which HyperDRC still counts because it can't confirm the "
                         "position of KiCad's marker." % c["exclusion_unconfirmed"])
            lines.append(text)
        pairs = c.get("clearances_after_short_limit")
        if pairs:
            lines.append("\n%s: KiCad reported %d contacts as clearances after its short limit. "
                         "They are included in the count beyond the limit." % (r["board"], len(pairs)))
    return "\n".join(lines)


def main(argv=None, runner=subprocess.run):
    if argv is None:
        argv = sys.argv[1:]
    extra = []
    if "--" in argv:
        i = argv.index("--")
        argv, extra = argv[:i], argv[i + 1:]
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("boards", nargs="*")
    ap.add_argument("--hyperdrc", required=True, help="the hyperdrc binary")
    ap.add_argument("--demos", action="store_true", help="add KiCad's bundled demo boards")
    ap.add_argument("--out", default="bench-out", help="folder for the reports (default bench-out)")
    ap.add_argument("--json", help="write the results here too")
    ap.add_argument("--no-kicad", action="store_true", help="time hyperdrc only")
    ap.add_argument("--no-creepage", action="store_true",
                    help="run both checkers without the creepage constraints of the custom rules")
    ap.add_argument("--max-peak-rss-mb", type=int, help="fail if any hyperdrc peak exceeds this many MB or is unavailable")
    ap.add_argument("--max-missed", type=int, help="exit 1 if more than this many KiCad findings are missed")
    ap.add_argument("--max-extra", type=int, help="exit 1 if the boards have more than this many extra findings in all")
    ap.add_argument("--max-severity-diff", type=int, help="exit 1 if more than this many matched findings differ in severity")
    ap.add_argument("--expected-extras", help='JSON {"boards": {board: allowed extra findings}}; exit 1 if a board has more')
    ap.add_argument("--kicad-reports", help="use the KiCad reports in this folder (<board>.kicad.json) "
                                            "instead of running kicad-cli")
    a = ap.parse_args(argv)
    if a.max_peak_rss_mb is not None and a.max_peak_rss_mb < 0:
        ap.error("--max-peak-rss-mb must be nonnegative")
    boards = list(a.boards) + (demo_boards() if a.demos else [])
    if not boards:
        ap.error("no boards (give some, or --demos with KiCad's demos installed)")
    cli = None if a.no_kicad or a.kicad_reports else find_kicad_cli()
    if not a.no_kicad and not a.kicad_reports and not cli:
        ap.error("kicad-cli not found: put it on the PATH, set KICAD_CLI, or pass --no-kicad")
    allowed = load_allowed(a.expected_extras) if a.expected_extras else {}
    os.makedirs(a.out, exist_ok=True)
    rows = []
    for b in boards:
        try:
            rows.append(bench_board(b, a.hyperdrc, a.out, cli, extra, runner, a.no_creepage, a.kicad_reports))
        except (OSError, RuntimeError, ValueError) as e:
            rows.append({"board": os.path.splitext(os.path.basename(b))[0], "path": b, "error": str(e)})
    print(table(rows))
    exported = [r["netlist_s"] for r in rows if "netlist_s" in r]
    if exported:
        print()
        print("Schematic parity: checked on %d board(s). kicad-cli took %.1f s in all to write their netlists, "
              "which the hyperdrc times don't include." % (len(exported), sum(exported)))
    if any(r.get("ledger") for r in rows):
        print()
        print("What KiCad finds that HyperDRC doesn't check:")
        print()
        print(ledger_table(rows))
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump({"rows": rows}, f, indent=2)
    if any("error" in r for r in rows):
        return 1
    rc = 0
    if a.max_peak_rss_mb is not None:
        for row in rows:
            peak = row["hyperdrc_peak_rss_bytes"]
            if peak is None or peak > a.max_peak_rss_mb * 1_000_000:
                value = "unavailable" if peak is None else "%d bytes" % peak
                print("%s: hyperdrc peak RSS %s (limit %d MB)" % (row["board"], value, a.max_peak_rss_mb), file=sys.stderr)
                rc = 1
    missed = sum(r["compare"]["missed"] for r in rows if r.get("compare"))
    if a.max_missed is not None and missed > a.max_missed:
        print("missed %d KiCad findings (allowed %d)" % (missed, a.max_missed), file=sys.stderr)
        rc = 1
    extra_found = sum(r["compare"]["extra"] for r in rows if r.get("compare"))
    if a.max_extra is not None and extra_found > a.max_extra:
        print("%d extra findings (allowed %d)" % (extra_found, a.max_extra), file=sys.stderr)
        rc = 1
    severity_diff = sum(r["compare"]["severity_diff"] for r in rows if r.get("compare"))
    if a.max_severity_diff is not None and severity_diff > a.max_severity_diff:
        print("severity differences: %d (allowed %d)" % (severity_diff, a.max_severity_diff), file=sys.stderr)
        rc = 1
    if a.expected_extras:
        errors, notes = check_extras(rows, allowed)
        for n in notes:
            print("note: " + n, file=sys.stderr)
        for e in errors:
            print(e, file=sys.stderr)
        if errors:
            rc = 1
    return rc


if __name__ == "__main__":
    sys.exit(main())
