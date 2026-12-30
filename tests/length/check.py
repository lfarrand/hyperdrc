#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Compare net lengths and 1 nm limits with KiCad 10.0.9 on temporary boards."""
import json
import re
import shutil
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path

HERE = Path(__file__).resolve().parent

A13 = "/DDR4-PS.A13 IC13 IC5"
# Each In9.Cu bend admits either a 55 um segment or its adjacent arc.
# Move one arc to the front of the board to break just that tie.
A13_MIXED = {
    "5b327d6b-f2df-4035-9fe1-70fa1be1da00": 17619646,
    "80c4871b-02fd-4899-abf4-b7c260de7674": 17619667,
}


def report(board):
    filename = board.with_suffix(".json")
    filename.unlink(missing_ok=True)
    subprocess.run(["kicad-cli", "pcb", "drc", "--format", "json", "--units", "mm",
                    "--severity-all", "--all-track-errors", "--output", filename, board], check=True)
    return read_report(filename)


def read_report(filename):
    data = json.loads(filename.read_text(encoding="utf-8"))
    if data["kicad_version"] != "10.0.9":
        raise ValueError("The length probe requires KiCad 10.0.9")
    return [v for v in data["violations"] if v["type"] == "length_out_of_range"]


def printed_lengths(recorded, query):
    values = {recorded[key][query] for key in ("lengths", "reverse_changes") if query in recorded[key]}
    if query == A13:
        values.update(f"{nm / 1e6:.4f}" for nm in A13_MIXED.values())
    return values


def check_live(findings, cli, recorded):
    """Check each printed length, including independent choices on different nets."""
    graph = recorded["lengths"]
    # Three nets appear twice under different rules. Bind each query to the
    # CLI's rule and bound using its graph-order measurement, checked below
    # against the probe at full precision.
    queries = {(q.split()[0], value): q for q, value in graph.items()}
    pending = {}
    for v in cli["violations"]:
        if v["type"] != "length_out_of_range":
            continue
        net = v["items"][0]["net"]
        bound = "min" if v["actual"] < v["required"] else "max"
        key = (v["rule"], net, bound, f"{v['required']:.4f}")
        query = queries.pop((net, f"{v['actual']:.4f}"), None)
        if not query or key in pending:
            raise ValueError(f"Unexpected or duplicate graph-order length: {v}")
        pending[key] = query
    if queries or len(pending) != len(graph):
        raise ValueError("Missing or duplicate graph-order lengths")

    # bench.py still fails on a missing DM1 finding. Here check its printed
    # value too whenever KiCad takes one of the two paths over the limit.
    dm1 = ("length_DDR_Byte1", "/DDR4-PS.DM1", "max", "32.0000")
    if len(findings) == len(graph) + 1:
        pending[dm1] = "/DDR4-PS.DM1 IC14 IC13"
    same = 0
    for v in findings:
        match = re.search(r"\(rule '([^']+)' (min|max) length ([0-9.]+) mm; actual ([0-9.]+) mm\)$",
                          v["description"])
        if not match:
            raise ValueError(f"Cannot read demo length: {v}")
        rule, bound, limit, shown = match.groups()
        net, = {re.search(r"\[(.+)\]", item["description"])[1] for item in v["items"]}
        query = pending.pop((rule, net, bound, limit), None)
        if not query:
            raise ValueError(f"Unexpected or duplicate demo length: {v}")
        if shown not in printed_lengths(recorded, query):
            raise ValueError(f"{query}: KiCad printed an unverified length of {shown} mm")
        if shown == graph.get(query):
            same += 1
        else:
            print(f"{query}: KiCad printed {shown} mm on an alternate path")
    if pending:
        raise ValueError(f"Missing demo lengths: {pending}")
    print(f"vme-wren: {same}/{len(findings)} live lengths match graph order, "
          f"all {len(findings)} match verified paths")


def check_reverse(binary, board, recorded):
    """Reproduce the 35 printed lengths of a second run on the original demo."""
    expected = recorded["lengths"] | recorded["reverse_changes"]
    if len(expected) != 35:
        raise ValueError(f"Expected 35 lengths in reverse order, got {len(expected)}")
    lines = subprocess.check_output([binary, board, "--reverse"], text=True, input="\n".join(expected) + "\n")
    for query, line in zip(expected, lines.splitlines(), strict=True):
        nm = int(line.split()[0])
        if f"{nm / 1e6:.4f}" != expected[query]:
            raise ValueError(f"Reverse order for {query}: KiCad {expected[query]} mm, HyperDRC {nm} nm")
    print(f"{board.stem} agrees on all 35 printed lengths in reverse order")


def compare(binary, board, expected, count, data=None):
    if len(expected) != count:
        raise ValueError(f"Expected {count} lengths, got {len(expected)}")
    run = subprocess.run([binary, board], input="\n".join(expected) + "\n", text=True,
                         stdout=subprocess.PIPE, check=True)
    if data is not None:
        # The CLI selects paths from the real rules. The probe selects them
        # by endpoint. Compare every measured nm before changing the board.
        if data["complete"] or not data["ambiguous_paths"]:
            raise ValueError("The demo must report ambiguous paths")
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
        # KiCad prints more digits if four decimal places hide the violation.
        # Compare each printed value on the identical selection, including
        # different paths on the same net. A count alone cannot verify this.
        for finding in findings:
            desc = finding["description"]
            name = re.search(r"rule '([^']+)'", desc)[1]
            shown = re.search(r"actual ([0-9.eE+-]+) mm", desc)[1]
            nm = tests[name][1]
            actual_mm = nm / 1e6
            rounded = f"{actual_mm:.4f}"
            if rounded == f"{(nm + delta) / 1e6:.4f}":
                if float(shown) == actual_mm:
                    continue
            elif shown == rounded:
                continue
            raise ValueError(f"{name} KiCad printed {shown} mm, HyperDRC measured {nm} nm")
    if count > 1:
        print(f"{board.stem} agrees on all {count} printed lengths and 1 nm limits")


def route_board(source, board, number, name, refs, count):
    """Keep the public demo's stackup, two endpoint pads and one net's copper."""
    text = source.read_text(encoding="utf-8")
    net = f'(net {number} "/DDR4-PS.{name}")'
    header = text[:text.index("\n\t(net ")] + '\n\t(net 0 "")\n\t' + net + '\n'
    for ref in refs:
        index = text.index(f'(property "Reference" "{ref}"')
        start = text.rindex("\n\t(footprint ", 0, index)
        end = text.index("\n\t)\n", index)
        footprint = text[start:end]
        pad, = (p for p in re.findall(r"^\t\t\(pad .*?^\t\t\)\n", footprint, re.M | re.S) if net in p)
        header += footprint[:footprint.index('\n\t\t(property "Value"')] + "\n" + pad + "\t)\n"
    copper = [item for item in re.findall(r"^\t\((?:segment|arc|via)\n.*?^\t\)\n", text, re.M | re.S)
              if f"(net {number})" in item]
    by_id = {re.search(r'\(uuid "([^"]+)"\)', item)[1]: item for item in copper}
    if len(by_id) != count or len(copper) != count:
        raise ValueError(f"Expected {count} distinct {name} tracks, arcs and vias")
    shutil.copyfile(source.with_suffix(".kicad_pro"), board.with_suffix(".kicad_pro"))
    return header, by_id


def ambiguous_report(checker, board, output):
    output.unlink(missing_ok=True)
    run = subprocess.run([checker, "--input", board, "--report", output, "-q"])
    data = json.loads(output.read_text(encoding="utf-8"))
    if (run.returncode != 3 or data["complete"] or not data.get("ambiguous_paths")
            or not any("fromTo() selected different items" in note for note in data["notes"])):
        raise ValueError(f"{board.stem} path ambiguity was not reported")
    return data


def check_a13(probe, source, board, recorded):
    """Pin the two mixed choices even when the live run uses neither."""
    header, copper = route_board(source, board, 359, "A13", ("IC13", "IC5"), 119)
    checker = probe.with_name("hyperdrc" + probe.suffix)
    output = board.with_suffix(".hyperdrc.json")
    for arc, nm in A13_MIXED.items():
        items = [arc] + [uid for uid in copper if uid != arc]
        board.write_text(header + "".join(copper[i] for i in items) + ")\n", encoding="utf-8")
        board.with_suffix(".kicad_dru").write_text(
            """(version 1)
(rule route (condition "A.fromTo('IC13-*','IC5-*')") (constraint length (min 16.5mm) (max 17.5mm)))
""", encoding="utf-8")
        data = ambiguous_report(checker, board, output)
        ours = [v["actual"] for v in data["violations"] if v["type"] == "length_out_of_range"]
        if ours != [nm / 1e6]:
            raise ValueError(f"A13 expected {nm} nm, got {ours} mm")
        finding, = report(board)
        shown = re.search(r"actual ([0-9.]+) mm", finding["description"])[1]
        if shown not in printed_lengths(recorded, A13):
            raise ValueError(f"Unknown A13 path: {shown} mm")
        # The heap need not follow file order. Fix the selection for KiCad's
        # exact-limit check just as on the whole demo.
        compare(probe, board, {A13: f"{nm / 1e6:.4f}"}, 1, data)
        print(f"A13: {nm} nm verified, KiCad chose {shown} mm with fromTo()")


def check_dm1(probe, source, board, paths):
    """Check each fixed selection without asking KiCad to break a fromTo tie."""
    header, copper = route_board(source, board, 548, "DM1", ("IC13", "IC14"), 75)
    text, ids = header + "".join(copper.values()), set(copper)
    board.write_text(text + ")\n", encoding="utf-8")
    query = "/DDR4-PS.DM1 IC14 IC13\n"
    nm, *items = subprocess.check_output([probe, board], text=True, input=query).split()
    if (int(nm) != 31904442 or len(items) != 72
            or set(items) != (ids - set(paths["31904442"])) | {"@IC13", "@IC14"}):
        raise ValueError(f"Unexpected DM1 path in graph order: {nm} nm, {items}")

    checker = probe.with_name("hyperdrc" + probe.suffix)
    output = board.with_suffix(".hyperdrc.json")
    # The original rule can miss a length violation on this net. Keep the
    # graph-order findings and require exit 3 even with drill findings.
    board.with_suffix(".kicad_dru").write_text(
        """(version 1)
(rule route (condition "A.fromTo('IC14-*', 'IC13-*')") (constraint length (min 31mm) (max 32mm)))
""", encoding="utf-8")
    ambiguous_report(checker, board, output)
    condition = "A.memberOfGroup('route') || A.memberOfFootprint('IC13') || A.memberOfFootprint('IC14')"
    for nm in (31904442, 32002112, 32002059):
        omitted = paths[str(nm)]
        selected = ids - set(omitted)
        if len(omitted) != 5 or len(selected) != 70:
            raise ValueError(f"Invalid DM1 selection for {nm} nm")
        members = " ".join(f'"{i}"' for i in sorted(selected))
        group = f'(group "route" (uuid "{uuid.uuid5(uuid.NAMESPACE_URL, str(nm))}") (members {members}))'
        board.write_text(text + group + "\n)\n", encoding="utf-8")
        for low, high in [(31000000, 32000000), (nm, nm), (nm - 1, nm - 1), (nm + 1, nm + 1)]:
            limits = f"(min {low / 1e6:.6f}mm) (max {high / 1e6:.6f}mm)"
            rules = f'(version 1)\n(rule fixed (condition "{condition}") (constraint length {limits}))\n'
            board.with_suffix(".kicad_dru").write_text(rules, encoding="utf-8")
            findings = report(board)
            output.unlink(missing_ok=True)
            run = subprocess.run([checker, "--input", board, "--report", output, "-q"])
            data = json.loads(output.read_text(encoding="utf-8"))
            ours = [v for v in data["violations"] if v["type"] == "length_out_of_range"]
            bound = "min" if nm < low else "max" if nm > high else None
            if (run.returncode not in (0, 2) or not data["complete"]
                    or len(ours) != int(bound is not None) or len(findings) != len(ours)):
                raise ValueError(f"DM1 {nm} nm at {limits}: KiCad {findings}, HyperDRC {ours}")
            if bound:
                required = low if bound == "min" else high
                # KiCad prints more digits when the default precision hides the violation.
                shown = 32.0021 if low != high else nm / 1e6
                match = re.search(r"rule 'fixed' (min|max) length ([0-9.]+) mm; actual ([0-9.]+) mm",
                                  findings[0]["description"])
                if (ours[0]["rule"] != "fixed" or ours[0]["actual"] != nm / 1e6
                        or ours[0]["required"] != required / 1e6 or not match or match[1] != bound
                        or float(match[2]) != required / 1e6 or float(match[3]) != shown):
                    raise ValueError(f"Wrong DM1 length or bound: {findings}, {ours}")
        print(f"DM1 agrees at {nm} nm, both 1 nm offsets and the demo limits")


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
        live = read_report(Path(sys.argv[4])) if len(sys.argv) > 4 else report(demo)
        cli = json.loads(Path(sys.argv[3]).read_text(encoding="utf-8"))
        check_live(live, cli, recorded)
        check_a13(Path(sys.argv[1]), Path(sys.argv[2]), Path(tmp) / "a13.kicad_pcb", recorded)
        check_reverse(sys.argv[1], demo, recorded)
        compare(sys.argv[1], demo, recorded["lengths"], 34, cli)
        check_dm1(Path(sys.argv[1]), Path(sys.argv[2]), Path(tmp) / "dm1.kicad_pcb", recorded["dm1_omitted"])
