#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Creepage on boards whose details may not be shown (CI's private MPS board): runs hyperdrc in
KiCad's model (--creepage-kicad) and in the physical one (the default) and prints a Markdown
table of summary numbers only: active findings, net pairs, searches, the creepage stage's time, the
whole run's time and peak memory, and how many custom rules were applied. No net, position or
item id is printed. A missing, invalid or incomplete report gives a status row
and exit code 1. Use a public label for each board. An unlabelled board
gets a number in the table. A confirmed exclusion does not count. An unconfirmed
finding stays active and requires checker exit code 2.

The default address space cap is 5000 MB on Linux. On macOS the wrapper cannot
enforce this cap. For a public board on macOS, use --max-memory 0 to run without
a cap. A requested cap that is unavailable stops the run before the checker starts.

  python3 tools/creepage_summary.py --hyperdrc build/hyperdrc "LABEL=BOARD.kicad_pcb" ...
"""
import argparse
from collections import Counter
from enum import Enum
import json
import math
import os
import subprocess
import sys
import tempfile
import time

if __package__:
    from . import bench
else:
    import bench

MODES = [("KiCad's model", ["--creepage-kicad"]), ("physical", [])]


class MeasurementError(Enum):
    UNSUPPORTED_CAP = "memory cap unsupported on macOS"
    WRAPPER = "measurement wrapper failed"


# Runs a command and prints its exit code and peak memory (KB): a process of its own per run,
# since a process's children's peak covers every child it ever had. The first argument caps the
# command's address space in MB (0: no cap), so a run that would exhaust the machine fails on
# its own instead of taking the runner down with it. The second is the seconds it may take (0:
# no limit): the wrapper itself stops and reaps the command then (subprocess.run kills its
# child on a timeout and waits for it) and prints "timeout", so nothing is left running to
# disturb the next measurement.
MEASURE = ("import resource, subprocess, sys; m = int(sys.argv[1]) << 20; t = float(sys.argv[2]) or None; "
           "cap = (lambda: resource.setrlimit(resource.RLIMIT_AS, (m, m))) if m > 0 else None\n"
           "try:\n"
           "    c = subprocess.run(sys.argv[3:], preexec_fn=cap, timeout=t).returncode\n"
           "except subprocess.TimeoutExpired:\n"
           "    c = 'timeout'\n"
           "rss = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss\n"
           "print(c, rss // 1024 if sys.platform == 'darwin' else rss)")

# How much longer than the command's own limit the wrapper is given before it is stopped from
# outside (which could leave the command running: the last resort, not the timeout).
GRACE = 30


def run(binary, board, extra, runner=subprocess.run, clock=time.perf_counter, timeout=None, max_mb=0):
    """Return (checker exit code, report, seconds, peak MB). A timeout has code None.
    A wrapper error has a MeasurementError instead of a checker exit code."""
    if max_mb < 0 or int(max_mb) != max_mb:
        raise ValueError("memory cap must be a whole number of MB greater than or equal to zero")
    if max_mb and sys.platform == "darwin":
        return MeasurementError.UNSUPPORTED_CAP, None, 0.0, 0.0
    with tempfile.TemporaryDirectory() as tmp:
        report = os.path.join(tmp, "r.json")
        t0 = clock()
        try:
            p = runner([sys.executable, "-c", MEASURE, str(int(max_mb)), "%g" % (timeout or 0), binary, "--input", board,
                        "--report", report, "-q", "--timing"] + list(extra),
                       capture_output=True, text=True, timeout=timeout + GRACE if timeout else None)
        except subprocess.TimeoutExpired:
            return None, None, clock() - t0, 0.0
        except (OSError, UnicodeError):
            return MeasurementError.WRAPPER, None, clock() - t0, 0.0
        secs = clock() - t0
        if p.returncode != 0:
            return MeasurementError.WRAPPER, None, secs, 0.0
        try:
            c, kb = (p.stdout or "").split()
            mb = int(kb) / 1024
            if mb < 0:
                return MeasurementError.WRAPPER, None, secs, 0.0
            if c == "timeout":
                return None, None, secs, mb
            code = int(c)
        except (ValueError, OverflowError):
            return MeasurementError.WRAPPER, None, secs, 0.0
        rep = None
        if code in (0, 2, 3):
            try:
                with open(report, encoding="utf-8") as f:
                    rep = json.load(f)
            except (OSError, ValueError, RecursionError):
                # Keep the exit code and measurements. Never print the path or a parser diagnostic.
                pass
        return code, rep, secs, mb


def measurement(value):
    try:
        return type(value) in (int, float) and math.isfinite(value) and value >= 0
    except OverflowError:  # An integer too large to format as a time or peak.
        return False


def witness_count(kind, n):
    """HyperDRC lists all items for a via count or a narrow connection."""
    if kind in ("missing_tuning_profile", "missing_footprint", "copper_sliver"):
        return n == 0
    if kind in ("too_many_vias", "connection_width"):
        return n > 0
    if kind == "track_on_post_machined_layer":
        return n >= 2  # One track can end on several bored vias and pads.
    if kind in bench.VARIABLE_TYPES:
        return n in (0, 1)
    if kind == "clearance":
        return n in (1, 2)
    if kind == "duplicate_footprints":
        return n == 2
    if kind in ("shorting_items", "solder_mask_bridge"):
        return n in (2, 3)
    if kind in ("invalid_outline", "length_out_of_range", bench.UNCOUPLED, "silk_over_copper"):
        return n in (1, 2)
    return n == (2 if kind in bench.PAIR_TYPES else 1)


def valid_witnesses(finding, rules=None):
    kind, items = finding["type"], finding.get("items")
    if not isinstance(items, list) or not witness_count(kind, len(items)):
        return False
    if not all(isinstance(i, dict) for i in items):
        return False
    if kind in bench.VARIABLE_TYPES and not items:
        # The drawing sheet has no UUID. Require the native sheet marker.
        if kind == "unresolved_variable":
            text = finding.get("description")
            return isinstance(text, str) and text.endswith("unresolved text variable in drawing sheet")
        text = finding.get("message")
        return isinstance(text, str) and text.endswith(" (in drawing sheet)")
    if kind == "clearance" and len(items) == 1:
        # An internal physical clearance is measured within one graphic
        # or between islands of the same zone. It needs a physical rule.
        index = finding.get("rule_index")
        if (items[0].get("kind") not in ("zone", "graphic") or rules is None
                or type(index) is not int or not 0 <= index < len(rules["rules"])):
            return False
        rule = rules["rules"][index]
        if (rule["status"] != "applied" or not isinstance(rule.get("name"), str)
                or rule["name"] != finding.get("rule")):
            return False
    if kind in ("zones_intersect", "connection_width"):
        # Only KiCad omits footprint zones. The native report always
        # includes both zones and every contributor to a connection.
        ids = [i.get("uuid") for i in items]
        return all(isinstance(u, str) and u for u in ids) and len(set(ids)) == len(ids)
    if kind == "invalid_outline":
        # A missing outline names the board itself. Only this item has no UUID.
        if len(items) == 1 and items[0].get("kind") == "board":
            description = finding.get("description")
            return items[0].get("uuid") == "" and isinstance(description, str) and bench.NO_OUTLINE in description
        if any(i.get("kind") != "edge" for i in items):
            return False
    if kind == "shorting_items" and len(items) == 3:
        # The copper that shorts two net-tie pads can be a footprint graphic or zone.
        if (not isinstance(finding.get("message"), str) or not finding["message"]
                or items[0].get("kind") not in ("graphic", "zone")
                or any(i.get("kind") != "pad" for i in items[1:])):
            return False
    return all(isinstance(i.get("uuid"), str) and i["uuid"] for i in items)


def unconfirmed_zone_rule(finding, rules):
    """Only a zone disallow rule can leave its own exclusion unconfirmed."""
    index = finding["exclusion_rule_index"]
    if (not finding.get("exclusion_unconfirmed") or finding["type"] != "items_not_allowed"
            or finding["items"][0].get("kind") != "zone" or rules is None
            or type(index) is not int or not 0 <= index < len(rules["rules"])):
        return False
    rule = rules["rules"][index]
    # KiCad accepts a quoted empty name. Both fields must still be present and equal.
    return (rule["status"] == "applied" and rule.get("why") == [] and rule.get("severity") == "exclusion"
            and isinstance(rule.get("name"), str) and rule["name"] == finding.get("rule"))


def unfiltered(report):
    """A partial selection can skip reading whole kinds of items."""
    # Both summaries request every check and all findings, without a baseline or a limit.
    if any(k in report for k in ("baseline", "included_severities", "severity_counts", "max_per_type", "removed")):
        return False
    checks = report.get("checks")
    return (isinstance(checks, dict) and checks.get("not_checked") == []
            and isinstance(checks.get("checked"), list)
            and all(isinstance(t, str) for t in checks["checked"])
            and sorted(checks["checked"]) == sorted(bench.TYPES))


# Keys to validate and the only labels allowed in a private failure report.
UNCHECKED = {
    "mask_faces_unchecked": "Unchecked mask faces",
    "sliver_layers_unchecked": "Unchecked sliver layers",
    "connection_width_unchecked": "Unchecked connection width",
    "zone_pairs_unchecked": "Unchecked zone pairs",
    "items_not_checked": "Unchecked items",
    "copper_graphics_not_checked": "Unchecked copper graphics",
    "zones_not_checked": "Unchecked zones",
    "net_lengths_unchecked": "Unchecked net lengths",
    "pair_gaps_unchecked": "Unchecked pair gaps",
    "pair_lengths_unchecked": "Unchecked pair lengths",
    "track_lengths_unchecked": "Unchecked track lengths",
    "track_joints_unchecked": "Unchecked track joints",
    "annular_widths_unchecked": "Unchecked annular widths",
    "parity_unchecked": "Unchecked parity",
    "pads_not_checked": "Unchecked pads",
    "net_ties_not_checked": "Unchecked net ties",
    "text_thickness_unchecked": "Unchecked text thickness",
    "text_variables_unchecked": "Unchecked text variables",
    "disallow_unchecked": "Unchecked disallow conditions",
    "physical_unchecked": "Unchecked physical clearance",
    "outline_unchecked": "Unchecked outline checks",
    "courtyards_not_checked": "Unchecked courtyards",
}


def unchecked_detail(stats):
    """Return only public labels and nonzero counts, or None for invalid counters."""
    if (not isinstance(stats, dict) or any(type(stats.get(key)) is not int or not 0 <= stats[key] < 2**64
                                          for key in UNCHECKED)
            or stats["copper_graphics_not_checked"] > stats["items_not_checked"]):
        return None
    return "".join(" %s %d." % (label, stats[key]) for key, label in UNCHECKED.items() if stats[key])


def complete(report, code):
    """Validate the full, unfiltered report requested by both summary commands."""
    if type(code) is not int or code not in (0, 2):
        return False
    if (not isinstance(report, dict) or report.get("complete") is not True
            or "custom_rules" not in report or not unfiltered(report)):
        return False
    rules = report["custom_rules"]
    if rules is not None and (not isinstance(rules, dict) or rules.get("complete") is not True
                              or not isinstance(rules.get("rules"), list) or rules.get("errors") != []
                              or any(not isinstance(r, dict) or r.get("status") not in
                                     ("applied", "not checked") for r in rules["rules"])):
        return False
    stats, counts, findings = report.get("stats"), report.get("counts"), report.get("violations")
    if (not isinstance(stats, dict) or not isinstance(counts, dict) or not isinstance(findings, list)
            or any(type(stats.get(k)) is not int or stats[k] != 0
                   for k in UNCHECKED)
            or any(k not in bench.TYPES or type(n) is not int or n < 0 for k, n in counts.items())):
        return False
    exclusions = report.get("exclusions")
    if (not isinstance(exclusions, dict)
            or any(type(exclusions.get(k)) is not int or exclusions[k] < 0
                   for k in ("in_project", "excluded", "unconfirmed"))):
        return False
    active = Counter()
    excluded = unconfirmed = 0
    for finding in findings:
        if (not isinstance(finding, dict) or finding.get("type") not in bench.TYPES
                or "known" in finding
                or type(finding.get("excluded", False)) is not bool
                or type(finding.get("exclusion_unconfirmed", False)) is not bool
                or finding.get("severity") not in ("error", "warning")
                or not valid_witnesses(finding, rules)):
            return False
        if finding["type"] == "missing_tuning_profile":
            if (not isinstance(finding.get("net_class"), str) or not finding["net_class"]
                    or not isinstance(finding.get("tuning_profile"), str) or not finding["tuning_profile"]):
                return False
        elif "net_class" in finding or "tuning_profile" in finding:
            return False
        # Check each source separately. One rule cannot explain another finding's missing project marker.
        if "exclusion_rule_index" in finding:
            if not unconfirmed_zone_rule(finding, rules):
                return False
        elif finding.get("exclusion_unconfirmed") and not exclusions["in_project"]:
            return False
        if finding.get("excluded"):
            # A custom rule can exclude a finding even with no exclusions in the project.
            if finding.get("exclusion_unconfirmed") or not isinstance(finding.get("comment"), str):
                return False
            excluded += 1
        else:
            if "comment" in finding:
                return False
            active[finding["type"]] += 1
            if finding.get("exclusion_unconfirmed"):
                unconfirmed += 1
    return (excluded == exclusions["excluded"] and unconfirmed == exclusions["unconfirmed"]
            and (code == 2) == bool(active) and {k: n for k, n in counts.items() if n} == dict(active))


def surface_status(notes):
    """Identify a surface check that blocked a full report without copying board text."""
    for note in notes if isinstance(notes, list) else []:
        if not isinstance(note, str):
            continue
        if "on solder mask not checked" in note:
            return "solder mask"
        if ": silkscreen clearance" not in note:
            continue
        for prefix in ("outline font text", "text with variables", "knockout text", "zone on silk or mask",
                       "rotated or incomplete text box", "dimension", "table"):
            if note.startswith(prefix):
                return "surface check, " + prefix
        return "surface check"
    return None


def checked_row(label, mode, code, report, seconds, peak, *, show_resources=False, require_search=False):
    """Return success and a row. Both entry points require the same complete report."""
    def failed(reason):
        return False, "| %s | %s | %s | | | | | | |" % (label, mode, reason)

    if isinstance(code, MeasurementError):
        return failed(code.value)
    if not all(measurement(t) for t in (seconds, peak)) or (code is not None and type(code) is not int):
        return failed("check failed")
    if code is None:
        reason = "timeout" if show_resources else "out of time after %.0f s" % seconds
    elif code not in (0, 2, 3):
        reason = "signal %d" % -code if code < 0 else "failed (exit %d)" % code
    elif isinstance(report, dict) and report.get("complete") is False:
        reason = "incomplete"
        # The CLI can report findings (exit 2) and an incomplete check at the same time.
        notes = report.get("notes")
        for note in notes if isinstance(notes, list) else []:
            if not isinstance(note, str) or not note.startswith("creepage not fully checked: "):
                continue
            if "graphics or text item(s) on copper layers" in note:
                reason = "incomplete (copper omitted)"
                break
            if "groove width" in note:
                reason = "incomplete (groove width)"
            elif "arc(s) within reach of a curved board edge or hole" in note:
                reason = "incomplete (arc near curved wall)"
        if reason == "incomplete" and (surface := surface_status(notes)):
            reason += " (" + surface + ")"
        if unfiltered(report):
            reason += unchecked_detail(report.get("stats")) or ""
    elif not complete(report, code):
        reason = "incomplete or invalid report"
    else:
        stats, timing = report["stats"], report.get("timing")
        if (not all(type(stats.get(k)) is int and stats[k] >= 0 for k in ("creepage_pairs", "creepage_searches"))
                or not isinstance(timing, dict) or not measurement(timing.get("creepage")) or not measurement(report.get("seconds"))):
            return failed("check failed")
        rules = report["custom_rules"]
        applied = sum(r["status"] == "applied" for r in rules["rules"]) if rules else 0
        if require_search and not (applied and stats["creepage_pairs"] and stats["creepage_searches"]):
            reason = "incomplete (no creepage search confirmed)"
        else:
            return True, "| %s | %s | %d | %d | %d | %.2f | %.2f | %.0f | %d applied, 0 not applied |" % (
                label, mode, report["counts"].get("creepage", 0), stats["creepage_pairs"], stats["creepage_searches"],
                timing["creepage"], seconds, peak, applied)
    if not show_resources:
        return failed(reason)
    # Only show process measurements on failure. The wrapper can time out before it reads RSS.
    return False, "| %s | %s | %s | | | | %.2f | %s | |" % (
        label, mode, reason, seconds, "%.0f" % peak if peak else "")


def row(label, mode, code, rep, secs, mb):
    return checked_row(label, mode, code, rep, secs, mb)[1]


def main(argv=None, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--hyperdrc", required=True)
    ap.add_argument("--timeout", type=float, default=1200, help="seconds allowed for each run (default 1200)")
    ap.add_argument("--max-memory", type=int, default=5000,
                    help="address space in whole MB for each run, 0 for no cap (default 5000)")
    ap.add_argument("boards", nargs="+", help="LABEL=BOARD")
    a = ap.parse_args(argv)
    if a.max_memory < 0:
        ap.error("--max-memory must be zero or more")
    if a.max_memory and sys.platform == "darwin":
        print("macOS cannot enforce the memory cap. Use --max-memory 0 to run without a cap.", file=sys.stderr)
    # Each row as it is known, so a job stopped part way still shows the rows before.
    print("| Board | Model | Findings or status | Net pairs | Searches | Creepage (s) | Run (s) | Peak memory (MB) | Custom rules |")
    print("|---|---|---:|---:|---:|---:|---:|---:|---|", flush=True)
    failed = False
    for index, spec in enumerate(a.boards, 1):
        label, sep, board = spec.partition("=")
        if not sep or "/" in label or "\\" in label:
            label, board = "", spec
        for mode, extra in MODES:
            result = run(a.hyperdrc, board, extra, runner, timeout=a.timeout, max_mb=a.max_memory)
            ok, line = checked_row(label or "Board %d" % index, mode, *result)
            failed |= not ok
            print(line, flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
