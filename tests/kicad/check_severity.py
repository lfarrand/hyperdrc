#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Compares HyperDRC's --severity options and --exit-code-violations with kicad-cli's.

  python3 tests/kicad/check_severity.py --hyperdrc build/hyperdrc

Runs both checkers with the same options on two boards of this folder: one has a finding of each
severity, the other has only an excluded one. The exit codes must be equal. With a --severity
option, the severities named in the reports and the findings listed must be equal too (without
one HyperDRC lists all its findings, and kicad-cli leaves the excluded ones out). Exit 1 on any
difference.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import bench  # noqa: E402

BOARDS = ["severities", "severity_exclusion"]
OPTIONS = [[], ["--severity-error"], ["--severity-warning"], ["--severity-exclusions"],
           ["--severity-error", "--severity-warning"], ["--severity-warning", "--severity-exclusions"], ["--severity-all"]]


def run(cmd, report, runner=subprocess.run):
    """(exit code, the report's severities, its findings in the types HyperDRC checks)"""
    bench.fresh(report)
    p = runner(cmd, capture_output=True, text=True)
    if not os.path.exists(report):
        raise RuntimeError("%s failed: %s" % (cmd[0], (p.stderr or p.stdout or "no report").strip()))
    with open(report, encoding="utf-8") as f:
        data = json.load(f)
    found = sorted((v["type"], sorted(i["uuid"] for i in v["items"])) for v in data["violations"] if v["type"] in bench.TYPES)
    return p.returncode, data.get("included_severities"), found


def check(board, options, hyperdrc, kicad, tmp, runner=subprocess.run):
    """What differs between the two checkers for one board and one set of options."""
    path = os.path.join(HERE, board + ".kicad_pcb")
    args = options + ["--exit-code-violations"]
    k_report, h_report = os.path.join(tmp, "kicad.json"), os.path.join(tmp, "hyperdrc.json")
    k = run([kicad, "pcb", "drc", "--format", "json", "--output", k_report] + args + [path], k_report, runner)
    h = run([hyperdrc, "--input", path, "--report", h_report, "-q"] + args, h_report, runner)
    names = ["exit code", "severities", "findings"] if options else ["exit code"]
    return ["%s %s: %s %s, KiCad %s" % (board, " ".join(args), name, ours, theirs)
            for name, ours, theirs in zip(names, h, k) if ours != theirs]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--hyperdrc", required=True, help="path to hyperdrc")
    args = ap.parse_args(argv)
    kicad = bench.find_kicad_cli()
    if not kicad:
        print("kicad-cli not found (set KICAD_CLI)", file=sys.stderr)
        return 1
    problems = []
    with tempfile.TemporaryDirectory() as tmp:
        for board in BOARDS:
            for options in OPTIONS:
                problems += check(board, options, args.hyperdrc, kicad, tmp)
    for p in problems:
        print(p)
    print("%d runs compared, %d differences" % (len(BOARDS) * len(OPTIONS), len(problems)))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
