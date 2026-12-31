#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Run the private board job. Only fixed labels and numeric results may leave the job."""
from collections import Counter
import contextlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from typing import NamedTuple

import bench
import creepage_summary
from creepage_summary import complete, measurement


def incomplete(report, code):
    """Only print known counters from an unfiltered, incomplete run."""
    failure = "Report validation failed."
    status = " Exit code %d." % code if type(code) is int and 0 < code <= 255 else ""
    if (type(code) is not int or code not in (2, 3) or not isinstance(report, dict)
            or report.get("complete") is not False or not creepage_summary.unfiltered(report)):
        return False, failure + status
    stats = report.get("stats")
    if (not isinstance(stats, dict) or any(type(stats.get(key)) is not int or not 0 <= stats[key] < 2**64
                                          for key in creepage_summary.UNCHECKED)
            or stats["copper_graphics_not_checked"] > stats["items_not_checked"]):
        return False, failure + status
    detail = "".join(" %s %d." % (label, stats[key]) for key, label in creepage_summary.UNCHECKED.items() if stats[key])
    return False, "Comparison incomplete." + status + detail


def comparison(board):
    with tempfile.TemporaryDirectory() as folder:
        try:
            row = bench.bench_board(str(board), "build/hyperdrc", folder, "kicad-cli", no_creepage=True)
        except Exception:
            # Even a parser error can contain a path or a complete finding.
            return False, "Compare error."
        if not isinstance(row, dict) or "error" in row:
            return False, "Compare error."
        code = row.get("hyperdrc_exit_code")
        try:
            report = bench.read_report(os.path.join(folder, board.stem + ".hyperdrc.json"))
        except Exception:
            return incomplete(None, code)
    if not complete(report, code):
        return incomplete(report, code)
    stats = report["stats"]
    total = " Unchecked copper graphics %d." % stats["copper_graphics_not_checked"]
    try:
        c = row["compare"]
        counts = (c["both"], c["missed"], c["extra"], c["severity_diff"], c["capped"], c["overlap"],
                  c["creepage_unchecked"], report["threads"], stats["pairs_tested"])
        times = (row["hyperdrc_s"], row["kicad_s"], report["seconds"])
        if (not all(type(n) is int and 0 <= n < 2**64 for n in counts) or report["threads"] == 0
                or not all(measurement(t) for t in times)):
            return incomplete(report, code)
    except (KeyError, TypeError):
        return incomplete(report, code)
    return True, ("Matched %d, missed %d, extra %d, severity differences %d, beyond limit %d, "
                  "overlaps %d, creepage findings excluded %d, threads %d, pairs tested %d. "
                  "HyperDRC %.3f s, KiCad %.3f s, check %.3f s." % (counts + times) + total)


def creepage_result(label, model, board, args):
    """Return a success flag and a row. Never copy diagnostic text into the row."""
    result = creepage_summary.run("build/hyperdrc", str(board), args, timeout=900, max_mb=5000)
    # The pinned snapshot has applicable rules and nearby pairs. Losing the
    # rule file must not look like agreement with its zero-finding reference.
    return creepage_summary.checked_row(label, model, *result, show_resources=True, require_search=label == "Pinned")


# The table is data. Neither the table nor the board project supplies a command.
SHARED = {"clearance", "track_width"}
KICAD_ONLY = {"open_connection": "unconnected_items", "schematic_field": "footprint_symbol_field_mismatch"}
VIA_EFFECTS = {"via_dangling", "dangling_via", "unconnected_items"}
FAST_TYPES = (set(bench.TYPES) - {"creepage"}) | {"dangling_via"}


def point(x, y):
    """Integer nanometres keep the inclusive 1 mm test exact."""
    if not all(type(v) in (int, float) and abs(v) <= 2147.483647 and round(v, 6) == v for v in (x, y)):
        raise ValueError("invalid position")
    return round(x * 1e6), round(y * 1e6)


def defect_table(path):
    def unique_fields(pairs):
        obj = dict(pairs)
        if len(obj) != len(pairs):
            raise ValueError("duplicate column")
        return obj

    rows = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_fields)
    if not isinstance(rows, list):
        raise ValueError("expected a list")
    sites = set()
    for row in rows:
        kind = row["kind"]
        tools = {"kicad", "hyperdrc"} if kind in SHARED else {"kicad"}
        expected = kind if kind in SHARED else KICAD_ONLY[kind]
        if (set(row) != tools | {"kind", "at", "before", "after"} or not isinstance(row["at"], list)
                or not isinstance(row["before"], str) or not isinstance(row["after"], str)):
            raise ValueError("invalid columns")
        site = (kind, point(*row["at"]))
        if site in sites:
            raise ValueError("duplicate defect")
        sites.add(site)
        for tool in tools:
            entry = row[tool]
            if (set(entry) != {"type", "rule"} or entry["type"] != expected
                    or not isinstance(entry["rule"], str) or not entry["rule"].strip()):
                raise ValueError("invalid expected finding")
    if Counter(clearance=2, track_width=1) - Counter(kind for kind, _ in sites):
        raise ValueError("missing required cases")
    return rows


def inject(text, row):
    """Change one board item. Return the new board and the item ID for the test."""
    kind, before, after = row["kind"], row["before"], row["after"]
    if kind == "clearance":
        via = bench.parse_sexpr(after)
        uid = bench.child(via, "uuid")[1].lower()
        at = bench.child(via, "at")
        net = bench.child(via, "net")
        if (before != "" or via[0] != "via" or not bench.KICAD_UUID.fullmatch(uid)
                or uid in text.lower() or not text.rstrip().endswith(")")
                or point(*map(float, at[1:])) != point(*row["at"]) or net[1] in ("", "0")):
            raise ValueError("invalid added via")
        return text.rstrip()[:-1] + "\n" + after + "\n)\n", uid

    if text.count(before) != 1 or before == after:
        raise ValueError("missing, ambiguous or unchanged item")
    old = bench.parse_sexpr(before)
    if kind == "schematic_field":
        new = bench.parse_sexpr(after)
        if old[0] != "property" or old[2] == new[2] or old[:2] + old[3:] != new[:2] + new[3:]:
            raise ValueError("expected one changed property value")
        uid = None
    else:
        uid = bench.child(old, "uuid")[1].lower()
        if old[0] != "segment" or not bench.KICAD_UUID.fullmatch(uid):
            raise ValueError("expected a track")
        if kind == "track_width":
            new = bench.parse_sexpr(after)
            width = bench.child(old, "width")
            value = bench.child(new, "width")[1]
            if not 0 < float(value) < float(width[1]):
                raise ValueError("expected a narrower track")
            width[1] = value
            if old != new:
                raise ValueError("only the width can change")
        else:
            if after != "":
                raise ValueError("expected removal of a track")
            uid = None  # The removed track cannot be a witness to the new open connection.
    return text.replace(before, after, 1), uid


class Finding(NamedTuple):
    kind: str
    rule: str
    items: tuple


def findings(report, scope=None):
    """Both tools write KiCad JSON. Its description identifies the rule and limit."""
    result = Counter()
    for section in bench.KICAD_LISTS:
        for f in report[section]:
            if f.get("excluded", False) is True or f["type"] not in FAST_TYPES:
                continue
            # Restrict KiCad's board checks to the items that HyperDRC reads.
            # Retain board-wide findings and the separate KiCad-only checks.
            if (scope is not None and f["items"] and f["type"] not in ("dangling_via", *KICAD_ONLY.values())
                    and not bench.in_scope(f, scope)):
                continue
            if (f.get("excluded", False) is not False or f["severity"] not in ("warning", "error")
                    or not f["description"].strip()):
                raise ValueError("invalid finding")
            # As in check_report.py, discard only the measured value.
            rule = re.sub(r"; actual [^()]*\)$", ")", f["description"])
            items = tuple(sorted((i["uuid"], point(i["pos"]["x"], i["pos"]["y"])) for i in f["items"]))
            result[Finding(f["type"], rule, items)] += 1
    return result


def check_delta(baseline, current, row, tool, uid):
    """Keep multiplicity and direction. Only new findings can satisfy the test."""
    expected = row[tool]
    x, y = point(*row["at"])
    added = current - baseline
    hit = None
    effects = 0
    changes = Counter()
    for direction, delta in (("+", added), ("-", baseline - current)):
        for f, count in sorted(delta.items()):
            if (row["kind"] == "clearance" and f.kind in VIA_EFFECTS
                    and any(item == uid for item, _ in f.items)):
                effects += count
                continue
            if (direction == "+" and hit is None and f.kind == expected["type"] and f.rule == expected["rule"]
                    and any((uid is None or item == uid) and (a - x)**2 + (b - y)**2 <= 10**12
                            for item, (a, b) in f.items)):
                hit = f
                count -= 1
            if count and f.kind not in bench.PARITY_TYPES:
                positions = tuple(sorted(pos for _, pos in f.items))
                changes[direction, f.kind, f.rule, positions] += count
    return hit is not None, effects, changes


def run_private(cmd, **kwargs):
    # CI sends stdout to the job summary. Never let a child inherit that stream.
    if "stdout" in kwargs or "stderr" in kwargs:
        raise ValueError("private commands must capture both streams")
    kwargs.update(capture_output=True, text=True)
    # Do not pass repository credentials to either process. Keep diagnostics private.
    env = {k: os.environ[k] for k in ("PATH", "HOME", "SYSTEMROOT", "TMPDIR", "TEMP", "TMP") if k in os.environ}
    # The groove comparison supplies a temporary KiCad configuration.
    # Keep only its location from the caller's environment.
    supplied = kwargs.pop("env", None)
    if supplied is not None and "KICAD_CONFIG_HOME" in supplied:
        env["KICAD_CONFIG_HOME"] = supplied["KICAD_CONFIG_HOME"]
    proc = subprocess.run(cmd, timeout=300, env=env, **kwargs)
    # With findings, even an incomplete HyperDRC run returns 2. Its KiCad
    # report has no completeness flag, so reject diagnostics on stderr.
    if cmd[0] == "build/hyperdrc" and proc.stderr:
        raise RuntimeError("HyperDRC diagnostic")
    return proc


def reports(board, schematic, row=None):
    with tempfile.TemporaryDirectory() as folder:
        copy = Path(bench.without_creepage(str(board), folder))
        text = copy.read_text(encoding="utf-8")
        uid = None
        if row:
            text, uid = inject(text, row)
            copy.write_text(text, encoding="utf-8")
        result = {}
        if row is None or row["kind"] in SHARED:
            path = Path(folder) / "hyperdrc.json"
            proc = run_private(["build/hyperdrc", "--input", str(copy), "--report", str(path), "-q",
                                *bench.kicad_report_options(copy)])
            report = bench.read_report(path, kicad_board=copy)
            if proc.returncode != (2 if any(report[k] for k in bench.KICAD_LISTS) else 0):
                raise RuntimeError("incomplete HyperDRC run")
            result["hyperdrc"] = findings(report)
        path = Path(folder) / "kicad.json"
        bench.run_kicad("kicad-cli", str(copy), str(path), runner=run_private,
                        extra=["--schematic-parity"] if schematic else [])
        report = bench.read_report(path, kicad_board=copy)
        if bench.kicad_capped(report) & FAST_TYPES:
            raise RuntimeError("KiCad limit reached")
        result["kicad"] = findings(report, bench.checked_uuids(text))
        return result, uid


def seeded(board, table):
    rows = defect_table(table)
    schematic = any(row["kind"] == "schematic_field" for row in rows)
    baseline, _ = reports(board, schematic)
    missed = Counter()
    effects = differences = 0
    for row in rows:
        current, uid = reports(board, schematic, row)
        changes = {}
        for tool, result in current.items():
            hit, count, changes[tool] = check_delta(baseline[tool], result, row, tool, uid)
            missed[tool] += int(not hit)
            if tool == "kicad":
                effects += count
        if row["kind"] in SHARED:
            ours, theirs = changes["hyperdrc"], changes["kicad"]
            differences += sum((ours - theirs).values()) + sum((theirs - ours).values())
    return not (sum(missed.values()) or differences), (
        "Cases %d. HyperDRC misses %d. KiCad misses %d. KiCad via effects %d. Other differences %d."
        % (len(rows), missed["hyperdrc"], missed["kicad"], effects, differences))


def main(mode):
    if mode not in ("compare", "creepage", "seeded"):
        return 1
    failed = False
    if mode == "creepage":
        print("| Board | Model | Findings or status | Net pairs | Searches | Creepage (s) | Run (s) | Peak (MB) | Rules |")
        print("|---|---|---:|---:|---:|---:|---:|---:|---|", flush=True)
    boards = [("Live", "mps")]
    if mode != "seeded":
        boards.insert(0, ("Pinned", "mps-pinned"))
    for label, root in boards:
        try:
            output = sys.stdout
            with open(os.devnull, "w") as sink, contextlib.redirect_stdout(sink), contextlib.redirect_stderr(sink):
                board, = Path(root).rglob("MPS_Switching_Cell.kicad_pcb")
                if mode == "creepage":
                    for model, args in creepage_summary.MODES:
                        try:
                            ok, line = creepage_result(label, model, board, args)
                        except Exception:
                            ok, line = False, "| %s | %s | check failed | | | | | | |" % (label, model)
                        failed |= not ok
                        print(line, file=output, flush=True)
                    continue
                if mode == "seeded":
                    ok, summary = seeded(board, Path(root) / "hyperdrc-defects.json")
                else:
                    ok, summary = comparison(board)
                failed |= not ok
                lines = ["### " + label, summary]
        except Exception:
            # Exceptions can contain board paths, rule names and diagnostics.
            if mode == "creepage":
                lines = ["| %s | %s | check failed | | | | | | |" % (label, model)
                         for model, _ in creepage_summary.MODES]
            else:
                lines = [label + " check failed."]
            failed = True
        print(*lines, sep="\n", flush=True)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]) if len(sys.argv) == 2 else 1)
