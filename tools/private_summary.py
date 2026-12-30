#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Run the private board job. Only fixed labels and numeric results may leave the job."""
import contextlib
import json
import os
import re
import subprocess
from pathlib import Path
import sys
import tempfile

import bench
import creepage_summary
import edit_bench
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


def edit_sample(raw, code):
    """Keep every byte except the three run fields. Serve removes line breaks."""
    report = json.loads(raw)
    if not complete(report, code):
        raise ValueError("incomplete check")
    stats, timing = report["stats"], report["timing"]
    counts = (stats["creepage_pairs"], stats["creepage_searches"])
    times = (timing["creepage"], timing["total"])
    if (not all(type(n) is int and n > 0 for n in counts)
            or not all(measurement(t) for t in times)
            or not measurement(report["seconds"])
            or type(report["threads"]) is not int or report["threads"] <= 0):
        raise ValueError("invalid edit measurement")
    # Match only the consecutive fields that write_report emits before stats.
    stable, removed = re.subn(r'  "seconds": [0-9.eE+-]+,  "threads": [0-9]+,  "timing": \{[^{}]*\},(?=  "stats": )',
                              "", raw.replace("\n", ""), count=1)
    if not removed:
        raise ValueError("invalid report layout")
    return stable, counts, times


def serve_sample(proc, board):
    proc.stdin.write(json.dumps({"op": "check", "input": board}) + "\n")
    proc.stdin.flush()
    line = proc.stdout.readline()
    reply = json.loads(line)
    if reply.get("ok") is not True or reply.get("op") != "check" or "error" in reply:
        raise ValueError("check failed")
    # Keep the checker's formatting, including the spelling of every distance.
    raw = line.rstrip("\n").partition('"report":')[2]
    if not raw.endswith("}"):
        raise ValueError("missing report")
    return edit_sample(raw[:-1], reply["exit_code"])


def cache_counts(log, searches):
    """Require a full pass and a local pass, including on Windows."""
    passes = re.findall(rb"^creepage (full|local), (\d+) reused, (\d+) searched\r?$", log, re.M)
    if len(passes) != 2 or passes[0][0] != b"full" or passes[1][0] != b"local":
        raise ValueError("no warm check")
    reused, searched = map(int, passes[1][1:])
    if reused + searched != searches:
        raise ValueError("inconsistent search count")
    return reused, searched


def one_track(binary, board, args):
    """Time one move on an isolated copy and verify it in a fresh process."""
    cmd = [binary, "--timing", "-q", *args]
    with tempfile.TemporaryDirectory() as folder:
        copy = edit_bench.copy_board_bundle(str(board), folder)
        with open(copy, encoding="utf-8", newline="") as handle:
            original = handle.read()
        scan = edit_bench.scan_board(original, 0, track_only=True)
        edited = edit_bench.edit_move_track(original, scan, 0)
        with tempfile.TemporaryFile() as log, subprocess.Popen(
                [*cmd, "--serve", "-v"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                stderr=log, text=True, encoding="utf-8") as proc:
            try:
                edit_bench.send_hello(proc)
                _, _, cold = serve_sample(proc, copy)
                edit_bench.write_atomic(copy, edited)
                warm, counts, elapsed = serve_sample(proc, copy)
                edit_bench.send_quit(proc)
                if proc.wait(timeout=30):
                    raise ValueError("server failed")
                log.seek(0)
                reused, searched = cache_counts(log.read(), counts[1])
            finally:
                if proc.poll() is None:
                    proc.kill()
        fresh = subprocess.run([*cmd, "--input", copy, "--report", "-"], stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, text=True, encoding="utf-8", timeout=900)
        expected, _, check = edit_sample(fresh.stdout, fresh.returncode)
        if warm != expected:
            raise ValueError("edit mismatch")
    return ("Pairs %d, searches %d, reused %d, repeated %d. Creepage and total seconds, initial %.6f / %.6f, "
            "warm %.6f / %.6f, fresh %.6f / %.6f." % (counts + (reused, searched) + cold + elapsed + check))


def main(mode):
    if mode not in ("compare", "creepage", "edit"):
        return 1
    failed = False
    if mode == "creepage":
        print("| Board | Model | Findings or status | Net pairs | Searches | Creepage (s) | Run (s) | Peak (MB) | Rules |")
        print("|---|---|---:|---:|---:|---:|---:|---:|---|", flush=True)
    for label, root in (("Pinned", "mps-pinned"), ("Live", "mps")):
        if mode == "edit" and label != "Pinned":
            continue
        try:
            output = sys.stdout
            with open(os.devnull, "w") as sink, contextlib.redirect_stdout(sink), contextlib.redirect_stderr(sink):
                board, = Path(root).rglob("MPS_Switching_Cell.kicad_pcb")
                if mode == "edit":
                    for model, args in creepage_summary.MODES:
                        try:
                            summary = one_track("build/hyperdrc", board, args)
                        except Exception:
                            failed = True
                            summary = "Check failed."
                        print(label, model, summary, file=output, flush=True)
                    continue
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
