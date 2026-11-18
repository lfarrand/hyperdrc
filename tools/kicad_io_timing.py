#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Time how long KiCad takes to load and to save boards, with its Python module (pcbnew).

Usage:
  python3 tools/kicad_io_timing.py BOARD.kicad_pcb...
  python3 tools/kicad_io_timing.py --demos --repeat 3 --json kicad-io.json

What a check from KiCad's editor costs today is a save (the action plugin saves the board so
that hyperdrc reads what is on screen) and then hyperdrc's own run; this measures the first
part. Each board is loaded with pcbnew.LoadBoard and saved with pcbnew.SaveBoard into a
temporary folder (the input is never written), --repeat times; the best time of each is
reported, with every run in the JSON. Needs KiCad's Python module: run it with the Python
KiCad was built for (on Ubuntu, the system python3 with the kicad package installed).
Exit 1 if a board fails to load or save, or pcbnew can't be imported.
"""
import argparse
import json
import os
import shutil
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench  # noqa: E402  (demo board list)


def import_pcbnew():
    import pcbnew  # noqa: PLC0415  (only where KiCad is installed)
    return pcbnew


def time_board(pcbnew, path, repeat=1, clock=time.perf_counter):
    """{"board", "path", "mb", "load_s", "save_s", "load_runs", "save_runs"} for one board: the
    best of `repeat` loads and saves. Raises RuntimeError if KiCad fails to load or save it."""
    name = os.path.splitext(os.path.basename(path))[0]
    loads, saves = [], []
    tmp = tempfile.mkdtemp(prefix="hyperdrc-kicad-io-")
    try:
        out = os.path.join(tmp, name + ".kicad_pcb")
        for _ in range(max(1, repeat)):
            t0 = clock()
            board = pcbnew.LoadBoard(path)
            t1 = clock()
            if board is None:
                raise RuntimeError("KiCad could not load %s" % path)
            if os.path.exists(out):
                os.remove(out)
            t2 = clock()
            ok = pcbnew.SaveBoard(out, board)
            t3 = clock()
            if ok is False or not os.path.exists(out):
                raise RuntimeError("KiCad could not save %s" % path)
            loads.append(t1 - t0)
            saves.append(t3 - t2)
            del board
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return {"board": name, "path": path, "mb": os.path.getsize(path) / 1e6, "load_s": min(loads),
            "save_s": min(saves), "load_runs": loads, "save_runs": saves}


def table(rows):
    lines = ["| Board | File (MB) | KiCad load (s) | KiCad save (s) |", "|---|---:|---:|---:|"]
    for r in rows:
        if "error" in r:
            lines.append("| %s | | error: %s | |" % (r["board"], r["error"]))
        else:
            lines.append("| %s | %.1f | %.2f | %.2f |" % (r["board"], r["mb"], r["load_s"], r["save_s"]))
    return "\n".join(lines)


def main(argv=None, pcbnew=None, clock=time.perf_counter):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("boards", nargs="*")
    ap.add_argument("--demos", action="store_true", help="add KiCad's bundled demo boards")
    ap.add_argument("--repeat", type=int, default=3, help="loads and saves per board; the best is kept (default 3)")
    ap.add_argument("--json", help="write the results here too")
    a = ap.parse_args(sys.argv[1:] if argv is None else argv)
    if a.repeat < 1:
        ap.error("--repeat needs a whole number from 1")
    boards = list(a.boards) + (bench.demo_boards() if a.demos else [])
    if not boards:
        ap.error("no boards (give some, or --demos with KiCad's demos installed)")
    if pcbnew is None:
        try:
            pcbnew = import_pcbnew()
        except ImportError as e:
            print("kicad_io_timing: KiCad's Python module is not available: %s" % e, file=sys.stderr)
            return 1
    rows = []
    for b in boards:
        try:
            rows.append(time_board(pcbnew, b, a.repeat, clock))
        except Exception as e:  # noqa: BLE001  KiCad's own errors come through SWIG as anything
            rows.append({"board": os.path.splitext(os.path.basename(b))[0], "path": b, "error": str(e)})
    print(table(rows))
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump({"rows": rows}, f, indent=2)
    return 1 if any("error" in r for r in rows) else 0


if __name__ == "__main__":
    sys.exit(main())
