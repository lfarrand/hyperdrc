#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Checks that HyperDRC reads boards in the formats of KiCad 6 to 9 as KiCad does.

  python3 tools/old_formats.py --hyperdrc build/hyperdrc --fetch demos-old   # KiCad's demo boards
  python3 tools/old_formats.py --hyperdrc build/hyperdrc my-old-board.kicad_pcb

For each board, the tool makes a copy and "kicad-cli pcb upgrade" writes the copy in the format of
KiCad 10. HyperDRC then checks the two files, and the two reports must have the same findings. Thus
KiCad is the reference for the old format, and HyperDRC's reader for KiCad 10 (which tools/bench.py
compares with KiCad's DRC) is the reference for the rest.

Most demo boards have no findings with their own rules, and two empty reports prove little. The tool
thus checks each board two times: with the board's own rules, and with STRICT_RULES, which give
findings on almost all copper.

--fetch gets the demo boards of KiCad at RELEASES from KiCad's repository (git, only the demos
folder). The commit of each release is fixed here. The boards are not in this repository. If the
folder has a release already, the tool does not get it again.

A board is different if:
  * a finding is in one report only (see finding_key and match_contacts for what must agree);
  * HyperDRC says that one board is fully checked and the other is not. One case is permitted: a
    file older than the KiCad 6 release that is not fully checked. HyperDRC does not read all of
    these formats, and says so (exit code 3).

Exit code 0: no differences. 1: differences. 2: the comparison is not complete (no boards, no
KiCad 10, or a program that failed).
"""
import argparse
import collections
import concurrent.futures
import functools
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench  # noqa: E402
import kicad_version  # noqa: E402

REPOSITORY = "https://gitlab.com/kicad/code/kicad.git"
# The last release of each version, and the commit of its tag.
RELEASES = {
    "6.0.11": "cdf04d55821ea53f821678025b0fd85e9552fbac",
    "7.0.11": "f67945aae92f39abd522454fc25cd73b145084dd",
    "8.0.9": "9c4f534cf1a8fa5b2f3e7d4e1804fad681de921a",
    "9.0.9": "92e7567e8c97db7d713818576838599b8d0779b0",
}
KICAD_5 = 20171130   # the format of the microwave demo in KiCad 6.0.11
KICAD_6 = 20211014   # the board format of the KiCad 6 release
ZONE_LAYER_CONNECTIONS = 20221018  # format that added (zone_layer_connections ...)
KICAD_10 = 20260206  # and of KiCad 10

STRICT_RULES = """(version 1)
(rule strict
  (constraint clearance (min 0.4mm))
  (constraint edge_clearance (min 1mm))
  (constraint hole_clearance (min 0.5mm))
  (constraint hole_to_hole (min 1mm))
  (constraint track_width (min 0.5mm))
  (constraint via_diameter (min 1mm))
  (constraint hole_size (min 0.6mm))
  (constraint annular_width (min 0.4mm)))
"""

VERSION = re.compile(r"\(\s*kicad_pcb\s*\(\s*version\s+(\d+)\s*\)")
ITEM_ID = re.compile(r'\((uuid|tstamp)\s+"?([^"()\s]+)"?\s*\)')
EMPTY_ZONE_CONN = re.compile(
    r"(?:^[ \t]*\(zone_layer_connections\)\r?\n|[ \t]+\(zone_layer_connections\)(?=[ \t\r\n)]))",
    re.MULTILINE,
)


class NotComplete(Exception):
    """The comparison can't be made: not a difference, and not a pass."""


def run(command, runner=subprocess.run):
    p = runner(command, capture_output=True, text=True)
    if p.returncode != 0:
        raise NotComplete("%s failed (exit %s): %s" % (" ".join(command), p.returncode, (p.stderr or p.stdout or "").strip()))


def git_env():
    """Keep the caller's transport settings, but do not select its repository."""
    # git -C changes directory only. Clear the variables from
    # git rev-parse --local-env-vars and the related namespace and path settings.
    local = {
        "GIT_DIR", "GIT_WORK_TREE", "GIT_IMPLICIT_WORK_TREE", "GIT_COMMON_DIR", "GIT_INDEX_FILE",
        "GIT_OBJECT_DIRECTORY", "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_QUARANTINE_PATH",
        "GIT_PREFIX", "GIT_SHALLOW_FILE", "GIT_GRAFT_FILE", "GIT_NAMESPACE", "GIT_ATTR_SOURCE",
        "GIT_REPLACE_REF_BASE", "GIT_NO_REPLACE_OBJECTS", "GIT_CONFIG", "GIT_CONFIG_PARAMETERS", "GIT_CONFIG_COUNT",
    }
    return {k: v for k, v in os.environ.items() if k not in local and not k.startswith(("GIT_CONFIG_KEY_", "GIT_CONFIG_VALUE_"))}


def fetch(folder, releases=None, repository=REPOSITORY, runner=subprocess.run):
    """The demos of each release in folder/<release>/demos. A folder that is there is complete:
    it gets its name last."""
    runner = functools.partial(runner, env=git_env())
    roots = []
    for release, commit in (RELEASES if releases is None else releases).items():
        root = os.path.join(folder, release)
        if not os.path.isdir(root):
            os.makedirs(folder, exist_ok=True)
            part = tempfile.mkdtemp(prefix=release + "-", dir=folder)
            try:
                git = ["git", "-C", part]
                run(git + ["init", "-q"], runner)
                run(git + ["remote", "add", "origin", repository], runner)
                run(git + ["fetch", "-q", "--depth", "1", "--filter=blob:none", "origin", commit], runner)
                run(git + ["sparse-checkout", "set", "--no-cone", "/demos/"], runner)
                run(git + ["checkout", "-q", "--detach", commit], runner)
                os.rename(part, root)
            finally:
                shutil.rmtree(part, ignore_errors=True)
        roots.append(root)
    return roots


def find_boards(paths):
    """The board files given, and all those below the folders given."""
    out = []
    for path in paths:
        if os.path.isdir(path):
            found = sorted(os.path.join(d, f) for d, _, files in os.walk(path) for f in files if f.endswith(".kicad_pcb"))
            if not found:
                raise NotComplete("no boards in %s" % path)
            out += found
        else:
            out.append(path)
    return out


def read_board(path):
    with open(path, encoding="utf-8") as f:
        text = f.read()
    m = VERSION.match(text.lstrip())
    if not m:
        raise NotComplete("%s has no format version" % path)
    return int(m.group(1)), {bench.item_id(field) for field in ITEM_ID.findall(text)}


def upgrade(cli, board, runner=subprocess.run):
    """Writes the board in KiCad's present format, in place."""
    run([cli, "pcb", "upgrade", board], runner)


def undo_empty_zone_connections(path):
    """Remove empty (zone_layer_connections) clauses written by KiCad 10 when upgrading older
    formats. Before format 20221018 the clause did not exist, so KiCad loads those vias and pads
    with ZLO_NONE (inner zones still connect). "kicad-cli pcb upgrade" saves without refilling
    zones and writes empty (zone_layer_connections) whenever remove_unused_layers is set, which
    reloads as ZLO_FORCE_NO_ZONE_CONNECTION and disconnects those items from inner zones."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    updated = EMPTY_ZONE_CONN.sub("", text)
    if updated != text:
        with open(path, "w", encoding="utf-8") as f:
            f.write(updated)


def check(binary, board, report, runner=subprocess.run):
    """HyperDRC's report of a board, with all findings."""
    p = runner([binary, "--input", board, "--report", report, "-q", "--all-track-errors"], capture_output=True, text=True)
    if p.returncode not in (0, 2, 3):
        raise NotComplete("hyperdrc failed on %s (exit %s): %s" % (board, p.returncode, (p.stderr or "").strip()))
    with open(report, encoding="utf-8") as f:
        out = json.load(f)
    if not isinstance(out.get("violations"), list) or not isinstance(out.get("complete"), bool):
        raise NotComplete("hyperdrc wrote no complete report for %s" % board)
    return out


def finding_key(v, shared, upgraded_from_5=False):
    """What must be the same in the two reports: the check, its severity and rule, the distances,
    and each item's kind, net and id. "shared" has the ids that the two files have.

    Not compared, because the file does not fix it:
      * the lines, which the upgrade changes, and the position, which can be one of several
        points at the same distance;
      * the id of a zone that is not in the two files: KiCad 10 writes none for a teardrop;
      * ids that the upgrade gives to KiCad 5 text, pads and graphics. Keep any id in the
        original report, so loss of that id still fails the comparison;
      * the layer between items that are on several layers: it is one of those with the smallest
        distance;
      * the piece of outline nearest to an item: at a corner, two pieces are at the same distance,
        and the upgrade changes the sequence of the pieces."""
    items = []
    one_layer = len(v["items"]) < 2
    for i in v["items"]:
        uid = bench.canonical_uuid(i["uuid"])
        if upgraded_from_5 and i["kind"] in ("text", "pad", "graphic") and uid not in shared:
            uid = ""
        if (i["kind"] == "zone" and uid not in shared) or (i["kind"] == "edge" and v["type"] in ("copper_edge_clearance", "silk_edge_clearance")):
            uid = ""
        items.append((i["kind"], i.get("net") or "", uid))
        one_layer = one_layer or i["kind"] in ("track", "arc", "graphic") or (
            i["kind"] == "pad" and "-" not in (i.get("layer") or "-"))
    return (v["type"], v["severity"], v.get("rule") or "", v.get("required"), v.get("actual"),
            (v.get("layer") or "") if one_layer else "", tuple(sorted(items)))


def match_contacts(clearances, shorts):
    """Match only changes of type after exact matches. KiCad 10.0.9 orders the pair by id.
    At zero distance it reports a short if the second item has a net object. A footprint
    graphic has none. The upgrade can change the order when it gives the graphic an id.
    KiCad attaches the clearance rule only to the clearance finding."""
    for key in clearances:
        kind, severity, _, required, actual, layer, items = key
        if (kind == "clearance" and actual == 0 and len(items) == 2 and ("graphic", "", "") in items
                and any(k in ("pad", "track", "arc", "via") for k, _, _ in items)):
            short = ("shorting_items", severity, "", required, actual, layer, items)
            count = min(clearances[key], shorts[short])
            if count:
                clearances[key] -= count
                shorts[short] -= count


def compare(old, new, shared, version):
    """The differences between the two reports, one text each."""
    before = collections.Counter(finding_key(v, shared) for v in old["violations"])
    after = collections.Counter(finding_key(v, shared, version == KICAD_5) for v in new["violations"])
    lost, added = before - after, after - before
    if version == KICAD_5:
        match_contacts(lost, added)
        match_contacts(added, lost)
    out = []
    for name, more in (("old", lost), ("upgraded", added)):
        out += ["only in the %s board: %s" % (name, (k,) if n == 1 else (k, "%d times" % n)) for k, n in sorted(more.items(), key=repr) if n]
    if old["complete"] != new["complete"] and not (new["complete"] and version < KICAD_6):
        out.append("fully checked: %s in the old board, %s in the upgraded board" % (old["complete"], new["complete"]))
    return out


def copy_rules(board, stem):
    """The project and the custom rules of a board, for a copy of it."""
    source = os.path.splitext(board)[0]
    for ext in (".kicad_pro", ".kicad_dru"):
        if os.path.exists(source + ext):
            shutil.copyfile(source + ext, stem + ext)


def check_board(board, binary, cli, runner=subprocess.run):
    """Compares a board with its upgraded copy. Returns a row for the table."""
    with tempfile.TemporaryDirectory(prefix="hyperdrc-old-") as tmp:
        copies = []
        for side in ("upgrade", "old", "new"):
            os.mkdir(os.path.join(tmp, side))
            copies.append(os.path.join(tmp, side, "board.kicad_pcb"))
        shutil.copyfile(board, copies[0])
        shutil.copyfile(board, copies[1])
        # KiCad has the copy in a folder of its own, thus it can't change the rules.
        upgrade(cli, copies[0], runner)
        shutil.copyfile(copies[0], copies[2])
        (version, old_ids), (new_version, new_ids) = read_board(copies[1]), read_board(copies[2])
        if version >= KICAD_10:
            raise NotComplete("%s is in the format of KiCad 10 already (%d)" % (board, version))
        if new_version != KICAD_10:
            raise NotComplete("KiCad wrote %s in format %d, not %d" % (board, new_version, KICAD_10))
        if version < ZONE_LAYER_CONNECTIONS:
            undo_empty_zone_connections(copies[2])
        row = {"board": board, "version": version, "differences": []}
        for rules in ("own", "strict"):
            reports = []
            for copy in copies[1:]:
                stem = os.path.splitext(copy)[0]
                if rules == "own":
                    copy_rules(board, stem)
                else:
                    with open(stem + ".kicad_dru", "w", encoding="utf-8") as f:
                        f.write(STRICT_RULES)
                reports.append(check(binary, copy, stem + ".json", runner))
            old, new = reports
            row[rules] = len(old["violations"])
            row["complete"] = old["complete"]
            row["differences"] += ["%s rules, %s" % (rules, d) for d in compare(old, new, old_ids & new_ids, version)]
        return row


def table(rows):
    """A Markdown table: one line for each format, then the boards to look at."""
    out = ["| Format | Boards | Findings, own rules | Findings, strict rules | Boards not fully checked | Boards with differences |",
           "| --- | ---: | ---: | ---: | ---: | ---: |"]
    formats = collections.defaultdict(list)
    for r in rows:
        formats[r["version"]].append(r)
    for version, group in sorted(formats.items()):
        out.append("| %d | %d | %d | %d | %d | %d |" % (version, len(group), sum(r["own"] for r in group), sum(r["strict"] for r in group),
                                                      sum(not r["complete"] for r in group), sum(bool(r["differences"]) for r in group)))
    for r in rows:
        if r["differences"]:
            out += ["", "%s (format %d), %d differences:" % (r["board"], r["version"], len(r["differences"])), ""]
            out += ["- " + d for d in r["differences"][:20]]
    return "\n".join(out)


def main(argv=None, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("boards", nargs="*", help="board files, or folders with boards")
    ap.add_argument("--hyperdrc", required=True, help="the hyperdrc program")
    ap.add_argument("--fetch", metavar="DIR", help="get the demo boards of KiCad 6 to 9 into DIR, and check them")
    ap.add_argument("--jobs", type=int, default=1, help="boards to check at the same time (default: 1)")
    ap.add_argument("--json", help="write the rows to this file")
    ap.add_argument("--markdown", help="write the table to this file")
    a = ap.parse_args(argv)
    try:
        cli = bench.find_kicad_cli()
        if not cli:
            raise NotComplete("kicad-cli not found (set KICAD_CLI)")
        ok, message = kicad_version.compare(kicad_version.recorded(), kicad_version.installed_text(cli, runner))
        if not ok:
            raise NotComplete(message)
        boards = find_boards((fetch(a.fetch, runner=runner) if a.fetch else []) + a.boards)
        if not boards:
            raise NotComplete("no boards: give some, or use --fetch")
        with concurrent.futures.ThreadPoolExecutor(max(1, a.jobs)) as pool:
            rows = list(pool.map(lambda b: check_board(b, a.hyperdrc, cli, runner), boards))
    except (NotComplete, OSError, ValueError) as e:
        print("old_formats: %s" % e, file=sys.stderr)
        return 2
    text = table(rows)
    print(text)
    if a.markdown:
        with open(a.markdown, "w", encoding="utf-8") as f:
            f.write(text + "\n")
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump(rows, f, indent=1)
    return 1 if any(r["differences"] for r in rows) else 0


if __name__ == "__main__":
    sys.exit(main())
