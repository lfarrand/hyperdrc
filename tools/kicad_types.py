#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""The scope map: each finding type of KiCad's DRC, and what HyperDRC does with it.

  python3 tools/kicad_types.py                      # print the table for docs/ROADMAP.md
  python3 tools/kicad_types.py --write              # put the table into docs/ROADMAP.md
  python3 tools/kicad_types.py --check              # exit 1 if docs/ROADMAP.md does not hold this table
  python3 tools/kicad_types.py --kicad              # compare the map with the installed KiCad
  python3 tools/kicad_types.py --reports bench-out  # compare the map with KiCad's reports (*.kicad.json)

The map is tools/kicad_types.json. It has one entry for each type that pcbnew/drc/drc_item.cpp
defines at the tag "kicad_version". Each entry has one status:

  checked        HyperDRC gives the type, and tools/bench.py compares it (TYPES)
  planned        the item of docs/PLAN.md with the number "item" adds it
  out of scope   HyperDRC does not give it; "cause" says why

"note" is optional. "in_project": false marks a type for which KiCad writes no severity into a
project file.

When a check lands, do these steps in the same pull request:

  1. Add the type to TYPES in tools/bench.py.
  2. In tools/kicad_types.json, change the entry of the type to {"status": "checked"}. Keep
     "in_project" if the entry has it.
  3. If KiCad has no code that gives the type, use "out of scope" with the cause.
  4. Run this tool with --write.

tests/python/test_kicad_types.py fails when the map and TYPES disagree, when a type waits for
an item that is done, and when the table in docs/ROADMAP.md is not current.

--kicad lets KiCad's Python module write a new project, and compares the keys of its
`rule_severities` with the map. Run it with the Python that has KiCad's `pcbnew`. KiCad does not
write the types with "in_project": false, so --kicad cannot see a new type of that kind.
--reports finds one only when a compared board has such a finding.

Exit 0 when all is as the map says, 1 when it is not, 2 when the comparison was not possible.
"""
import argparse
import glob
import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench  # noqa: E402  (the lists of findings in a KiCad report)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAP = os.path.join(ROOT, "tools", "kicad_types.json")
ROADMAP = os.path.join(ROOT, "docs", "ROADMAP.md")
BEGIN = "<!-- kicad-types:begin (made by tools/kicad_types.py --write; do not edit) -->"
END = "<!-- kicad-types:end -->"
# The field that each status needs. An entry must not have the field of another status.
STATUS_FIELD = {"checked": None, "planned": "item", "out of scope": "cause"}
FIELDS = {"status", "item", "cause", "note", "in_project"}


class MapError(ValueError):
    """The map, or a file to compare it with, cannot be used."""


def unique_keys(pairs):
    """An object of the map. JSON readers keep the last of two equal keys without a word."""
    out = {}
    for key, value in pairs:
        if key in out:
            raise MapError("%r is there twice" % key)
        out[key] = value
    return out


def validate(data):
    """The map's data, or a MapError that names the entry with the fault."""
    if not isinstance(data, dict) or not isinstance(data.get("kicad_version"), str):
        raise MapError("the map has no \"kicad_version\"")
    if not isinstance(data.get("types"), dict) or not data["types"]:
        raise MapError("the map has no \"types\"")
    for name, entry in data["types"].items():
        if (not isinstance(entry, dict) or not isinstance(entry.get("status"), str)
                or entry["status"] not in STATUS_FIELD):
            raise MapError("%s: the status must be one of: %s" % (name, ", ".join(STATUS_FIELD)))
        unknown = sorted(set(entry) - FIELDS)
        if unknown:
            raise MapError("%s: unknown field(s) %s" % (name, ", ".join(unknown)))
        for status, field in STATUS_FIELD.items():
            if field and (field in entry) != (status == entry["status"]):
                raise MapError("%s: \"%s\" goes with the status \"%s\", and only with it" % (name, field, status))
        if "item" in entry and (type(entry["item"]) is not int or entry["item"] < 1):
            raise MapError("%s: \"item\" must be the number of a plan item" % name)
        for field in ("cause", "note"):
            text = entry.get(field, "x")
            if not isinstance(text, str) or not text.strip() or "|" in text or "\n" in text:
                raise MapError("%s: \"%s\" must be one line of text without '|'" % (name, field))
        if not isinstance(entry.get("in_project", True), bool):
            raise MapError("%s: \"in_project\" must be true or false" % name)
    return data


def load(path=MAP):
    with open(path, encoding="utf-8") as f:
        return validate(json.load(f, object_pairs_hook=unique_keys))


def with_status(data, status):
    """The names of the types that have this status, in the order of the map."""
    return [name for name, entry in data["types"].items() if entry["status"] == status]


def block(data):
    """The text for docs/ROADMAP.md, markers included."""
    types = data["types"]
    lines = [BEGIN, "",
             "KiCad %s has %d finding types: %d checked, %d planned, %d out of scope."
             % ((data["kicad_version"], len(types)) + tuple(len(with_status(data, s)) for s in STATUS_FIELD)),
             "", "| KiCad type | Status |", "|---|---|"]
    for name, entry in types.items():
        cell = {"checked": "checked", "planned": "item %s" % entry.get("item"),
                "out of scope": "out of scope: %s" % entry.get("cause")}[entry["status"]]
        if "note" in entry:
            cell += " (%s)" % entry["note"]
        lines.append("| `%s` | %s |" % (name, cell))
    return "\n".join(lines + ["", END])


def replace_block(text, new):
    """The text of docs/ROADMAP.md with its table replaced by new."""
    a, b = text.find(BEGIN), text.find(END)
    if a < 0 or b < a:
        raise MapError("the roadmap has no table block (%s ... %s)" % (BEGIN, END))
    return text[:a] + new + text[b + len(END):]


def severity_keys(path):
    """The keys of `rule_severities` in a project file."""
    with open(path, encoding="utf-8") as f:
        node = json.load(f)
    for key in ("board", "design_settings", "rule_severities"):
        node = node.get(key) if isinstance(node, dict) else None
    if not isinstance(node, dict) or not node:
        raise MapError("%s has no rule_severities" % path)
    return set(node)


def installed_keys(pcbnew):
    """The keys of `rule_severities` in a new project that the installed KiCad writes."""
    with tempfile.TemporaryDirectory(prefix="hyperdrc-kicad-types-") as tmp:
        board = os.path.join(tmp, "types.kicad_pcb")
        if pcbnew.SaveBoard(board, pcbnew.NewBoard(board)) is False:
            raise MapError("KiCad could not save a new board")
        return severity_keys(os.path.join(tmp, "types.kicad_pro"))


def compare_project(data, keys):
    """What is wrong between the map and the severities that KiCad wrote: a list of messages."""
    types = data["types"]
    problems = ["KiCad has the type %s, and the map does not" % k for k in sorted(keys - set(types))]
    for name, entry in types.items():
        if entry.get("in_project", True) and name not in keys:
            problems.append("the map has the type %s, and KiCad's project does not" % name)
        elif not entry.get("in_project", True) and name in keys:
            problems.append("KiCad's project has the type %s, and the map says \"in_project\": false" % name)
    return problems


def report_types(folder):
    """(number of KiCad reports, {type: boards that have it}) for the reports in a folder."""
    paths, found = sorted(glob.glob(os.path.join(glob.escape(folder), "*.kicad.json"))), {}
    if not paths:
        raise MapError("%s has no KiCad report (*.kicad.json)" % folder)
    for path in paths:
        board = os.path.basename(path)[:-len(".kicad.json")]
        report = bench.read_report(path, kicad_board=board + ".kicad_pcb")
        for key in bench.KICAD_LISTS:
            for finding in report[key]:
                found.setdefault(finding["type"], set()).add(board)
    return len(paths), found


def compare_reports(data, found):
    """The types in KiCad's reports that the map does not have: a list of messages."""
    return ["KiCad gives the type %s (%s), and the map does not have it" % (t, ", ".join(sorted(found[t])))
            for t in sorted(set(found) - set(data["types"]))]


def update_roadmap(path, new, write):
    """Puts the table into the roadmap, or (write false) says if it is not there."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    updated = replace_block(text, new)
    if updated == text:
        return []
    if not write:
        return ["the table in %s is not current; run tools/kicad_types.py --write" % path]
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(updated)
    return []


def main(argv=None, pcbnew=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--map", default=MAP, help="the map (default: tools/kicad_types.json)")
    ap.add_argument("--roadmap", default=ROADMAP, help="the roadmap (default: docs/ROADMAP.md)")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--write", action="store_true", help="put the table into the roadmap")
    mode.add_argument("--check", action="store_true", help="exit 1 if the roadmap does not hold this table")
    ap.add_argument("--kicad", action="store_true", help="compare with a project that the installed KiCad writes")
    ap.add_argument("--reports", metavar="DIR", help="compare with the KiCad reports in this folder")
    a = ap.parse_args(argv)
    problems = []
    try:
        data = load(a.map)
        if a.write or a.check:
            problems += update_roadmap(a.roadmap, block(data), a.write)
        if a.kicad:
            if pcbnew is None:
                import pcbnew  # noqa: PLC0415  (only where KiCad is installed)
            keys = installed_keys(pcbnew)
            print("KiCad's new project has %d finding types; the map has %d" % (len(keys), len(data["types"])))
            problems += compare_project(data, keys)
        if a.reports:
            count, found = report_types(a.reports)
            print("%d KiCad reports have %d finding types" % (count, len(found)))
            problems += compare_reports(data, found)
        if not (a.write or a.check or a.kicad or a.reports):
            print(block(data))
    except (ImportError, OSError, ValueError) as e:
        print("kicad_types: %s" % e, file=sys.stderr)
        return 2
    for p in problems:
        print("kicad_types: %s" % p, file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
