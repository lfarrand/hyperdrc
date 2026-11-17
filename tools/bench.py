#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Check KiCad boards with hyperdrc and with KiCad's own DRC, and compare speed and findings.

Usage:
  python3 tools/bench.py --hyperdrc build/hyperdrc BOARD.kicad_pcb...
  python3 tools/bench.py --hyperdrc build/hyperdrc --demos          # KiCad's bundled demo boards
  python3 tools/bench.py --hyperdrc build/hyperdrc --demos --json bench.json --out bench-out
  python3 tools/bench.py --hyperdrc build/hyperdrc --no-kicad BOARD...   # hyperdrc timing only

For each board both checkers run on the file as saved, with the rules in its project. KiCad
checks far more than hyperdrc does today (pads, zones, footprints, silkscreen, ...), so the
comparison only counts KiCad violations of the types hyperdrc checks whose items are all
tracks, arcs, vias or board-outline graphics. Findings are matched by type and the uuids of
the items involved:
  both      found by both
  missed    found by KiCad only (hyperdrc should have found it)
  extra     found by hyperdrc only (a false positive, or a KiCad finding we failed to match)
The input boards are never modified. Needs kicad-cli on the PATH (or $KICAD_CLI) unless
--no-kicad is given.

--no-creepage runs KiCad on a temporary copy whose custom rules (.kicad_dru) have their
creepage constraints removed: KiCad's creepage engine can run out of memory on large boards
(it did on the 12-layer MPS Switching Cell board), and hyperdrc doesn't check creepage, so the
comparison is unchanged. Every report is deleted before its checker runs, so a report left by
an earlier run can never stand in for a failed one.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

# Violation types hyperdrc reports (KiCad's names).
TYPES = ["clearance", "shorting_items", "tracks_crossing", "hole_clearance", "hole_to_hole", "holes_co_located",
         "copper_edge_clearance", "track_width", "via_diameter", "drill_out_of_range", "annular_width"]

DEMOS = ["ecc83/ecc83-pp", "interf_u/interf_u", "pic_programmer/pic_programmer", "stickhub/StickHub",
         "complex_hierarchy/complex_hierarchy", "kit-dev-coldfire-xilinx_5213/kit-dev-coldfire-xilinx_5213",
         "video/video", "cm5_minima/CM5_MINIMA_3", "tiny_tapeout/tinytapeout-demo",
         "royalblue54L_feather/RoyalBlue54L-Feather", "openair-max/One-Air-Max", "vme-wren/vme-wren",
         "jetson-agx-thor-baseboard/jetson-agx-thor-baseboard"]

DEMO_ROOTS = ["/usr/share/kicad/demos", "/usr/local/share/kicad/demos",
              "C:/Program Files/KiCad/10.0/share/kicad/demos", "C:/Program Files/KiCad/9.0/share/kicad/demos",
              "/Applications/KiCad/KiCad.app/Contents/SharedSupport/demos"]


def demo_boards(roots=None):
    for root in roots or DEMO_ROOTS:
        if os.path.isdir(root):
            return [os.path.join(root, d + ".kicad_pcb") for d in DEMOS
                    if os.path.exists(os.path.join(root, d + ".kicad_pcb"))]
    return []


# ---------------------------------------------------------------------------------------------
# Board scan: which items does hyperdrc check? (A small S-expression reader; KiCad escapes
# quotes and backslashes in strings.)

TOKEN = re.compile(r'\(|\)|"(?:\\.|[^"\\])*"?|[^\s()"]+')
UNESCAPE = re.compile(r"\\(.)", re.S)


def tokens(text):
    """'(' and ')', ("str", value) for quoted strings (KiCad escapes undone), atoms as str."""
    for m in TOKEN.finditer(text):
        t = m.group()
        if t[0] == '"':
            yield ("str", UNESCAPE.sub(r"\1", t[1:-1] if len(t) > 1 and t.endswith('"') else t[1:]))
        else:
            yield t


def parse_sexpr(text):
    stack, root = [[]], None
    for t in tokens(text):
        if t == "(":
            stack.append([])
        elif t == ")":
            if len(stack) < 2:
                raise ValueError("unbalanced ')'")
            node = stack.pop()
            stack[-1].append(node)
        else:
            stack[-1].append(t[1] if isinstance(t, tuple) else t)
    if len(stack) != 1 or len(stack[0]) != 1:
        raise ValueError("expected one top-level list")
    root = stack[0][0]
    return root


def child(node, key):
    for c in node[1:]:
        if isinstance(c, list) and c and c[0] == key:
            return c
    return None


CHECKED = {"segment", "arc", "via", "gr_line", "gr_arc", "gr_circle", "gr_rect", "gr_poly"}


def checked_uuids(board_text):
    """uuids of the items hyperdrc checks: top-level tracks, arcs, vias and Edge.Cuts graphics.
    Other top-level items (footprints and zones, most of a large file) are skipped unbuilt."""
    out = set()
    stack = []      # lists being built, inside a wanted top-level item
    depth = 0       # nesting depth in the file
    skipping = False
    expect_head = False
    for t in tokens(board_text):
        if t == "(":
            depth += 1
            if depth == 2:
                expect_head = True
                continue
            if not skipping and depth > 2:
                stack.append([])
            continue
        if t == ")":
            expect_head = False
            if depth == 2 and not skipping and stack:
                item = stack.pop()
                head = item[0]
                if head.startswith("gr_"):
                    layer = child(item, "layer")
                    if not layer or len(layer) < 2 or layer[1] != "Edge.Cuts":
                        item = None
                if item is not None:
                    u = child(item, "uuid") or child(item, "tstamp")
                    if u and len(u) > 1:
                        out.add(u[1])
            elif depth > 2 and not skipping:
                node = stack.pop()
                stack[-1].append(node)
            if depth == 2:
                skipping = False
            depth -= 1
            continue
        value = t[1] if isinstance(t, tuple) else t
        if expect_head:
            expect_head = False
            if isinstance(t, str) and t in CHECKED:
                stack = [[t]]
            else:
                skipping = True
            continue
        if depth > 2 and not skipping:
            stack[-1].append(value)
        elif depth == 2 and not skipping:
            stack[-1].append(value)
    return out


# ---------------------------------------------------------------------------------------------
# Reports

def kicad_findings(report, scope):
    """Set of (type, uuids) from a kicad-cli JSON report, limited to hyperdrc's types and to
    violations whose items are all in `scope`."""
    found = set()
    for v in report.get("violations", []):
        t = v.get("type")
        uu = tuple(sorted(i.get("uuid", "") for i in v.get("items", [])))
        if t in TYPES and uu and all(u in scope for u in uu):
            found.add((t, uu))
    return found


def hyperdrc_findings(report):
    return {(v["type"], tuple(sorted(i.get("uuid", "") for i in v["items"]))) for v in report.get("violations", [])}


def compare(kicad, ours):
    both, missed, extra = kicad & ours, kicad - ours, ours - kicad
    by_type = {}
    for name, s in (("both", both), ("missed", missed), ("extra", extra)):
        for t, _ in s:
            by_type.setdefault(t, {"both": 0, "missed": 0, "extra": 0})[name] += 1
    return {"both": len(both), "missed": len(missed), "extra": len(extra), "by_type": by_type,
            "missed_items": sorted(missed)[:50], "extra_items": sorted(extra)[:50]}


# ---------------------------------------------------------------------------------------------
# Running the checkers

def find_kicad_cli(env=None, which=shutil.which):
    env = os.environ if env is None else env
    return env.get("KICAD_CLI") or which("kicad-cli")


# ---------------------------------------------------------------------------------------------
# Custom rules without creepage

def _skip_comment(text, j):
    """text[j] is '#'. If it starts a comment (first non-blank character on its line, as in
    KiCad's lexer), the index of the line's end; otherwise j."""
    k = j - 1
    while k >= 0 and text[k] in " \t":
        k -= 1
    if k >= 0 and text[k] != "\n":
        return j
    nl = text.find("\n", j)
    return len(text) if nl < 0 else nl


def balanced_end(text, i):
    """Index just past the S-expression that starts at text[i] == '(' (strings, escapes and
    '#' comment lines respected)."""
    depth, in_str, j = 0, False, i
    while j < len(text):
        c = text[j]
        if in_str:
            if c == "\\":
                j += 2
                continue
            if c == '"':
                in_str = False
        elif c == '"':
            in_str = True
        elif c == "#" and _skip_comment(text, j) != j:
            j = _skip_comment(text, j)
            continue
        elif c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return j + 1
        j += 1
    raise ValueError("unbalanced s-expression")


def _head(text, j, n=2):
    """The first n atoms of the list starting at text[j] == '(' (fewer if a nested list or the
    end comes first). Whitespace and '#' comment lines between tokens are skipped, as KiCad's
    lexer does."""
    out, k = [], j + 1
    while len(out) < n and k < len(text):
        c = text[k]
        if c in " \t\r\n":
            k += 1
        elif c == "#" and _skip_comment(text, k) != k:
            k = _skip_comment(text, k)
        elif c in "()\"":
            break
        else:
            e = k
            while e < len(text) and text[e] not in " \t\r\n()\"":
                e += 1
            out.append(text[k:e])
            k = e
    return out


def _constraints(rule):
    """(start, end) of each constraint list directly inside a rule."""
    out, j = [], 1
    while j < len(rule):
        c = rule[j]
        if c == '"':
            j = _string_end(rule, j)
            continue
        if c == "#" and _skip_comment(rule, j) != j:
            j = _skip_comment(rule, j)
            continue
        if c == "(":
            e = balanced_end(rule, j)
            if _head(rule, j, 1) == ["constraint"]:
                out.append((j, e))
            j = e
            continue
        j += 1
    return out


def _string_end(text, j):
    """Index just past the quoted string starting at text[j] == '"'."""
    k = j + 1
    while k < len(text):
        if text[k] == "\\":
            k += 2
            continue
        if text[k] == '"':
            return k + 1
        k += 1
    raise ValueError("unterminated string")


def strip_creepage(dru):
    """A .kicad_dru text without its creepage constraints; a rule left with no constraint at all
    is removed whole. Comments and every other rule are kept as written."""
    out, i, j = [], 0, 0
    while j < len(dru):
        c = dru[j]
        if c == "#" and _skip_comment(dru, j) != j:
            j = _skip_comment(dru, j)
        elif c == '"':
            j = _string_end(dru, j)
        elif c == "(":
            e = balanced_end(dru, j)
            if _head(dru, j, 1) == ["rule"]:
                rule = dru[j:e]
                spans = _constraints(rule)
                kept = [(a, b) for a, b in spans if _head(rule, a) != ["constraint", "creepage"]]
                if len(kept) != len(spans):
                    out.append(dru[i:j])
                    if kept:
                        for a, b in reversed([sp for sp in spans if sp not in kept]):
                            rule = rule[:a] + rule[b:]
                        out.append(rule)
                    i = e
            j = e
        else:
            j += 1
    out.append(dru[i:])
    return "".join(out)


def without_creepage(board, tmp):
    """Copy the board, its project and its custom rules (creepage removed) into `tmp`; returns
    the copied board's path."""
    stem = os.path.splitext(board)[0]
    name = os.path.basename(stem)
    shutil.copyfile(board, os.path.join(tmp, name + ".kicad_pcb"))
    if os.path.exists(stem + ".kicad_pro"):
        shutil.copyfile(stem + ".kicad_pro", os.path.join(tmp, name + ".kicad_pro"))
    if os.path.exists(stem + ".kicad_dru"):
        with open(stem + ".kicad_dru", encoding="utf-8") as f:
            text = strip_creepage(f.read())
        with open(os.path.join(tmp, name + ".kicad_dru"), "w", encoding="utf-8") as f:
            f.write(text)
    return os.path.join(tmp, name + ".kicad_pcb")


def fresh(report):
    """Delete a report left by an earlier run: a checker that fails must not leave it standing."""
    if os.path.exists(report):
        os.remove(report)


def run_hyperdrc(binary, board, report, extra=(), runner=subprocess.run):
    fresh(report)
    t0 = time.perf_counter()
    p = runner([binary, "--input", board, "--report", report, "-q"] + list(extra), capture_output=True, text=True)
    secs = time.perf_counter() - t0
    if p.returncode not in (0, 2) or not os.path.exists(report):
        raise RuntimeError("hyperdrc failed on %s: %s" % (board, (p.stderr or "no report").strip()))
    return secs


def run_kicad(cli, board, report, runner=subprocess.run):
    fresh(report)
    t0 = time.perf_counter()
    p = runner([cli, "pcb", "drc", "--format", "json", "--units", "mm", "--severity-all", "--output", report, board],
               capture_output=True, text=True)
    secs = time.perf_counter() - t0
    if not os.path.exists(report):
        raise RuntimeError("kicad-cli failed on %s: %s" % (board, (p.stderr or p.stdout or "").strip()))
    return secs


def bench_board(board, binary, out, cli=None, extra=(), runner=subprocess.run, no_creepage=False):
    name = os.path.splitext(os.path.basename(board))[0]
    row = {"board": name, "path": board}
    hrep = os.path.join(out, name + ".hyperdrc.json")
    row["hyperdrc_s"] = run_hyperdrc(binary, board, hrep, extra, runner)
    with open(hrep, encoding="utf-8") as f:
        ours = json.load(f)
    row["hyperdrc_internal_s"] = ours.get("seconds")
    row["hyperdrc_counts"] = ours.get("counts", {})
    if cli:
        krep = os.path.join(out, name + ".kicad.json")
        if no_creepage:
            tmp = tempfile.mkdtemp(prefix="hyperdrc-bench-")
            try:
                row["kicad_s"] = run_kicad(cli, without_creepage(board, tmp), krep, runner)
            finally:
                shutil.rmtree(tmp, ignore_errors=True)
            row["kicad_rules"] = "custom rules without creepage"
        else:
            row["kicad_s"] = run_kicad(cli, board, krep, runner)
        with open(krep, encoding="utf-8") as f:
            kicad = json.load(f)
        with open(board, encoding="utf-8") as f:
            scope = checked_uuids(f.read())
        row["compare"] = compare(kicad_findings(kicad, scope), hyperdrc_findings(ours))
    return row


def table(rows):
    lines = ["| Board | hyperdrc (s) | KiCad DRC (s) | Speed-up | Both | Missed | Extra |",
             "|---|---:|---:|---:|---:|---:|---:|"]
    for r in rows:
        if "error" in r:
            lines.append("| %s | error: %s | | | | | |" % (r["board"], r["error"]))
            continue
        k = r.get("kicad_s")
        c = r.get("compare")
        lines.append("| %s | %.3f | %s | %s | %s | %s | %s |" % (
            r["board"], r["hyperdrc_s"], "%.2f" % k if k is not None else "-",
            "%.0fx" % (k / r["hyperdrc_s"]) if k is not None and r["hyperdrc_s"] > 0 else "-",
            c["both"] if c else "-", c["missed"] if c else "-", c["extra"] if c else "-"))
    return "\n".join(lines)


def main(argv=None, runner=subprocess.run):
    if argv is None:
        argv = sys.argv[1:]
    extra = []
    if "--" in argv:
        i = argv.index("--")
        argv, extra = argv[:i], argv[i + 1:]
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("boards", nargs="*")
    ap.add_argument("--hyperdrc", required=True, help="the hyperdrc binary")
    ap.add_argument("--demos", action="store_true", help="add KiCad's bundled demo boards")
    ap.add_argument("--out", default="bench-out", help="folder for the reports (default bench-out)")
    ap.add_argument("--json", help="write the results here too")
    ap.add_argument("--no-kicad", action="store_true", help="time hyperdrc only")
    ap.add_argument("--no-creepage", action="store_true",
                    help="run KiCad without the creepage constraints of the custom rules")
    ap.add_argument("--max-missed", type=int, help="exit 1 if more than this many KiCad findings are missed")
    a = ap.parse_args(argv)
    boards = list(a.boards) + (demo_boards() if a.demos else [])
    if not boards:
        ap.error("no boards (give some, or --demos with KiCad's demos installed)")
    cli = None if a.no_kicad else find_kicad_cli()
    if not a.no_kicad and not cli:
        ap.error("kicad-cli not found: put it on the PATH, set KICAD_CLI, or pass --no-kicad")
    os.makedirs(a.out, exist_ok=True)
    rows = []
    for b in boards:
        try:
            rows.append(bench_board(b, a.hyperdrc, a.out, cli, extra, runner, a.no_creepage))
        except (OSError, RuntimeError, ValueError) as e:
            rows.append({"board": os.path.splitext(os.path.basename(b))[0], "path": b, "error": str(e)})
    print(table(rows))
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump({"rows": rows}, f, indent=2)
    if any("error" in r for r in rows):
        return 1
    missed = sum(r["compare"]["missed"] for r in rows if r.get("compare"))
    if a.max_missed is not None and missed > a.max_missed:
        print("missed %d KiCad findings (allowed %d)" % (missed, a.max_missed), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
