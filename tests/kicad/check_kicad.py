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
    for v in report.get("violations", []):
        if v.get("type") in bench.TYPES:
            key = "%s/%s%s" % (v["type"], v.get("severity"), " (excluded)" if v.get("excluded") else "")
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


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    version_check = "--no-version-check" not in argv
    argv = [a for a in argv if a != "--no-version-check"]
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
    for p in problems:
        print(p, file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
