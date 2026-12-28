#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Run the private board job. Only fixed labels and numeric results may leave the job."""
import contextlib
import os
from pathlib import Path
import sys
import tempfile

import bench
import creepage_summary
from creepage_summary import complete, measurement


def counters(report):
    """Read only numeric fields. Even a note with a familiar prefix can contain private data."""
    stats = report["stats"]
    skipped = report["checks"]["not_checked"]
    if not isinstance(skipped, list) or not all(isinstance(t, str) for t in skipped):
        raise ValueError("invalid check list")
    counts = (len(skipped), stats["items_not_checked"], stats["unread_copper"],
              stats["creepage_copper_omitted"], stats["creepage_arcs_unchecked"],
              stats["creepage_outlines_unchecked"], stats["creepage_bores_unchecked"],
              stats["creepage_groove_unsettled"], stats["pairs_tested"])
    if (not all(type(n) is int and 0 <= n < 2**64 for n in counts)
            or not measurement(report["seconds"])):
        raise ValueError("invalid counters")
    return ("Types not checked %d, items not checked %d, unread copper %d, "
            "creepage copper omitted %d, arcs unchecked %d, outlines unchecked %d, "
            "bores unchecked %d, unsettled groove pairs %d, broad-phase pairs tested %d, "
            "check %.6f s." % (*counts, report["seconds"]))


def comparison(board):
    with tempfile.TemporaryDirectory() as folder:
        row = bench.bench_board(str(board), "build/hyperdrc", folder, "kicad-cli", no_creepage=True)
        report = bench.read_report(os.path.join(folder, board.stem + ".hyperdrc.json"))
    code = row.get("hyperdrc_exit_code")
    if "error" in row or not complete(report, code):
        line = "Comparison incomplete."
        if ("error" not in row and type(code) is int and code in (2, 3)
                and isinstance(report, dict) and report.get("complete") is False):
            line += " " + counters(report)
        return False, line
    c = row["compare"]
    counts = (c["both"], c["missed"], c["extra"], c["severity_diff"], c["capped"], c["overlap"],
              c["creepage_unchecked"], report["threads"])
    times = (row["hyperdrc_s"], row["kicad_s"])
    if (not all(type(n) is int and n >= 0 for n in counts) or report["threads"] == 0
            or not all(measurement(t) for t in times)):
        raise ValueError("invalid summary")
    return True, ("Matched %d, missed %d, extra %d, severity differences %d, beyond limit %d, "
            "overlaps %d, creepage findings excluded %d, threads %d. "
            "HyperDRC %.3f s, KiCad %.3f s. " % (counts + times) + counters(report))


def creepage_result(label, model, board, args):
    """Return a success flag and a row. Never copy diagnostic text into the row."""
    result = creepage_summary.run("build/hyperdrc", str(board), args, timeout=900, max_mb=5000)
    ok, line = creepage_summary.checked_row(label, model, *result, show_resources=True)
    code, report, _, _ = result
    details = ""
    if ok or (type(code) is int and code in (2, 3) and isinstance(report, dict)
              and report.get("complete") is False and "stats" in report):
        details = counters(report)
    return ok, line + " " + details + " |"


def main(mode):
    if mode not in ("compare", "creepage"):
        return 1
    failed = False
    if mode == "creepage":
        print("| Board | Model | Findings or status | Net pairs | Searches | Creepage (s) | Run (s) | Peak (MB) | Rules | Check totals |")
        print("|---|---|---:|---:|---:|---:|---:|---:|---|---|", flush=True)
    for label, root in (("Pinned", "mps-pinned"), ("Live", "mps")):
        try:
            output = sys.stdout
            with open(os.devnull, "w") as sink, contextlib.redirect_stdout(sink), contextlib.redirect_stderr(sink):
                board, = Path(root).rglob("MPS_Switching_Cell.kicad_pcb")
                if mode == "creepage":
                    for model, args in creepage_summary.MODES:
                        try:
                            ok, line = creepage_result(label, model, board, args)
                        except Exception:
                            ok, line = False, "| %s | %s | check failed | | | | | | | |" % (label, model)
                        failed |= not ok
                        print(line, file=output, flush=True)
                    continue
                ok, summary = comparison(board)
                failed |= not ok
                lines = ["### " + label, summary]
        except Exception:
            # Exceptions can contain board paths, rule names and diagnostics.
            if mode == "creepage":
                lines = ["| %s | %s | check failed | | | | | | | |" % (label, model)
                         for model, _ in creepage_summary.MODES]
            else:
                lines = [label + " check failed."]
            failed = True
        print(*lines, sep="\n", flush=True)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]) if len(sys.argv) == 2 else 1)
