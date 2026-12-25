#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Time KiCad 10/11 IPC Board.get_as_string() against Board.save_copy() / saved files.

Connects to a running KiCad PCB editor over the IPC API (kipy), measures
Board.get_as_string() and Board.save_copy(), compares the serialized board text,
and optionally compares HyperDRC reports on both copies.

  python3 tools/ipc_board_timing.py --repeat 3 --hyperdrc build/hyperdrc --markdown
"""
import argparse
import difflib
import importlib
import json
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "kicad_plugin"))
from hyperdrc.ipc_action import board_file_path  # noqa: E402


def connect_board(kipy_mod=None, socket_path=None, token=None, env=None):
    """Connect to a live KiCad editor over IPC and return (client, board, source_path)."""
    env = os.environ if env is None else env
    if kipy_mod is None:
        try:
            kipy_mod = importlib.import_module("kipy")
        except ImportError as exc:
            raise RuntimeError("kicad-python (kipy) is not installed") from exc
    kwargs = {}
    sock = socket_path if socket_path is not None else env.get("KICAD_API_SOCKET")
    tok = token if token is not None else env.get("KICAD_API_TOKEN")
    if sock:
        kwargs["socket_path"] = sock
    if tok:
        kwargs["kicad_token"] = tok
    client = kipy_mod.KiCad(**kwargs)
    ping = getattr(client, "ping", None)
    if callable(ping):
        ping()
    board = client.get_board()
    if board is None:
        raise RuntimeError("no board is open in KiCad")
    return client, board, board_file_path(board)


def _summarize_runs(runs, text):
    data = text.encode("utf-8")
    return {
        "runs": [round(t, 6) for t in runs],
        "best": round(min(runs), 6),
        "median": round(statistics.median(runs), 6),
        "bytes": len(data),
    }


def time_get_as_string(board, repeat=3, clock=time.perf_counter):
    """Time board.get_as_string() over `repeat` runs; return (stats_dict, last_text)."""
    if repeat < 1:
        raise ValueError("repeat must be >= 1")
    get_as_string = getattr(board, "get_as_string", None)
    if not callable(get_as_string):
        raise RuntimeError("KiCad IPC board does not expose get_as_string()")
    runs = []
    last_text = ""
    for _ in range(repeat):
        t0 = clock()
        text = get_as_string()
        dt = clock() - t0
        if not isinstance(text, str) or not text:
            raise RuntimeError("KiCad IPC get_as_string() returned empty text")
        runs.append(dt)
        last_text = text
    return _summarize_runs(runs, last_text), last_text


def _invoke_save_copy(save_copy, path):
    try:
        save_copy(path, overwrite=True)
    except TypeError:
        save_copy(path)


def time_save_copy(board, repeat=3, clock=time.perf_counter):
    """Time board.save_copy() into a temporary file over `repeat` runs; return (stats_dict, text)."""
    if repeat < 1:
        raise ValueError("repeat must be >= 1")
    save_copy = getattr(board, "save_copy", None)
    if not callable(save_copy):
        raise RuntimeError("KiCad IPC board does not expose save_copy()")
    tmp = tempfile.mkdtemp(prefix="hyperdrc-ipc-timing-")
    try:
        out_path = os.path.join(tmp, "board.kicad_pcb")
        runs = []
        for _ in range(repeat):
            if os.path.exists(out_path):
                os.remove(out_path)
            t0 = clock()
            _invoke_save_copy(save_copy, out_path)
            dt = clock() - t0
            if not os.path.exists(out_path):
                raise RuntimeError("KiCad IPC save_copy() did not write %s" % out_path)
            runs.append(dt)
        saved_text = Path(out_path).read_text(encoding="utf-8")
        return _summarize_runs(runs, saved_text), saved_text
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def compare_texts(ipc_text, saved_text):
    """Compare text from get_as_string() against a saved board file."""
    ipc_bytes = len(ipc_text.encode("utf-8"))
    saved_bytes = len(saved_text.encode("utf-8"))
    exact = ipc_text == saved_text
    diff_lines = 0
    if not exact:
        diff = difflib.unified_diff(
            saved_text.splitlines(),
            ipc_text.splitlines(),
            fromfile="saved",
            tofile="get_as_string",
            n=0,
        )
        for line in diff:
            if (line.startswith("+") or line.startswith("-")) and not line.startswith(("+++", "---")):
                diff_lines += 1
    return {
        "ipc_bytes": ipc_bytes,
        "saved_bytes": saved_bytes,
        "exact_match": exact,
        "diff_lines": diff_lines,
    }


def normalize_report(report_text):
    """Parse a HyperDRC JSON report and strip run-specific fields for parity comparison."""
    data = json.loads(report_text)
    for key in ("source", "seconds", "threads", "timing"):
        data.pop(key, None)
    return json.dumps(data, sort_keys=True, separators=(",", ":"))


def compare_hyperdrc_reports(binary, ipc_text, saved_text, project=None, custom_rules=None,
                             run=subprocess.run):
    """Run hyperdrc on both board texts and verify identical exit codes and normalized reports."""
    tmp = tempfile.mkdtemp(prefix="hyperdrc-ipc-cmp-")
    try:
        pcb = os.path.join(tmp, "board.kicad_pcb")
        if custom_rules and os.path.isfile(custom_rules):
            shutil.copyfile(custom_rules, os.path.join(tmp, "board.kicad_dru"))
        cmd = [str(binary), "--input", pcb, "--report", "-", "--threads", "1"]
        if project and os.path.isfile(project):
            cmd += ["--project", str(project)]
        else:
            cmd += ["--no-project"]
        results = {}
        for label, text in (("ipc", ipc_text), ("saved", saved_text)):
            Path(pcb).write_bytes(text.encode("utf-8"))
            proc = run(cmd, capture_output=True, text=True, check=False)
            if proc.returncode not in (0, 2, 3):
                return {
                    "exit_ipc": proc.returncode if label == "ipc" else results.get("ipc", (None,))[0],
                    "exit_saved": proc.returncode if label == "saved" else None,
                    "reports_equal": False,
                    "error": "hyperdrc failed on %s (exit %d): %s" % (label, proc.returncode, proc.stderr.strip()),
                }
            results[label] = (proc.returncode, normalize_report(proc.stdout))
        exit_ipc, norm_ipc = results["ipc"]
        exit_saved, norm_saved = results["saved"]
        equal = exit_ipc == exit_saved and norm_ipc == norm_saved
        return {
            "exit_ipc": exit_ipc,
            "exit_saved": exit_saved,
            "reports_equal": equal,
            "error": "" if equal else "HyperDRC reports differ between get_as_string() and saved board",
        }
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def run_benchmark(repeat=3, socket_path=None, token=None, saved_path=None,
                  include_save_copy=True, hyperdrc=None, kipy_mod=None,
                  clock=time.perf_counter, env=None, run=subprocess.run):
    """Run the full IPC timing and parity comparison against a live KiCad editor."""
    _, board, source = connect_board(kipy_mod=kipy_mod, socket_path=socket_path, token=token, env=env)
    get_stats, ipc_text = time_get_as_string(board, repeat=repeat, clock=clock)

    save_stats = None
    saved_text = None
    if include_save_copy:
        save_stats, saved_text = time_save_copy(board, repeat=repeat, clock=clock)
    if saved_path:
        saved_text = Path(saved_path).read_text(encoding="utf-8")

    text_cmp = compare_texts(ipc_text, saved_text) if saved_text is not None else None
    drc_cmp = None
    if hyperdrc and saved_text is not None:
        base_src = saved_path or source
        project = os.path.splitext(base_src)[0] + ".kicad_pro" if base_src else None
        custom_rules = os.path.splitext(base_src)[0] + ".kicad_dru" if base_src else None
        drc_cmp = compare_hyperdrc_reports(
            hyperdrc, ipc_text, saved_text, project=project, custom_rules=custom_rules, run=run,
        )

    return {
        "board": os.path.basename(saved_path or source) or "board.kicad_pcb",
        "source": saved_path or source,
        "repeat": repeat,
        "get_as_string": get_stats,
        "save_copy": save_stats,
        "text_compare": text_cmp,
        "hyperdrc_compare": drc_cmp,
    }


def format_markdown(result):
    """Format a run_benchmark result as a Markdown table ready for docs/BENCHMARKS.md."""
    g = result["get_as_string"]
    s = result.get("save_copy")
    size_mb = g["bytes"] / 1_000_000.0
    save_cell = ("%.3f / %.3f" % (s["best"], s["median"])) if s else "n/a"
    ratio_cell = ("%.2fx" % (s["best"] / g["best"])) if (s and g["best"] > 0) else "n/a"
    text_cmp = result.get("text_compare")
    if text_cmp is None:
        text_cell = "not compared"
    elif text_cmp["exact_match"]:
        text_cell = "exact match"
    else:
        text_cell = "%d diff lines" % text_cmp["diff_lines"]
    drc_cmp = result.get("hyperdrc_compare")
    if drc_cmp is None:
        drc_cell = "not run"
    else:
        drc_cell = "identical (exit %d)" % drc_cmp["exit_ipc"] if drc_cmp["reports_equal"] else "DIFFER"

    lines = [
        "| Board | Size (MB) | `get_as_string()` best / med (s) | `save_copy()` best / med (s) | Save / IPC | Text match | HyperDRC report |",
        "|---|---:|---:|---:|---:|---|---|",
        "| %s | %.1f | %.3f / %.3f | %s | %s | %s | %s |" % (
            result["board"], size_mb, g["best"], g["median"], save_cell, ratio_cell, text_cell, drc_cell,
        ),
    ]
    return "\n".join(lines)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repeat", type=int, default=3, help="number of timed runs (default 3)")
    ap.add_argument("--socket", default=None, help="override KICAD_API_SOCKET")
    ap.add_argument("--token", default=None, help="override KICAD_API_TOKEN")
    ap.add_argument("--saved", default=None, help="saved .kicad_pcb file to compare against")
    ap.add_argument("--no-save-copy", action="store_true", help="skip timing board.save_copy()")
    ap.add_argument("--hyperdrc", default=None, help="hyperdrc binary to compare DRC reports on both copies")
    ap.add_argument("--json", dest="json_out", default=None, help="write JSON result to FILE ('-' for stdout)")
    ap.add_argument("--markdown", action="store_true", help="print a Markdown table for docs/BENCHMARKS.md")
    args = ap.parse_args(argv)

    if args.repeat < 1:
        ap.error("--repeat must be >= 1")
    try:
        result = run_benchmark(
            repeat=args.repeat,
            socket_path=args.socket,
            token=args.token,
            saved_path=args.saved,
            include_save_copy=not args.no_save_copy,
            hyperdrc=args.hyperdrc,
        )
    except Exception as exc:
        print("ipc_board_timing: %s" % exc, file=sys.stderr)
        return 1

    if args.json_out == "-":
        print(json.dumps(result, indent=2))
    elif args.json_out:
        Path(args.json_out).write_bytes((json.dumps(result, indent=2) + "\n").encode("utf-8"))

    if args.markdown or not args.json_out:
        print(format_markdown(result))

    drc_cmp = result.get("hyperdrc_compare")
    if drc_cmp is not None and not drc_cmp["reports_equal"]:
        print("ipc_board_timing: %s" % drc_cmp["error"], file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":  # pragma: no cover
    sys.exit(main())
