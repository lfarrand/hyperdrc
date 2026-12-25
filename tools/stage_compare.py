#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Compare two hyperdrc builds on the same boards: the time of each stage, and the reports.

Usage:
  python3 tools/stage_compare.py --before old/hyperdrc --after build/hyperdrc BOARD.kicad_pcb...
  python3 tools/stage_compare.py --before old/hyperdrc --after build/hyperdrc --demos \\
      --repeat 15 --threads 1,2,0 --json stages.json

For each board and each number of threads (0: hyperdrc's default) the two builds run in turn,
which goes first changing each time, so a load that comes and goes falls on both. The table
gives, for each build, the run with the lowest total of --repeat, by stage; the median total is
in the JSON with every run. The load average before and after is printed and recorded: times
from a busy machine show little. No KiCad is needed.

The exit codes must agree. The reports must be the same byte for byte, for the two builds and for
every number of threads, after the fields that describe the run ("seconds", "threads", "timing")
are taken out. Exit 1 if one differs, or a run fails.
"""
import argparse
import json
import os
import platform
import re
import statistics
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench  # noqa: E402  (demo board list)

READING = ["map_file", "scan", "parse", "build_board", "read_fills"]
RUN_FIELDS = re.compile(rb'\n  "(?:seconds|threads|timing)": [^\n]*')


def run_once(binary, board, threads, runner=subprocess.run):
    """(stage times in seconds, the exit code and the report without run fields)."""
    cmd = [binary, "--input", board, "--report", "-", "-q", "--timing", "--all-track-errors"]
    if threads:
        cmd += ["--threads", str(threads)]
    p = runner(cmd, capture_output=True)
    if p.returncode not in (0, 2, 3):  # clean, findings, not fully checked
        raise RuntimeError("%s failed on %s (exit %d): %s" % (
            binary, board, p.returncode, p.stderr.decode(errors="replace").strip()[-500:]))
    return json.loads(p.stdout)["timing"], (p.returncode, RUN_FIELDS.sub(b"", p.stdout))


def compare_board(before, after, board, threads, repeat, runner=subprocess.run):
    """One row for each number of threads in `threads`."""
    rows, reference = [], None
    for n in threads:
        runs = {"before": [], "after": []}
        same = True
        for k in range(max(1, repeat)):
            order = [("before", before), ("after", after)]
            for label, binary in order if k % 2 == 0 else reversed(order):
                times, report = run_once(binary, board, n, runner)
                runs[label].append(times)
                reference = report if reference is None else reference
                same = same and report == reference
        rows.append({
            "board": os.path.splitext(os.path.basename(board))[0],
            "mb": round(os.path.getsize(board) / 1e6, 1),
            "threads": n,
            "same_report": same,
            "best": {label: min(r, key=lambda t: t["total"]) for label, r in runs.items()},
            "median_total": {label: statistics.median(t["total"] for t in r) for label, r in runs.items()},
            "runs": runs,
        })
    return rows


def table(rows):
    """Markdown: each build's best run in milliseconds, before -> after."""
    lines = ["| Board | Threads | " + " | ".join(READING) + " | reading | total | Same report |",
             "|---|---:|" + "---:|" * (len(READING) + 2) + "---|"]
    for r in rows:
        b, a = r["best"]["before"], r["best"]["after"]
        cells = [(b[s], a[s]) for s in READING]
        cells += [(sum(x for x, _ in cells), sum(y for _, y in cells)), (b["total"], a["total"])]
        lines.append("| %s | %s | %s | %s |" % (
            r["board"], r["threads"] or "default", " | ".join("%.1f -> %.1f" % (x * 1e3, y * 1e3) for x, y in cells),
            "yes" if r["same_report"] else "**no**"))
    return "\n".join(lines)


def load_average():
    """The 1, 5 and 15 minute load averages, or None where the system has none (Windows)."""
    try:
        return [round(x, 2) for x in os.getloadavg()]
    except (AttributeError, OSError):
        return None


def thread_list(text):
    counts = [int(x) for x in text.split(",")]
    if any(n < 0 for n in counts):
        raise ValueError(text)
    return counts


def main(argv=None, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("boards", nargs="*")
    ap.add_argument("--before", required=True, help="the hyperdrc binary to compare with")
    ap.add_argument("--after", required=True, help="the new hyperdrc binary")
    ap.add_argument("--demos", action="store_true", help="add KiCad's bundled demo boards")
    ap.add_argument("--repeat", type=int, default=5, help="runs of each build for each row (default 5)")
    ap.add_argument("--threads", type=thread_list, default=[0], metavar="N,N...",
                    help="numbers of threads to run with (default 0: hyperdrc's own choice)")
    ap.add_argument("--json", help="write every run here")
    a = ap.parse_args(argv)
    boards = list(a.boards) + (bench.demo_boards() if a.demos else [])
    if not boards:
        print("stage_compare: no boards given", file=sys.stderr)
        return 1
    result = {"machine": platform.platform(), "cores": os.cpu_count(), "repeat": a.repeat, "load_before": load_average(), "rows": []}
    try:
        for board in boards:
            result["rows"] += compare_board(a.before, a.after, board, a.threads, a.repeat, runner)
    except (OSError, RuntimeError, ValueError, KeyError) as e:
        print("stage_compare: %s" % e, file=sys.stderr)
        return 1
    result["load_after"] = load_average()
    print(table(result["rows"]))
    print("\nBest of %d runs each, ms, before -> after. %s, %s cores, load average %s before, %s after." % (
        a.repeat, result["machine"], result["cores"], result["load_before"], result["load_after"]))
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump(result, f, indent=1)
    different = [r["board"] for r in result["rows"] if not r["same_report"]]
    if different:
        print("stage_compare: the reports differ on %s" % ", ".join(sorted(set(different))), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
