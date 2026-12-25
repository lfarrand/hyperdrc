#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Benchmark the incremental edit loop through hyperdrc --serve.

Usage:
  python3 tools/edit_bench.py --hyperdrc build/hyperdrc BOARD.kicad_pcb...
  python3 tools/edit_bench.py --hyperdrc build/hyperdrc --boards a.kicad_pcb b.kicad_pcb \\
      --threads 8 --repeats 10 --json edit-bench.json --markdown edit-bench.md

For each board, this tool copies the board and its sibling .kicad_pro and .kicad_dru files
into a temporary directory, starts one `hyperdrc --serve --timing` process, loads the board
once, and plays a fixed, deterministic sequence of four edit types:

  1. move_track       Move the first top-level segment by deterministic 0.125 mm steps.
  2. add_via          Add one new top-level via per iteration before the board end.
  3. delete_footprint Delete one top-level footprint per iteration (resetting if needed).
  4. zone_refill      Shift vertices inside the first filled zone polygon.

The tool resets the working file to the original board between edit types with one unmeasured
sync request so each edit type starts from the same state. It checks every `--serve` reply for
errors, calculates the median and 95th percentile (p95) of both end-to-end wall time and
reported check time, and writes a Markdown table and optional JSON record.

The JSON output includes a `bench_record` mapping and the module exposes `to_bench_record` and
`merge_into_record` for integration with item 29's commit benchmark record.
"""
import argparse
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import time

EDIT_TYPES = ("move_track", "add_via", "delete_footprint", "zone_refill")
EDIT_LABELS = {
    "move_track": "Move a track",
    "add_via": "Add a via",
    "delete_footprint": "Delete a footprint",
    "zone_refill": "Zone refill",
}
DEFAULT_DEMOS = (
    "jetson-agx-thor-baseboard/jetson-agx-thor-baseboard.kicad_pcb",
    "vme-wren/vme-wren.kicad_pcb",
)
DEMO_ROOTS = (
    "/Library/Application Support/kicad/demos",
    "/usr/share/kicad/demos",
    "/usr/local/share/kicad/demos",
    "/Applications/KiCad/KiCad.app/Contents/SharedSupport/demos",
)

_TOKEN = re.compile(r'"(?:\\.|[^"\\])*"|[()]')
_NUM = r"[-+]?(?:\d+(?:\.\d*)?|\.\d+)"
_START_RE = re.compile(r"\(\s*start\s+(%s)\s+(%s)\s*\)" % (_NUM, _NUM))
_END_RE = re.compile(r"\(\s*end\s+(%s)\s+(%s)\s*\)" % (_NUM, _NUM))
_XY_RE = re.compile(r"\(\s*xy\s+(%s)\s+(%s)\s*\)" % (_NUM, _NUM))
_VIA_LAYERS_RE = re.compile(r'\(\s*layers\s+"([^"]+)"\s+"([^"]+)"\s*\)')
_COPPER_LAYER_RE = re.compile(r'\(\s*\d+\s+"([^"]+\.Cu)"\s+')


def format_coord(value):
    """Format a millimetre coordinate deterministically without trailing zeros."""
    text = ("%.6f" % value).rstrip("0").rstrip(".")
    return "0" if text in ("", "-0") else text


def percentile(values, pct):
    """Linear-interpolated percentile (NIST R-7) of a non-empty numeric sequence."""
    ordered = sorted(values)
    if not ordered:
        raise ValueError("percentile requires at least one sample")
    pos = (len(ordered) - 1) * (pct / 100.0)
    lo = int(pos)
    hi = min(lo + 1, len(ordered) - 1)
    frac = pos - lo
    return ordered[lo] + (ordered[hi] - ordered[lo]) * frac


def _match_paren(text, start):
    """Return the index immediately after the ')' that matches '(' at `start`."""
    depth = 0
    for match in _TOKEN.finditer(text, start):
        tok = match.group(0)
        if tok == "(":
            depth += 1
        elif tok == ")":
            depth -= 1
            if depth == 0:
                return match.end()
    raise ValueError("unclosed '(' in board file")


def _head_atom(text, start):
    """Read the head token name right after '(' at `start`."""
    pos = start + 1
    end = len(text)
    while pos < end and text[pos] in " \t\r\n":
        pos += 1
    head_end = pos
    while head_end < end and text[head_end] not in ' \t\r\n()"':
        head_end += 1
    return text[pos:head_end]


def scan_board(text, max_footprints):
    """Locate the top-level spans needed by the four deterministic edit types."""
    open_pos = text.find("(")
    if open_pos < 0 or _head_atom(text, open_pos) != "kicad_pcb":
        raise ValueError("input does not start with a (kicad_pcb ...) list")
    board_end = text.rfind(")")
    if board_end <= open_pos:
        raise ValueError("board file has no closing ')'")

    segment = None
    via_layers = None
    copper_layers = []
    footprints = []
    zone = None

    pos = open_pos + 1
    found_close = False
    early_stop = False
    while pos < len(text):
        match = _TOKEN.search(text, pos)
        if not match:
            break
        tok = match.group(0)
        if tok == ")":
            board_end = match.start()
            found_close = True
            break
        if tok != "(":
            pos = match.end()
            continue

        item_start = match.start()
        head = _head_atom(text, item_start)
        item_end = _match_paren(text, item_start)
        if head == "layers" and not copper_layers:
            copper_layers = _COPPER_LAYER_RE.findall(text[item_start:item_end])
        elif head == "segment" and segment is None:
            chunk = text[item_start:item_end]
            if _START_RE.search(chunk) and _END_RE.search(chunk):
                segment = (item_start, item_end)
        elif head == "via" and via_layers is None:
            found = _VIA_LAYERS_RE.search(text[item_start:item_end])
            if found:
                via_layers = (found.group(1), found.group(2))
        elif head in ("footprint", "module") and len(footprints) < max_footprints:
            footprints.append((item_start, item_end))
        elif head == "zone" and zone is None:
            chunk = text[item_start:item_end]
            fill_pos = chunk.find("(filled_polygon")
            if fill_pos >= 0 and _XY_RE.search(chunk, fill_pos):
                zone = (item_start, item_end)

        pos = item_end
        if segment is not None and via_layers is not None and len(footprints) >= max_footprints and zone is not None:
            early_stop = True
            break

    if not found_close and not (early_stop and board_end >= pos):
        raise ValueError("unclosed '(' in board file")

    if via_layers is None:
        if len(copper_layers) >= 2:
            via_layers = (copper_layers[0], copper_layers[-1])
        elif len(copper_layers) == 1:
            via_layers = (copper_layers[0], copper_layers[0])
        else:
            via_layers = ("F.Cu", "B.Cu")

    if segment is None:
        raise ValueError("board has no top-level segment to move")
    if not footprints:
        raise ValueError("board has no top-level footprint to delete")
    if zone is None:
        raise ValueError("board has no top-level filled zone to refill")

    return {
        "segment": segment,
        "via_layers": via_layers,
        "footprints": footprints,
        "zone": zone,
        "board_end": board_end,
    }


def edit_move_track(base_text, scan, step):
    """Shift the target segment's start and end X coordinates by (step + 1) * 0.125 mm."""
    s, e = scan["segment"]
    delta = (step + 1) * 0.125
    seg = base_text[s:e]

    def shift(match, tag):
        x = float(match.group(1)) + delta
        return "(%s %s %s)" % (tag, format_coord(x), match.group(2))

    seg = _START_RE.sub(lambda m: shift(m, "start"), seg, count=1)
    seg = _END_RE.sub(lambda m: shift(m, "end"), seg, count=1)
    return base_text[:s] + seg + base_text[e:]


def edit_add_via(base_text, scan, step):
    """Insert (step + 1) deterministic vias before the closing parenthesis of the board."""
    l0, l1 = scan["via_layers"]
    vias = []
    for idx in range(step + 1):
        x = format_coord(10.0 + idx * 2.0)
        y = format_coord(10.0 + (idx % 4) * 1.5)
        uid = "00000000-0000-4000-8000-ed1700%06d" % (idx + 1)
        vias.append(
            '\t(via (at %s %s) (size 0.5) (drill 0.25) (layers "%s" "%s") (net 0) (uuid "%s"))\n'
            % (x, y, l0, l1, uid)
        )
    end = scan["board_end"]
    return base_text[:end] + "\n" + "".join(vias) + base_text[end:]


def edit_delete_footprint(base_text, scan, count):
    """Remove the first `count` scanned top-level footprints from `base_text`."""
    spans = scan["footprints"][:count]
    out = []
    cursor = 0
    for s, e in spans:
        out.append(base_text[cursor:s])
        cursor = e
    out.append(base_text[cursor:])
    return "".join(out)


def edit_zone_refill(base_text, scan, step):
    """Modify coordinates inside the first filled_polygon of the target zone."""
    s, e = scan["zone"]
    chunk = base_text[s:e]
    fill_pos = chunk.find("(filled_polygon")
    delta = (step + 1) * 0.05
    def shift_xy(match):
        x = float(match.group(1)) + delta
        return "(xy %s %s)" % (format_coord(x), match.group(2))

    head = chunk[:fill_pos]
    tail = _XY_RE.sub(shift_xy, chunk[fill_pos:], count=2)
    # Add a deterministic space change so downstream byte offsets shift on every step.
    pad = " " * ((step % 4) + 1)
    return base_text[:s] + head + pad + tail + base_text[e:]


def write_atomic(path, text):
    """Write `text` to a sibling temporary file and atomically replace `path`."""
    tmp = path + ".edit-bench-tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)
    os.replace(tmp, path)


def _is_number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


PROTOCOL_VERSION = 1


def _send_request(proc, request):
    """Send one protocol v1 JSON Lines request and validate the common reply envelope."""
    payload = json.dumps(request) + "\n"
    t0 = time.perf_counter()
    try:
        proc.stdin.write(payload)
        proc.stdin.flush()
    except OSError as exc:
        raise RuntimeError("serve stdin failed: %s" % exc) from exc
    line = proc.stdout.readline()
    wall_ms = (time.perf_counter() - t0) * 1000.0
    if not line:
        stderr = proc.stderr.read() if proc.stderr else ""
        raise RuntimeError("serve process exited unexpectedly: %s" % stderr.strip()[-300:])
    try:
        reply = json.loads(line)
    except json.JSONDecodeError as exc:
        raise RuntimeError("invalid JSON from serve: %s" % exc) from exc
    if not isinstance(reply, dict):
        raise RuntimeError("serve reply is not a JSON object")
    if reply.get("ok") is False or "error" in reply:
        raise RuntimeError("serve returned error: %s" % reply.get("error", "unknown error"))
    if reply.get("ok") is not True:
        raise RuntimeError("serve reply lacks ok=true")
    return reply, wall_ms


def send_hello(proc):
    """Perform the protocol v1 handshake with `hyperdrc --serve`."""
    reply, _ = _send_request(proc, {"op": "hello", "version": PROTOCOL_VERSION})
    if reply.get("op") != "hello" or reply.get("version") != PROTOCOL_VERSION:
        raise RuntimeError("unexpected serve hello reply: %r" % (reply,))
    return reply


def send_quit(proc):
    """Close a protocol v1 `hyperdrc --serve` session cleanly."""
    reply, _ = _send_request(proc, {"op": "quit"})
    if reply.get("op") != "quit":
        raise RuntimeError("unexpected serve quit reply: %r" % (reply,))
    return reply


def send_check(proc, board_path):
    """Send one protocol v1 `check` request to `hyperdrc --serve` and validate the reply."""
    reply, wall_ms = _send_request(proc, {"op": "check", "input": board_path})
    if reply.get("op") != "check":
        raise RuntimeError("unexpected serve check op: %r" % (reply.get("op"),))
    code = reply.get("exit_code")
    if isinstance(code, bool) or code not in (0, 2, 3):
        raise RuntimeError("unexpected serve exit_code: %r" % (code,))
    report = reply.get("report")
    if not isinstance(report, dict) or not _is_number(report.get("seconds")):
        raise RuntimeError("serve reply lacks a valid report")
    timing = report.get("timing")
    total_ms = float(timing["total"]) * 1000.0 if isinstance(timing, dict) and _is_number(timing.get("total")) else None
    violations = report.get("violations")
    return {
        "wall_ms": round(wall_ms, 3),
        "check_ms": round(float(report["seconds"]) * 1000.0, 3),
        "total_ms": round(total_ms, 3) if total_ms is not None else None,
        "exit_code": code,
        "findings": len(violations) if isinstance(violations, list) else 0,
    }


def summarize_samples(samples):
    """Aggregate median and 95th percentile timings for one edit type."""
    walls = [s["wall_ms"] for s in samples]
    checks = [s["check_ms"] for s in samples]
    totals = [s["total_ms"] for s in samples if s["total_ms"] is not None]
    out = {
        "samples": len(samples),
        "wall_median_ms": round(percentile(walls, 50), 3),
        "wall_p95_ms": round(percentile(walls, 95), 3),
        "wall_min_ms": round(min(walls), 3),
        "wall_max_ms": round(max(walls), 3),
        "check_median_ms": round(percentile(checks, 50), 3),
        "check_p95_ms": round(percentile(checks, 95), 3),
        "total_median_ms": round(percentile(totals, 50), 3) if len(totals) == len(samples) else None,
        "total_p95_ms": round(percentile(totals, 95), 3) if len(totals) == len(samples) else None,
        "wall_ms": walls,
        "check_ms": checks,
        "total_ms": totals if len(totals) == len(samples) else None,
    }
    return out


def copy_board_bundle(board_path, dest_dir):
    """Copy a board and its optional .kicad_pro and .kicad_dru siblings into `dest_dir`."""
    base_name = os.path.basename(board_path)
    work_board = os.path.join(dest_dir, base_name)
    shutil.copy2(board_path, work_board)
    stem = os.path.splitext(board_path)[0]
    work_stem = os.path.splitext(work_board)[0]
    for ext in (".kicad_pro", ".kicad_dru"):
        src = stem + ext
        if os.path.isfile(src):
            shutil.copy2(src, work_stem + ext)
    return work_board


def benchmark_board(binary, board_path, repeats, threads=0, all_track_errors=False, popen=subprocess.Popen):
    """Run all four deterministic edit sequences on one board through `hyperdrc --serve`."""
    if not os.path.isfile(board_path):
        raise FileNotFoundError("board file not found: %s" % board_path)
    with open(board_path, "r", encoding="utf-8") as handle:
        base_text = handle.read()
    scan = scan_board(base_text, repeats)

    cmd = [binary, "--serve", "--timing"]
    if threads > 0:
        cmd += ["--threads", str(threads)]
    if all_track_errors:
        cmd.append("--all-track-errors")

    with tempfile.TemporaryDirectory(prefix="hyperdrc-edit-bench-") as tmp_dir:
        work_board = copy_board_bundle(board_path, tmp_dir)
        proc = popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
        )
        try:
            send_hello(proc)
            initial = send_check(proc, work_board)
            edits_out = {}

            # 1. Move a track
            move_samples = []
            for step in range(repeats):
                write_atomic(work_board, edit_move_track(base_text, scan, step))
                move_samples.append(send_check(proc, work_board))
            edits_out["move_track"] = summarize_samples(move_samples)

            # Reset to clean baseline before add_via
            write_atomic(work_board, base_text)
            send_check(proc, work_board)

            # 2. Add a via (one new via per iteration)
            via_samples = []
            for step in range(repeats):
                write_atomic(work_board, edit_add_via(base_text, scan, step))
                via_samples.append(send_check(proc, work_board))
            edits_out["add_via"] = summarize_samples(via_samples)

            # Reset to clean baseline before delete_footprint
            write_atomic(work_board, base_text)
            send_check(proc, work_board)

            # 3. Delete a footprint (reset cleanly if the board has fewer than `repeats` footprints)
            fp_samples = []
            fp_count = len(scan["footprints"])
            for step in range(repeats):
                cycle = step % fp_count
                if step > 0 and cycle == 0:
                    write_atomic(work_board, base_text)
                    send_check(proc, work_board)
                write_atomic(work_board, edit_delete_footprint(base_text, scan, cycle + 1))
                fp_samples.append(send_check(proc, work_board))
            edits_out["delete_footprint"] = summarize_samples(fp_samples)

            # Reset to clean baseline before zone_refill
            write_atomic(work_board, base_text)
            send_check(proc, work_board)

            # 4. Zone refill
            zone_samples = []
            for step in range(repeats):
                write_atomic(work_board, edit_zone_refill(base_text, scan, step))
                zone_samples.append(send_check(proc, work_board))
            edits_out["zone_refill"] = summarize_samples(zone_samples)

            send_quit(proc)
            proc.stdin.close()
            rc = proc.wait(timeout=30)
            if rc != 0:
                stderr = proc.stderr.read() if proc.stderr else ""
                raise RuntimeError("serve exited with code %d: %s" % (rc, stderr.strip()[-300:]))
        except Exception:
            proc.kill()
            proc.wait()
            raise
        finally:
            for stream in (proc.stdin, proc.stdout, proc.stderr):
                if stream and not stream.closed:
                    stream.close()

    return {
        "board": os.path.splitext(os.path.basename(board_path))[0],
        "path": board_path,
        "mb": round(os.path.getsize(board_path) / 1e6, 1),
        "initial": initial,
        "edits": edits_out,
    }


def to_bench_record(result):
    """Build a compact per-board edit-loop summary compatible with item 29's JSON record."""
    record = {}
    for board in result["boards"]:
        entry = {}
        for kind in EDIT_TYPES:
            stats = board["edits"][kind]
            entry[kind] = {
                "wall_median_ms": stats["wall_median_ms"],
                "wall_p95_ms": stats["wall_p95_ms"],
                "check_median_ms": stats["check_median_ms"],
                "check_p95_ms": stats["check_p95_ms"],
                "total_median_ms": stats["total_median_ms"],
                "total_p95_ms": stats["total_p95_ms"],
            }
        record[board["board"]] = entry
    return record


def merge_into_record(record, result):
    """Attach edit-loop summary metrics to an existing item 29 benchmark record dict."""
    updated = dict(record)
    updated["edit_loop"] = {
        "schema_version": result.get("schema_version", 1),
        "threads": result.get("threads"),
        "repeats": result.get("repeats"),
        "boards": to_bench_record(result),
    }
    return updated


def format_markdown(result):
    """Render the median and p95 edit-loop benchmark table in Markdown."""
    lines = [
        "| Board | Edit | Wall median (ms) | Wall p95 (ms) | Check median (ms) | Check p95 (ms) |",
        "|---|---|---:|---:|---:|---:|",
    ]
    for board in result["boards"]:
        for kind in EDIT_TYPES:
            stats = board["edits"][kind]
            lines.append(
                "| %s | %s | %.1f | %.1f | %.1f | %.1f |"
                % (
                    board["board"],
                    EDIT_LABELS[kind],
                    stats["wall_median_ms"],
                    stats["wall_p95_ms"],
                    stats["check_median_ms"],
                    stats["check_p95_ms"],
                )
            )
    threads = result["threads"] or "default"
    commit = result.get("commit") or "unknown"
    lines.append("")
    lines.append(
        "Processor: %s (%s cores). Commit: `%s`. Threads: %s. Repeats: %d. Load average: %s before, %s after."
        % (
            result["processor"],
            result["cores"],
            commit,
            threads,
            result["repeats"],
            result["load_before"],
            result["load_after"],
        )
    )
    return "\n".join(lines)


def load_average():
    """Return 1, 5 and 15 minute load averages, or None on platforms without getloadavg."""
    try:
        return [round(x, 2) for x in os.getloadavg()]
    except (AttributeError, OSError):
        return None


def processor_name(runner=subprocess.run):
    """Return a human-readable processor name."""
    if platform.system() == "Darwin":
        try:
            proc = runner(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True)
            if proc.returncode == 0 and proc.stdout.strip():
                return proc.stdout.strip()
        except OSError:
            pass
    return platform.processor() or platform.machine() or "unknown"


def git_commit(runner=subprocess.run):
    """Return the short HEAD commit SHA if git is available, else None."""
    try:
        proc = runner(["git", "rev-parse", "--short", "HEAD"], capture_output=True, text=True)
        if proc.returncode == 0 and proc.stdout.strip():
            return proc.stdout.strip()
    except OSError:
        pass
    return None


def demo_boards(roots=None):
    """Locate Jetson and vme-wren under KiCad's demo directories."""
    for root in roots or DEMO_ROOTS:
        if os.path.isdir(root):
            found = [
                path
                for rel in DEFAULT_DEMOS
                for path in (os.path.join(root, *rel.split("/")),)
                if os.path.isfile(path)
            ]
            if found:
                return found
    return []


def main(argv=None, popen=subprocess.Popen, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pos_boards", nargs="*", metavar="BOARD", help="KiCad board files (.kicad_pcb)")
    ap.add_argument("--hyperdrc", required=True, help="path to the hyperdrc binary")
    ap.add_argument("--boards", nargs="+", default=[], help="KiCad board files (.kicad_pcb)")
    ap.add_argument("--demos", action="store_true", help="add Jetson and vme-wren from KiCad demos")
    ap.add_argument("--threads", type=int, default=0, help="threads for hyperdrc (0: hyperdrc default)")
    ap.add_argument("--repeats", type=int, default=10, help="measured iterations per edit type (default 10)")
    ap.add_argument("--all-track-errors", action="store_true", help="pass --all-track-errors to hyperdrc --serve")
    ap.add_argument("--json", dest="json_path", help="write structured JSON results to this file")
    ap.add_argument("--markdown", dest="markdown_path", help="write Markdown table to this file ('-' for stdout)")
    args = ap.parse_args(argv)

    if args.repeats < 1:
        print("edit_bench: --repeats must be at least 1", file=sys.stderr)
        return 1
    if args.threads < 0:
        print("edit_bench: --threads must be 0 or greater", file=sys.stderr)
        return 1
    if not os.path.isfile(args.hyperdrc):
        print("edit_bench: hyperdrc binary not found: %s" % args.hyperdrc, file=sys.stderr)
        return 1

    boards = list(args.pos_boards) + list(args.boards)
    if args.demos:
        boards += demo_boards()
    if not boards:
        print("edit_bench: no boards given", file=sys.stderr)
        return 1

    before = load_average()
    rows = []
    try:
        for board in boards:
            rows.append(
                benchmark_board(
                    args.hyperdrc,
                    board,
                    args.repeats,
                    threads=args.threads,
                    all_track_errors=args.all_track_errors,
                    popen=popen,
                )
            )
    except (OSError, RuntimeError, ValueError) as exc:
        print("edit_bench: %s" % exc, file=sys.stderr)
        return 1

    result = {
        "schema_version": 1,
        "tool": "edit_bench",
        "commit": git_commit(runner=runner),
        "machine": platform.platform(),
        "processor": processor_name(runner=runner),
        "cores": os.cpu_count(),
        "threads": args.threads,
        "repeats": args.repeats,
        "all_track_errors": args.all_track_errors,
        "load_before": before,
        "load_after": load_average(),
        "edit_types": list(EDIT_TYPES),
        "boards": rows,
    }
    result["bench_record"] = to_bench_record(result)

    md = format_markdown(result)
    if args.markdown_path and args.markdown_path != "-":
        with open(args.markdown_path, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(md + "\n")
    print(md)

    if args.json_path:
        with open(args.json_path, "w", encoding="utf-8", newline="\n") as handle:
            json.dump(result, handle, indent=1)
            handle.write("\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
