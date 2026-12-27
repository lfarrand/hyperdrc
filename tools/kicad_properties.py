#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Check the rule property list, the parser and the generated board.

Run with --source /path/to/kicad-10.0.9 to compare with KiCad's registrations.
For a new release, review the registration sites and CreateVarRef first. Update the
names, types and status in kicad_properties.json and regenerate rule_properties.
"""
import argparse
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAP = ROOT / "tools/kicad_properties.json"
DRU = ROOT / "src/dru.cpp"
FIXTURE = ROOT / "tests/kicad/rule_properties.kicad_dru"
REGISTRATION = re.compile(
    r'new\s+PROPERTY(?:_ENUM)?\s*<\s*(\w+)\s*,\s*([^()]+?)\s*>\s*\(\s*(?:_HKI|wxS|wxT)\(\s*"([^"]+)"'
)


def registrations(root):
    """The base classes, board items and tuning patterns at the release tag."""
    pcb = root / "pcbnew"
    paths = [*pcb.glob("*.cpp"), *pcb.glob("generators/*.cpp"), *(root / "common").glob("eda_*.cpp")]
    result = set()
    for path in paths:
        code = re.sub(r"//[^\n]*|/\*.*?\*/", "", path.read_text(encoding="utf-8"), flags=re.S)
        matches = REGISTRATION.findall(code)
        if len(matches) != len(re.findall(r"new\s+PROPERTY(?:_ENUM)?\s*<", code)):
            raise ValueError(f"Unrecognized property registration in {path}")
        for owner, args, name in matches:
            result.add((owner, name, args.split(",")[0].strip()))
    return result


def check(data, parser, fixture, source=None):
    """A spelling can apply to more than one class. Test it once in the board."""
    errors = []
    seen, registered, answered = set(), set(), set()
    if data["kicad_version"] != json.loads((ROOT / "tests/kicad/expect.json").read_text(encoding="utf-8"))["kicad_version"]:
        errors.append("The KiCad versions differ.")
    for row in data["properties"]:
        owner, name, kind = row["class"], row["name"], row["type"]
        if not (owner and name and kind) or (owner, name) in seen:
            errors.append(f"Empty or duplicate property: {owner}.{name}")
        seen.add((owner, name))
        if owner != "PCBEXPR_UCODE":
            registered.add((owner, name, kind))
        if row.get("status") == "answered":
            answered.add(name.replace(" ", "_"))
        elif row.get("status") != "not answered" or not row.get("cause", "").strip():
            errors.append(f"Missing status or cause: {owner}.{name}")
    if source is not None and registered != source:
        errors.append(f"KiCad registrations differ: {sorted(registered ^ source)}")
    table = re.findall(r'\{"(\w+)",\s*Prop::\w+\}', parser)
    if set(table) != answered or len(table) != len(answered):
        errors.append(f"Check kProps for duplicates and differences: {sorted(set(table) ^ answered)}")
    rules = re.findall(r'^\(rule "(\w+)" (.*)$', fixture, re.M)
    if {name for name, _ in rules} != answered or len(rules) != len(answered):
        errors.append("The fixture needs one rule per answered property name.")
    for name, rule in rules:
        if not re.search(rf"\bA\.{name}\b", rule):
            errors.append(f"The rule for {name} does not use it.")
    return errors


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, help="KiCad source directory")
    args = parser.parse_args(argv)
    data = json.loads(MAP.read_text(encoding="utf-8"))
    errors = check(data, DRU.read_text(encoding="utf-8"), FIXTURE.read_text(encoding="utf-8"),
                   registrations(args.source) if args.source else None)
    for error in errors:
        print(error)
    if not errors:
        print(f"Checked {len(data['properties'])} entries for KiCad {data['kicad_version']}.")
    return int(bool(errors))


if __name__ == "__main__":
    raise SystemExit(main())
