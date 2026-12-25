#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Compare net lengths and 1 nm limits with KiCad 10.0.9 on two temporary boards."""
import json
import re
import shutil
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path

HERE = Path(__file__).resolve().parent


def report(board):
    filename = board.with_suffix(".json")
    filename.unlink(missing_ok=True)
    subprocess.run(["kicad-cli", "pcb", "drc", "--format", "json", "--units", "mm",
                    "--severity-all", "--all-track-errors", "--output", filename, board], check=True)
    data = json.loads(filename.read_text(encoding="utf-8"))
    if data["kicad_version"] != "10.0.9":
        raise ValueError("The length probe requires KiCad 10.0.9")
    return [v for v in data["violations"] if v["type"] == "length_out_of_range"]


def compare(binary, board, expected, count, cli_report=None):
    if len(expected) != count:
        raise ValueError(f"Expected {count} lengths, got {len(expected)}")
    run = subprocess.run([binary, board], input="\n".join(expected) + "\n", text=True,
                         stdout=subprocess.PIPE, check=True)
    if cli_report:
        # The CLI selects paths from the real rules. The probe selects them
        # by endpoint. Compare every measured nm before changing the board.
        data = json.loads(Path(cli_report).read_text(encoding="utf-8"))
        actual = sorted((v["items"][0]["net"], round(v["actual"] * 1e6)) for v in data["violations"]
                        if v["type"] == "length_out_of_range")
        wanted = sorted((q.split()[0], int(line.split()[0]))
                        for q, line in zip(expected, run.stdout.splitlines(), strict=True))
        if actual != wanted:
            raise ValueError(f"Length rule selections differ from the probe: {actual} vs {wanted}")
    groups = []
    tests = {}
    for query, line in zip(expected, run.stdout.splitlines(), strict=True):
        nm, *items = line.split()
        if f"{int(nm) / 1e6:.4f}" != expected[query]:
            raise ValueError(f"{query} KiCad {expected[query]} mm, HyperDRC {nm} nm")
        name = f"path{len(tests)}"
        condition = f"A.NetName == '{query.split()[0]}'"
        if items:
            # KiCad visits neighbours in memory address order. Select the
            # same tracks, vias and pads for both measurements of a path.
            members = " ".join(f'"{i}"' for i in items if not i.startswith("@"))
            group_id = uuid.uuid5(uuid.NAMESPACE_URL, query)
            groups.append(f'(group "{name}" (uuid "{group_id}") (members {members}))')
            clauses = [f"A.memberOfGroup('{name}')"]
            clauses.extend(f"A.memberOfFootprint('{i[1:]}')" for i in items if i.startswith("@"))
            condition += " && (" + " || ".join(clauses) + ")"
        tests[name] = (condition, int(nm))
    if groups:
        # The demo already groups tracks in tuning patterns. Remove the
        # group records in the temporary file. All copper stays in place.
        text = board.read_text(encoding="utf-8").rstrip()
        text = re.sub(r"^\t\((?:generated|group)\b.*?^\t\)\n", "", text, flags=re.M | re.S)
        board.write_text(text[:-1] + "\n".join(groups) + "\n)\n", encoding="utf-8")

    # KiCad prints four decimals. Test both limits at the calculated value,
    # then move them by one nm. Every rule must fire on the second run.
    for delta in (0, 1):
        rules = ["(version 1)"]
        for name, (condition, nm) in tests.items():
            limit = f"{(nm + delta) / 1e6:.6f}mm"
            rules.append(f'''(rule "{name}" (condition "{condition}")
  (constraint length (min {limit}) (max {limit})))''')
        board.with_suffix(".kicad_dru").write_text("\n".join(rules) + "\n", encoding="utf-8")
        findings = report(board)
        actual = sorted(re.search(r"rule '([^']+)'", v["description"])[1] for v in findings)
        if actual != (sorted(tests) if delta else []):
            raise ValueError(f"Unexpected findings at {delta} nm offset: {findings}")
    print(f"{board.stem} agrees on all {count} lengths and 1 nm limits")


def copy_board(source, directory):
    for ext in (".kicad_pcb", ".kicad_pro", ".kicad_dru"):
        shutil.copyfile(source.with_suffix(ext), directory / source.with_suffix(ext).name)
    return directory / source.name


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        probe = copy_board(HERE / "length_probe.kicad_pcb", Path(tmp))
        values = {re.search(r"\[(.+)\]", v["items"][0]["description"])[1]:
                  re.search(r"actual ([0-9.eE+-]+) mm", v["description"])[1] for v in report(probe)}
        compare(sys.argv[1], probe, values, 9)
        demo = copy_board(Path(sys.argv[2]), Path(tmp))
        recorded = json.loads((HERE / "vme-wren.json").read_text(encoding="utf-8"))
        compare(sys.argv[1], demo, recorded["lengths"], 34, sys.argv[3])
