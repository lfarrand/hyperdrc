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
    code = row.get("hyperdrc_exit_code")
    # An unrelated omission (e.g. copper text) need not hide the graphics total.
    # A filtered run may never have read the graphics. Never infer zero from notes.
    ok = complete(report, code)
    partial = (type(code) is int and code in (2, 3) and isinstance(report, dict)
               and report.get("complete") is False and creepage_summary.unfiltered(report))
    if "error" in row or not (ok or partial):
        return False, "Comparison incomplete."
    stats = report["stats"]
    graphics, items = stats["copper_graphics_not_checked"], stats["items_not_checked"]
    if type(graphics) is not int or type(items) is not int or not 0 <= graphics <= items < 2**64:
        raise ValueError("invalid graphics count")
    total = " Unchecked copper graphics %d." % graphics
    if not ok:
        return False, "Comparison incomplete." + total
    c = row["compare"]
    counts = (c["both"], c["missed"], c["extra"], c["severity_diff"], c["capped"], c["overlap"],
              c["creepage_unchecked"], report["threads"], stats["pairs_tested"])
    times = (row["hyperdrc_s"], row["kicad_s"], report["seconds"])
    if (not all(type(n) is int and n >= 0 for n in counts) or report["threads"] == 0
            or not all(measurement(t) for t in times)):
        raise ValueError("invalid summary")
    return True, ("Matched %d, missed %d, extra %d, severity differences %d, beyond limit %d, "
                  "overlaps %d, creepage findings excluded %d, threads %d, pairs tested %d. "
                  "HyperDRC %.3f s, KiCad %.3f s, check %.3f s." % (counts + times) + total)


def creepage_result(label, model, board, args):
    """Return a success flag and a row. Never copy diagnostic text into the row."""
    result = creepage_summary.run("build/hyperdrc", str(board), args, timeout=900, max_mb=5000)
    # The pinned snapshot has applicable rules and nearby pairs. Losing the
    # rule file must not look like agreement with its zero-finding reference.
    return creepage_summary.checked_row(label, model, *result, show_resources=True, require_search=label == "Pinned")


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
                ok, summary = comparison(board)
                failed |= not ok
                lines = ["### " + label, summary]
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
