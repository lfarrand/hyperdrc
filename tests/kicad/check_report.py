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

Two things are not compared:
- the distance after "actual". KiCad measures some shapes as polygons, and gives the overlap of two
  zones a distance;
- the items of a creepage finding. KiCad's own choice changes between runs. The findings are
  matched by rule and net pair.

Exit status: 0 the same, 1 different, 2 no comparison was possible."""

import argparse
from collections import Counter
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


def said(finding):
    """What the report says about a finding, without what is not compared."""
    items = [] if finding["type"] == "creepage" else [
        (i["uuid"], i["description"], i["pos"]["x"], i["pos"]["y"]) for i in finding["items"]]
    # KiCad collects length, skew, via-count and connection-width items in std::set/unordered_set,
    # so their order depends on heap addresses. Compare the exact items independent of order.
    if finding["type"] in ("length_out_of_range", "skew_out_of_range", "too_many_vias", "connection_width"):
        items.sort()
    elif finding["type"] == bench.UNCOUPLED and len(items) == 2:
        # KiCad takes the first item from each of two pointer sets, positive
        # then negative. With only one net both witnesses come from its set.
        nets = [re.search(r"\[(.+)\] on ", item[1]) for item in items]
        if all(nets) and nets[0][1] == nets[1][1]:
            items.sort()
    return (finding["severity"], ACTUAL.sub("", finding["description"]), items)


def differences(kicad, ours):
    """(number of findings compared, [text of each difference])."""
    out = ["%s: KiCad has %r, HyperDRC %r" % (k, kicad.get(k), ours.get(k)) for k in HEADER if kicad.get(k) != ours.get(k)]
    n = 0
    for section in ("violations", "schematic_parity"):
        theirs = {}
        for f in kicad.get(section, []):
            theirs.setdefault(key(f), []).append(said(f))
        leftover_ours = {}
        for f in ours.get(section, []):
            candidates = theirs.get(key(f))
            if not candidates:
                leftover_ours.setdefault(f["type"], []).append(said(f))
                continue
            n += 1
            mine = said(f)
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
                p = runner([a.hyperdrc, "--input", board, "--report", report, "-q"] + bench.kicad_report_options(board) + extra,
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
            for who, data in (("KiCad", kicad), ("HyperDRC", ours)):
                wrong = json_schema.errors(data, schema)
                if wrong:
                    raise ValueError("%s's report does not agree with KiCad's schema: %s" % (who, wrong[0]))
            n, diffs = differences(kicad, ours)
        except (OSError, RuntimeError, ValueError) as e:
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
