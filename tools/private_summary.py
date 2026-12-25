#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Run the private board job. Only fixed labels and numeric results may leave the job."""
from collections import Counter
import contextlib
import math
import os
from pathlib import Path
import sys
import tempfile

import bench
import creepage_summary


def measurement(value):
    return type(value) in (int, float) and math.isfinite(value) and value >= 0


def item_count_ok(finding):
    """A track that ends on several bored vias and pads is one finding that names them all."""
    n = len(finding["items"])
    if finding["type"] == "track_on_post_machined_layer":
        return n >= 2
    return n == (2 if finding["type"] in bench.PAIR_TYPES else 1)


def complete(report):
    """A missing field must not produce a normal row with a zero count."""
    if not isinstance(report, dict) or report.get("complete") is not True or "custom_rules" not in report:
        return False
    rules = report["custom_rules"]
    if rules is not None and (not isinstance(rules, dict) or rules.get("complete") is not True
                              or not isinstance(rules.get("rules"), list) or rules.get("errors") != []
                              or any(not isinstance(r, dict) or r.get("status") not in
                                     ("applied", "not checked") for r in rules["rules"])):
        return False
    stats, counts, findings = report.get("stats"), report.get("counts"), report.get("violations")
    if (not isinstance(stats, dict) or not isinstance(counts, dict) or not isinstance(findings, list)
            or "zones_not_checked" not in stats
            or any(type(stats.get(k, 0)) is not int or stats.get(k, 0) != 0
                   for k in ("zones_not_checked", "items_not_checked", "parity_unchecked"))
            or any(type(n) is not int for n in counts.values())):
        return False
    for finding in findings:
        if (not isinstance(finding, dict) or finding.get("type") not in bench.TYPES
                or finding.get("severity") not in ("error", "warning")
                or not isinstance(finding.get("items"), list)
                or not item_count_ok(finding)
                or any(not isinstance(i, dict) or not isinstance(i.get("uuid"), str) or not i["uuid"]
                       for i in finding["items"])):
            return False
    return counts == dict(Counter(v["type"] for v in findings))


def comparison(board):
    with tempfile.TemporaryDirectory() as folder:
        row = bench.bench_board(str(board), "build/hyperdrc", folder, "kicad-cli", no_creepage=True)
        report = bench.read_report(os.path.join(folder, board.stem + ".hyperdrc.json"))
    if not complete(report):
        return None
    c = row["compare"]
    counts = (c["both"], c["missed"], c["extra"], c["severity_diff"], c["capped"], c["overlap"],
              c["creepage_unchecked"], report["threads"], report["stats"]["pairs_tested"])
    times = (row["hyperdrc_s"], row["kicad_s"], report["seconds"])
    if (not all(type(n) is int and n >= 0 for n in counts)
            or not all(measurement(t) for t in times)):
        raise ValueError("invalid summary")
    return ("Matched %d, missed %d, extra %d, severity differences %d, beyond limit %d, "
            "overlaps %d, creepage findings excluded %d, threads %d, pairs tested %d. "
            "HyperDRC %.3f s, KiCad %.3f s, check %.3f s." % (counts + times))


def main(mode):
    failed = False
    if mode == "creepage":
        print("| Board | Model | Findings | Net pairs | Searches | Creepage (s) | Run (s) | Peak (MB) | Rules |")
        print("|---|---|---:|---:|---:|---:|---:|---:|---|")
    for label, root in (("Pinned", "mps-pinned"), ("Live", "mps")):
        try:
            with open(os.devnull, "w") as sink, contextlib.redirect_stdout(sink), contextlib.redirect_stderr(sink):
                board, = Path(root).rglob("MPS_Switching_Cell.kicad_pcb")
                if mode == "creepage":
                    lines = []
                    for model, args in creepage_summary.MODES:
                        result = creepage_summary.run("build/hyperdrc", str(board), args, timeout=900, max_mb=5000)
                        code, report, seconds, peak = result
                        if code not in (0, 2) or not report or not complete(report) or (code == 2) != bool(report["violations"]):
                            failed = True
                            lines.append("| %s | %s | incomplete or failed | | | | | | |" % (label, model))
                            continue
                        # A missing counter or time is not a measurement of zero.
                        stats = report["stats"]
                        if not all(type(stats.get(k)) is int and stats[k] >= 0
                                   for k in ("creepage_pairs", "creepage_searches")):
                            raise ValueError("missing creepage counters")
                        elapsed = report["timing"]["creepage"]
                        if not all(measurement(t) for t in (elapsed, seconds, peak, report["seconds"])):
                            raise ValueError("invalid creepage time")
                        lines.append(creepage_summary.row(label, model, *result))
                else:
                    summary = comparison(board)
                    failed |= summary is None
                    lines = ["### " + label, summary or "Comparison incomplete."]
        except Exception:
            # Exceptions can contain board paths, rule names and diagnostics.
            lines = [label + " check failed."]
            failed = True
        print(*lines, sep="\n", flush=True)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
