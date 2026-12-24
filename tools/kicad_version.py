#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Checks that the KiCad installed is the one whose answers tests/kicad/expect.json holds.

  python3 tools/kicad_version.py                 # against expect.json's "kicad_version"
  python3 tools/kicad_version.py --expect 10.0.9

CI installs the KiCad release that .github/workflows/ci.yml names, from the package store
(lfarrand/kicad-packages), so the version moves only when that file does. KiCad's answers on
the purpose-made boards may move with a new release, and the comparison would fail without
saying why. This names both versions instead. Moving the baseline is its own change: rerun
the boards with the new KiCad, update expect.json and its "kicad_version", the `version` of
both KiCad installs in ci.yml, the map of finding types (tools/kicad_types.json: read
drc_item.cpp at the new tag), and the docs.

Exit 0 when they match, 1 when they don't, 2 when the installed version can't be read.
"""
import argparse
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXPECT = os.path.join(ROOT, "tests", "kicad", "expect.json")
VERSION = re.compile(r"\d+(?:\.\d+)+")


def parse(text):
    """The first dotted version number in `text` ("10.0.8" from "10.0.8" or from
    "10.0.8~ubuntu24.04.1"), or None."""
    m = VERSION.search(text or "")
    return m.group(0) if m else None


def compare(expected, installed_text):
    """(ok, message) for the KiCad answers recorded for `expected` and `kicad-cli version`'s
    output. Versions match exactly: a patch release can change DRC answers too."""
    installed = parse(installed_text)
    if installed is None:
        return False, "could not read KiCad's version from %r" % (installed_text or "").strip()
    if installed == expected:
        return True, "KiCad %s, as expect.json" % installed
    return False, ("KiCad %s is installed, but tests/kicad/expect.json holds KiCad %s's answers. Rerun the boards in "
                   "tests/kicad with KiCad %s and update expect.json (and its \"kicad_version\") in a pull request of "
                   "its own, or install KiCad %s." % (installed, expected, installed, expected))


def installed_text(cli="kicad-cli", run=subprocess.run):
    """What `kicad-cli version` prints, or None when it can't be run."""
    try:
        p = run([cli, "version"], capture_output=True, text=True)
    except OSError:
        return None
    if p.returncode != 0:
        return None
    return p.stdout


def recorded(path=EXPECT):
    """The KiCad version expect.json's answers came from."""
    with open(path, encoding="utf-8") as f:
        return json.load(f)["kicad_version"]


def main(argv=None, run=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--expect", help="the version to expect (default: expect.json's kicad_version)")
    ap.add_argument("--kicad-cli", default="kicad-cli")
    a = ap.parse_args(sys.argv[1:] if argv is None else argv)
    expected = a.expect or recorded()
    text = installed_text(a.kicad_cli, run)
    if text is None:
        print("kicad_version: could not run '%s version'" % a.kicad_cli, file=sys.stderr)
        return 2
    ok, msg = compare(expected, text)
    print(msg, file=sys.stdout if ok else sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
