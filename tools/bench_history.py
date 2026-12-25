#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""A benchmark record for each commit, and a gate on it.

  python3 tools/bench_history.py record --hyperdrc build/hyperdrc --bench bench.json --out perf.json
  python3 tools/bench_history.py check --record perf.json
  python3 tools/bench_history.py self-test --hyperdrc build/hyperdrc --record perf.json
  python3 tools/bench_history.py update --record perf.json [--cause TEXT]

record     Counts the instructions of hyperdrc under Callgrind on three of KiCad's demo boards
           (BOARDS). Writes the counts, the stage times of each board in `--bench` (the JSON file
           of tools/bench.py), the commit and the tools to one JSON file.
check      Compares the counts with tools/perf_budget.json. Exit code 1: a count is above its
           budget by more than the tolerance (2%). Exit code 2: the two cannot be compared (a
           board is missing, or its files are not the ones that the budget was measured on).
self-test  Puts a 5% slowdown into the smallest board on purpose (tools/perf_slowdown.c, loaded
           into the process), counts again, and makes sure that the gate finds it. Exit code 1:
           the gate did not find it.
update     Writes the counts of a record to the budget. A larger count, or a board with other
           files, needs --cause: the measured cause, which goes into the budget file. Give the
           same cause in the description of the pull request. Do not increase a budget to make
           the job green.

Time on a shared machine is noise; an instruction count is almost the same on each machine. It
is not a time: it does not show cache misses, or work that moved from one thread to another.

The checker runs with --threads 1. The reader does not read that option: it uses each processor
(up to 8). Its counts for 2, 4 and 8 processors differ by about 0.1%, but one processor selects
the reader without threads, which has a count about 9% lower. So `record` stops on a machine
with one processor.

The budget is for x86-64, and for the compiler that it names. Another compiler or C library can
move a count with no change in this repository; `check` then names both."""
import argparse
import concurrent.futures
import hashlib
import json
import os
import platform
import re
import subprocess
import sys
import tempfile

import bench

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUDGET = os.path.join(ROOT, "tools", "perf_budget.json")
SLOWDOWN_SOURCE = os.path.join(ROOT, "tools", "perf_slowdown.c")
SCHEMA = 1

# The boards to count, the smallest first: `video` is most of all the reader and the pairs of
# tracks, `vme-wren` has custom rules with areas, and Jetson is the largest file.
BOARDS = ["video", "vme-wren", "jetson-agx-thor-baseboard"]
SLOWDOWN_PERCENT = 5
TIMEOUT_S = 1200


class PerfError(Exception):
    """There is no count, or no valid comparison. Never a pass."""


# ---------------------------------------------------------------------------------------------
# Measurement

def inputs_digest(board):
    """SHA-256 of all that a count depends on in the board's folder: the board, its project and
    its custom rules. A file that is not there is part of the digest too."""
    h = hashlib.sha256()
    stem = os.path.splitext(board)[0]
    for ext in (".kicad_pcb", ".kicad_pro", ".kicad_dru"):
        if os.path.exists(stem + ext):
            with open(stem + ext, "rb") as f:
                data = f.read()
            h.update(("%s %d\n" % (ext, len(data))).encode())
            h.update(data)
        else:
            h.update(("%s absent\n" % ext).encode())
    return h.hexdigest()


def parse_callgrind(text):
    """The instruction count of a Callgrind profile (its one `totals:` line)."""
    events = re.findall(r"^events: (.*)$", text, re.M)
    totals = re.findall(r"^totals: (\d+)\s*$", text, re.M)
    if [e.strip() for e in events] != ["Ir"] or len(totals) != 1 or int(totals[0]) <= 0:
        raise PerfError("the Callgrind profile does not have one instruction count")
    return int(totals[0])


def count_instructions(binary, board, profile, runner=subprocess.run, env=None):
    """The instructions that hyperdrc executes to check `board`, all threads. Callgrind's profile
    stays in the file `profile`."""
    name = os.path.splitext(os.path.basename(board))[0]
    bench.fresh(profile)
    with tempfile.TemporaryDirectory(prefix="hyperdrc-perf-") as tmp:
        report = os.path.join(tmp, "report.json")
        cmd = ["valgrind", "--tool=callgrind", "--callgrind-out-file=" + profile, binary, "--input", board,
               "--report", report, "-q", "--all-track-errors", "--creepage-kicad", "--threads", "1"]
        try:
            p = runner(cmd, capture_output=True, text=True, timeout=TIMEOUT_S, env=env)
        except subprocess.TimeoutExpired:
            raise PerfError("%s: Callgrind did not end in %d s" % (name, TIMEOUT_S))
        except OSError as e:
            raise PerfError("%s: could not start valgrind: %s" % (name, e))
        # 0, 2 and 3 are the exit codes of a completed check. A process that was killed has another.
        if p.returncode not in (0, 2, 3) or not os.path.exists(report):
            raise PerfError("%s: hyperdrc under Callgrind failed (exit code %s): %s" % (
                name, p.returncode, (p.stderr or "").strip()[-600:]))
    try:
        with open(profile, encoding="utf-8", errors="replace") as f:
            return parse_callgrind(f.read())
    except (OSError, PerfError) as e:
        raise PerfError("%s: %s" % (name, e))


def find_boards(names, demos=None):
    """{name: path} of the demo boards `names`."""
    found = {os.path.splitext(os.path.basename(p))[0]: p for p in bench.demo_boards([demos] if demos else None)}
    missing = [n for n in names if n not in found]
    if missing:
        raise PerfError("KiCad's demo boards are not installed: %s" % ", ".join(missing))
    return {n: found[n] for n in names}


def first_line(cmd, runner=subprocess.run):
    """The first line that a command prints, or None."""
    try:
        p = runner(cmd, capture_output=True, text=True)
    except OSError:
        return None
    lines = (p.stdout or "").strip().splitlines()
    return lines[0] if p.returncode == 0 and lines else None


def run_url(env):
    """The address of the GitHub Actions run, or None outside one."""
    if not env.get("GITHUB_RUN_ID"):
        return None
    return "%s/%s/actions/runs/%s" % (env.get("GITHUB_SERVER_URL", "https://github.com"),
                                      env.get("GITHUB_REPOSITORY", ""), env["GITHUB_RUN_ID"])


def stage_times(rows):
    """{board: stage times in seconds} from the rows of tools/bench.py. Each board of BOARDS must
    have them."""
    times = {r["board"]: r["hyperdrc_timing"] for r in rows if r.get("hyperdrc_timing")}
    missing = [b for b in BOARDS if b not in times]
    if missing:
        raise PerfError("the file of tools/bench.py has no stage times for %s" % ", ".join(missing))
    return times


def make_record(binary, rows, profiles, demos=None, jobs=1, runner=subprocess.run, env=None, cpus=None):
    """The benchmark record of this commit."""
    env = os.environ if env is None else env
    cpus = os.cpu_count() if cpus is None else cpus
    if not cpus or cpus < 2:
        raise PerfError("this machine has one processor: the reader then takes another path, and its count is not "
                        "comparable")
    times = stage_times(rows)
    paths = find_boards(BOARDS, demos)
    os.makedirs(profiles, exist_ok=True)

    def one(name):
        n = count_instructions(binary, paths[name], os.path.join(profiles, name + ".callgrind"), runner)
        return {"instructions": n, "inputs_sha256": inputs_digest(paths[name])}
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        boards = dict(zip(BOARDS, pool.map(one, BOARDS)))
    return {
        "schema": SCHEMA,
        "commit": first_line(["git", "-C", ROOT, "rev-parse", "HEAD"], runner) or env.get("GITHUB_SHA"),
        "ref": env.get("GITHUB_REF"),
        "run": run_url(env),
        "machine": {"arch": platform.machine(), "system": platform.system(), "cpus": cpus},
        "tools": {"compiler": first_line(["c++", "--version"], runner),
                  "valgrind": first_line(["valgrind", "--version"], runner),
                  "libc": " ".join(platform.libc_ver()).strip() or None},
        "boards": boards,
        "stage_seconds": times,
    }


# ---------------------------------------------------------------------------------------------
# The budget

def load(path, what):
    """A record or a budget, with the parts that a comparison reads checked."""
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError) as e:
        raise PerfError("cannot read the %s %s: %s" % (what, path, e))
    if not isinstance(data, dict) or data.get("schema") != SCHEMA or not isinstance(data.get("boards"), dict):
        raise PerfError("%s is not a %s of schema %d" % (path, what, SCHEMA))
    for name, b in data["boards"].items():
        n = b.get("instructions") if isinstance(b, dict) else None
        if type(n) is not int or n <= 0 or not isinstance(b.get("inputs_sha256"), str):
            raise PerfError("%s: the entry of %s is not correct" % (path, name))
    if what == "budget":
        t = data.get("tolerance_percent")
        if type(t) not in (int, float) or not 0 <= t < 100:
            raise PerfError("%s has no correct tolerance_percent" % path)
    return data


def compare(record, budget, names=None):
    """One row for each board: {board, instructions, budget, change (percent), over, under}.
    `over` and `under`: more than the tolerance above or below the budget. Raises PerfError when a
    board is not in the two files, or was measured on other files."""
    names = BOARDS if names is None else names
    for b in names:
        for what, data in (("record", record), ("budget", budget)):
            if b not in data["boards"]:
                raise PerfError("the %s has no count for %s" % (what, b))
    ra, ba = (record.get("machine") or {}).get("arch"), budget.get("arch")
    if ra != ba:
        raise PerfError("the record is from %s and the budget is for %s" % (ra, ba))
    rows = []
    for b in names:
        got, want = record["boards"][b], budget["boards"][b]
        if got["inputs_sha256"] != want["inputs_sha256"]:
            raise PerfError("%s: the files of this board are not the ones that the budget was measured on. "
                            "Measure the budget again (tools/bench_history.py update)" % b)
        n, m, t = got["instructions"], want["instructions"], budget["tolerance_percent"]
        rows.append({"board": b, "instructions": n, "budget": m, "change": 100.0 * (n - m) / m,
                     "over": n * 100 > m * (100 + t), "under": n * 100 < m * (100 - t)})
    return rows


def tools_note(record, budget):
    """A sentence when the record and the budget come from different tools, else None."""
    a, b = record.get("tools") or {}, budget.get("tools") or {}
    diff = ["%s: %s, budget %s" % (k, a.get(k), b.get(k)) for k in sorted(set(a) | set(b)) if a.get(k) != b.get(k)]
    return "The tools are not those of the budget (%s)." % "; ".join(diff) if diff else None


def table(rows, tolerance):
    lines = ["| Board | Instructions (millions) | Budget (millions) | Change | Result |", "|---|---:|---:|---:|---|"]
    for r in rows:
        result = "**over the budget**" if r["over"] else "below: lower the budget" if r["under"] else "ok"
        lines.append("| %s | %s | %s | %+.2f%% | %s |" % (
            r["board"], "{:,.1f}".format(r["instructions"] / 1e6), "{:,.1f}".format(r["budget"] / 1e6), r["change"],
            result))
    return "\n".join(lines + ["", "The job fails when a count is more than %g%% above its budget." % tolerance])


def updated_budget(record, old, cause=None):
    """The budget with the counts of `record`. `old` is the present budget, or None."""
    arch = (record.get("machine") or {}).get("arch")
    if old and arch != old.get("arch"):
        raise PerfError("the record is from %s and the budget is for %s" % (arch, old.get("arch")))
    boards = {}
    for name in BOARDS:
        if name not in record["boards"]:
            raise PerfError("the record has no count for %s" % name)
        new = {k: record["boards"][name][k] for k in ("instructions", "inputs_sha256")}
        prev = old["boards"].get(name) if old else None
        if prev and (new["instructions"] > prev["instructions"] or new["inputs_sha256"] != prev["inputs_sha256"]):
            if not (cause or "").strip():
                raise PerfError("%s: the budget goes from %d to %d, or its files changed. Give the measured cause "
                                "with --cause" % (name, prev["instructions"], new["instructions"]))
            new["cause"] = cause.strip()
        elif prev and prev.get("cause"):
            new["cause"] = prev["cause"]
        boards[name] = new
    return {"schema": SCHEMA, "tolerance_percent": old["tolerance_percent"] if old else 2,
            "arch": arch, "measured_at": record.get("commit"),
            "tools": record.get("tools"), "boards": boards}


# ---------------------------------------------------------------------------------------------
# The slowdown put in on purpose

def self_test(binary, record, tolerance, demos=None, runner=subprocess.run, env=None):
    """Counts the smallest board again with SLOWDOWN_PERCENT more instructions, and compares that
    with the count in `record` as its budget, with the tolerance of the budget file. Returns
    (True when the gate found it, message)."""
    name = BOARDS[0]
    if name not in record["boards"]:
        raise PerfError("the record has no count for %s" % name)
    base = record["boards"][name]
    board = find_boards([name], demos)[name]
    with tempfile.TemporaryDirectory(prefix="hyperdrc-slow-") as tmp:
        lib = os.path.join(tmp, "slowdown.so")
        try:
            p = runner(["cc", "-O2", "-shared", "-fPIC", "-o", lib, SLOWDOWN_SOURCE], capture_output=True, text=True)
        except OSError as e:
            raise PerfError("could not start the C compiler: %s" % e)
        if p.returncode != 0:
            raise PerfError("%s does not compile: %s" % (SLOWDOWN_SOURCE, (p.stderr or "").strip()))
        env = dict(os.environ if env is None else env, LD_PRELOAD=lib,
                   HD_SLOWDOWN_INSTRUCTIONS=str(base["instructions"] * SLOWDOWN_PERCENT // 100))
        n = count_instructions(binary, board, os.path.join(tmp, "slow.callgrind"), runner, env)
    slow = dict(record, boards={name: {"instructions": n, "inputs_sha256": inputs_digest(board)}})
    budget = {"tolerance_percent": tolerance, "arch": (record.get("machine") or {}).get("arch"), "boards": {name: base}}
    row = compare(slow, budget, [name])[0]
    # The slowdown must be the one that was asked for: a larger one proves less.
    if not SLOWDOWN_PERCENT - 1 <= row["change"] <= SLOWDOWN_PERCENT + 1:
        return False, "self-test: the slowdown on %s is %+.2f%%, not %d%%" % (name, row["change"], SLOWDOWN_PERCENT)
    return row["over"], "self-test: a slowdown of %+.2f%% put in on purpose on %s is %s" % (
        row["change"], name, "found" if row["over"] else "NOT found")


# ---------------------------------------------------------------------------------------------

def write_json(path, data):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(data, f, indent=2)
        f.write("\n")


def run(a, runner):
    if a.command == "record":
        bench.fresh(a.out)  # a failed run must not leave the record of an earlier commit
        try:
            with open(a.bench, encoding="utf-8") as f:
                rows = json.load(f)["rows"]
        except (OSError, ValueError, KeyError, TypeError) as e:
            raise PerfError("cannot read %s: %r" % (a.bench, e))
        record = make_record(a.hyperdrc, rows, a.profiles, a.demos, a.jobs, runner)
        write_json(a.out, record)
        for name in BOARDS:
            print("%s: %s instructions" % (name, "{:,}".format(record["boards"][name]["instructions"])))
        return 0
    record = load(a.record, "record")
    if a.command == "check":
        budget = load(a.budget, "budget")
        rows = compare(record, budget)
        print("Instruction counts (Callgrind) against `tools/perf_budget.json`:\n")
        print(table(rows, budget["tolerance_percent"]))
        note = tools_note(record, budget)
        if note:
            print("\n" + note)
        over = [r["board"] for r in rows if r["over"]]
        if over:
            print("over the instruction budget: %s. Find the cause. Do not increase the budget to make the job green."
                  % ", ".join(over), file=sys.stderr)
        return 1 if over else 0
    if a.command == "self-test":
        found, message = self_test(a.hyperdrc, record, load(a.budget, "budget")["tolerance_percent"], a.demos, runner)
        print(message, file=sys.stdout if found else sys.stderr)
        return 0 if found else 1
    old = load(a.budget, "budget") if os.path.exists(a.budget) else None
    write_json(a.budget, updated_budget(record, old, a.cause))
    print("wrote %s" % a.budget)
    return 0


def main(argv=None, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    p = sub.add_parser("record", help="count the instructions and write the record")
    p.add_argument("--hyperdrc", required=True, help="the hyperdrc binary (a Release build)")
    p.add_argument("--bench", required=True, help="the JSON file of tools/bench.py, for the stage times")
    p.add_argument("--out", required=True, help="write the record here")
    p.add_argument("--profiles", default="perf-out", help="folder for Callgrind's profiles (default perf-out)")
    p.add_argument("--demos", help="folder of KiCad's demo boards (default: where KiCad installs them)")
    p.add_argument("--jobs", type=int, default=1, help="boards to count at the same time (default 1)")
    p = sub.add_parser("check", help="compare a record with the budget")
    p.add_argument("--record", required=True)
    p.add_argument("--budget", default=BUDGET)
    p = sub.add_parser("self-test", help="make sure that the gate finds a 5%% slowdown")
    p.add_argument("--hyperdrc", required=True)
    p.add_argument("--record", required=True)
    p.add_argument("--budget", default=BUDGET, help="for its tolerance")
    p.add_argument("--demos")
    p = sub.add_parser("update", help="write the counts of a record to the budget")
    p.add_argument("--record", required=True)
    p.add_argument("--budget", default=BUDGET)
    p.add_argument("--cause", help="the measured cause of an increase")
    a = ap.parse_args(sys.argv[1:] if argv is None else argv)
    try:
        return run(a, runner)
    except PerfError as e:
        print("bench_history: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
