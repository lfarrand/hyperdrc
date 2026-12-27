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


def comparison(board):
    with tempfile.TemporaryDirectory() as folder:
        row = bench.bench_board(str(board), "build/hyperdrc", folder, "kicad-cli", no_creepage=True)
        report = bench.read_report(os.path.join(folder, board.stem + ".hyperdrc.json"))
    if "error" in row or not complete(report, row.get("hyperdrc_exit_code")):
        return None
    c = row["compare"]
    counts = (c["both"], c["missed"], c["extra"], c["severity_diff"], c["capped"], c["overlap"],
              c["creepage_unchecked"], report["threads"], report["stats"]["pairs_tested"])
    times = (row["hyperdrc_s"], row["kicad_s"], report["seconds"])
    if (not all(type(n) is int and n >= 0 for n in counts) or report["threads"] == 0
            or not all(measurement(t) for t in times)):
        raise ValueError("invalid summary")
    return ("Matched %d, missed %d, extra %d, severity differences %d, beyond limit %d, "
            "overlaps %d, creepage findings excluded %d, threads %d, pairs tested %d. "
            "HyperDRC %.3f s, KiCad %.3f s, check %.3f s." % (counts + times))


def creepage_result(label, model, board, args):
    """Return a success flag and a row. Never copy diagnostic text into the row."""
    result = creepage_summary.run("build/hyperdrc", str(board), args, timeout=900, max_mb=5000)
    return creepage_summary.checked_row(label, model, *result, show_resources=True)


def main(mode):
    if mode not in ("compare", "creepage"):
        return 1
    failed = False
    if mode == "creepage":
        print("| Board | Model | Findings or status | Net pairs | Searches | Creepage (s) | Run (s) | Peak (MB) | Rules |")
        print("|---|---|---:|---:|---:|---:|---:|---:|---|", flush=True)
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
                            ok, line = False, "| %s | %s | check failed | | | | | | |" % (label, model)
                        failed |= not ok
                        print(line, file=output, flush=True)
                    continue
                summary = comparison(board)
                failed |= summary is None
                lines = ["### " + label, summary or "Comparison incomplete."]
        except Exception:
            # Exceptions can contain board paths, rule names and diagnostics.
            if mode == "creepage":
                lines = ["| %s | %s | check failed | | | | | | |" % (label, model)
                         for model, _ in creepage_summary.MODES]
            else:
                lines = [label + " check failed."]
            failed = True
        print(*lines, sep="\n", flush=True)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]) if len(sys.argv) == 2 else 1)
