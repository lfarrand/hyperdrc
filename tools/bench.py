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
(connectivity, library checks, ...). The comparison includes only the types and board items
that HyperDRC checks. It matches findings by type and UUIDs. UUID case has no effect.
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

Every KiCad finding outside that scope (a type hyperdrc doesn't check, or an item it doesn't
read; and every unconnected item) goes into the board's ledger: counts by type and severity, in
the JSON (`ledger`) and as the table "What KiCad finds that HyperDRC doesn't check", grouped by
family. A type whose count reached KiCad's per-type limit is marked: its count is a floor.
hyperdrc runs with --timing, and its stage times go into the JSON (`hyperdrc_timing`).

Creepage: hyperdrc runs with --creepage-kicad (KiCad's model of it), and findings are matched
tie-aware: by rule, net pair and distance (within CREEPAGE_TOL_MM), because for equal paths
KiCad's witness items vary from run to run. Within a rule and pair, distances are paired in
ascending order (as many as can be); the rest are missed or extra.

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

# Use KiCad's names. Keep this list equal to the checked types in tools/kicad_types.json.
SILK_TYPES = ["silk_overlap", "silk_over_copper", "silk_edge_clearance"]
TEXT_TYPES = ["text_height", "text_thickness", "nonmirrored_text_on_back_layer", "mirrored_text_on_front_layer"]
TYPES = ["clearance", "shorting_items", "tracks_crossing", "hole_clearance", "hole_to_hole", "holes_co_located",
         "copper_edge_clearance", "track_width", "via_diameter", "drill_out_of_range", "microvia_drill_out_of_range",
         "annular_width", "items_not_allowed", "creepage", "track_angle", "track_segment_length",
         "solder_mask_bridge"] + TEXT_TYPES + SILK_TYPES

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


def tokens(text):
    """'(' and ')', ("str", value) for quoted strings (KiCad escapes undone), atoms as str."""
    for m in TOKEN.finditer(text):
        t = m.group()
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


CHECKED = {"segment", "arc", "via", "gr_line", "gr_arc", "gr_circle", "gr_rect", "gr_poly", "gr_curve", "zone",
           "gr_text", "gr_text_box", "dimension", "table"}
FOOTPRINT_CHECKED = {"pad", "zone", "fp_line", "fp_arc", "fp_circle", "fp_rect", "fp_poly", "fp_curve",
                     "fp_text", "fp_text_box", "property", "dimension"}


class CheckedUUIDs(set):
    """Keep text metrics, copper strokes and creepage in their own scopes."""

    def __init__(self):
        super().__init__()
        self.text = set()
        self.outline_fonts = set()
        self.no_copper_ban = set()
        self.no_geometry = set()
        self.surface = set()
        self.no_silk = set()
        self.mask_text = set()
        self.mask_graphics = set()


def in_scope(scope, kind, uuids):
    excluded = ()
    if kind in SILK_TYPES:
        excluded = getattr(scope, "no_silk", ())
    elif kind == "text_thickness":
        # The glyphs depend on the installed font. KiCad tests their outlines.
        excluded = getattr(scope, "outline_fonts", ())
    elif kind == "creepage":
        excluded = getattr(scope, "text", ())
    elif kind == "items_not_allowed":
        # Layer bans apply to copper labels even if the font is unavailable.
        excluded = getattr(scope, "no_copper_ban", ())
    elif kind == "solder_mask_bridge" and isinstance(scope, CheckedUUIDs):
        return all(u in scope and (u not in scope.no_geometry or u in scope.mask_text) for u in uuids)
    elif kind not in TEXT_TYPES:
        excluded = getattr(scope, "no_geometry", ())
    mask_only = getattr(scope, "mask_graphics", ())
    return all(u in scope and u not in excluded
               and (kind in SILK_TYPES or (u not in getattr(scope, "surface", ()) and u not in mask_only))
               for u in uuids)


def checked_uuids(board_text):
    """uuids of the items hyperdrc checks: top-level tracks, arcs, vias, zones and graphics on
    Edge.Cuts, mask and copper layers, footprints themselves (keepouts), and the pads, zones and such
    graphics of footprints. Include silk and mask graphics for silk and mask checks, and all text for size checks."""
    out = CheckedUUIDs()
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
        if (stack is None and len(heads) == 3 and heads[1] in ("footprint", "module")
                and heads[2] in ("uuid", "tstamp")):
            out.add(canonical_uuid(value))  # the footprint's own uuid
            continue
        if heads and heads[-1] is None:
            heads[-1] = value if isinstance(t, str) else ""
            d = len(heads)
            if stack is None and isinstance(t, str) and (
                    (d == 2 and t in CHECKED) or (d == 3 and heads[1] in ("footprint", "module") and t in FOOTPRINT_CHECKED)):
                stack = [[t]]
                want = d
                continue
        if stack is not None:
            stack[-1].append(value)
    out.update(out.text)
    return out


def finish_item(item, out):
    head = item[0]
    if head == "table":
        for cell in (child(item, "cells") or [])[1:]:
            if isinstance(cell, list) and cell and cell[0] == "table_cell":
                finish_item(cell, out)
        return
    if head in ("gr_text", "gr_text_box", "fp_text", "fp_text_box", "property", "dimension", "table_cell"):
        text = child(item, "gr_text") or item
        u = child(text, "uuid") or child(text, "tstamp") or child(item, "uuid") or child(item, "tstamp")
        if u and len(u) > 1:
            uid = canonical_uuid(u[1])
            out.text.add(uid)
            font = child(child(text, "effects") or [], "font")
            face = child(font or [], "face")
            if face and len(face) > 1 and face[1] and not face[1].startswith("KiCad Font"):
                out.outline_fonts.add(uid)
            layer = child(text, "layer") or ["layer", "" if head in ("fp_text", "property") else "F.Cu"]
            knockout = child(text, "knockout")
            if (head not in ("dimension", "table_cell") and len(layer) > 1 and layer[1] in ("F.Mask", "B.Mask")
                    and uid not in out.outline_fonts and "knockout" not in layer
                    and (not knockout or knockout[1:] == ["no"])):
                out.mask_text.add(uid)
            if head in ("dimension", "table_cell") or len(layer) < 2 or not str(layer[1]).endswith(".Cu"):
                out.no_copper_ban.add(uid)
            # Include stroke-font knockout frames in the silk comparison.
            if head in ("dimension", "table_cell") or uid in out.outline_fonts:
                out.no_silk.add(uid)
            if (uid in out.no_copper_ban or uid in out.no_silk or "knockout" in layer
                    or (knockout and knockout[1:] != ["no"])):
                out.no_geometry.add(uid)
        return
    mask_only = False
    surface = False
    if head.startswith("gr_") or head.startswith("fp_"):
        # parsePCB_SHAPE starts on F.Cu. A list without copper keeps the current layer.
        checked = True
        for field in item[1:]:
            if not isinstance(field, list) or not field:
                continue
            if field[0] == "layer":
                layer = field[1] if len(field) > 1 and isinstance(field[1], str) else ""
                mask_only = layer in ("F.Mask", "B.Mask")
                surface = layer in ("F.SilkS", "B.SilkS", "Margin", "F.Adhes", "B.Adhes",
                                    "F.Paste", "B.Paste", "F.CrtYd", "B.CrtYd", "F.Fab", "B.Fab")
                checked = mask_only or surface or layer == "Edge.Cuts" or layer.endswith(".Cu")
            elif field[0] == "layers" and any(isinstance(n, str) and n.endswith(".Cu") for n in field[1:]):
                checked = True
                mask_only = False
                surface = False
        if not checked:
            return
    u = child(item, "uuid") or child(item, "tstamp")
    if u and len(u) > 1:
        uid = canonical_uuid(u[1])
        out.add(uid)
        if mask_only:
            out.mask_graphics.add(uid)
        if surface:
            out.surface.add(uid)


# ---------------------------------------------------------------------------------------------
# Reports

# A missing item can put a finding outside checked_uuids and hide a miss.
KICAD_UUID = re.compile(r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}", re.IGNORECASE)
PAIR_TYPES = {"silk_overlap", "silk_edge_clearance", "silk_over_copper", "clearance", "shorting_items", "tracks_crossing", "hole_clearance",
              "hole_to_hole", "holes_co_located", "copper_edge_clearance", "creepage", "track_angle", "solder_mask_bridge"}


def canonical_uuid(value):
    """KiCad writes UUIDs in lower case. Preserve other identifiers such as old timestamps."""
    return value.lower() if KICAD_UUID.fullmatch(value) else value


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
                           or not item["uuid"] for item in finding["items"])):
                raise ValueError("%s has an invalid finding at %s[%d]" % (path, key, i))
            if kicad_board is not None:
                items = finding["items"]
                kind = finding["type"]
                # A positive minimum mask web width produces one item
                # against the combined mask. Individual openings give a pair.
                counts = (1, 2) if kind == "silk_over_copper" else (2,) if kind in PAIR_TYPES else (1,)
                if kind in TYPES and len(items) not in counts:
                    raise ValueError("%s has the wrong item count at %s[%d]" % (path, key, i))
                if any(not KICAD_UUID.fullmatch(item["uuid"]) for item in items):
                    raise ValueError("%s has an invalid UUID at %s[%d]" % (path, key, i))
            for item in finding["items"]:
                item["uuid"] = canonical_uuid(item["uuid"])
    return report


def kicad_findings(report, scope):
    """Set of (type, uuids) from a kicad-cli JSON report, limited to hyperdrc's types and to
    violations whose items are all in `scope`. Creepage and track angles have separate keys."""
    found = set()
    for v in report.get("violations", []):
        t = v.get("type")
        if t in ("creepage", "track_angle"):
            continue
        uu = tuple(sorted(i.get("uuid", "") for i in v.get("items", [])))
        if t in TYPES and uu and in_scope(scope, t, uu):
            found.add((t, uu))
    return found


# Families of KiCad violation types, for the ledger table (docs/PLAN.md, section 1.1). A type not
# listed here is shown under "Other".
FAMILIES = {
    "Library parity": ["lib_footprint_issues", "lib_footprint_mismatch"],
    "Connectivity": ["via_dangling", "unconnected_items", "track_dangling", "isolated_copper", "starved_thermal"],
    "Neck width": ["connection_width"],
    "Length and pairs": ["length_out_of_range", "diff_pair_gap_out_of_range", "diff_pair_uncoupled_length_too_long",
                         "skew_out_of_range", "too_many_vias"],
    "Courtyards": ["courtyards_overlap", "pth_inside_courtyard", "npth_inside_courtyard", "malformed_courtyard",
                   "missing_courtyard"],
    "Padstack and footprint": ["padstack_invalid", "padstack", "footprint_type_mismatch", "footprint"],
    "Zone outlines": ["zones_intersect"],
}
FAMILY_OF = {t: f for f, ts in FAMILIES.items() for t in ts}

# The lists of findings in a kicad-cli JSON report. Unconnected items are reported apart from
# the violations; schematic parity only with --schematic-parity.
KICAD_LISTS = ["violations", "unconnected_items", "schematic_parity"]


def ledger(report, scope):
    """KiCad findings outside hyperdrc's scope: those of a type it doesn't check, with no items,
    or naming an item it doesn't read (the complement of kicad_findings), and every unconnected
    item or schematic parity finding. {"total": n, "by_type": {type: {severity: n}},
    "floor_types": [types whose count reached KiCad's limit: a floor]}."""
    by_type, counts = {}, {}
    for key in KICAD_LISTS:
        for v in report.get(key, []) or []:
            t = v.get("type") or ("unconnected_items" if key == "unconnected_items" else "unknown")
            counts[t] = counts.get(t, 0) + 1
            uu = [i.get("uuid", "") for i in v.get("items", [])]
            if key == "violations" and t in TYPES and uu and in_scope(scope, t, uu):
                continue  # in scope: compared, not in the ledger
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
    return {(v["type"], tuple(sorted(i.get("uuid", "") for i in v["items"]))) for v in report.get("violations", [])
            if v["type"] not in ("creepage", "track_angle")}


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
        if not items or not in_scope(scope, "creepage", (i.get("uuid", "") for i in items)):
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
    """{(type, uuids): severity} for every violation in a report (KiCad's or hyperdrc's). KiCad
    reports a pair one time for each layer, and a rule can make one layer a warning and a
    different layer an error. The highest severity is used, whatever the order of the findings."""
    out = {}
    for v in report.get("violations", []):
        key = (v.get("type"), tuple(sorted(i.get("uuid", "") for i in v.get("items", []))))
        severity = v.get("severity")
        if key not in out or SEVERITY_RANK.get(severity, 0) > SEVERITY_RANK.get(out[key], 0):
            out[key] = severity
    return out


def kicad_capped(report):
    """Violation types KiCad stopped reporting because it hit its per-type limit. The limit
    counts every finding of the type, in scope or not."""
    counts = {}
    for v in report.get("violations", []):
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


def without_creepage(board, tmp):
    """Copy the board, its project and its custom rules (creepage removed) into `tmp`; returns
    the copied board's path."""
    stem = os.path.splitext(board)[0]
    name = os.path.basename(stem)
    shutil.copyfile(board, os.path.join(tmp, name + ".kicad_pcb"))
    if os.path.exists(stem + ".kicad_pro"):
        shutil.copyfile(stem + ".kicad_pro", os.path.join(tmp, name + ".kicad_pro"))
    if os.path.exists(stem + ".kicad_dru"):
        with open(stem + ".kicad_dru", encoding="utf-8") as f:
            text = strip_creepage(f.read())
        with open(os.path.join(tmp, name + ".kicad_dru"), "w", encoding="utf-8") as f:
            f.write(text)
    return os.path.join(tmp, name + ".kicad_pcb")


def fresh(report):
    """Delete a report left by an earlier run: a checker that fails must not leave it standing."""
    if os.path.exists(report):
        os.remove(report)


def run_hyperdrc(binary, board, report, extra=(), runner=subprocess.run):
    fresh(report)
    t0 = time.perf_counter()
    p = runner([binary, "--input", board, "--report", report, "-q", "--all-track-errors", "--creepage-kicad", "--timing"] + list(extra),
               capture_output=True, text=True)
    secs = time.perf_counter() - t0
    if p.returncode not in (0, 2, 3) or not os.path.exists(report):
        raise RuntimeError("hyperdrc failed on %s: %s" % (board, (p.stderr or "no report").strip()))
    return secs


def run_kicad(cli, board, report, runner=subprocess.run, extra=()):
    """kicad-cli's DRC of `board` into `report`; `extra` adds options (tools/parity_fuzz.py passes
    --refill-zones --save-board)."""
    fresh(report)
    t0 = time.perf_counter()
    p = runner([cli, "pcb", "drc", "--format", "json", "--units", "mm", "--severity-all", "--all-track-errors"]
               + list(extra) + ["--output", report, board], capture_output=True, text=True)
    secs = time.perf_counter() - t0
    # We do not request --exit-code-violations. KiCad must return zero even with findings.
    # A failed job can leave a report behind, for example if --save-board failed.
    if p.returncode != 0 or not os.path.exists(report):
        raise RuntimeError("kicad-cli failed on %s (exit %s): %s" % (board, p.returncode, (p.stderr or p.stdout or "").strip()))
    return secs


def bench_board(board, binary, out, cli=None, extra=(), runner=subprocess.run, no_creepage=False, kicad_reports=None):
    name = os.path.splitext(os.path.basename(board))[0]
    row = {"board": name, "path": board}
    hrep = os.path.join(out, name + ".hyperdrc.json")
    # Without creepage: both checkers read one copy with those constraints taken out, so they
    # are given the same rules (hyperdrc's own --no-creepage would set a whole rule aside for
    # its creepage constraint, the rule's other constraints with it).
    tmp = tempfile.mkdtemp(prefix="hyperdrc-bench-") if no_creepage else None
    try:
        target = without_creepage(board, tmp) if no_creepage else board
        row["hyperdrc_s"] = run_hyperdrc(binary, target, hrep, list(extra), runner)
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
            row["kicad_s"] = run_kicad(cli, target, krep, runner)
            if no_creepage:
                row["kicad_rules"] = "custom rules without creepage"
    finally:
        if tmp:
            shutil.rmtree(tmp, ignore_errors=True)
    if krep:
        kicad = read_report(krep, kicad_board=board)
        with open(board, encoding="utf-8") as f:
            board_text = f.read()
        scope = checked_uuids(board_text)
        row["compare"] = compare_reports(kicad, ours, scope, creepage=not no_creepage, board_text=board_text)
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
            ids = [canonical_uuid(c[1]) for c in pad if isinstance(c, list) and len(c) == 2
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


def mask_witnesses(kicad, ours, findings, severity):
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
            rows.append((key, v["severity"], choices[ids]))
    # Reassign an earlier match if a later witness has only one choice.
    matched = {}

    def assign(index, seen):
        for triple in rows[index][2]:
            if triple in seen:
                continue
            seen.add(triple)
            if triple not in matched or assign(matched[triple], seen):
                matched[triple] = index
                return True
        return False

    for i, (key, _, _) in enumerate(rows):
        findings.discard(key)
        assign(i, set())
    keys = {i: triple for triple, i in matched.items()}
    for i, (key, level, _) in enumerate(rows):
        result = keys.get(i, key)
        if result in findings:
            result = (kind, result[1] + (str(i),))
        findings.add(result)
        severity[result] = level


def compare_reports(kicad, ours, scope, creepage=True, board_text=None):
    """compare() of a KiCad report and a hyperdrc report of the same board, whose checked items
    are `scope` (checked_uuids of the board's text). creepage=False: KiCad didn't check it, so
    hyperdrc's creepage findings are counted apart (creepage_unchecked), not as extra."""
    k, o = kicad_findings(kicad, scope), hyperdrc_findings(ours)
    ksev, osev = severities(kicad), severities(ours)
    mask_witnesses(kicad, ours, k, ksev)
    repeated_text_limits(kicad, k, ksev)
    repeated_text_limits(ours, o, osev)
    ka, oa = angle_keys(kicad, ours, scope)
    k.update(ka)
    o.update(oa)
    ksev.update(ka)
    osev.update(oa)
    if creepage:
        ck, co, cks, cos = creepage_keys(kicad_creepage(kicad, scope), hyperdrc_creepage(ours))
        k |= ck
        o |= co
        ksev.update(cks)
        osev.update(cos)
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
             "Overlaps KiCad misses |",
             "|---|---:|---:|---:|---:|---:|---:|---:|---:|"]
    for r in rows:
        if "error" in r:
            lines.append("| %s | error: %s | | | | | | | |" % (r["board"], r["error"]))
            continue
        k = r.get("kicad_s")
        c = r.get("compare")
        lines.append("| %s | %.3f | %s | %s | %s | %s | %s | %s | %s |" % (
            r["board"], r["hyperdrc_s"], "%.2f" % k if k is not None else "-",
            "%.0fx" % (k / r["hyperdrc_s"]) if k is not None and r["hyperdrc_s"] > 0 else "-",
            c["both"] if c else "-", c["missed"] if c else "-", c["extra"] if c else "-",
            c.get("capped", 0) if c else "-", c.get("overlap", 0) if c else "-"))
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
    ap.add_argument("--max-missed", type=int, help="exit 1 if more than this many KiCad findings are missed")
    ap.add_argument("--max-extra", type=int, help="exit 1 if the boards have more than this many extra findings in all")
    ap.add_argument("--max-severity-diff", type=int, help="exit 1 if more than this many matched findings differ in severity")
    ap.add_argument("--expected-extras", help='JSON {"boards": {board: allowed extra findings}}; exit 1 if a board has more')
    ap.add_argument("--kicad-reports", help="use the KiCad reports in this folder (<board>.kicad.json) "
                                            "instead of running kicad-cli")
    a = ap.parse_args(argv)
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
