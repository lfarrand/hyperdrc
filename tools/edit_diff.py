#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Compare all findings on two saved revisions of a board.

Keep each board with its project and custom rules. The tool saves before.json,
after.json and diff.json in a new directory. It also writes diff.json to stdout.
Exit code 0 means that the comparison is complete. Use the normal HyperDRC
exit code to check the board.
"""
import argparse
from collections import Counter, defaultdict
import json
import math
from pathlib import Path
import string
import subprocess
import sys


UUID_CASE = str.maketrans(string.ascii_uppercase, string.ascii_lowercase)


def identity(v):
    """Use the keys from read_baseline in src/report.cpp. Keep repeated UUIDs."""
    kind = v["type"]
    if kind == "missing_tuning_profile":
        if v.get("net_class") and v.get("tuning_profile"):
            return kind, v["net_class"], v["tuning_profile"]
        return None
    if not v["items"]:
        if kind == "invalid_outline":
            return (kind,)
        if kind == "missing_footprint" and v.get("description"):
            return kind, v["description"].split(": ", 1)[-1]
        return None
    ids = []
    for item in v["items"]:
        uuid = item.get("uuid", "")
        if not uuid and item.get("kind") != "board":
            return None
        ids.append(uuid.translate(UUID_CASE))
    return kind, tuple(sorted(ids))


def values(v):
    return {"severity": v["severity"], "excluded": v.get("excluded", False),
            "rule": v["rule"], "rule_index": v.get("rule_index"),
            "actual": v["actual"], "gap": v["gap"], "required": v["required"]}


def pairs(left, right):
    """Remove exact copies first. Use a weaker key only for a unique pair."""
    def place(v):
        return v["layer"], tuple(v["pos"])

    def exact(v):
        return place(v), tuple(values(v).values())

    def same_severity(v):
        return place(v), v["severity"], v.get("excluded", False)

    def groups(rows, key):
        result = defaultdict(list)
        for i, row in rows.items():
            result[key(row)].append(i)
        return result

    for key in (exact, same_severity, place):
        if not left or not right:
            return
        old = groups(left, key)
        new = groups(right, key)
        for k, a in old.items():
            b = new.get(k, [])
            if key is exact or len(a) == len(b) == 1:
                for i, j in zip(a, b):
                    del left[i], right[j]
                    yield i, j
    # A single joint can move. Do not guess which of several joints moved.
    if len(left) == len(right) == 1:
        yield left.popitem()[0], right.popitem()[0]


def compare(before, after):
    """Partition both reports. Indices start at zero in each violations array."""
    result = {"added": [], "disappeared": [], "changed": [], "unchanged": [],
              "unpaired": {"before": [], "after": []}, "errors": []}
    groups = defaultdict(lambda: ({}, {}))
    missing = [set(), set()]
    for side, (name, rows) in enumerate((("before", before), ("after", after))):
        for i, v in enumerate(rows):
            key = identity(v)
            if key is None:
                result["unpaired"][name].append(i)
                missing[side].add(v["type"])
            else:
                groups[key][side][i] = v
    if any(missing):
        result["errors"].append("A finding has no identity.")

    ambiguous = False
    for key, (left, right) in groups.items():
        for i, j in pairs(left, right):
            pair = {"before": i, "after": j}
            old, new = values(before[i]), values(after[j])
            if old == new:
                result["unchanged"].append(pair)
            else:
                result["changed"].append({**pair, "from": old, "to": new})
        # An unidentified finding could be the counterpart of a remaining row.
        if left and right:
            ambiguous = True
        if right or key[0] in missing[1]:
            result["unpaired"]["before"].extend(left)
        else:
            result["disappeared"].extend(left)
        if left or key[0] in missing[0]:
            result["unpaired"]["after"].extend(right)
        else:
            result["added"].extend(right)
    if ambiguous:
        result["errors"].append("More than one pairing is possible.")
    for indices in (result["added"], result["disappeared"], *result["unpaired"].values()):
        indices.sort()
    for name in ("changed", "unchanged"):
        result[name].sort(key=lambda pair: pair["before"])
    return result


def number(x):
    return type(x) in (int, float) and math.isfinite(x)


def unique_object(fields):
    obj = dict(fields)
    if len(obj) != len(fields):
        raise ValueError("A JSON object has a duplicate key.")
    return obj


def invalid_number(text):
    raise ValueError(f"Invalid JSON number {text}.")


def validate_finding(v, checked, i):
    if (not isinstance(v, dict) or v["type"] not in checked or v["severity"] not in ("warning", "error")
            or not isinstance(v.get("excluded", False), bool) or v.get("exclusion_unconfirmed")
            or not isinstance(v["layer"], str) or not isinstance(v["rule"], str)
            or not isinstance(v["pos"], list) or len(v["pos"]) != 2
            or not all(number(x) for x in (*v["pos"], v["actual"], v["gap"], v["required"]))
            or not isinstance(v["items"], list)
            or any(not isinstance(item, dict) or not isinstance(item.get("uuid", ""), str)
                   for item in v["items"])
            or any(not isinstance(v.get(k, ""), str) for k in ("description", "net_class", "tuning_profile"))
            or type(v.get("rule_index", 0)) is not int or v.get("rule_index", 0) < 0):
        raise ValueError(f"Invalid or uncertain finding at index {i}.")


def validate(report, code):
    """Reject partial runs even when HyperDRC returned 2 for violations."""
    if code not in (0, 2):
        raise ValueError("HyperDRC did not finish the check.")
    checks = report["checks"]
    if not isinstance(checks, dict):
        raise ValueError("Invalid list of checks.")
    if report["complete"] is not True or checks.get("not_checked", []) != []:
        raise ValueError("The check is incomplete.")
    if any(k in report for k in ("max_per_type", "removed", "included_severities", "baseline")):
        raise ValueError("The report has a limit, a filter or a baseline.")
    checked = checks["checked"]
    if (not isinstance(report["hyperdrc_version"], str) or not report["hyperdrc_version"]
            or report["units"] != "mm" or not isinstance(checked, list) or not checked
            or not all(isinstance(t, str) and t for t in checked) or len(set(checked)) != len(checked)
            or not isinstance(report["violations"], list)):
        raise ValueError("Invalid report header.")
    counts = Counter()
    excluded = 0
    scope = set(checked)
    for i, v in enumerate(report["violations"]):
        validate_finding(v, scope, i)
        if v.get("excluded"):
            excluded += 1
        else:
            counts[v["type"]] += 1
    exclusions = report["exclusions"]
    if (any(type(exclusions[k]) is not int for k in ("unconfirmed", "excluded"))
            or exclusions["unconfirmed"] != 0 or exclusions["excluded"] != excluded
            or dict(counts) != report["counts"] or any(type(n) is not int for n in report["counts"].values())
            or code != (2 if counts else 0)):
        raise ValueError("Check the finding counts, exclusions and exit code.")


def check(args, board, side):
    command = [args.hyperdrc, "--input", str(board.absolute()), "--report", "-"]
    if args.creepage_kicad:
        command.append("--creepage-kicad")
    if args.threads is not None:
        command.extend(["--threads", str(args.threads)])
    try:
        run = subprocess.run(command, stdout=subprocess.PIPE)
    except OSError as exc:
        return None, None, str(exc)
    (args.out / (side + ".json")).write_bytes(run.stdout)
    report = None
    try:
        report = json.loads(run.stdout, object_pairs_hook=unique_object, parse_constant=invalid_number)
        validate(report, run.returncode)
    except (ValueError, TypeError, KeyError, OverflowError, RecursionError) as exc:
        return run.returncode, report, str(exc)
    return run.returncode, report, None


def indices(report):
    rows = report.get("violations") if isinstance(report, dict) else None
    return list(range(len(rows))) if isinstance(rows, list) else []


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("before", type=Path, help="board file before the edit")
    parser.add_argument("after", type=Path, help="board file after the edit")
    parser.add_argument("--out", type=Path, required=True, help="new directory for both reports and the comparison")
    parser.add_argument("--hyperdrc", default="hyperdrc", help="HyperDRC executable for both runs")
    parser.add_argument("--threads", type=int, help="thread count for both runs (1 to 1024)")
    parser.add_argument("--creepage-kicad", action="store_true",
                        help="use KiCad's creepage model for both runs (default: physical model)")
    args = parser.parse_args(argv)
    if args.threads is not None and not 1 <= args.threads <= 1024:
        parser.error("--threads must be from 1 to 1024")
    try:
        args.out.mkdir(parents=True)
        old_code, old, old_error = check(args, args.before, "before")
        new_code, new, new_error = check(args, args.after, "after")
        errors = [f"{side}: {error}" for side, error in (("before", old_error), ("after", new_error))
                  if error is not None]
        if not errors and (set(old["checks"]["checked"]) != set(new["checks"]["checked"])
                           or old["hyperdrc_version"] != new["hyperdrc_version"]):
            errors.append("The checked types or HyperDRC versions differ.")
        if errors:
            result = {"errors": errors, "unpaired": {"before": indices(old), "after": indices(new)},
                      "added": [], "disappeared": [], "changed": [], "unchanged": []}
        else:
            result = compare(old["violations"], new["violations"])
        result.update(before_exit=old_code, after_exit=new_code, comparable=not result["errors"])
        output = json.dumps(result, sort_keys=True, indent=2, allow_nan=False) + "\n"
        (args.out / "diff.json").write_bytes(output.encode("utf-8"))
        sys.stdout.write(output)
        return 0 if result["comparable"] else 1
    except OSError as exc:
        print(f"edit_diff: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
