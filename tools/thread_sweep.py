#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Sweep HyperDRC thread counts and measure per-stage scaling.

Usage:
  python3 tools/thread_sweep.py --hyperdrc build/hyperdrc --demos --threads 1,2,4,8,12,16,18 \\
      --repeats 3 --json sweep.json --markdown sweep.md
  python3 tools/thread_sweep.py --hyperdrc build/hyperdrc --max-threads 8 board.kicad_pcb

For each board and thread count, this tool runs `hyperdrc --timing --threads T` repeatedly,
checks that reports agree once run-specific fields are removed, computes the
median time, speedup ratio against the baseline thread count (T=1 when present) and stage share
percentage for every stage, and flags stages that do not scale at the focus thread count
(default: 8 threads, flagging stages over 15% share or below 1.5x speedup). The Item 34
summary always uses >15% at 8 threads, independently of the configurable flags.
"""
import argparse
import json
import os
import platform
import statistics
import subprocess
import sys
import time

# Match kStageNames and is_check_stage in include/hd/timing.hpp.
READING_STAGES = ("map_file", "scan", "parse", "build_board", "read_fills", "read_rules", "read_netlist")
CHECKING_STAGES = (
    "connectivity",
    "area_classes",
    "build_shapes",
    "broad_phase",
    "narrow_phase",
    "zones",
    "single_item_checks",
    "dangling",
    "keepouts",
    "courtyards",
    "creepage",
    "schematic_parity",
    "sort",
)
CANONICAL_STAGES = READING_STAGES + CHECKING_STAGES + ("write",)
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


def _is_number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def parse_threads(text):
    """Parse a comma-separated list of positive unique thread counts."""
    counts = []
    seen = set()
    for part in text.split(","):
        part = part.strip()
        if not part:
            raise ValueError("empty thread count in %r" % (text,))
        value = int(part)
        if value < 1:
            raise ValueError("thread count must be at least 1, got %d" % value)
        if value not in seen:
            seen.add(value)
            counts.append(value)
    return counts


def resolve_threads(threads_arg, max_threads_arg):
    """Determine the ordered list of thread counts to sweep."""
    if threads_arg is not None:
        return parse_threads(threads_arg)
    if max_threads_arg is not None:
        if max_threads_arg < 1:
            raise ValueError("--max-threads must be at least 1")
        return list(range(1, max_threads_arg + 1))
    cores = os.cpu_count() or 1
    base = [1, 2, 4, 8, 12, 16, 18]
    counts = [t for t in base if t <= cores]
    if cores not in counts:
        counts.append(cores)
    return counts


def stable_signature(exit_code, report):
    """Canonical representation of a report without run-specific timing fields."""
    trimmed = {k: v for k, v in report.items() if k not in ("seconds", "threads", "timing")}
    return exit_code, json.dumps(trimmed, sort_keys=True, separators=(",", ":"))


def run_once(binary, board_path, threads, all_track_errors=False, runner=subprocess.run):
    """Execute one timed hyperdrc run and return parsed timings and report signature."""
    cmd = [binary, "--input", board_path, "--report", "-", "-q", "--timing", "--threads", str(threads)]
    if all_track_errors:
        cmd.append("--all-track-errors")
    t0 = time.perf_counter()
    proc = runner(cmd, capture_output=True, text=True)
    wall_ms = (time.perf_counter() - t0) * 1000.0
    if proc.returncode not in (0, 2, 3):
        err = (proc.stderr or "").strip()[-300:]
        raise RuntimeError("%s failed on %s (exit %d): %s" % (binary, board_path, proc.returncode, err))
    try:
        report = json.loads(proc.stdout)
    except json.JSONDecodeError as exc:
        raise RuntimeError("invalid JSON from %s on %s: %s" % (binary, board_path, exc)) from exc
    if not isinstance(report, dict):
        raise RuntimeError("report from %s is not a JSON object" % binary)
    timing = report.get("timing")
    if not isinstance(timing, dict) or not _is_number(timing.get("total")):
        raise RuntimeError("report from %s lacks valid timing.total" % binary)
    # timing_json writes nine decimal places in seconds. Keep nanoseconds through
    # the median and share calculations so rounding cannot move a stage across 15%.
    stages_ns = {}
    for key, val in timing.items():
        if key == "total":
            continue
        if not _is_number(val):
            raise RuntimeError("stage %r has non-numeric timing: %r" % (key, val))
        if key not in CANONICAL_STAGES:
            raise RuntimeError("unclassified timing stage %r from %s; update thread_sweep.py" % (key, binary))
        stages_ns[key] = round(val * 1e9)
    return {
        "wall_ms": round(wall_ms, 3),
        "total_ns": round(timing["total"] * 1e9),
        "stages_ns": stages_ns,
        "signature": stable_signature(proc.returncode, report),
    }


def pick_focus_thread(thread_counts, requested):
    """Choose the focus thread count used to flag non-scaling stages."""
    if requested in thread_counts:
        return requested
    at_or_below = [t for t in thread_counts if t <= requested]
    return max(at_or_below) if at_or_below else max(thread_counts)


def sweep_board(
    binary,
    board_path,
    thread_counts,
    repeats,
    all_track_errors=False,
    focus_threads=8,
    share_threshold=15.0,
    speedup_threshold=1.5,
    runner=subprocess.run,
):
    """Sweep all thread counts on one board and summarize stage scaling."""
    if not os.path.isfile(board_path):
        raise FileNotFoundError("board file not found: %s" % board_path)

    raw = {}
    reference = None
    all_stage_names = set()
    for threads in thread_counts:
        samples = []
        for _ in range(repeats):
            run = run_once(binary, board_path, threads, all_track_errors=all_track_errors, runner=runner)
            if reference is None:
                reference = run["signature"]
            elif run["signature"] != reference:
                raise RuntimeError("report differed on %s at %d threads" % (board_path, threads))
            all_stage_names.update(run["stages_ns"])
            samples.append(run)
        raw[threads] = samples

    stages = [st for st in CANONICAL_STAGES if st in all_stage_names]
    baseline_t = 1 if 1 in raw else thread_counts[0]

    per_thread = {}
    stage_times_ns = {}
    for threads in thread_counts:
        samples = raw[threads]
        walls = [s["wall_ms"] for s in samples]
        totals = [s["total_ns"] for s in samples]
        total_ns = statistics.median(totals)
        medians_ns = {
            st: statistics.median(s["stages_ns"].get(st, 0) for s in samples) for st in stages
        }
        stage_times_ns[threads] = medians_ns
        per_thread[threads] = {
            "threads": threads,
            "wall_median_ms": round(statistics.median(walls), 3),
            "wall_min_ms": round(min(walls), 3),
            "total_median_ms": total_ns / 1e6,
            "total_min_ms": min(totals) / 1e6,
            "reading_median_ms": sum(medians_ns.get(st, 0) for st in READING_STAGES) / 1e6,
            "checking_median_ms": sum(medians_ns.get(st, 0) for st in CHECKING_STAGES) / 1e6,
            "stage_median_ms": {st: med / 1e6 for st, med in medians_ns.items()},
            "stage_share_pct": {st: 100 * med / total_ns if total_ns > 0 else 0.0
                                for st, med in medians_ns.items()},
            "wall_ms": walls,
            "total_ms": [t / 1e6 for t in totals],
        }

    base = per_thread[baseline_t]
    base_total = base["total_median_ms"]
    rows = []
    for threads in thread_counts:
        entry = per_thread[threads]
        total_med = entry["total_median_ms"]
        entry["speedup"] = round(base_total / total_med, 2) if base_total > 0 and total_med > 0 else None
        stage_speedup = {}
        for st in stages:
            med = stage_times_ns[threads][st]
            bmed = stage_times_ns[baseline_t][st]
            stage_speedup[st] = bmed / med if bmed > 0 and med > 0 else None
        entry["stage_speedup"] = stage_speedup
        rows.append(entry)

    focus_t = pick_focus_thread(thread_counts, focus_threads)
    focus = per_thread[focus_t]
    flagged = []
    for st in stages:
        share = focus["stage_share_pct"][st]
        speedup = focus["stage_speedup"][st]
        over_limit = share > share_threshold
        if share < 1.0 and not over_limit:
            continue
        poor_scaling = (focus_t > baseline_t) and (speedup is None or speedup < speedup_threshold)
        if poor_scaling or over_limit:
            flagged.append({
                "stage": st,
                "threads": focus_t,
                "median_ms": focus["stage_median_ms"][st],
                "share_pct": share,
                "speedup": speedup,
                "over_share_threshold": over_limit,
                "poor_scaling": poor_scaling,
            })
    flagged.sort(key=lambda item: (-item["share_pct"], item["stage"]))

    over_15 = None
    if 8 in per_thread and per_thread[8]["total_median_ms"] > 0:
        shares = per_thread[8]["stage_share_pct"]
        over_15 = sorted((st for st in stages if shares[st] > 15), key=lambda st: (-shares[st], st))

    return {
        "board": os.path.splitext(os.path.basename(board_path))[0],
        "path": board_path,
        "mb": round(os.path.getsize(board_path) / 1e6, 1),
        "baseline_threads": baseline_t,
        "focus_threads": focus_t,
        "stages": stages,
        "runs": rows,
        "over_15_pct_at_8_threads": over_15,
        "flagged": flagged,
    }


def metric_text(value, digits, *cutoffs):
    """Don't display a value on one side of a cutoff as exactly the cutoff."""
    rounded = round(value, digits)
    if rounded in cutoffs and rounded != value:
        return str(value)
    return "%.*f" % (digits, value)


def format_markdown(result):
    """Render thread-scaling summary tables and flagged non-scaling stages in Markdown."""
    def share_text(share):
        return metric_text(share, 1, 15, result["share_threshold"]) + "%"

    def speedup_text(speedup):
        return metric_text(speedup, 2, result["speedup_threshold"]) + "x"

    out = []
    for board in result["boards"]:
        out.append("### %s (%.1f MB)" % (board["board"], board["mb"]))
        out.append("")
        out.append("| Threads | Total median (ms) | Wall median (ms) | Speedup (vs T=%d) | Reading (ms) | Checking (ms) |"
                   % board["baseline_threads"])
        out.append("|---:|---:|---:|---:|---:|---:|")
        for run in board["runs"]:
            sp = ("%.2fx" % run["speedup"]) if run["speedup"] is not None else "-"
            out.append("| %d | %.1f | %.1f | %s | %.1f | %.1f |" % (
                run["threads"],
                run["total_median_ms"],
                run["wall_median_ms"],
                sp,
                run["reading_median_ms"],
                run["checking_median_ms"],
            ))
        out.append("")
        headers = ["Stage"] + ["T=%d ms (%%)" % r["threads"] for r in board["runs"]] + ["Speedup (T=%d)" % board["focus_threads"]]
        out.append("| " + " | ".join(headers) + " |")
        out.append("|---|" + "---:|" * (len(headers) - 1))
        focus_run = next(r for r in board["runs"] if r["threads"] == board["focus_threads"])
        for st in board["stages"]:
            max_ms = max(r["stage_median_ms"][st] for r in board["runs"])
            if max_ms < 0.1:
                continue
            cells = ["%.1f (%s)" % (r["stage_median_ms"][st], share_text(r["stage_share_pct"][st]))
                     for r in board["runs"]]
            sp = focus_run["stage_speedup"][st]
            cells.append(speedup_text(sp) if sp is not None else "-")
            out.append("| `%s` | %s |" % (st, " | ".join(cells)))
        out.append("")
        over_15 = board["over_15_pct_at_8_threads"]
        if over_15 is None:
            summary = "unavailable (requires a positive total at T=8)"
        elif over_15:
            shares = next(r["stage_share_pct"] for r in board["runs"] if r["threads"] == 8)
            summary = ", ".join("`%s` (%s)" % (st, share_text(shares[st])) for st in over_15)
        else:
            summary = "none"
        out.append("**Stages >15% of total at T=8** — " + summary)
        out.append("")
        if board["flagged"]:
            out.append("Flagged stages at T=%d (share > %g%% or speedup < %.2fx):"
                       % (board["focus_threads"], result["share_threshold"], result["speedup_threshold"]))
            for item in board["flagged"]:
                sp = speedup_text(item["speedup"]) if item["speedup"] is not None else "n/a"
                tag = " **[>%g%% share]**" % result["share_threshold"] if item["over_share_threshold"] else ""
                out.append("- `%s`: %.1f ms (%s of total, speedup %s)%s" % (
                    item["stage"], item["median_ms"], share_text(item["share_pct"]), sp, tag))
        else:
            out.append("No non-scaling stages flagged at T=%d." % board["focus_threads"])
        out.append("")

    commit = result.get("commit") or "unknown"
    out.append(
        "Processor: %s (%s cores). Commit: `%s`. Repeats: %d. Load average: %s before, %s after."
        % (
            result["processor"],
            result["cores"],
            commit,
            result["repeats"],
            result["load_before"],
            result["load_after"],
        )
    )
    return "\n".join(out)


def load_average():
    """Return 1, 5 and 15 minute load averages, or None where unavailable."""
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
                if os.path.isfile(path := os.path.join(root, *rel.split("/")))
            ]
            if found:
                return found
    return []


def main(argv=None, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pos_boards", nargs="*", metavar="BOARD", help="KiCad board files (.kicad_pcb)")
    ap.add_argument("--hyperdrc", required=True, help="path to the hyperdrc binary")
    ap.add_argument("--boards", nargs="+", default=[], help="KiCad board files (.kicad_pcb)")
    ap.add_argument("--demos", action="store_true", help="add Jetson and vme-wren from KiCad demos")
    ap.add_argument("--threads", help="comma-separated thread counts (e.g. 1,2,4,8,12,16,18)")
    ap.add_argument("--max-threads", type=int, help="sweep every thread count from 1 to N")
    ap.add_argument("--repeats", type=int, default=3, help="runs per thread count (default 3)")
    ap.add_argument("--all-track-errors", action="store_true", help="pass --all-track-errors to hyperdrc")
    ap.add_argument("--focus-threads", type=int, default=8, help="thread count for non-scaling flags (default 8)")
    ap.add_argument("--share-threshold", type=float, default=15.0, help="stage share %% flag threshold (default 15.0)")
    ap.add_argument("--speedup-threshold", type=float, default=1.5, help="minimum speedup ratio before flagging (default 1.5)")
    ap.add_argument("--json", dest="json_path", help="write structured JSON results to this file")
    ap.add_argument("--markdown", dest="markdown_path", help="write Markdown report to this file ('-' for stdout)")
    args = ap.parse_args(argv)

    if args.repeats < 1:
        print("thread_sweep: --repeats must be at least 1", file=sys.stderr)
        return 1
    if not os.path.isfile(args.hyperdrc):
        print("thread_sweep: hyperdrc binary not found: %s" % args.hyperdrc, file=sys.stderr)
        return 1
    try:
        thread_counts = resolve_threads(args.threads, args.max_threads)
    except ValueError as exc:
        print("thread_sweep: %s" % exc, file=sys.stderr)
        return 1

    boards = list(args.pos_boards) + list(args.boards)
    if args.demos:
        boards += demo_boards()
    if not boards:
        print("thread_sweep: no boards given", file=sys.stderr)
        return 1

    before = load_average()
    rows = []
    try:
        for board in boards:
            rows.append(
                sweep_board(
                    args.hyperdrc,
                    board,
                    thread_counts,
                    args.repeats,
                    all_track_errors=args.all_track_errors,
                    focus_threads=args.focus_threads,
                    share_threshold=args.share_threshold,
                    speedup_threshold=args.speedup_threshold,
                    runner=runner,
                )
            )
    except (OSError, RuntimeError, ValueError, OverflowError) as exc:
        print("thread_sweep: %s" % exc, file=sys.stderr)
        return 1

    result = {
        "schema_version": 1,
        "tool": "thread_sweep",
        "commit": git_commit(runner=runner),
        "machine": platform.platform(),
        "processor": processor_name(runner=runner),
        "cores": os.cpu_count(),
        "threads": thread_counts,
        "repeats": args.repeats,
        "all_track_errors": args.all_track_errors,
        "focus_threads": args.focus_threads,
        "share_threshold": args.share_threshold,
        "speedup_threshold": args.speedup_threshold,
        "load_before": before,
        "load_after": load_average(),
        "boards": rows,
    }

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
