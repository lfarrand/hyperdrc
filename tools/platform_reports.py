#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""The same report on each platform (docs/PLAN.md, item 114).

  python3 tools/platform_reports.py write --hyperdrc build/hyperdrc --out DIR
  python3 tools/platform_reports.py compare linux-x86-64=DIR windows-x86-64=DIR macos-arm64=DIR

`write` runs hyperdrc on each fixture board in tests/kicad and on the boards of 200 seeds of
tools/parity_fuzz.py. It needs no KiCad. It checks each board in two modes:

  default   the options of a usual run
  kicad     --all-track-errors --creepage-kicad, as in the comparison with KiCad

It runs each mode with 1 thread and with 8 threads, and fails if the two reports differ. DIR then
is the bundle of this platform:

  index.json                              the exit code of each report, and the SHA-256 of each
                                          input file
  reports/fixtures/<board>.<mode>.json    the reports of the fixture boards
  reports/generated/<board>.<mode>.json   the reports of the generated boards
  platform.json                           the platform that the hyperdrc file is made for (this
                                          is not compared as text)

A report in the bundle has the bytes that hyperdrc wrote, without the lines `seconds` and
`threads`. These describe the run, not the board. hyperdrc runs in the folder of the board and
gets only the name of the file. Thus no path is in a report, and there is no need to change one.
Line ends are not changed: a report with a different line end is a difference.

`compare` reads the bundles, each with the name of its platform. It compares all files byte for
byte with those of the first bundle, and shows the first different lines. It fails if:

  - a file is different, missing or not expected. The expected reports come from tests/kicad and
    from the seeds, not from the bundles.
  - a bundle is missing, or its hyperdrc was made for a different platform than its name says.

If index.json shows a different SHA-256, the platforms did not read the same board. Correct that
first. The exit code is 0 when all bundles are the same, and 1 when they are not.
"""
import argparse
import concurrent.futures
import difflib
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import parity_fuzz  # noqa: E402

FIXTURES = os.path.join(os.path.dirname(HERE), "tests", "kicad")
SEEDS = "0:200"
MODES = {"default": [], "kicad": ["--all-track-errors", "--creepage-kicad"]}
THREADS = (1, 8)
EXITS = (0, 2, 3)               # clean, violations, not fully checked: hyperdrc wrote a report
INPUTS = (".kicad_pcb", ".kicad_pro", ".kicad_dru")
RUN_FIELDS = ("seconds", "threads")
TIMEOUT = 600                   # seconds for one run of hyperdrc
INDEX, PLATFORM = "index.json", "platform.json"
MAX_FILES, MAX_LINES, MAX_WIDTH = 10, 12, 400  # what `compare` prints of the differences


class ReportError(Exception):
    """A bundle that cannot be made or read."""


def without_run_fields(report):
    """The bytes of a report without the lines that describe the run. Each line must be there
    one time: a report in a new form is an error, not a report with nothing to remove."""
    for field in RUN_FIELDS:
        report, n = re.subn(rb'^  "%s": [0-9.eE+-]+,\r?\n' % field.encode(), b"", report, flags=re.M)
        if n != 1:
            raise ReportError("the report has %d lines with the field '%s', not 1" % (n, field))
    try:
        fields = json.loads(report.decode("utf-8"))
    except ValueError as e:
        raise ReportError("the report is not JSON: %s" % e) from e
    left = [f for f in RUN_FIELDS + ("timing",) if f in fields]
    if left:
        raise ReportError("the report still has the field '%s'" % left[0])
    return report


def binary_platform(path):
    """The platform that a program file is made for, from its header: linux-x86-64, macos-arm64.
    The platform of Python can be different: an arm64 computer also runs x86-64 programs."""
    with open(path, "rb") as f:
        head = f.read(4096)
    try:
        if head[:4] == b"\x7fELF" and head[5] == 1:                       # little-endian ELF
            system, machine = "linux", {62: "x86-64", 183: "arm64"}[struct.unpack_from("<H", head, 18)[0]]
        elif head[:2] == b"MZ":
            at = struct.unpack_from("<I", head, 0x3C)[0]
            if head[at:at + 4] != b"PE\0\0":
                raise KeyError("PE")
            system, machine = "windows", {0x8664: "x86-64", 0xAA64: "arm64"}[struct.unpack_from("<H", head, at + 4)[0]]
        elif head[:4] == b"\xcf\xfa\xed\xfe":                             # 64-bit Mach-O
            system, machine = "macos", {0x01000007: "x86-64", 0x0100000C: "arm64"}[struct.unpack_from("<I", head, 4)[0]]
        else:
            raise KeyError("header")
    except (IndexError, KeyError, struct.error) as e:
        raise ReportError("%s is not a program for a known platform" % path) from e
    return "%s-%s" % (system, machine)


def fixture_names(folder):
    names = sorted(f[:-len(".kicad_pcb")] for f in os.listdir(folder) if f.endswith(".kicad_pcb"))
    if not names:
        raise ReportError("no boards in %s" % folder)
    return names


def seed_list(text):
    seeds = parity_fuzz.parse_seeds(text)
    if not seeds or len(set(seeds)) != len(seeds):
        raise ReportError("--seeds %s: no seeds, or a seed two times" % text)
    return seeds


def report_file(group, board, mode):
    return "reports/%s/%s.%s.json" % (group, board, mode)


def expected_files(fixtures, seeds):
    """Each file of a bundle, but not platform.json."""
    boards = [("fixtures", n) for n in fixture_names(fixtures)] + [("generated", "fuzz%d" % s) for s in seeds]
    return [INDEX] + [report_file(g, b, mode) for g, b in boards for mode in MODES]


def input_hashes(folder, board):
    """{file name: SHA-256} of the files that hyperdrc reads for a board."""
    hashes = {}
    for ext in INPUTS:
        path = os.path.join(folder, board + ext)
        if os.path.exists(path):
            with open(path, "rb") as f:
                hashes[board + ext] = hashlib.sha256(f.read()).hexdigest()
    return hashes


def check(hyperdrc, folder, board, mode, scratch, runner=subprocess.run):
    """(exit code, report without the run fields) of one board, the same with each count of
    threads."""
    first = None
    for threads in THREADS:
        path = os.path.join(scratch, "%s.%s.%d.json" % (board, mode, threads))
        p = runner([hyperdrc, "--input", board + ".kicad_pcb", "--report", path, "-q", "--threads", str(threads)] + MODES[mode],
                   cwd=folder, capture_output=True, encoding="utf-8", errors="replace", timeout=TIMEOUT)
        if p.returncode not in EXITS:
            raise ReportError("hyperdrc exit %d: %s" % (p.returncode, (p.stderr or "").strip()[-2000:]))
        with open(path, "rb") as f:
            got = p.returncode, without_run_fields(f.read())
        os.remove(path)
        if first is None:
            first = got
        elif got != first:
            raise ReportError("not the same with %d and %d threads (exit %d and %d)\n%s" % (
                THREADS[0], threads, first[0], got[0],
                "\n".join(first_difference(first[1], got[1], "%d threads" % THREADS[0], "%d threads" % threads))))
    return first


def write_bytes(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def json_bytes(value):
    return (json.dumps(value, indent=1, sort_keys=True) + "\n").encode("utf-8")


def write(hyperdrc, out, fixtures=FIXTURES, seeds=tuple(range(200)), jobs=2, runner=subprocess.run):
    """Writes the bundle of this platform into the folder `out`, which must be new or empty.
    Returns the number of reports."""
    if os.path.isdir(out) and os.listdir(out):
        raise ReportError("%s is not empty" % out)
    hyperdrc, fixtures = os.path.abspath(hyperdrc), os.path.abspath(fixtures)   # it runs in other folders
    platform = binary_platform(hyperdrc)
    scratch = tempfile.mkdtemp(prefix="hyperdrc-platform-")
    try:
        boards = [("fixtures", fixtures, n) for n in fixture_names(fixtures)]
        generated = os.path.join(scratch, "generated")
        for seed in seeds:
            case = parity_fuzz.generate(seed)
            case.write(generated)
            boards.append(("generated", generated, case.name))
        reports = os.path.join(scratch, "reports")
        os.makedirs(reports)

        def one(task):
            group, folder, board, mode = task
            try:
                return check(hyperdrc, folder, board, mode, reports, runner)
            except (OSError, subprocess.SubprocessError, ReportError) as e:
                raise ReportError("%s/%s, mode %s: %s" % (group, board, mode, e)) from e

        tasks = [(g, folder, b, mode) for g, folder, b in boards for mode in MODES]
        index = {"%s/%s" % (g, b): {"inputs": input_hashes(folder, b), "exit": {}} for g, folder, b in boards}
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
            results = pool.map(one, tasks)
            try:
                for (group, _, board, mode), (rc, report) in zip(tasks, results):
                    index["%s/%s" % (group, board)]["exit"][mode] = rc
                    write_bytes(os.path.join(out, report_file(group, board, mode)), report)
            except ReportError:
                pool.shutdown(cancel_futures=True)
                raise
    finally:
        shutil.rmtree(scratch, ignore_errors=True)
    write_bytes(os.path.join(out, PLATFORM), json_bytes({"platform": platform}))
    write_bytes(os.path.join(out, INDEX), json_bytes(index))        # the last file: the bundle is complete
    return len(tasks)


def printable(line):
    """A line of a report as visible ASCII text, not longer than MAX_WIDTH."""
    text = line.decode("utf-8", "backslashreplace").encode("unicode_escape").decode("ascii")
    return text if len(text) <= MAX_WIDTH else text[:MAX_WIDTH] + "..."


def first_difference(a, b, name_a, name_b):
    """Lines of text that show where two different byte strings start to differ."""
    at = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
    line = a.count(b"\n", 0, at)
    out = ["  first different byte: %d, on line %d (%d and %d bytes)" % (at, line + 1, len(a), len(b))]
    # Only the lines near the first difference: a report can have thousands.
    window = [[printable(x) for x in text.split(b"\n")[line:line + MAX_LINES]] for text in (a, b)]
    diff = [d for d in difflib.unified_diff(window[0], window[1], name_a, name_b, lineterm="", n=0) if not d.startswith("@@")]
    if window[0][0] == window[1][0]:          # the difference is after the part of the line that is shown
        start = max(0, at - 40)
        diff = ["--- " + name_a, "+++ " + name_b, "-" + printable(a[start:at + 40]), "+" + printable(b[start:at + 40])]
    return out + ["  " + d for d in diff[:2 + 2 * MAX_LINES]]


def files_in(folder):
    found = set()
    for root, _, names in os.walk(folder):
        found.update(os.path.relpath(os.path.join(root, n), folder).replace(os.sep, "/") for n in names)
    return found


def expected_platform(name):
    """The platform part of a bundle label: 'linux-x86-64' for both 'linux-x86-64' and
    'linux-x86-64:lto'."""
    return name.split(":", 1)[0]


def bundle_problems(name, folder, expected):
    """What is wrong with one bundle, before its files are compared."""
    if not os.path.isdir(folder):
        return ["%s: there is no bundle at %s" % (name, folder)]
    problems = []
    try:
        with open(os.path.join(folder, PLATFORM), encoding="utf-8") as f:
            platform = json.load(f)["platform"]
        if platform != expected_platform(name):
            problems.append("%s: the bundle is from hyperdrc for %s" % (name, platform))
    except (OSError, ValueError, KeyError, TypeError) as e:
        problems.append("%s: cannot read %s: %r" % (name, PLATFORM, e))
    found = files_in(folder) - {PLATFORM}
    problems += ["%s: %s is missing" % (name, f) for f in expected if f not in found]
    problems += ["%s: %s is not expected" % (name, f) for f in sorted(found - set(expected))]
    return problems


def compare(bundles, expected):
    """bundles: [(platform, folder)], two or more. Returns (what is wrong with the bundles, one
    text for each file that differs from the first bundle)."""
    problems = [p for name, folder in bundles for p in bundle_problems(name, folder, expected)]
    different = []
    base = bundles[0][0]
    for file in expected:
        paths = [os.path.join(folder, file) for _, folder in bundles]
        if not os.path.isfile(paths[0]):
            continue                          # already in problems
        with open(paths[0], "rb") as f:
            want = f.read()
        for (name, _), path in zip(bundles[1:], paths[1:]):
            if not os.path.isfile(path):
                continue
            with open(path, "rb") as f:
                got = f.read()
            if got != want:
                different.append("\n".join(["%s: %s and %s are different" % (file, base, name)]
                                           + first_difference(want, got, base, name)))
    return problems, different


def some(texts, limit):
    """The first texts, and how many more there are."""
    return texts[:limit] + (["... and %d more" % (len(texts) - limit)] if len(texts) > limit else [])


def named_bundle(text):
    name, eq, folder = text.partition("=")
    if not (name and eq and folder):
        raise argparse.ArgumentTypeError("%r is not PLATFORM[:LABEL]=DIR" % text)
    if ":" in name:
        plat, _, label = name.partition(":")
        if not (plat and label):
            raise argparse.ArgumentTypeError("%r is not PLATFORM[:LABEL]=DIR" % text)
    return name, folder


def main(argv=None, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    w = sub.add_parser("write", help="write the reports of this platform")
    w.add_argument("--hyperdrc", required=True)
    w.add_argument("--out", required=True, help="a new or empty folder")
    w.add_argument("--jobs", type=int, default=2, help="runs of hyperdrc at the same time (default 2)")
    c = sub.add_parser("compare", help="compare the reports of two or more platforms or builds")
    c.add_argument("bundles", nargs="+", type=named_bundle, metavar="PLATFORM[:LABEL]=DIR")
    for p in (w, c):
        p.add_argument("--fixtures", default=FIXTURES, help="folder of the fixture boards (default tests/kicad)")
        p.add_argument("--seeds", default=SEEDS, help="seeds as start:stop or with commas (default %s)" % SEEDS)
    a = ap.parse_args(argv)
    if a.command == "write" and a.jobs < 1:
        ap.error("--jobs must be 1 or more")
    if a.command == "compare":
        names = [n for n, _ in a.bundles]
        if len(names) < 2 or len(set(names)) != len(names):
            ap.error("give two or more bundles, each of a different platform")
    try:
        seeds = seed_list(a.seeds)
        if a.command == "write":
            n = write(a.hyperdrc, a.out, a.fixtures, seeds, a.jobs, runner)
            print("%d reports of %s in %s" % (n, binary_platform(a.hyperdrc), a.out))
            return 0
        expected = expected_files(a.fixtures, seeds)
    except (OSError, ValueError, ReportError) as e:
        print("platform_reports: %s" % e, file=sys.stderr)
        return 1
    problems, different = compare(a.bundles, expected)
    if problems or different:
        print("\n".join(some(problems, 4 * MAX_FILES) + some(different, MAX_FILES)), flush=True)
        print("platform_reports: %d problems with the bundles, %d different files" % (len(problems), len(different)), file=sys.stderr)
        return 1
    print("The %d files are the same on %s." % (len(expected), ", ".join(names)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
