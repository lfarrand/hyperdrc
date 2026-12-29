#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Checks KiCad's own answers on the boards in this folder against expect.json: for each board,
the number of KiCad findings of each type HyperDRC checks (those that the project excludes on
their own). These pin the KiCad behaviour that
HyperDRC is matched against (its per-type report limit, one finding per shared layer, which
overlaps it reports), so a KiCad release that changes one fails the kicad-compare job instead of
silently changing what "parity" means. expect.json also records the KiCad version the answers
came from ("kicad_version"); a different kicad-cli fails first, naming both versions.

  python3 tests/kicad/check_kicad.py REPORT_DIR    # REPORT_DIR holds <board>.kicad.json
  python3 tests/kicad/check_kicad.py --no-version-check REPORT_DIR
  python3 tests/kicad/check_kicad.py --clusters bench.json REPORT_DIR   # needs pcbnew
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import bench  # noqa: E402
import kicad_version  # noqa: E402


def counts(report):
    out = {}
    for v in (report.get("violations") or []) + (report.get("schematic_parity") or []) + (report.get("unconnected_items") or []):
        if v.get("type") in bench.TYPES:
            # bench.py injects synthetic exclusions for EDGE_TYPES to check marker positions.
            excl = " (excluded)" if v.get("excluded") and v.get("type") not in bench.EDGE_TYPES else ""
            key = "%s/%s%s" % (v["type"], v.get("severity"), excl)
            out[key] = out.get(key, 0) + 1
    return out


def check(report_dir, expect):
    """Messages for every board whose KiCad report differs from its expectation."""
    problems = []
    for board, want in sorted(expect.items()):
        path = os.path.join(report_dir, board + ".kicad.json")
        if not os.path.exists(path):
            problems.append("%s: no KiCad report" % board)
            continue
        with open(path, encoding="utf-8") as f:
            got = counts(json.load(f))
        if got != want["kicad"]:
            problems.append("%s: KiCad reported %s, expected %s (%s)" % (board, got, want["kicad"], want["why"]))
    return problems


def check_clusters(report_dir, summary):
    """Check split nets and missing-outline markers using data omitted by the CLI."""
    import pcbnew
    with open(summary, encoding="utf-8") as f:
        rows = json.load(f)["rows"]
    problems = []
    total = 0
    for row in rows:
        name = row["board"]
        with open(os.path.join(report_dir, name + ".hyperdrc.json"), encoding="utf-8") as f:
            report = json.load(f)
        groups = report.get("split_clusters", [])
        # KiCad's JSON gives the PCB item's origin. Its marker is at the
        # centre of the board's bounding box (DRC_TEST_PROVIDER_MISC).
        markers = [v for v in report.get("violations", []) if v["type"] == "invalid_outline"
                   and any(item["kind"] == "board" for item in v["items"])]
        if not groups and not markers:
            continue
        board = pcbnew.LoadBoard(row["path"])
        for marker in markers:
            centre = board.GetBoundingBox().Centre()
            if [round(mm * 1e6) for mm in marker["pos"]] != [centre.x, centre.y]:
                problems.append("%s: wrong missing-outline marker at %s" % (name, marker["pos"]))
        if not groups:
            continue
        graph = board.GetConnectivity()
        items = {i.m_Uuid.AsString(): i for seq in (board.GetTracks(), board.GetPads(), board.GetDrawings()) for i in seq}
        # The first item is an anchor. A zone UUID alone can select several islands.
        seen = set()
        for group in groups:
            ids = [bench.canonical_uuid(u) for u in group["items"]]
            anchor = items[ids[0]]
            connected = sorted(i.m_Uuid.AsString() for i in graph.GetConnectedItems(anchor))
            if (group["net"] != anchor.GetNetname() or sorted(ids) != connected or ids[0] in seen):
                problems.append("%s: different cluster at %s on %s" % (name, ids[0], group["net"]))
            seen.update(ids)
            total += 1
        if graph.GetUnconnectedCount(False) != len(groups) - len({g["net"] for g in groups}):
            problems.append("%s: different number of missing connections" % name)
    print("Checked %d copper clusters on split nets" % total)
    return problems


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    version_check = "--no-version-check" not in argv
    argv = [a for a in argv if a != "--no-version-check"]
    summary = None
    if len(argv) == 3 and argv[0] == "--clusters":
        summary, argv = argv[1], argv[2:]
    if len(argv) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    with open(os.path.join(HERE, "expect.json"), encoding="utf-8") as f:
        expect = json.load(f)
    problems = []
    if version_check:
        text = kicad_version.installed_text()
        ok, msg = kicad_version.compare(expect["kicad_version"], text) if text is not None else (
            False, "could not run 'kicad-cli version'")
        if not ok:
            problems.append(msg)
    problems += check(argv[0], expect["boards"])
    if summary:
        problems += check_clusters(argv[0], summary)
    for p in problems:
        print(p, file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
