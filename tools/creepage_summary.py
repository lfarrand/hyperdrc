#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Creepage on boards whose details may not be shown (CI's private MPS board): runs hyperdrc in
KiCad's model (--creepage-kicad) and in the physical one (the default) and prints a Markdown
table of summary numbers only: findings, net pairs, searches, the creepage stage's time, the
whole run's time and peak memory, and how many custom rules were applied. No net, position or
item id is printed.

  python3 tools/creepage_summary.py --hyperdrc build/hyperdrc "LABEL=BOARD.kicad_pcb" ...
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import time

MODES = [("KiCad's model", ["--creepage-kicad"]), ("physical", [])]

# Runs a command and prints its exit code and peak memory (KB): a process of its own per run,
# since a process's children's peak covers every child it ever had. The first argument caps the
# command's address space in MB (0: no cap), so a run that would exhaust the machine fails on
# its own instead of taking the runner down with it.
MEASURE = ("import resource, subprocess, sys; m = int(sys.argv[1]) << 20; "
           "cap = (lambda: resource.setrlimit(resource.RLIMIT_AS, (m, m))) if m > 0 else None; "
           "c = subprocess.run(sys.argv[2:], preexec_fn=cap).returncode; "
           "print(c, resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)")


def run(binary, board, extra, runner=subprocess.run, clock=time.perf_counter, timeout=None, max_mb=0):
    """One hyperdrc run: (exit code, report or None, seconds, peak memory in MB). Exit code
    None: it ran out of time. `max_mb` caps its memory (0: no cap)."""
    with tempfile.TemporaryDirectory() as tmp:
        report = os.path.join(tmp, "r.json")
        t0 = clock()
        try:
            p = runner([sys.executable, "-c", MEASURE, str(int(max_mb)), binary, "--input", board, "--report", report, "-q", "--timing"] + list(extra),
                       capture_output=True, text=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return None, None, clock() - t0, 0.0
        secs = clock() - t0
        code, mb = 1, 0.0
        try:
            c, kb = (p.stdout or "").split()[-2:]
            code, mb = int(c), int(kb) / 1024
        except ValueError:
            pass
        rep = None
        if code in (0, 2, 3) and os.path.exists(report):
            with open(report, encoding="utf-8") as f:
                rep = json.load(f)
        return code, rep, secs, mb


def row(label, mode, code, rep, secs, mb):
    if code is None:
        return "| %s | %s | out of time after %.0f s | | | | | | |" % (label, mode, secs)
    if rep is None:
        return "| %s | %s | failed (exit %d) | | | | | | |" % (label, mode, code)
    stats = rep.get("stats", {})
    rules = (rep.get("custom_rules") or {}).get("rules", [])
    applied = sum(1 for r in rules if r.get("status") == "applied")
    not_applied = sum(1 for r in rules if r.get("status") == "not applied")
    return "| %s | %s | %d | %d | %d | %.2f | %.2f | %.0f | %d applied, %d not applied |" % (
        label, mode, (rep.get("counts") or {}).get("creepage", 0), stats.get("creepage_pairs", 0),
        stats.get("creepage_searches", 0), (rep.get("timing") or {}).get("creepage", 0.0), secs, mb, applied, not_applied)


def main(argv=None, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--hyperdrc", required=True)
    ap.add_argument("--timeout", type=float, default=1200, help="seconds allowed for each run (default 1200)")
    ap.add_argument("--max-memory", type=float, default=5000,
                    help="MB of address space allowed for each run, 0 for no cap (default 5000)")
    ap.add_argument("boards", nargs="+", help="LABEL=BOARD")
    a = ap.parse_args(argv)
    # Each row as it is known, so a job stopped part way still shows the rows before.
    print("| Board | Model | Creepage findings | Net pairs | Searches | Creepage (s) | Run (s) | Peak memory (MB) | Custom rules |")
    print("|---|---|---:|---:|---:|---:|---:|---:|---|", flush=True)
    failed = False
    for spec in a.boards:
        label, _, board = spec.rpartition("=")
        for mode, extra in MODES:
            code, rep, secs, mb = run(a.hyperdrc, board, extra, runner, timeout=a.timeout, max_mb=a.max_memory)
            failed |= rep is None
            print(row(label or board, mode, code, rep, secs, mb), flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
