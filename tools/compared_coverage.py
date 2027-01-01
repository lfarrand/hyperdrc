#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""The lines of src/ that no board compared with KiCad runs.

  python3 tools/compared_coverage.py --build build [--jobs 4]         # report, and the gate
  python3 tools/compared_coverage.py --build build --update [--cause TEXT]

`--build` is a build folder with -DHD_COVERAGE=ON (GCC). The tool runs hyperdrc on the boards that
the kicad-compare job compares with KiCad: the 13 demo boards (DEMOS in tools/bench.py) and each
board in tests/kicad. For boards with a schematic it uses kicad-cli (on PATH or $KICAD_CLI)
to export a fresh .net file for both --netlist runs. It uses the options of tools/bench.py,
tests/kicad/check_report.py (including the creepage CSV) and tests/kicad/check_severity.py on the same boards as each
comparison, and also runs fixtures with a creepage rule in HyperDRC's physical creepage model
(Lee's decision, 2026-12-27). The KiCad runs use the project groove setting. The tool then
reads the counters with `gcov` and counts the lines of src/ that did not run. Only unit tests
run those lines, or nothing does.

The counters go to a temporary folder. The unit tests that ran in the same build have no effect
on the number, and this tool does not change their counters.

Exit codes:
  0  the number is not above the baseline (tools/compared_coverage.json)
  1  the number is above the baseline: compared boards leave more lines not run
  2  the number cannot be found: a board, a source file or a counter is missing, or hyperdrc
     failed. A part of the data is never enough: it would give a wrong number.

When the number increases, add a board to tests/kicad that runs the new code. --update writes the
baseline. An increase needs --cause, which goes into the file: say why no board can run the lines.

The randomised boards (tools/parity_fuzz.py) are not in the number. They need KiCad, and lines
that only a random board runs have no named fixture."""
import argparse
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

import bench

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASELINE = os.path.join(ROOT, "tools", "compared_coverage.json")
SCHEMA = 1
LARGEST = 10
JOBS = 2
PHYSICAL_GROOVE_OPTIONS = {
    "creep_slot": [["--all-track-errors", "--creepage-groove-um", "250"],
                   ["--all-track-errors", "--pollution-degree", "2"]],
    "creep_notch": [["--all-track-errors", "--creepage-groove-um", "250"]],
}


class CoverageError(Exception):
    """There is no complete number. Never a pass."""


def has_creepage_rule(board):
    """True when the board has a companion .kicad_dru file that mentions creepage outside comments."""
    dru = os.path.splitext(board)[0] + ".kicad_dru"
    if not os.path.isfile(dru):
        return False
    with open(dru, encoding="utf-8", errors="replace") as f:
        text = re.sub(r'"(?:\\.|[^"\\])*"|#[^\n]*', lambda m: m.group(0) if m.group(0)[0] == '"' else "", f.read())
    return "creepage" in text


def physical_creepage_options(board):
    """Physical-mode creepage runs for fixtures with a creepage rule (Lee's decision, 2026-12-27).
    Test a 250 um override on creep_slot and creep_notch. Only creep_slot also tests
    pollution degree 2. These runs do not change the options for KiCad comparisons."""
    name = os.path.splitext(os.path.basename(board))[0]
    if not has_creepage_rule(board):
        if name in PHYSICAL_GROOVE_OPTIONS:
            raise CoverageError(f"{name} needs a creepage rule for the physical groove runs")
        return []
    # Default physical model (uses the project's min_groove_width when set), plus CLI groove flags.
    return [["--all-track-errors"]] + PHYSICAL_GROOVE_OPTIONS.get(name, [])


# ---------------------------------------------------------------------------------------------
# The boards and the runs

def compared_boards(root=ROOT, demos=None):
    """Paths of the boards that kicad-compare compares: each demo board of tools/bench.py and each
    board of tests/kicad. bench.demo_boards leaves out a demo that is not there; here it is an
    error, and so is a fixture without an entry in expect.json, or an entry without a board."""
    found = bench.demo_boards([demos] if demos else None)
    have = {os.path.splitext(os.path.basename(p))[0] for p in found}
    missing = [d for d in bench.DEMOS if os.path.basename(d) not in have]
    if missing:
        raise CoverageError("KiCad's demo boards are not installed: %s" % ", ".join(missing))
    folder = os.path.join(root, "tests", "kicad")
    fixtures = sorted(glob.glob(os.path.join(folder, "*.kicad_pcb")))
    try:
        with open(os.path.join(folder, "expect.json"), encoding="utf-8") as f:
            expected = set(json.load(f)["boards"])
    except (OSError, ValueError, KeyError, TypeError) as e:
        raise CoverageError("cannot read tests/kicad/expect.json: %r" % e)
    names = {os.path.splitext(os.path.basename(p))[0] for p in fixtures}
    if names != expected or not names:
        raise CoverageError("tests/kicad and its expect.json do not have the same boards: %s" % (
            ", ".join(sorted(names ^ expected)) or "none"))
    return found + fixtures


def run_boards(binary, boards, prefix, runner=subprocess.run, jobs=JOBS):
    """Runs hyperdrc on each board as tools/bench.py does, plus physical-mode creepage runs on
    creepage fixtures (Lee's decision, 2026-12-27), `jobs` at a time. The counters go below
    `prefix`: libgcov locks a counter file while it adds the counts of one run."""
    env = dict(os.environ, GCOV_PREFIX=prefix)
    env.pop("GCOV_PREFIX_STRIP", None)

    def run(cmd, **kw):
        return runner(cmd, env=env, **kw)

    def compare(board, report):
        parity = []
        schematic = bench.schematic_of(board)
        if schematic:
            cli = bench.find_kicad_cli()
            if not cli:
                raise RuntimeError("kicad-cli is required to export the netlist of %s" % schematic)
            # Use each job's own path, even if two boards have the same basename.
            netlist = os.path.splitext(report)[0] + ".net"
            original = bench.sheet_tree(board)
            bench.export_netlist(cli, schematic, netlist, runner)
            if original != bench.sheet_tree(board):
                raise RuntimeError("schematic changed during netlist export for %s" % board)
            parity = ["--netlist", netlist]
        bench.run_hyperdrc(binary, board, report, parity, runner=run)
        # KiCad JSON does not accept --timing. The severity comparison uses
        # the default track and creepage options on its fixtures.
        options = [bench.kicad_report_options(board, report) + parity]
        name = os.path.splitext(os.path.basename(board))[0]
        if name in bench.BASELINE_BOARDS:
            baseline = report + ".baseline"
            os.replace(report, baseline)
            options.append(bench.BASELINE_OPTIONS + [baseline])
        if name in bench.SILK_TEXT_BOARDS:
            bench.silk_text_report(binary, board, run)
        if name in bench.SURFACE_BOARDS:
            # Keep the full report for the same baseline check as check_report.py.
            baseline = report + ".baseline"
            os.replace(report, baseline)
            options.extend([bench.SURFACE_OPTIONS, bench.SURFACE_OPTIONS + ["--baseline", baseline]])
            if name == "text_copper":
                bench.limited_text_reports(binary, board, report, baseline, run)
        if name in bench.SEVERITY_BOARDS:
            options.extend(args + ["--exit-code-violations"] for args in bench.SEVERITY_OPTIONS)
        options.extend(physical_creepage_options(board))
        for args in options:
            bench.fresh(report)
            p = run([binary, "--input", board, "--report", report, "-q"] + args, capture_output=True, text=True)
            accepted = (0, 5) if "--exit-code-violations" in args else (0, 2, 3)
            if p.returncode not in accepted or not os.path.isfile(report):
                raise RuntimeError("hyperdrc failed on %s with %s (exit %s): %s" %
                                   (board, " ".join(args), p.returncode, (p.stderr or "no report").strip()))
            try:
                with open(report, encoding="utf-8") as f:
                    json.load(f)
            except (OSError, ValueError) as e:
                raise RuntimeError("invalid report on %s with %s: %s" % (board, " ".join(args), e))

    with tempfile.TemporaryDirectory(prefix="hyperdrc-cov-") as out, ThreadPoolExecutor(jobs) as pool:
        runs = [pool.submit(compare, b, os.path.join(out, "%d.json" % i)) for i, b in enumerate(boards)]
        try:
            for r in runs:
                r.result()
        except (OSError, RuntimeError, ValueError) as e:
            for r in runs:
                r.cancel()
            raise CoverageError(str(e))


# ---------------------------------------------------------------------------------------------
# gcov

def notes_files(build, sources):
    """{source name: its .gcno file} for each of `sources` (names in src/). GCC writes the .gcno
    when it compiles with coverage."""
    found = {}
    for p in glob.glob(os.path.join(glob.escape(build), "CMakeFiles", "*.dir", "src", "*.gcno")):
        name = os.path.basename(p)[:-len(".gcno")]
        if name in found:
            raise CoverageError("%s was compiled two times: %s and %s" % (name, found[name], p))
        found[name] = p
    missing = sorted(set(sources) - set(found))
    if missing:
        raise CoverageError("%s is not a coverage build (-DHD_COVERAGE=ON) of each file in src/. No .gcno file for %s"
                            % (build, ", ".join(missing)))
    return {s: found[s] for s in sources}


def counter_path(gcno, prefix, pathmod=os.path):
    """Where libgcov writes the .gcda file for `gcno` under `prefix`."""
    _, tail = pathmod.splitdrive(gcno)
    rel = tail[:-len(".gcno")] + ".gcda"
    return pathmod.join(prefix, rel.lstrip("/\\"))


def read_gcov(gcno, prefix, runner=subprocess.run):
    """gcov's JSON for one source file: the notes file of the build with the counters below
    `prefix`."""
    real = os.path.realpath(gcno)
    counters = counter_path(real, prefix)
    if not os.path.exists(counters):
        raise CoverageError("no counters for %s: hyperdrc did not write them" % os.path.basename(gcno)[:-len(".gcno")])
    shutil.copyfile(real, counters[:-len(".gcda")] + ".gcno")
    try:
        p = runner(["gcov", "--json-format", "--stdout", counters], capture_output=True, text=True)
    except OSError as e:
        raise CoverageError("could not start gcov: %s" % e)
    if p.returncode != 0:
        raise CoverageError("gcov failed on %s: %s" % (counters, (p.stderr or "").strip()))
    if "mismatch" in (p.stderr or ""):
        raise CoverageError("the counters are from another build: %s" % p.stderr.strip())
    try:
        data = json.loads(p.stdout)
        data["files"], data["gcc_version"]
    except (ValueError, KeyError, TypeError) as e:
        raise CoverageError("cannot read gcov's output for %s: %r" % (counters, e))
    return data


def merge(documents, root=ROOT):
    """{file in src/: {"lines": {line: did it run}, "functions": {(first, last): name}}} from gcov's
    JSON for each source file. A header is in more than one: a line ran when it ran in one."""
    src = os.path.join(os.path.realpath(root), "src") + os.sep
    files = {}
    for doc in documents:
        for f in doc["files"]:
            path = os.path.realpath(os.path.join(doc.get("current_working_directory", ""), f["file"]))
            if not path.startswith(src):
                continue
            entry = files.setdefault(path[len(src):].replace(os.sep, "/"), {"lines": {}, "functions": {}})
            for line in f["lines"]:
                n = line["line_number"]
                entry["lines"][n] = entry["lines"].get(n, False) or line["count"] > 0
            for fn in f["functions"]:
                entry["functions"].setdefault((fn["start_line"], fn["end_line"]), fn["demangled_name"])
    return files


def short_name(name):
    """A function's name without its parameters, template arguments, return type and the
    namespace hd: the instances of one template have one name."""
    out, depth = "", 0
    for c in name.replace("(anonymous namespace)::", ""):
        if c == "<" and not out.endswith(("operator", "operator<")):
            depth += 1
        elif c == ">" and depth:
            depth -= 1
        elif not depth:
            out += c
    call = out.find("operator()")
    end = out.find("(", call + len("operator()") if call >= 0 else 0)
    out = out[:end] if end >= 0 else out
    return re.search(r"(\S*operator .*|\S*)$", out).group().replace("hd::", "")


def by_function(files):
    """[{file, function, line, not_run, lines}] for each function with a line that did not run, the
    largest number first. A lambda or a local class belongs to the function round it, because a
    reader looks for that function."""
    out = []
    for path, f in files.items():
        groups = {}
        for n, ran in f["lines"].items():
            around = [r for r in f["functions"] if r[0] <= n <= r[1]]
            r = min(around, key=lambda r: (r[0], -r[1])) if around else None
            g = groups.setdefault(r, [0, 0])
            g[0] += not ran
            g[1] += 1
        for r, (missed, total) in groups.items():
            if missed:
                out.append({"file": path, "function": short_name(f["functions"][r]) if r else "(no function)",
                            "line": r[0] if r else 0, "not_run": missed, "lines": total})
    return sorted(out, key=lambda g: (-g["not_run"], g["file"], g["line"]))


def ranges(numbers):
    """[3, 4, 5, 9] as "3-5, 9"."""
    out = []
    for n in sorted(numbers):
        if out and n == out[-1][1] + 1:
            out[-1][1] = n
        else:
            out.append([n, n])
    return ", ".join(str(a) if a == b else "%d-%d" % (a, b) for a, b in out)


def measure(build, boards, root=ROOT, runner=subprocess.run, jobs=JOBS):
    """The result: the lines of src/ that `boards` do not run."""
    binary = os.path.join(build, "hyperdrc")
    sources = sorted(os.path.basename(p) for p in glob.glob(os.path.join(root, "src", "*.cpp")))
    if not sources:
        raise CoverageError("no source files in %s" % os.path.join(root, "src"))
    notes = notes_files(build, sources)
    with tempfile.TemporaryDirectory(prefix="hyperdrc-gcov-") as prefix:
        prefix = os.path.realpath(prefix)
        run_boards(binary, boards, prefix, runner, jobs=jobs)
        docs = [read_gcov(notes[s], prefix, runner) for s in sources]
    files = merge(docs, root)
    empty = [s for s in sources if not files.get(s, {}).get("lines")]
    if empty:
        raise CoverageError("gcov has no lines for %s" % ", ".join(empty))
    missed = {p: [n for n, ran in f["lines"].items() if not ran] for p, f in files.items()}
    return {
        "schema": SCHEMA,
        "boards": [os.path.splitext(os.path.basename(b))[0] for b in boards],
        "gcc": docs[0]["gcc_version"],
        "lines": sum(len(f["lines"]) for f in files.values()),
        "lines_not_run": sum(len(m) for m in missed.values()),
        "files": {p: {"not_run": len(missed[p]), "lines": len(files[p]["lines"]), "where": ranges(missed[p])}
                  for p in sorted(files)},
        "functions": by_function(files),
    }


# ---------------------------------------------------------------------------------------------
# The baseline

def load_baseline(path):
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError) as e:
        raise CoverageError("cannot read the baseline %s: %s" % (path, e))
    n = data.get("lines_not_run") if isinstance(data, dict) else None
    files = data.get("files") if isinstance(data, dict) else None
    if (type(n) is not int or n < 0 or data.get("schema") != SCHEMA or not isinstance(files, dict)
            or any(type(v) is not int for v in files.values()) or sum(files.values()) != n):
        raise CoverageError("%s is not a correct baseline of schema %d" % (path, SCHEMA))
    return data


def new_baseline(result, old, cause=None):
    n = result["lines_not_run"]
    out = {"schema": SCHEMA, "lines_not_run": n, "gcc": result["gcc"],
           "files": {p: f["not_run"] for p, f in result["files"].items() if f["not_run"]}}
    if old and n > old["lines_not_run"]:
        if not (cause or "").strip():
            raise CoverageError("the baseline goes from %d to %d lines. Add a board that runs them, or say with --cause "
                                "why no board can" % (old["lines_not_run"], n))
        out["cause"] = cause.strip()
    elif old and old.get("cause"):
        out["cause"] = old["cause"]
    return out


def markdown(result, baseline):
    n, total = result["lines_not_run"], result["lines"]
    lines = ["### Lines of `src` that no compared board runs", "",
             "**%d** of %d lines (%.1f%%), on %d boards." % (n, total, 100.0 * n / total, len(result["boards"]))]
    if baseline:
        was = baseline["lines_not_run"]
        verdict = ("**above the baseline**" if n > was else "below the baseline: write a new one with `--update`"
                   if n < was else "equal to the baseline")
        lines[-1] += " Baseline %d: %s." % (was, verdict)
        if n > was:
            grown = [(p, baseline["files"].get(p, 0), f["not_run"]) for p, f in result["files"].items()
                     if f["not_run"] > baseline["files"].get(p, 0)]
            lines += ["", "More lines in: " + ", ".join("`%s` (%d, was %d)" % (p, now, old) for p, old, now in grown) + "."]
        if baseline.get("gcc") != result["gcc"]:
            lines += ["", "The baseline is from GCC %s, this number from GCC %s: the compiler can change the number."
                      % (baseline.get("gcc"), result["gcc"])]
    lines += ["", "The %d functions with the most such lines:" % min(LARGEST, len(result["functions"])), "",
              "| Function | Where | Lines not run | Lines |", "|---|---|---:|---:|"]
    for g in result["functions"][:LARGEST]:
        lines.append("| `%s` | `src/%s:%d` | %d | %d |" % (g["function"].replace("|", "\\|"), g["file"], g["line"],
                                                            g["not_run"], g["lines"]))
    return "\n".join(lines)


def write_json(path, data):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(data, f, indent=2)
        f.write("\n")


def main(argv=None, runner=subprocess.run, root=ROOT):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", required=True, help="a build folder with -DHD_COVERAGE=ON (GCC)")
    ap.add_argument("--jobs", type=int, default=JOBS, help="boards to run in parallel (default: %(default)s)")
    ap.add_argument("--demos", help="folder of KiCad's demo boards (default: where KiCad installs them)")
    ap.add_argument("--json", help="write the full result here: each file's lines, each function")
    ap.add_argument("--baseline", default=BASELINE)
    ap.add_argument("--update", action="store_true", help="write the number to the baseline")
    ap.add_argument("--cause", help="with --update: why the number increases")
    a = ap.parse_args(sys.argv[1:] if argv is None else argv)
    if a.jobs < 1:
        ap.error("--jobs must be a positive integer")
    try:
        if a.json:
            bench.fresh(a.json)  # a failed run must not leave an older result
        baseline = None if a.update and not os.path.exists(a.baseline) else load_baseline(a.baseline)
        result = measure(a.build, compared_boards(root, a.demos), root, runner, jobs=a.jobs)
        if a.json:
            write_json(a.json, result)
        print(markdown(result, baseline))
        if a.update:
            write_json(a.baseline, new_baseline(result, baseline, a.cause))
            print("\nwrote %s" % a.baseline)
            return 0
    except CoverageError as e:
        print("compared_coverage: %s" % e, file=sys.stderr)
        return 2
    if result["lines_not_run"] > baseline["lines_not_run"]:
        print("%d lines of src/ run on no compared board, the baseline is %d. Add a board to tests/kicad that runs the "
              "new code." % (result["lines_not_run"], baseline["lines_not_run"]), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
