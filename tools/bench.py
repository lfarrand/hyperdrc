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
(silkscreen, library checks, ...). The comparison includes only the types and board items
that HyperDRC checks. It matches findings by type and UUIDs. UUID case has no effect. The findings
about a pad or footprint definition use the item and KiCad's message. Findings about a net tie's
drawn copper use the first two items. The comparison counts repeated findings.
  both      found by both
  missed    found by KiCad only (hyperdrc should have found it)
  extra     found by hyperdrc only (a false positive, or a KiCad finding we failed to match)
  capped    found by hyperdrc only, of a type KiCad stopped reporting: KiCad reports at most
            199 findings of each type (499 clearance findings), so beyond that its report can't
            confirm or refute ours. After 199 matching shorts, KiCad can report additional
            touching or overlapping pads as zero-gap clearances. The table counts these pairs and
            the JSON lists their UUIDs in clearances_after_short_limit. Each pair stays
            in the capped count. It adds no exact match.
  overlap   found by hyperdrc only: copper of two tracks, arcs or vias of different nets that
            overlaps (a negative gap in hyperdrc's report; or a hole cutting into it), which
            KiCad 10.0.8 doesn't report (exact touching it does; tests/kicad/arc_touch and
            via_over_via reproduce it). Not counted as extra.
Matched findings whose severities differ are counted too (severity_diff). The input boards are
never modified. Needs kicad-cli on the PATH (or $KICAD_CLI) unless --no-kicad is given, or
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
read; and every unconnected item) goes into the board's ledger: counts by type and severity, in
the JSON (`ledger`) and as the table "What KiCad finds that HyperDRC doesn't check", grouped by
family. A type whose count reached KiCad's per-type limit is marked: its count is a floor.
hyperdrc runs with --timing, and its stage times go into the JSON (`hyperdrc_timing`).
On Linux and macOS, the table shows the peak resident set size of each hyperdrc process
in decimal MB. The JSON gives bytes (`hyperdrc_peak_rss_bytes`). A dash or JSON null
means the measurement is unavailable. With --max-peak-rss-mb, a missing measurement
or a peak above the limit fails the run.

Creepage: hyperdrc runs with --creepage-kicad (KiCad's model of it), and findings are matched
tie-aware: by rule, net pair and distance (within CREEPAGE_TOL_MM), because for equal paths
KiCad's witness items vary from run to run. Within a rule and pair, distances are paired in
ascending order (as many as can be); the rest are missed or extra.

Assertions: each rule reports an item that fails it, so assertion_failure findings are matched
by rule and item, and a second one of the same rule and item has a number.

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
from collections import Counter
import json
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
TYPES = ["clearance", "shorting_items", "tracks_crossing", "hole_clearance", "hole_to_hole", "holes_co_located",
         "copper_edge_clearance", "track_width", "via_diameter", "drill_out_of_range", "microvia_drill_out_of_range",
         "annular_width", "items_not_allowed", "creepage", "track_angle", "track_segment_length",
         "assertion_failure", "item_on_disabled_layer", "invalid_outline", "text_on_edge_cuts",
         "padstack", "padstack_invalid", "through_hole_pad_without_hole", "footprint",
         "footprint_type_mismatch"] + PARITY_TYPES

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
# Board scan: which items does hyperdrc check? (A small S-expression reader; KiCad escapes
# quotes and backslashes in strings.)

TOKEN = re.compile(r'\(|\)|"(?:\\.|[^"\\])*"?|[^\s()"]+')
UNESCAPE = re.compile(r"\\(.)", re.S)


# KiCad 9 wrote these without their '(' in some files: "(curved_edges no)filter_ratio 0.9)".
# KiCad reads them all the same (parseTEARDROP_PARAMETERS), and so does HyperDRC.
TEARDROP_VALUES = {"best_length_ratio", "max_length", "best_width_ratio", "max_width", "curve_points", "filter_ratio"}


def tokens(text):
    """'(' and ')', ("str", value) for quoted strings (KiCad escapes undone), atoms as str."""
    last = None
    for m in TOKEN.finditer(text):
        t = m.group()
        if last == ")" and t in TEARDROP_VALUES:
            yield "("
        last = t
        if t[0] == '"':
            yield ("str", UNESCAPE.sub(r"\1", t[1:-1] if len(t) > 1 and t.endswith('"') else t[1:]))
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
    findings about the outline can name (text, and curves, which edge distances skip)."""

    def __init__(self, items=(), edge=()):
        super().__init__(items)
        self.edge = set(edge)

    def covers(self, finding_type, uuids):
        edge = self.edge if finding_type in EDGE_TYPES else ()
        return all(u in self or u in edge for u in uuids)


CHECKED = {"segment", "arc", "via", "gr_line", "gr_arc", "gr_circle", "gr_rect", "gr_poly", "zone"}
FOOTPRINT_CHECKED = {"pad", "zone", "fp_line", "fp_arc", "fp_circle", "fp_rect", "fp_poly"}
# Checked only by the outline tests, when on Edge.Cuts.
EDGE_CHECKED = {"gr_curve", "gr_text", "gr_text_box", "dimension", "table", "barcode"}
FOOTPRINT_EDGE_CHECKED = {"fp_curve", "fp_text", "fp_text_box", "property", "dimension"}


def checked_uuids(board_text):
    """uuids of the items hyperdrc checks: top-level tracks, arcs, vias, zones and Edge.Cuts
    graphics, footprints (keepouts, type and net-tie groups), and the pads, zones and Edge.Cuts
    graphics of footprints; in `edge`, the curves and text on Edge.Cuts of both (see Scope)."""
    footprint_heads = {"footprint", "module"}
    out = Scope()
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
                    finish_item(node, out)
                    stack = None
                else:
                    stack[-1].append(node)
            heads.pop()
            continue
        value = t[1] if isinstance(t, tuple) else t
        if (stack is None and len(heads) == 3 and heads[1] in footprint_heads
                and heads[2] in ("uuid", "tstamp")):
            out.add(item_id((heads[2], value)))  # the footprint's own uuid
            continue
        if heads and heads[-1] is None:
            heads[-1] = value if isinstance(t, str) else ""
            d = len(heads)
            if stack is None and isinstance(t, str) and (
                    (d == 2 and (t in CHECKED or t in EDGE_CHECKED)) or
                    (d == 3 and heads[1] in footprint_heads and (t in FOOTPRINT_CHECKED or t in FOOTPRINT_EDGE_CHECKED))):
                stack = [[t]]
                want = d
                continue
        if stack is not None:
            stack[-1].append(value)
    return out


def finish_item(item, out):
    head = item[0]
    edge = head in EDGE_CHECKED or head in FOOTPRINT_EDGE_CHECKED
    if head == "dimension":
        # KiCad's dimension is its own text: the layer and uuid read last are the ones it has.
        flat = [c for part in item[1:] if isinstance(part, list)
                for c in (part[1:] if part and part[0] == "gr_text" else [part]) if isinstance(c, list)]
        item = [head] + flat[::-1]
    if edge or head.startswith("gr_") or head.startswith("fp_"):
        layer = child(item, "layer")
        if not layer or len(layer) < 2 or layer[1] != "Edge.Cuts":
            return
    u = child(item, "uuid") or child(item, "tstamp")
    if u and len(u) > 1:
        (out.edge if edge else out).add(item_id(u))


# ---------------------------------------------------------------------------------------------
# Reports

# A missing item can put a finding outside checked_uuids and hide a miss.
KICAD_UUID = re.compile(r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}", re.IGNORECASE)
KICAD_5_TIME = re.compile(r"[0-9a-f]{1,8}", re.IGNORECASE)
PAIR_TYPES = {"clearance", "shorting_items", "tracks_crossing", "hole_clearance",
              "hole_to_hole", "holes_co_located", "copper_edge_clearance", "creepage", "track_angle"}


def canonical_uuid(value):
    """KiCad writes UUIDs in lower case. Preserve other identifiers."""
    return value.lower() if KICAD_UUID.fullmatch(value) else value


def item_id(field):
    """The id KiCad gives an item, from its (uuid x) or (tstamp x). KiCad 5 wrote a time, which
    KiCad puts in the last 8 digits (KIID::KIID)."""
    if field[0] == "tstamp" and KICAD_5_TIME.fullmatch(field[1]):
        return "00000000-0000-0000-0000-" + field[1].lower().zfill(12)
    return canonical_uuid(field[1])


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
                # KiCad gives no item for an assertion that fails on a footprint's zone or on one
                # of its fields other than Reference and Value (BOARD::FillItemMap).
                expected_items = 0 if kind == "missing_footprint" else 2 if kind in PAIR_TYPES or kind == "duplicate_footprints" else 1
                ok_edge = (kind == "invalid_outline" and 1 <= len(items) <= 2) or (kind == "text_on_edge_cuts" and len(items) <= 1)
                if (kind in TYPES and len(items) != expected_items and not ok_edge
                        and not (kind in ("assertion_failure", DISABLED) and not items)):
                    raise ValueError("%s has the wrong item count at %s[%d]" % (path, key, i))
                if any(not KICAD_UUID.fullmatch(item["uuid"]) for item in items):
                    raise ValueError("%s has an invalid UUID at %s[%d]" % (path, key, i))
            for item in finding["items"]:
                item["uuid"] = canonical_uuid(item["uuid"])
    return report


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


def keyed(report):
    """[(key, violation)] for every violation in a report (KiCad's or hyperdrc's). The key is
    (type, uuids), with three exceptions. A pad or footprint definition uses the item and the
    message. A net-tie short has its first two items (KiCad's JSON gives no more) after the
    words "net tie". Equal keys of DEFINITION_TYPES, net-tie shorts and EDGE_TYPES are numbered:
    "#2" and so on."""
    out, seen = [], {}
    for v in report.get("violations", []):
        t, uu = v.get("type"), [i.get("uuid", "") for i in v.get("items", [])]
        if t in DEFINITION_TYPES:
            key = tuple(uu) + (definition_message(v),)
        elif net_tie_short(v):
            key = ("net tie",) + tuple(sorted(uu[:2]))
        elif t in EDGE_TYPES:
            key = finding_uuids(v)
        else:
            out.append(((t, finding_uuids(v)), v))
            continue
        n = seen[(t, key)] = seen.get((t, key), 0) + 1
        out.append(((t, key if n == 1 else key + ("#%d" % n,)), v))
    return out


def count_keys(violations):
    return keyed({"violations": violations})


def in_scope(v, scope):
    """Whether hyperdrc checks what this KiCad finding is about. KiCad names no item for a text on
    Edge.Cuts that is a footprint's own field (BOARD::FillItemMap has only the reference and the
    value): those are matched by number (fieldless_texts). For a net tie the pads must be in
    `scope`, and the graphic can be anything that is not text."""
    t, uu = v.get("type"), finding_uuids(v)
    if t == DISABLED:
        return True
    if t not in TYPES:
        return False
    if uu == (BOARD_ITEM,) or (t == "text_on_edge_cuts" and not uu):
        return True
    if net_tie_short(v):
        items = v.get("items", [])
        return (bool(items) and items[-1].get("uuid", "") in scope
                and not re.match(r"(Footprint )?[Tt]ext|PCB [Tt]ext", items[0].get("description", "")))
    return bool(uu) and (scope.covers(t, uu) if isinstance(scope, Scope) else all(u in scope for u in uu))


def kicad_findings(report, scope):
    """Set of finding keys (keyed) from a kicad-cli JSON report, limited to hyperdrc's types
    and to violations whose items are all in `scope`. Creepage, track angles, assertions and items
    on disabled layers are matched apart."""
    return {k for k, v in keyed(report)
            if k[0] not in ("creepage", "track_angle", "assertion_failure", DISABLED) and in_scope(v, scope)}


FIELD_TEXT = re.compile(r": (?:property|fp_text) \(line \d+\)$")
LEGACY_TEXT = re.compile(r": fp_text \(line \d+\)$")


def fieldless_texts(kicad, report, given=None):
    """KiCad's text_on_edge_cuts findings that name no item, given the keys of our findings about
    footprint texts that it doesn't name, as many as there are: {key: new key}. The findings KiCad
    could exclude (placed(given)) take the ones it did."""
    known = placed(given)
    k = kicad_findings(kicad, Scope())
    nameless = sorted((not v.get("excluded"), key) for key, v in count_keys(kicad.get("violations", []))
                      if key in k and key[0] == "text_on_edge_cuts" and (not key[1] or key[1][0].startswith("#")))
    named = {key for key, _ in count_keys(kicad.get("violations", []))}
    free = sorted((key not in known, key) for key, v in count_keys(report.get("violations", []))
                  if key[0] == "text_on_edge_cuts" and key not in named and FIELD_TEXT.search(v.get("description", "")))
    return {old: new for (_, old), (_, new) in zip(nameless, free)}


def placed(given):
    """The keys of the findings of `given` (a hyperdrc report made into exclusions, or None) that
    KiCad can exclude. Not those of a hidden fp_text: KiCad makes it a field with a new uuid in
    each run (and saves that one), so its position can't be compared."""
    return {key for key, v in count_keys((given or {}).get("violations", []))
            if key[0] in EDGE_TYPES and key[1] != (BOARD_ITEM,) and not LEGACY_TEXT.search(v.get("description", ""))}


# Families of KiCad violation types, for the ledger table (docs/PLAN.md, section 1.1). A type not
# listed here is shown under "Other".
FAMILIES = {
    "Library parity": ["lib_footprint_issues", "lib_footprint_mismatch"],
    "Silkscreen": ["silk_overlap", "silk_edge_clearance", "silk_over_copper"],
    "Connectivity": ["via_dangling", "unconnected_items", "track_dangling", "isolated_copper", "starved_thermal"],
    "Neck width": ["connection_width"],
    "Solder mask": ["solder_mask_bridge"],
    "Text": ["text_height", "text_thickness", "nonmirrored_text_on_back_layer", "mirrored_text_on_front_layer"],
    "Length and pairs": ["length_out_of_range", "diff_pair_gap_out_of_range", "diff_pair_uncoupled_length_too_long",
                         "skew_out_of_range", "too_many_vias"],
    "Courtyards": ["courtyards_overlap", "pth_inside_courtyard", "npth_inside_courtyard", "malformed_courtyard",
                   "missing_courtyard"],
    "Zone outlines": ["zones_intersect"],
}
FAMILY_OF = {t: f for f, ts in FAMILIES.items() for t in ts}

# The lists of findings in a kicad-cli JSON report. Unconnected items and schematic parity (only
# with --schematic-parity) are reported apart from the violations.
KICAD_LISTS = ["violations", "unconnected_items", "schematic_parity"]


def ledger(report, scope):
    """KiCad findings outside hyperdrc's scope: those of a type it doesn't check, with no items,
    or naming an item it doesn't read (the complement of kicad_findings), every unconnected item,
    and a schematic parity finding of a type it doesn't check. {"total": n, "by_type": {type: {severity: n}},
    "floor_types": [types whose count reached KiCad's limit: a floor]}."""
    by_type, counts = {}, {}
    for key in KICAD_LISTS:
        for v in report.get(key, []) or []:
            t = v.get("type") or ("unconnected_items" if key == "unconnected_items" else "unknown")
            counts[t] = counts.get(t, 0) + 1
            if key == "violations" and in_scope(v, scope):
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


def hyperdrc_findings(report):
    return {k for k, _ in keyed(report)
            if k[0] not in ("creepage", "track_angle", "assertion_failure", DISABLED) and k[0] not in PARITY_TYPES}


def kicad_parity(report):
    """[(type, uuids, message, severity)] for KiCad's schematic parity findings."""
    return [(v.get("type"), tuple(sorted(i.get("uuid", "") for i in v.get("items", []))), v.get("description", ""),
             v.get("severity")) for v in report.get("schematic_parity") or [] if v.get("type") in PARITY_TYPES]


def hyperdrc_parity(report):
    """The same for a hyperdrc report, which has them among the violations."""
    return [(v["type"], tuple(sorted(i.get("uuid", "") for i in v["items"])), v.get("message", ""), v.get("severity"))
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
    out, seen = {}, {}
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
        out["assertion_failure", uu + ("rule " + rule if n == 1 else "rule %s #%d" % (rule, n),)] = v.get("severity")
    return out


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
        ks[(DISABLED, uu)] = v.get("severity")
    for v in ours.get("violations", []):
        if v["type"] != DISABLED:
            continue
        key = (DISABLED, tuple(sorted(i.get("uuid", "") for i in v["items"])))
        slots = nameless.get(v.get("layer"))
        if (key not in ks and slots and len(v["items"]) == 1
                and v["items"][0].get("kind") in NAMELESS_KINDS
                and v["items"][0].get("kicad_unnamed") is True):
            key = slots.pop(0)
        os_[key] = v.get("severity")
    return set(ks), set(os_), ks, os_


# KiCad writes very small distances in exponent form ("actual 1.000e-06 mm").
KICAD_CREEPAGE = re.compile(r"\(rule '(.*)' creepage ([-+\d.eE]+) mm; actual ([-+\d.eE]+) mm\)")
NO_NET = "<no net>"


def kicad_creepage(report, scope):
    """[(nets, rule, distance mm, severity)] for KiCad's creepage findings whose items are in
    `scope`. Nets from the items' descriptions ("Track [HV] on F.Cu"; "<no net>", which is also an
    unplated pad's, described with no net). Raises
    RuntimeError for a finding whose description doesn't give its rule and distance."""
    out = []
    for v in report.get("violations", []):
        if v.get("type") != "creepage":
            continue
        items = v.get("items", [])
        if not items or not all(i.get("uuid", "") in scope for i in items):
            continue
        m = KICAD_CREEPAGE.search(v.get("description", ""))
        if not m:
            # A finding that can't be read must not drop out of the comparison unnoticed.
            raise RuntimeError("KiCad creepage finding not understood: %r" % v.get("description", ""))
        nets = []
        for i in items:
            d = i.get("description", "")
            n = re.search(r"\[([^\]]*)\]", d)
            # An unplated pad has no net, and KiCad names none ("NPTH pad of P1").
            nets.append(n.group(1) if n else ("<no net>" if d.startswith("NPTH pad") else "?"))
        out.append((tuple(sorted(nets)), m.group(1), float(m.group(3)), v.get("severity")))
    return out


def hyperdrc_creepage(report):
    """The same for a hyperdrc report."""
    return [(tuple(sorted(i.get("net") or NO_NET for i in v["items"])), v.get("rule", ""), float(v["actual"]), v.get("severity"))
            for v in report.get("violations", []) if v["type"] == "creepage"]


def creepage_keys(kicad, ours, tol=CREEPAGE_TOL_MM):
    """Finding keys for the two lists of creepage records, equal where they match: same rule and
    net pair, distances within `tol`. Returns (kicad keys, our keys, {key: kicad severity},
    {key: our severity}).

    Within a rule and net pair both lists are taken in ascending order of distance and paired
    as they come, which pairs as many as can be paired (taking the nearest first can leave two
    unpaired that an ordered pairing matches). Every finding has a key of its own: equal
    distances between the same nets under the same rule (two item pairs equally far apart) are
    numbered, and a pair shares its number.

    Where the two nets' copper touches or overlaps (a short, which both report as one), the
    distance is 0, and hyperdrc says 0. KiCad's graph over overlapping shapes gives some small
    number instead (0.0315 mm between two overlapping rounded pads, say), so one of our findings
    at exactly 0 that is left over pairs with a KiCad finding of the same rule and nets that is
    left over, whatever KiCad's distance."""
    groups = {}
    for side, recs in ((0, kicad), (1, ours)):
        for nets, rule, dist, sev in recs:
            groups.setdefault((nets, rule), ([], []))[side].append((dist, sev))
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
        touching = [j for j, (d2, _) in enumerate(oa) if not used[j] and d2 == 0]
        for i in range(len(ka)):
            if match[i] is None and touching:
                match[i] = touching.pop(0)
                used[match[i]] = True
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
            out.setdefault(key, Counter())[v["severity"]] += 1
        return out

    left, right = groups(kicad, True), groups(ours, False)
    ks, os_ = {}, {}
    for key in left.keys() | right.keys():
        a, b = left.get(key, Counter()), right.get(key, Counter())
        common = a & b
        for counts, result in ((a, ks), (b, os_)):
            values = sorted(common.elements()) + sorted((counts - common).elements())
            for n, severity in enumerate(values, 1):
                result[("track_angle", key + (str(n),))] = severity
    return ks, os_


SEVERITY_RANK = {"error": 2, "warning": 1}


def severities(report):
    """{finding key: severity} for every violation in a report (KiCad's or hyperdrc's). KiCad
    reports a pair one time for each layer, and a rule can make one layer a warning and a
    different layer an error. The highest severity is used, whatever the order of the findings."""
    out = {}
    for key, v in keyed(report):
        severity = v.get("severity")
        if key not in out or SEVERITY_RANK.get(severity, 0) > SEVERITY_RANK.get(out[key], 0):
            out[key] = severity
    return out


def kicad_capped(report):
    """Violation types KiCad stopped reporting because it hit its per-type limit. The limit
    counts every finding of the type, in scope or not."""
    counts = {}
    for v in (report.get("violations") or []) + (report.get("schematic_parity") or []):
        counts[v.get("type")] = counts.get(v.get("type"), 0) + 1
    return {t for t, n in counts.items() if n >= KICAD_LIMITS.get(t, KICAD_LIMIT)}


ROUTING_KINDS = {"track", "arc", "via"}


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


def compare(kicad, ours, capped=frozenset(), kicad_sev=None, our_sev=None, overlap=frozenset()):
    both, missed, extra = kicad & ours, kicad - ours, ours - kicad
    beyond = {f for f in extra if f[0] in capped}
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


def run_hyperdrc(binary, board, report, extra=(), runner=subprocess.run, *, metrics=None):
    fresh(report)
    cmd = [binary, "--input", board, "--report", report, "-q", "--all-track-errors", "--creepage-kicad", "--timing"] + list(extra)
    t0 = time.perf_counter()
    p, peak = run_measured(cmd, runner)
    secs = time.perf_counter() - t0
    if p.returncode not in (0, 2, 3) or not os.path.exists(report):
        raise RuntimeError("hyperdrc failed on %s: %s" % (board, (p.stderr or "no report").strip()))
    if metrics is not None:
        metrics["hyperdrc_peak_rss_bytes"] = peak
    return secs


def run_kicad(cli, board, report, runner=subprocess.run, extra=()):
    """kicad-cli's DRC of `board` into `report`; `extra` adds options (tools/parity_fuzz.py passes
    --refill-zones --save-board)."""
    fresh(report)
    original = sheet_tree(board) if "--schematic-parity" in extra else None
    t0 = time.perf_counter()
    p = runner([cli, "pcb", "drc", "--format", "json", "--units", "mm", "--severity-all", "--all-track-errors"]
               + list(extra) + ["--output", report, board], capture_output=True, text=True)
    secs = time.perf_counter() - t0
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
        krep = None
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
                exclude(os.path.splitext(target)[0] + ".kicad_pro", ours)
                given = ours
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
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if krep:
        kicad = read_report(krep, kicad_board=board)
        if kicad.get("schematic_parity") and not netlist:
            raise RuntimeError("missing netlist for schematic parity on %s" % name)
        with open(board, encoding="utf-8") as f:
            board_text = f.read()
        scope = checked_uuids(board_text)
        row["compare"] = compare_reports(kicad, ours, scope, creepage=not no_creepage, board_text=board_text, given=given)
        row["ledger"] = ledger(kicad, scope)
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
    names = {}
    for row in (child(board, "layers") or [])[1:]:
        if isinstance(row, list) and len(row) >= 3:
            label = row[3] if len(row) > 3 and isinstance(row[3], str) and row[3] else row[1]
            names[row[1]] = label if row[1] not in names else None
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


def clearances_after_short_limit(kicad, ours, k, o, board_text):
    """KiCad 10.0.9 testPadAgainstItem falls through to clearance when it can no
    longer report shorts. Require all 199 short pairs and independent evidence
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
    for ids in candidates:
        short, clearance = shorts[ids], clearances[ids]
        if not short or not clearance or short["severity"] != clearance["severity"]:
            continue
        if short.get("actual") != 0 or not short.get("gap", 1) <= 0:
            continue
        pads = {i["uuid"]: i for i in short["items"] if i.get("kind") == "pad"}
        nets = {i.get("net") for i in pads.values()}
        if len(nets) != 2 or not all(nets) or len({display_net(n) for n in nets}) != 2:
            continue
        m = re.fullmatch(r"Clearance violation \(.* clearance (\d+\.\d{4}|\d\.\d{3}e[+-]\d{2}) mm; actual 0\.0000 mm\)",
                         clearance.get("description", ""))
        # Half a unit in the last printed place. KiCad switches to scientific
        # notation for small distances, where 0.00005 mm is much too large.
        required = short.get("required", 0)
        if not m or not required > 0:
            continue
        shown = Decimal(m[1])
        if shown <= 0 or abs(shown - Decimal(str(required))) > Decimal(5).scaleb(shown.as_tuple().exponent - 1):
            continue
        if all(describes_pad(i.get("description", ""), pads[i["uuid"]], short.get("layer"),
                             identities.get(i["uuid"]), names)
               for i in clearance["items"]):
            verified.add(ids)
    return verified


NO_UUID = "00000000-0000-0000-0000-000000000000"


def exclusions(ours):
    """Our findings of EDGE_TYPES as KiCad writes the exclusions in a project: type, position in
    nm, and the two items' uuids in order (PCB_MARKER::SerializeToString). KiCad's report has no
    position for a finding, but with these in the project it marks the findings that are the same
    in every field."""
    out = []
    for v in ours.get("violations", []):
        uu = [i.get("uuid", "") for i in v.get("items", [])]
        if v.get("type") in EDGE_TYPES and uu and uu[0]:
            out.append("%s|%d|%d|%s|%s" % (v["type"], round(v["pos"][0] * 1e6), round(v["pos"][1] * 1e6), uu[0],
                                           uu[1] if len(uu) > 1 else NO_UUID))
    return out


def exclude(project, ours):
    """Puts exclusions(ours) in the project file (made if there is none). Returns whether there
    are any; the file is then changed, so it must be a copy."""
    found = exclusions(ours)
    if not found:
        return False
    data = {"meta": {"filename": os.path.basename(project), "version": 3}}
    if os.path.exists(project):
        with open(project, encoding="utf-8") as f:
            data = json.load(f)
    data.setdefault("board", {}).setdefault("design_settings", {})["drc_exclusions"] = found
    with open(project, "w", encoding="utf-8", newline="\n") as f:
        json.dump(data, f, indent=2)
    return True


def compare_reports(kicad, ours, scope, creepage=True, board_text=None, given=None):
    """compare() of a KiCad report and a hyperdrc report of the same board, whose checked items
    are `scope` (checked_uuids of the board's text). creepage=False: KiCad didn't check it, so
    hyperdrc's creepage findings are counted apart (creepage_unchecked), not as extra.
    given: the hyperdrc report KiCad ran with the exclusions of (exclude()), when it did: a finding
    about the outline in it must also be at the same place."""
    k, o = kicad_findings(kicad, scope), hyperdrc_findings(ours)
    ksev, osev = severities(kicad), severities(ours)
    ka, oa = angle_keys(kicad, ours, scope)
    ka.update(assertion_keys(kicad, scope))
    oa.update(assertion_keys(ours))
    k.update(ka)
    o.update(oa)
    ksev.update(ka)
    osev.update(oa)
    dk, do, dks, dos = disabled_keys(kicad, ours)
    k |= dk
    o |= do
    ksev.update(dks)
    osev.update(dos)
    renamed = fieldless_texts(kicad, ours, given)
    if given:
        # One of ours that KiCad found at another place is no match: missed and extra.
        compared = placed(given) & o
        for key, v in count_keys(kicad.get("violations", [])):
            now = renamed.get(key, key)
            if key in k and now in compared and not v.get("excluded"):
                renamed[key] = (now[0], now[1] + ("elsewhere",))
    for old, new in renamed.items():
        k.remove(old)
        ksev[new] = ksev.pop(old)
    k.update(renamed.values())
    if creepage:
        ck, co, cks, cos = creepage_keys(kicad_creepage(kicad, scope), hyperdrc_creepage(ours))
        k |= ck
        o |= co
        ksev.update(cks)
        osev.update(cos)
    kp, op = parity_keys(kicad_parity(kicad)), parity_keys(hyperdrc_parity(ours))
    k |= set(kp)
    o |= set(op)
    ksev.update(kp)
    osev.update(op)
    capped = kicad_capped(kicad)
    fallback = clearances_after_short_limit(kicad, ours, k, o, board_text) if "shorting_items" in capped else set()
    k.difference_update(("clearance", ids) for ids in fallback)
    result = compare(k, o, capped, ksev, osev, overlaps(ours))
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
        pairs = (r.get("compare") or {}).get("clearances_after_short_limit")
        if pairs:
            lines.append("\n%s: KiCad reported %d pad contacts as clearances after its short limit. "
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
