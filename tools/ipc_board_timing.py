#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Time KiCad 10.0.9 IPC Board.get_as_string() against Board.save_as() / saved files.

Connects to a running KiCad PCB editor over the IPC API (kipy), measures
Board.get_as_string() and Board.save_as(), compares the serialized board text,
and optionally compares HyperDRC reports on both copies. Use a disposable
project in a read-only directory for save_as(). For normal editing, use
--no-save-copy and optionally --saved FILE.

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
from hyperdrc.findings import sync_rule_files  # noqa: E402
from hyperdrc.ipc_action import (  # noqa: E402
    IPC_TIMEOUT_MS, _BoardSession, board_file_path, ipc_rule_paths, save_board_copy,
)


def connect_board(kipy_mod=None, socket_path=None, token=None, env=None):
    """Connect to a live KiCad editor over IPC and return (client, board, source_path)."""
    env = os.environ if env is None else env
    if kipy_mod is None:
        try:
            kipy_mod = importlib.import_module("kipy")
        except ImportError as exc:
            raise RuntimeError("kicad-python (kipy) is not installed") from exc
    kwargs = {"timeout_ms": IPC_TIMEOUT_MS}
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


def time_get_as_string(board, repeat=3, clock=time.perf_counter, session=None):
    """Time board.get_as_string() over `repeat` runs; return (stats_dict, last_text)."""
    if repeat < 1:
        raise ValueError("repeat must be >= 1")
    get_as_string = getattr(board, "get_as_string", None)
    if not callable(get_as_string):
        raise RuntimeError("KiCad IPC board does not expose get_as_string()")
    runs = []
    last_text = ""
    for _ in range(repeat):
        if session is not None:
            session.require_current()
        t0 = clock()
        text = get_as_string()
        dt = clock() - t0
        if not isinstance(text, str) or not text:
            raise RuntimeError("KiCad IPC get_as_string() returned empty text")
        runs.append(dt)
        last_text = text
    return _summarize_runs(runs, last_text), last_text


def time_save_copy(board, repeat=3, clock=time.perf_counter, session=None):
    """Time SaveCopyOfDocument without writing the adjacent project or rule files."""
    if repeat < 1:
        raise ValueError("repeat must be >= 1")
    with tempfile.TemporaryDirectory(prefix="hyperdrc-ipc-timing-") as tmp:
        output = Path(tmp) / "board.kicad_pcb"
        runs = []
        for _ in range(repeat):
            if session is not None:
                session.require_current()
            runs.append(save_board_copy(board, output, clock))
        saved_text = output.read_bytes().decode("utf-8")
        return _summarize_runs(runs, saved_text), saved_text


def _changed_lines(saved, ipc):
    # Matching millions of repeated property lines at once makes SequenceMatcher
    # quadratic on Jetson. Split at identical UUID lines in the same order.
    # Include line endings in the anchors as well as in the intervening text.
    anchors = {line: i for i, line in enumerate(saved) if line.lstrip().startswith('(uuid "')}
    start_i = start_j = changes = 0
    for j, line in enumerate(ipc):
        i = anchors.get(line, -1)
        if i < start_i:
            continue
        changes += _block_changes(saved[start_i:i], ipc[start_j:j])
        start_i, start_j = i + 1, j + 1
    return changes + _block_changes(saved[start_i:], ipc[start_j:])


def _block_changes(a, b):
    if a == b:
        return 0
    matches = difflib.SequenceMatcher(None, a, b).get_matching_blocks()
    return len(a) + len(b) - 2 * sum(m.size for m in matches)


def compare_texts(ipc_text, saved_text):
    """Compare text from get_as_string() against a saved board file."""
    ipc_bytes = len(ipc_text.encode("utf-8"))
    saved_bytes = len(saved_text.encode("utf-8"))
    exact = ipc_text == saved_text
    diff_lines = 0
    if not exact:
        diff_lines = _changed_lines(saved_text.splitlines(keepends=True), ipc_text.splitlines(keepends=True))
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
        # Freeze both settings files before either check. A save during
        # the first run must not change the inputs to the second.
        sync_rule_files(pcb, custom_rules, project)
        project = os.path.join(tmp, "board.kicad_pro")
        cmd = [str(binary), "--input", pcb, "--report", "-", "--threads", "1"]
        if os.path.isfile(project):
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


def _input_paths(board, source, saved_path, hyperdrc):
    # --saved changes the comparison file. The open board still needs protection.
    for filename in (source, saved_path):
        if filename:
            path = Path(filename)
            yield path
            yield path.with_suffix(".kicad_pro")
            yield path.with_suffix(".kicad_dru")
    # KiCad's project can have a different name from the board.
    for path in ipc_rule_paths(board, source):
        if path:
            yield Path(path)
    project = getattr(getattr(board, "document", None), "project", None)
    if getattr(project, "name", ""):
        for suffix in (".kicad_pro", ".kicad_dru"):
            yield Path(getattr(project, "path", "") or ".") / (project.name + suffix)
    if hyperdrc:
        yield Path(hyperdrc)
        executable = shutil.which(hyperdrc)
        if executable:
            yield Path(executable)


def _check_json_output(output, inputs):
    # Resolve paths even if the project or rules file does not exist yet.
    # samefile also catches hard links and case aliases on case-insensitive volumes.
    resolved = output.resolve()
    for path in inputs:
        if resolved != path.resolve():
            try:
                if not output.samefile(path):
                    continue
            except FileNotFoundError:
                continue
        raise ValueError("--json must not name an input file (%s)" % path)


def _write_json(output, inputs, result):
    # Recheck after measurement. Replace the file so a link created after
    # the last check cannot direct a write into the board or the checker.
    f = tempfile.NamedTemporaryFile(dir=output.parent, delete=False)
    temp = Path(f.name)
    try:
        with f:
            f.write((json.dumps(result, indent=2) + "\n").encode("utf-8"))
        _check_json_output(output, inputs)
        temp.replace(output)
    finally:
        temp.unlink(missing_ok=True)


def run_benchmark(repeat=3, socket_path=None, token=None, saved_path=None,
                  include_save_copy=True, hyperdrc=None, kipy_mod=None,
                  clock=time.perf_counter, env=None, run=subprocess.run, json_out=None):
    """Run the full IPC timing and parity comparison against a live KiCad editor."""
    client, board, source = connect_board(kipy_mod=kipy_mod, socket_path=socket_path, token=token, env=env)
    output = Path(json_out) if json_out and json_out != "-" else None
    if output is not None:
        inputs = list(_input_paths(board, source, saved_path, hyperdrc))
        _check_json_output(output, inputs)
    session = _BoardSession(client, board)
    get_stats, ipc_text = time_get_as_string(board, repeat=repeat, clock=clock, session=session)

    save_stats = None
    saved_text = None
    if include_save_copy:
        save_stats, saved_text = time_save_copy(board, repeat=repeat, clock=clock, session=session)
    session.require_current()
    if saved_path:
        saved_text = Path(saved_path).read_bytes().decode("utf-8")

    text_cmp = compare_texts(ipc_text, saved_text) if saved_text is not None else None
    drc_cmp = None
    if hyperdrc and saved_text is not None:
        # --saved supplies only the board bytes. Check both with the open
        # project's settings and the open board's custom rules.
        custom_rules, project = ipc_rule_paths(board, source)
        drc_cmp = compare_hyperdrc_reports(
            hyperdrc, ipc_text, saved_text, project=project, custom_rules=custom_rules, run=run,
        )

    result = {
        "board": os.path.basename(saved_path or source) or "board.kicad_pcb",
        "source": saved_path or source,
        "repeat": repeat,
        "get_as_string": get_stats,
        "save_copy": save_stats,
        "text_compare": text_cmp,
        "hyperdrc_compare": drc_cmp,
    }
    if output is not None:
        _write_json(output, inputs, result)
    return result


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
        "| Board | Size (MB) | `get_as_string()` best / med (s) | `save_as()` best / med (s) | Save / IPC | Text match | HyperDRC report |",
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
    ap.add_argument("--no-save-copy", action="store_true", help="skip timing board.save_as()")
    ap.add_argument("--hyperdrc", default=None, help="hyperdrc binary to compare DRC reports on both copies")
    ap.add_argument("--json", dest="json_out", default=None,
                    help="write JSON to FILE ('-' for stdout). FILE must be separate from all inputs")
    ap.add_argument("--markdown", action="store_true", help="print a Markdown table for docs/BENCHMARKS.md")
    args = ap.parse_args(argv)

    if args.repeat < 1:
        ap.error("--repeat must be >= 1")
    if args.json_out == "-" and args.markdown:
        ap.error("--json - and --markdown cannot both write to stdout")
    try:
        result = run_benchmark(
            repeat=args.repeat,
            socket_path=args.socket,
            token=args.token,
            saved_path=args.saved,
            include_save_copy=not args.no_save_copy,
            hyperdrc=args.hyperdrc,
            json_out=args.json_out,
        )
    except Exception as exc:
        print("ipc_board_timing: %s" % exc, file=sys.stderr)
        return 1

    if args.json_out == "-":
        print(json.dumps(result, indent=2))

    if args.markdown or not args.json_out:
        print(format_markdown(result))

    drc_cmp = result.get("hyperdrc_compare")
    if drc_cmp is not None and not drc_cmp["reports_equal"]:
        print("ipc_board_timing: %s" % drc_cmp["error"], file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":  # pragma: no cover
    sys.exit(main())
