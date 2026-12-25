#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Compare two hyperdrc binaries on the same boards: are the reports the same, and how much work
did each do?

  python3 tools/compare_builds.py --base old/hyperdrc --new build/hyperdrc BOARD.kicad_pcb...
  python3 tools/compare_builds.py --base old/hyperdrc --new build/hyperdrc --high-voltage --runs 15
  python3 tools/compare_builds.py --write-high-voltage hv.kicad_pcb     # only write that board

The two binaries take turns, so that a change of the computer's load falls on both. For each
board, thread count and set of options, the table has the pairs tested, the smallest and the
median time of the check (`seconds` in the report: without reading the board), and, on macOS,
the smallest count of instructions retired by the whole process (/usr/bin/time -l). The load
changes the times a lot and the instructions very little. The load average at the start and at
the end is in the output: do not use the times when it is not near 0.

Reports must be the same apart from what describes the run: `seconds`, `threads`, `timing` and
`stats.pairs_tested`. Every run is compared, not only the last one. Exit code 1 if one differs,
and its name is printed. No net, position or item id is printed.

--high-voltage adds a generated board with a net class that needs 8 mm to all other copper on 12
layers: a small part of the copper has a very large clearance. It is a stand-in for the private
MPS Switching Cell board, not a copy of it: its numbers are not that board's numbers.
"""
import argparse
import json
import os
import platform
import random
import re
import statistics
import subprocess
import sys
import tempfile

HV_LAYERS = ["F.Cu"] + ["In%d.Cu" % i for i in range(1, 11)] + ["B.Cu"]
HV_RULES = """(version 1)
(rule "high voltage" (condition "A.NetClass == 'HV' && B.NetClass != 'HV'") (constraint clearance (min 8mm)))
(rule "high voltage phases" (condition "A.NetClass == 'HV' && B.NetClass == 'HV' && A.NetName != B.NetName")
  (constraint clearance (min 3mm)))
(rule "high voltage holes" (condition "A.NetClass == 'HV' && B.NetClass != 'HV'") (constraint hole_clearance (min 8mm)))
(rule "gate loops" (condition "A.NetName == 'GATE*' && B.NetName != 'GATE*'") (constraint clearance (min 0.3mm)))
"""


def high_voltage_board(seed=1, tracks=7000):
    """The text of a 120 x 80 mm board: high voltage copper at the left, a dense control part at
    the right, about `tracks` tracks and a via for every eight of them."""
    r = random.Random(seed)
    out = ['(kicad_pcb (version 20241229) (generator "compare_builds")', ' (general (thickness 1.6))', ' (layers']
    out += ['  (%d "%s" signal)' % (0 if n == 0 else 2 if n == 11 else 2 * n + 2, name) for n, name in enumerate(HV_LAYERS)]
    out += ['  (25 "Edge.Cuts" user)', ' )']
    count = 0

    def item(text):
        nonlocal count
        count += 1
        out.append(' (%s (uuid "00000000-0000-4000-8000-%012d"))' % (text, count))

    item('gr_rect (start 0 0) (end 120 80) (stroke (width 0.1) (type solid)) (fill no) (layer "Edge.Cuts")')
    hv = tracks // 25
    for k in range(hv):
        net = k % 2
        x, y = 2 + r.random() * 20, 2 + net * 40 + r.random() * 36
        item('segment (start %.4f %.4f) (end %.4f %.4f) (width 1) (layer "%s") (net "HV%d")'
             % (x, y, x + r.random() * 6, y, HV_LAYERS[k % 12], net))
    nets = ["GND", "+15V"] + ["GATE%d" % i for i in range(20)] + ["SIG%d" % i for i in range(200)]
    for k in range(tracks - hv):
        # Rows of 0.25 mm: most neighbours are legal, some of the tracks across them are not.
        x, y = 30 + r.random() * 85, 1 + 0.5 * r.randrange(156)
        length, net = 0.5 + r.random() * 3, r.choice(nets)
        item('segment (start %.4f %.4f) (end %.4f %.4f) (width 0.15) (layer "%s") (net "%s")'
             % (x, y, x + length, y, HV_LAYERS[r.randrange(12)], net))
        if k % 8 == 0:
            item('via (at %.4f %.4f) (size 0.5) (drill 0.25) (layers "F.Cu" "B.Cu") (net "%s")' % (x, y, net))
    return "\n".join(out) + "\n)\n"


def write_high_voltage(path, seed=1, tracks=7000):
    """Write the board, its project and its rules."""
    base = os.path.splitext(path)[0]
    project = {"board": {"design_settings": {"rules": {"min_clearance": 0.0, "min_copper_edge_clearance": 0.5,
                                                       "min_hole_clearance": 0.25, "min_hole_to_hole": 0.25}}},
               "net_settings": {"classes": [{"name": "Default", "clearance": 0.15}, {"name": "HV", "clearance": 0.5, "priority": 0}],
                                "netclass_patterns": [{"netclass": "HV", "pattern": "HV*"}]}}
    for name, text in ((path, high_voltage_board(seed, tracks)), (base + ".kicad_pro", json.dumps(project, indent=1) + "\n"),
                       (base + ".kicad_dru", HV_RULES)):
        with open(name, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)


def findings_of(report):
    """The report without what describes the run, as text."""
    rest = {k: v for k, v in report.items() if k not in ("seconds", "threads", "timing")}
    rest["stats"] = {k: v for k, v in report.get("stats", {}).items() if k != "pairs_tested"}
    return json.dumps(rest, indent=1)


def run(binary, board, options, runner=subprocess.run, system=None):
    """One run: {"findings", "count", "pairs", "seconds", "timing", "instructions"}."""
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "r.json")
        cmd = [binary, "--input", board, "--report", path, "-q", "--timing"] + list(options)
        mac = (system or platform.system()) == "Darwin"
        p = runner((["/usr/bin/time", "-l"] if mac else []) + cmd, capture_output=True, text=True)
        if p.returncode not in (0, 2, 3) or not os.path.exists(path):
            raise RuntimeError("%s failed on %s: %s" % (binary, os.path.basename(board), (p.stderr or "no report").strip()[:500]))
        with open(path, encoding="utf-8") as f:
            report = json.load(f)
    m = re.search(r"(\d+)\s+instructions retired", p.stderr or "")
    return {"findings": findings_of(report), "count": len(report.get("violations", [])), "pairs": report["stats"]["pairs_tested"],
            "seconds": report["seconds"], "timing": report.get("timing", {}), "instructions": int(m.group(1)) if m else None}


def summary(runs):
    counts = [r["instructions"] for r in runs if r["instructions"]]
    stages = sorted({k for r in runs for k in r["timing"]})
    return {"pairs": runs[0]["pairs"], "min_ms": 1000 * min(r["seconds"] for r in runs),
            "median_ms": 1000 * statistics.median(r["seconds"] for r in runs), "instructions": min(counts) if counts else None,
            "stages_ms": {s: 1000 * min(r["timing"].get(s, 0.0) for r in runs) for s in stages}}


def compare(base, new, board, options, runs, runner=subprocess.run, system=None):
    """`runs` runs of each binary, in turns: a row of the table."""
    results = ([], [])
    for k in range(runs):
        for which in ((0, 1) if k % 2 == 0 else (1, 0)):
            results[which].append(run((base, new)[which], board, options, runner, system))
    first = results[0][0]
    return {"board": os.path.basename(board), "options": " ".join(options), "findings": first["count"],
            "same": all(r["findings"] == first["findings"] for side in results for r in side),
            "base": summary(results[0]), "new": summary(results[1])}


def table(rows):
    def ratio(a, b):
        return "%.2f" % (b / a) if a and b is not None else ""

    out = ["| Board | Options | Findings | Same report | Pairs, base | Pairs, new | Check min (median) ms, base | Check min (median) ms, new |"
           " Instructions new / base |", "|---|---|---:|---|---:|---:|---:|---:|---:|"]
    for r in rows:
        a, b = r["base"], r["new"]
        out.append("| %s | %s | %d | %s | %d | %d | %.1f (%.1f) | %.1f (%.1f) | %s |"
                   % (r["board"], r["options"], r["findings"], "yes" if r["same"] else "**NO**", a["pairs"], b["pairs"], a["min_ms"],
                      a["median_ms"], b["min_ms"], b["median_ms"], ratio(a["instructions"], b["instructions"])))
    return "\n".join(out)


def load():
    return [round(x, 2) for x in os.getloadavg()] if hasattr(os, "getloadavg") else None


def main(argv=None, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("boards", nargs="*")
    ap.add_argument("--base", help="the hyperdrc binary to compare with")
    ap.add_argument("--new", help="the hyperdrc binary under test")
    ap.add_argument("--runs", type=int, default=5, help="runs of each binary (default 5)")
    ap.add_argument("--threads", type=int, action="append", help="repeatable (default 1)")
    ap.add_argument("--options", action="append", default=[],
                    help='more hyperdrc options as one text, e.g. --options="--all-track-errors --creepage-kicad"; repeatable: '
                    "each set gets its own rows")
    ap.add_argument("--high-voltage", action="store_true", help="add the generated high voltage board")
    ap.add_argument("--write-high-voltage", metavar="FILE", help="write that board (.kicad_pcb, .kicad_pro, .kicad_dru) and stop")
    ap.add_argument("--json", help="write the results here too")
    args = ap.parse_args(argv)
    if args.write_high_voltage:
        write_high_voltage(args.write_high_voltage)
        return 0
    if not args.base or not args.new or args.runs < 1 or not (args.boards or args.high_voltage):
        ap.error("--base, --new, at least one run and a board (or --high-voltage) are needed")
    rows, before = [], load()
    with tempfile.TemporaryDirectory() as tmp:
        boards = list(args.boards)
        if args.high_voltage:
            boards.append(os.path.join(tmp, "high_voltage.kicad_pcb"))
            write_high_voltage(boards[-1])
        for board in boards:
            for threads in args.threads or [1]:
                for more in args.options or [""]:
                    rows.append(compare(args.base, args.new, board, ["--threads", str(threads)] + more.split(), args.runs, runner))
    result = {"load_before": before, "load_after": load(), "cpus": os.cpu_count(), "system": platform.platform(), "runs": args.runs,
              "rows": rows}
    print(table(rows))
    print("\nLoad average (1, 5, 15 min) before %s, after %s; %s logical CPUs; %d runs each."
          % (before, result["load_after"], result["cpus"], args.runs))
    if args.json:
        with open(args.json, "w", encoding="utf-8", newline="\n") as f:
            json.dump(result, f, indent=1)
    different = [r for r in rows if not r["same"]]
    for r in different:
        print("DIFFERENT REPORTS: %s %s" % (r["board"], r["options"]), file=sys.stderr)
    return 1 if different else 0


if __name__ == "__main__":
    sys.exit(main())
