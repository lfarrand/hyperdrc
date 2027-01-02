#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Compares HyperDRC's report in KiCad's JSON format (--format kicad-json) with KiCad's own report.

    python3 tests/kicad/check_report.py --hyperdrc build/hyperdrc REPORTS board.kicad_pcb ...

REPORTS holds the reports that tools/bench.py made (<board>.kicad.json, all severities and all
track errors). tools/bench.py compares which findings there are. This compares what the report says
about each finding that both have: the severity, the description, and the text, position and order
of its items. The header must be the same too, but for the date and the list of ignored checks.
Both reports must agree with KiCad's schema (tests/schemas/drc.v1.json).
For the three baseline fixtures, also check the SARIF counts, levels and exclusions
against KiCad. Each result on the same board must have the state "unchanged".
Items from pointer sets are compared independent of heap order. For uncoupled
lengths only items on the same net can change order.
Check that each reported creepage failure has a negative margin in the review table.
For the curved mask and dimension fixtures, compare the silk text report with KiCad's JSON.
On surface fixtures, compare SARIF types and severities with KiCad. Check that
the full HyperDRC report identifies each selected finding as unchanged.

Two things are not compared:
- the distance after "actual". KiCad measures some shapes as polygons, and gives the overlap of two
  zones a distance. Compare this distance too on the arc, circle and cutout fixtures;
- the items of a creepage finding. KiCad's own choice changes between runs. The findings are
  matched by rule and net pair.

Exit status: 0 the same, 1 different, 2 no comparison was possible."""

import argparse
from collections import Counter
import csv
import math
import json
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, "tools"), os.path.join(ROOT, "tests", "python")]
import bench  # noqa: E402
import json_schema  # noqa: E402

SCHEMA = os.path.join(ROOT, "tests", "schemas", "drc.v1.json")

HEADER = ("$schema", "coordinate_units", "kicad_version", "source")
ACTUAL = re.compile(r"; actual [^()]*\)$")
# Finding types whose item lists are deterministic and must not be skipped on item-count mismatch.
STRICT_LEFTOVER_ITEMS = {"zones_intersect"}
# KiCad collects contributors in std::unordered_set<BOARD_ITEM*> and truncates to 2 items in JSON
# reports, so when more than 2 items contribute, compare leftover findings by severity and description.
UNORDERED_SUBSET = {"connection_width"}


def key(finding):
    """What identifies a finding in both reports."""
    # Compare the full list in said(). A sheet, a table cell or a field can
    # have no UUID. A missing item must still differ from a named one.
    if finding["type"] in bench.VARIABLE_TYPES:
        return (finding["type"], ())
    if finding["type"] == "creepage":
        return ("creepage", ACTUAL.sub("", finding["description"]),
                tuple(sorted(bench.creepage_net(i["description"]) for i in finding["items"])))
    return (finding["type"], tuple(sorted(i["uuid"] for i in finding["items"])))


def said(finding, exact=False):
    """What the report says about a finding, without what is not compared."""
    items = [] if finding["type"] == "creepage" else [
        (i["uuid"], i["description"], i["pos"]["x"], i["pos"]["y"]) for i in finding["items"]]
    # KiCad collects length, skew, via-count and connection-width items in std::set/unordered_set,
    # so their order depends on heap addresses. Compare the exact items independent of order.
    if finding["type"] in ("length_out_of_range", "skew_out_of_range", "too_many_vias", "connection_width", "solder_mask_bridge"):
        items.sort()
    elif finding["type"] == bench.UNCOUPLED and len(items) == 2:
        # KiCad takes the first item from each of two pointer sets, positive
        # then negative. With only one net both witnesses come from its set.
        nets = [re.search(r"\[(.+)\] on ", item[1]) for item in items]
        if all(nets) and nets[0][1] == nets[1][1]:
            items.sort()
    description = finding["description"]
    return (finding["severity"], description if exact else ACTUAL.sub("", description), items)


def differences(kicad, ours, exact=False):
    """(number of findings compared, [text of each difference])."""
    out = ["%s: KiCad has %r, HyperDRC %r" % (k, kicad.get(k), ours.get(k)) for k in HEADER if kicad.get(k) != ours.get(k)]
    n = 0
    for section in ("violations", "schematic_parity"):
        theirs = {}
        for f in kicad.get(section, []):
            theirs.setdefault(key(f), []).append(said(f, exact))
        leftover_ours = {}
        for f in ours.get(section, []):
            candidates = theirs.get(key(f))
            if not candidates:
                leftover_ours.setdefault(f["type"], []).append(said(f, exact))
                continue
            n += 1
            mine = said(f, exact)
            if mine in candidates:
                candidates.remove(mine)     # a pair can have a finding on each of several layers
            else:
                out.append("%s:\n    KiCad    %r\n    HyperDRC %r" % (f["type"], candidates[0], mine))
                candidates.pop(0)
        leftover_theirs = {}
        for k, rem in theirs.items():
            if rem:
                leftover_theirs.setdefault(k[0], []).extend(rem)
        for kind, mine_list in leftover_ours.items():
            their_list = leftover_theirs.get(kind)
            if not their_list:
                continue            # tools/bench.py reports a finding that only one has
            if kind in UNORDERED_SUBSET:
                rem = [(s, d) for s, d, _ in their_list]
                for mine in mine_list:
                    if not rem:
                        break
                    n += 1
                    pair = (mine[0], mine[1])
                    if pair in rem:
                        rem.remove(pair)
                    else:
                        out.append("%s:\n    KiCad    %r\n    HyperDRC %r" % (kind, rem.pop(0), pair))
                continue
            if kind in STRICT_LEFTOVER_ITEMS:
                for mine, theirs_one in zip(mine_list, their_list):
                    n += 1
                    out.append("%s:\n    KiCad    %r\n    HyperDRC %r" % (kind, theirs_one, mine))
    return n, out


def check_baseline(kicad, sarif):
    """Compare the counts even when KiCad gives no item IDs."""
    types = {"copper_sliver", "zones_intersect", "connection_width"}
    expected = Counter((v["type"], v["severity"], bool(v.get("excluded"))) for v in kicad["violations"]
                       if v["type"] in types)
    try:
        run, = sarif["runs"]
        actual = Counter((v["ruleId"], v["level"], bool(v.get("suppressions"))) for v in run["results"]
                         if v["ruleId"] in types)
        if any(v.get("baselineState") != "unchanged" for v in run["results"]):
            raise ValueError("SARIF has a new or unidentified result on the same board")
    except (KeyError, TypeError, AttributeError) as e:
        raise ValueError("invalid SARIF result: %s" % e) from e
    if not expected or expected != actual:
        raise ValueError("SARIF baseline differs from KiCad: expected %s, got %s" % (expected, actual))


def check_surface(board, binary, kicad, baseline, runner):
    """The selected surface checks must retain KiCad's severities and repeated findings."""
    cmd = [binary, "--input", board, "-q", "--report", "-"] + bench.SURFACE_OPTIONS

    def results(args):
        result = runner(args, capture_output=True, text=True)
        if result.returncode not in (0, 2, 3):
            raise RuntimeError("SARIF check failed: " + result.stderr)
        return json.loads(result.stdout)["runs"][0]["results"]

    expected = Counter((v["type"], v["severity"]) for v in kicad["violations"] if v["type"] in bench.SURFACE_TYPES)
    selected = results(cmd)
    actual = Counter((v["ruleId"], v["level"]) for v in selected)
    if expected != actual:
        raise ValueError(f"SARIF findings differ: missing {expected - actual}, extra {actual - expected}")
    marked = results(cmd + ["--baseline", baseline])
    if any(v.pop("baselineState", None) != "unchanged" for v in marked) or marked != selected:
        raise ValueError("selected SARIF findings changed against the full report")


def check_silk_text(kicad, text):
    """Each clipped line on these fixtures has one witness and no custom rule."""
    expected = []
    for v in kicad["violations"]:
        if v["type"] == "silk_over_copper":
            item, = v["items"]
            pos = item["pos"]
            expected.append(f'[silk_over_copper]: {v["description"]}\n    Local override; {v["severity"]}\n'
                            f'    @({pos["x"]:.4f} mm, {pos["y"]:.4f} mm): {item["description"]}')
    header = f"** Found {len(expected)} DRC violations **\n"
    section = text.partition(header)[2].partition("\n\n** Found 0 unconnected pads **")[0]
    if not expected or Counter(re.split(r"\n(?=\[)", section)) != Counter(expected):
        raise ValueError("silk text report differs from KiCad")


def check_limited_text(kicad, reports):
    """A limit can remove details. The totals must still match KiCad."""
    expected = Counter(v["type"] for v in kicad["violations"] if v["type"] in bench.TEXT_PAIR_TYPES)
    total = sum(expected.values())
    removed = {kind: n - 1 for kind, n in expected.items() if n > 1}
    for known, (data, summary) in enumerate(reports):
        kept = Counter(v["type"] for v in data["violations"])
        if data["counts"] != expected or kept != Counter(expected.keys()) or data["removed"] != removed:
            raise ValueError("limited text counts differ from KiCad")
        if any(bool(v.get("known")) != bool(known) for v in data["violations"]):
            raise ValueError("incorrect baseline state in limited text report")
        first = f"0 new violations, {total} known in the baseline" if known else f"{total} violations ("
        if not summary.startswith(first):
            raise ValueError("incorrect text summary")


def check_table(stream, report):
    """Compare the worst margin per rule and net pair with the KiCad-format findings."""
    rows = csv.reader(stream, strict=True)
    if next(rows, None) != ["rule", "net_a", "net_b", "required_mm", "distance_mm", "margin_mm", "layer"]:
        raise ValueError("wrong creepage table header")
    failed = {}
    for rule, a, b, required, distance, margin, layer in rows:
        nets = tuple(sorted(bench.display_net(n) or bench.NO_NET for n in (a, b)))
        bound = distance.startswith("more than ")
        actual = float(distance.removeprefix("more than "))
        gap = float(margin.removeprefix("more than "))
        if (not layer or bound != margin.startswith("more than ") or
                not math.isclose(actual - float(required), gap, rel_tol=0, abs_tol=0.0000011)):
            raise ValueError("invalid creepage table row for %r" % (nets,))
        if not bound and margin.startswith("-"):
            failed.setdefault((rule, nets), []).append(actual)
    for finding in report.get("violations", []):
        if finding["type"] != "creepage":
            continue
        nets = tuple(sorted(bench.creepage_net(i["description"]) for i in finding["items"]))
        match = bench.KICAD_CREEPAGE.search(finding["description"])
        if not match or not any(d <= float(match[3]) + bench.CREEPAGE_TOL_MM for d in failed.get((match[1], nets), [])):
            raise ValueError("missing failing creepage table row for %r" % (nets,))


def main(argv=None, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--hyperdrc", required=True)
    ap.add_argument("reports")
    ap.add_argument("boards", nargs="*")
    ap.add_argument("--demos", action="store_true", help="add KiCad's demo boards, as tools/bench.py --demos")
    a = ap.parse_intermixed_args(argv)
    boards = a.boards + (bench.demo_boards() if a.demos else [])
    if not boards:
        ap.error("no boards")
    with open(SCHEMA, encoding="utf-8") as f:
        schema = json.load(f)
    total, bad = 0, 0
    for board in boards:
        name = os.path.splitext(os.path.basename(board))[0]
        try:
            kicad = bench.read_report(os.path.join(a.reports, name + ".kicad.json"), kicad_board=board)
            netlist = os.path.join(a.reports, name + ".net")
            extra = ["--netlist", netlist] if os.path.exists(netlist) else []
            if kicad.get("schematic_parity") and not extra:
                raise RuntimeError("missing netlist %s for schematic parity" % netlist)
            with tempfile.TemporaryDirectory() as tmp:
                report = os.path.join(tmp, "report.json")
                p = runner([a.hyperdrc, "--input", board, "--report", report, "-q"] + bench.kicad_report_options(board, report) + extra,
                           capture_output=True, text=True)
                if p.returncode not in (0, 2, 3) or not os.path.exists(report):
                    raise RuntimeError("hyperdrc exit %s: %s" % (p.returncode, (p.stderr or "").strip()))
                ours = bench.read_report(report, kicad_board=board)
                if name in bench.BASELINE_BOARDS:
                    baseline = os.path.join(a.reports, name + ".hyperdrc.json")
                    sarif = os.path.join(tmp, "result.sarif")
                    p = runner([a.hyperdrc, "--input", board, "--report", sarif, "-q"] + bench.BASELINE_OPTIONS + [baseline],
                               capture_output=True, text=True)
                    if p.returncode not in (0, 3):
                        raise RuntimeError("SARIF exit %s: %s" % (p.returncode, (p.stderr or "").strip()))
                    with open(sarif, encoding="utf-8") as f:
                        check_baseline(kicad, json.load(f))
                with open(report + ".csv", encoding="utf-8", newline="") as table:
                    check_table(table, ours)
            for who, data in (("KiCad", kicad), ("HyperDRC", ours)):
                wrong = json_schema.errors(data, schema)
                if wrong:
                    raise ValueError("%s's report does not agree with KiCad's schema: %s" % (who, wrong[0]))
            if name in bench.SILK_TEXT_BOARDS:
                check_silk_text(kicad, bench.silk_text_report(a.hyperdrc, board, runner))
            if name in bench.SURFACE_BOARDS:
                baseline = os.path.join(a.reports, name + ".hyperdrc.json")
                check_surface(board, a.hyperdrc, kicad, baseline, runner)
                if name == "text_copper":
                    with tempfile.TemporaryDirectory() as tmp:
                        path = os.path.join(tmp, "limited.json")
                        check_limited_text(kicad, bench.limited_text_reports(a.hyperdrc, board, path, baseline, runner))
            n, diffs = differences(kicad, ours, exact=name in {"graphic_tie_ring", "mask_arc_pads", "silk_circle_inside", "silk_cutout"})
        except (OSError, RuntimeError, ValueError, csv.Error) as e:
            print("%s: %s" % (name, e), file=sys.stderr)
            return 2
        total += n
        bad += len(diffs)
        for d in diffs:
            print("%s: %s" % (name, d))
    if not total:
        print("check_report: no finding to compare", file=sys.stderr)
        return 2
    print("check_report: %d findings on %d boards, %d differences" % (total, len(boards), bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
