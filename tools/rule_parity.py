#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Compare rule file acceptance and rule selection with KiCad 10.0.9 (docs/PLAN.md, item 70).

kicad-cli returns success and checks the board with implicit rules after a parse error.
A control rule must fire on the back track for every accepted file. The front track
checks which custom width rule takes effect, with its severity and limit value.
Both tracks violate the board minimum when KiCad falls back to implicit rules.

  python3 tools/rule_parity.py gen 17 --out case17
  python3 tools/rule_parity.py run --hyperdrc build/hyperdrc --seeds 0:200 --jobs 4 \\
      --out rule-out --json rule.json --markdown rule.md
"""
import argparse
import concurrent.futures
from datetime import datetime, timezone
import json
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench  # noqa: E402

BOARD_TEXT = """(kicad_pcb
\t(version 20241229)
\t(generator "hyperdrc-rule-parity")
\t(generator_version "9.0")
\t(general
\t\t(thickness 1.6)
\t\t(legacy_teardrops no)
\t)
\t(paper "A4")
\t(layers
\t\t(0 "F.Cu" signal)
\t\t(2 "B.Cu" signal)
\t\t(5 "F.SilkS" user "F.Silkscreen")
\t\t(7 "B.SilkS" user "B.Silkscreen")
\t\t(1 "F.Mask" user)
\t\t(3 "B.Mask" user)
\t\t(25 "Edge.Cuts" user)
\t\t(31 "F.CrtYd" user "F.Courtyard")
\t\t(29 "B.CrtYd" user "B.Courtyard")
\t\t(35 "F.Fab" user)
\t\t(33 "B.Fab" user)
\t)
\t(setup
\t\t(pad_to_mask_clearance 0)
\t)
\t(net 0 "")
\t(net 1 "TEST")
\t(net 2 "CHECK")
\t(gr_rect (start 0 0) (end 20 20) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "3ed9660b-93f7-5a8b-8c2e-b18a08a440be"))
\t(segment (start 2 3) (end 6 3) (width 0.2) (layer "F.Cu") (net 1) (uuid "09f8b6c0-77e3-5a29-95e2-3f183129090e"))
\t(segment (start 2 6) (end 6 6) (width 0.2) (layer "B.Cu") (net 2) (uuid "563d830d-7059-5284-9c93-9be3f17244d3"))
)
"""

PROJECT_DATA = {
    "board": {
        "design_settings": {
            "rules": {
                "min_clearance": 0.0,
                "min_copper_edge_clearance": 0.0,
                "min_hole_clearance": 0.0,
                "min_hole_to_hole": 0.0,
                "min_through_hole_diameter": 0.0,
                "min_track_width": 0.25,
                "min_via_annular_width": 0.0,
                "min_via_diameter": 0.0,
            }
        }
    },
    "meta": {"filename": "check.kicad_pro", "version": 3},
    "net_settings": {
        "classes": [{
            "name": "Default",
            "clearance": 0.2,
            "track_width": 0.2,
            "via_diameter": 0.6,
            "via_drill": 0.3,
            "diff_pair_gap": 0.25,
            "diff_pair_width": 0.2,
            "priority": 2147483647,
        }],
        "meta": {"version": 4},
    },
}

CONTROL = """(rule control (condition "A.NetName == 'CHECK'") (constraint track_width (min 0.5mm)))"""

DISTANCES = """clearance creepage hole_clearance edge_clearance hole_size hole hole_to_hole
courtyard_clearance silk_clearance text_height text_thickness track_width track_segment_length
connection_width annular_width via_diameter thermal_relief_gap thermal_spoke_width
solder_mask_expansion solder_mask_sliver solder_paste_abs_margin solder_paste_rel_margin
length skew diff_pair_gap diff_pair_uncoupled physical_clearance physical_hole_clearance
mechanical_clearance mechanical_hole_clearance""".split()

COUNTS = "via_count via_dangling track_angle bridged_mask".split()

SPECIAL = [
    "skew (within_diff_pairs) (max 2ps)",
    "length (min 3fs) (max 10ps)",
    "length (min 'text') (max 1mm)",
    "length (min !1mm) (max 1mm)",
    "min_resolved_spokes 3",
    'zone_connection "solid"',
    "zone_connection thermal_reliefs",
    "zone_connection none",
    'assertion "A.Type == \'Track\'"',
    'assertion "x +"',
    'assertion "${UNKNOWN}"',
    "disallow",
    'disallow "track" via through_via blind_via buried_via micro_via pad zone text graphic hole footprint',
]

PREDICATES = [
    "A.Type == 'Track'",
    "A.NetName != 'NO'",
    "A.NetName == 'T*'",
    "L.Layer == 'B.Cu'",
    "A.Width <= 0.2mm",
    "A.Width > 7mil",
    "A.Width >= 0.01in",
    "A.Width < 0.3mm",
    "A.hasNetclass('Default')",
    "A.hasExactNetclass('Default')",
    "A.existsOnLayer('F.Cu')",
    "!A.isMicroVia()",
    "!A.isBlindVia()",
    "!A.isBuriedVia()",
    "!A.isBlindBuriedVia()",
    "!A.isPlated()",
    "A.memberOfGroup('x')",
    "A.memberOfSheet('/x')",
    "A.memberOfSheetOrChildren('/')",
    "A.memberOfFootprint('U1')",
    "A.inDiffPair('x')",
    "A.intersectsArea('x')",
    "A.enclosedByArea('x')",
    "A.intersectsKeepout('x')",
    "A.insideArea('x')",
    "A.intersectsCourtyard('U1')",
    "A.Net_Class == 'Default'",
    "A.Locked == 0 + 0",
]

# Valid conditions that KiCad accepts at compile time, tested on an unchecked
# constraint so HyperDRC accepts the file without marking checked rules incomplete.
VALID_EXTRA_CONDITIONS = [
    "",
    "A.Type == 'Track",
    "A.existsOnLayer('')",
    "A.existsOnLayer(A.Width)",
    "A.fromTo('', '')",
    "A.fromTo('a', 'b')",
    "A.isPlated('x')",
    "A.ComponentClass == 'X'",
    "A.Parent == null",
    "A.getField('') == 'x'",
    "A.getField(A.Width) == 'x'",
    "A.NetName == '${PROJECTNAME}'",
    "A.NetName == '${COMMENT1}'",
    "A.NetName == '${FOO:BAR}'",
    "A.memberOfFootprint('${CLASS:HV}')",
    "A",
    "L.Width == 0mm",
]

VALUES = [
    "0.3mm",
    "6mil",
    "0.01in",
    "0,3 mm",
    "0.3mm / 2",
    "(0.1mm + 0.2mm) * 2",
    "2 * 0.15mm",
    "1mm - 0.6mm",
    '"0.42mm"',
    "0.1mm) (min 0.3mm",
    "2 * 3",
    "-1",
    "+0.4mm",
    "1mm / 0",
    "1deg",
    "1fs + 0.1mm",
    "'text'",
    "A.Width",
    "!0.1mm",
]

# Each mutation breaks one production of KiCad 10.0.9's rule-file or LIBEVAL grammar.
ERRORS = {
    "missing version": "",
    "version empty": "(version)",
    "version number": '(version "1")',
    "version tail": "(version 1 2)",
    "version token": '("version" 1)',
    "version value": "(version x)",
    "top level": "(unknown)",
    "open rule": "(rule broken",
    "extra close": ")",
    "unterminated quote": '(rule "x)',
    "escaped newline": '(rule "a\\\nb")',
    "multiline": '(rule "a\nb")',
    "bar in name": "(rule a|b)",
    "missing name": "(rule)",
    "numeric name": "(rule 123)",
    "quoted rule": '("rule" test)',
    "inline comment": "(rule r (constraint clearance (min 1mm))) # tail",
    "bare item": "(rule r stray)",
    "priority": "(priority 1)",
    "severity empty": "(severity)",
    "severity": "(severity info)",
    "severity tail": "(severity error extra)",
    "quoted severity": '(severity "warning")',
    "layer empty": "(layer)",
    "layer": "(layer NoSuchLayer)",
    "layer tail": "(layer outer inner)",
    "two layers": "(layer outer) (layer inner)",
    "quoted layer": '(layer "outer")',
    "bar in layer": "(layer F.Cu|B.Cu)",
    "condition empty": "(condition)",
    "condition number": "(condition 1)",
    "condition tail": '(condition "A.Locked" more)',
    "condition tab": '(condition "A.Width\t> 1mm")',
    "condition semi": '(condition "A.Width > 1mm;")',
    "condition parse then good": '(condition "A.Width >") (condition "A.Locked")',
    "condition empty then bad": '(condition "") (condition "A.Bad")',
    "property": '(condition "A.BadProperty")',
    "angle property": '(condition "A.Angle == 0deg")',
    "priority property": '(condition "A.Priority == null")',
    "receiver": '(condition "C.Width > 0mm")',
    "function": '(condition "A.badFunction()")',
    "bare function": '(condition "isPlated()")',
    "bare ident": '(condition "true")',
    "operator": '(condition "A.Width = 0mm")',
    "operand": '(condition "A.Width >")',
    "variable": """(condition "A.NetName == '${UNKNOWN}'")""",
    "comment99": """(condition "A.NetName == '${COMMENT99}'")""",
    "condition units": '(condition "A.Width == 1")',
    "missing group arg": '(condition "A.memberOfGroup()")',
    "empty group arg": """(condition "A.memberOfGroup('')")""",
    "missing sheet arg": '(condition "A.memberOfSheet()")',
    "missing netclass arg": '(condition "A.hasNetclass()")',
    "missing existsOnLayer arg": '(condition "A.existsOnLayer()")',
    "missing fromTo arg 0": '(condition "A.fromTo()")',
    "missing fromTo arg 1": """(condition "A.fromTo('a')")""",
    "missing area arg": '(condition "A.intersectsArea()")',
    "missing getField arg": '(condition "A.getField()")',
    "constraint empty": "(constraint)",
    "constraint": "(constraint line_width)",
    "quoted constraint": '(constraint "length")',
    "duplicate": "(constraint hole) (constraint hole_size)",
    "duplicate alias": "(constraint physical_clearance (min 0.1mm)) (constraint mechanical_clearance (min 0.2mm))",
    "disallow": "(constraint disallow circle)",
    "connection": "(constraint zone_connection thermal)",
    "connection tail": "(constraint zone_connection solid extra)",
    "spokes": "(constraint min_resolved_spokes 2mm)",
    "spokes tail": "(constraint min_resolved_spokes 2 3)",
    "assertion": "(constraint assertion 2)",
    "assertion empty": "(constraint assertion)",
    "skew flag": "(constraint length (within_diff_pairs))",
    "limit": "(constraint length (minimum 1mm))",
    "empty bound": "(constraint length (min))",
    "mixed": "(constraint skew (min 2mm) (max 1ps))",
    "mixed cmp": "(constraint length (min 1mm < 2mm) (max 1mm))",
    "mixed text angle": "(constraint track_angle (min 'text') (max 90))",
    "time": "(constraint clearance (min 1fs))",
    "time arithmetic": "(constraint track_width (min 0.1mm + 1fs))",
    "angle": "(constraint track_angle (min 2deg))",
    "count": "(constraint via_count (max 1mm))",
    "units": "(constraint clearance (min 1))",
    "plus unitless": "(constraint track_width (min +1))",
    "expression": "(constraint clearance (min 1mm +))",
    "quoted limit": '(constraint length ("min" 1mm))',
    "bad unit": "(constraint length (min 1cm))",
    "var in limit": "(constraint track_width (min '${UNKNOWN}'))",
}

ERROR_KEYS = list(ERRORS)
WIDTH_RE = re.compile(r"\((?:rule '([^']*)'|board setup constraints) (?:min|max) width ([0-9.eE+-]+) mm;")


def mutation_for(seed):
    """The deliberate error kind for odd seeds, or None for valid even seeds."""
    if seed % 2 == 0:
        return None
    return ERROR_KEYS[(seed // 2) % len(ERROR_KEYS)]


def generate(seed):
    """Build one .kicad_dru file from a seed. Even seeds are valid; odd seeds have one error."""
    rng = random.Random(seed)
    pick = rng.choice
    header = pick(["(version 1)", "(version 2)", "(version 1) (version 1)", "(version +1)",
                   "(version 1.5)", "(version -1)"])
    name = pick(["test", '"123"', '"width #1"', '"a test"', '"a|b"'])
    cond_kind = rng.randrange(12)
    if cond_kind == 0:
        cond_clause = '(condition "")'
    elif cond_kind == 1:
        cond_clause = '(condition "A.Type == \'Track")'
    elif cond_kind == 2:
        cond_clause = '(condition "A.Bad") (condition "%s")' % pick(["", "A.Type == 'Track'", "A.Locked"])
    else:
        expr = pick(PREDICATES)
        for _ in range(rng.randrange(4)):
            expr = "(%s %s %s)" % (expr, pick(["&&", "||"]), pick(PREDICATES))
        cond_clause = '(condition "%s")' % expr
    layer_clause = pick([
        "(layer outer)", "(layer inner)", '(layer "*.Cu")', "(layer F.Cu)", "(layer B.Cu)",
        "(layer F.Silkscreen)", "(layer Rescue)", '(layer "*") (layer outer)', '(layer "*?*") (layer F.Cu)',
    ])
    sev_clause = pick([
        "(severity error)", "(severity warning)", "(severity ignore)", "(severity exclusion)",
        "(severity warning) (severity error)",
    ])
    val_clause = "(constraint track_width (%s %s))" % (pick(["min", "max", "opt"]), pick(VALUES))
    clauses = [cond_clause, layer_clause, sev_clause, val_clause]
    rng.shuffle(clauses)

    # Check syntax even for constraints without a HyperDRC provider. Keep
    # those constraints on an absent layer so only width findings can occur.
    if rng.randrange(5) == 0:
        extra = '(rule syntax (layer In2.Cu) (condition "%s") (constraint length (min 1mm)))' % pick(VALID_EXTRA_CONDITIONS)
    else:
        kind = pick(DISTANCES + COUNTS + SPECIAL)
        if kind in DISTANCES:
            kind += " (min 0.3mm) (opt 16mil) (max 1in)"
        elif kind in COUNTS:
            kind += " (max 3)"
        extra = "(rule syntax (layer In2.Cu) (constraint %s))" % kind

    label = mutation_for(seed)
    if label is not None:
        mutation = ERRORS[label]
        if label.startswith("version") or label == "missing version":
            header = mutation
        elif mutation.startswith(("(rule", '("rule"', "(unknown)", ")", "#")):
            extra = mutation
        else:
            extra = "(rule syntax %s)" % mutation

    fallback = "(rule base (layer F.Cu) (constraint track_width (min 0.35mm)))"
    # Place extra before the checked width rules so a compileRules() error in extra
    # throws before KiCad adds a custom max-width rule to m_constraintMap (KiCad 10.0.9
    # clears m_rules on PARSE_ERROR in DRC_ENGINE::InitEngine but leaves m_constraintMap).
    return "%s\n  # seed %d (\n%s\n%s\n(rule %s %s)\n%s\n" % (
        header, seed, extra, fallback, name, " ".join(clauses), CONTROL)


def write_case(folder, dru_text):
    """Write check.kicad_pcb, check.kicad_pro and check.kicad_dru into folder."""
    os.makedirs(folder, exist_ok=True)
    board = os.path.join(folder, "check.kicad_pcb")
    with open(board, "w", encoding="utf-8", newline="\n") as f:
        f.write(BOARD_TEXT)
    with open(os.path.join(folder, "check.kicad_pro"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(PROJECT_DATA, f, indent=2)
        f.write("\n")
    with open(os.path.join(folder, "check.kicad_dru"), "w", encoding="utf-8", newline="\n") as f:
        f.write(dru_text)
    return board


def finding_severity(v):
    """KiCad retains the project severity on an excluded finding."""
    return v.get("severity", "") + (" (excluded)" if v.get("excluded") else "")


def width_track(finding):
    items = finding.get("items", [])
    if len(items) != 1 or not items[0].get("uuid"):
        raise ValueError("expected one track UUID for a width finding")
    return items[0]["uuid"].lower()


def extract_kicad_rules(kicad_report):
    """Return (accepted, sorted list of (rule, severity, required_mm, track_uuid)) from KiCad's report."""
    rules = []
    for v in kicad_report.get("violations", []):
        if v.get("type") != "track_width":
            continue
        m = WIDTH_RE.search(v.get("description", ""))
        if not m:
            raise ValueError("could not read KiCad track_width rule from %r" % (v.get("description"),))
        rules.append((m.group(1) or "", finding_severity(v), round(float(m.group(2)), 4), width_track(v)))
    rules.sort()
    accepted = any(r == "control" for r, _, _, _ in rules)
    return accepted, rules


def extract_hyperdrc_rules(ours_report):
    """Return (accepted, checked_applied, sorted list of (rule, severity, required_mm, track_uuid))."""
    custom = ours_report.get("custom_rules") or {}
    errors = custom.get("errors") or []
    accepted = len(errors) == 0
    # Every width rule (everything other than the In2.Cu syntax probe) must be applied
    # whenever the file is accepted. The syntax rule may hold disallow text/graphic or
    # unchecked constraints.
    checked_applied = accepted and all(
        r.get("status") == "applied"
        for r in custom.get("rules", [])
        if r.get("name") != "syntax"
    )
    rules = sorted(
        (v.get("rule", ""), finding_severity(v), round(float(v.get("required", 0.0)), 4), width_track(v))
        for v in ours_report.get("violations", [])
        if v.get("type") == "track_width"
    )
    return accepted, checked_applied, rules


def compare_rule_reports(kicad_report, ours_report):
    """Compare rule-file acceptance and applied track_width rules between KiCad and HyperDRC."""
    k_acc, k_rules = extract_kicad_rules(kicad_report)
    h_acc, h_complete, h_rules = extract_hyperdrc_rules(ours_report)
    sig = []
    if k_acc != h_acc:
        sig.append(["acceptance", "kicad=%s hyperdrc=%s" % (k_acc, h_acc)])
    if h_acc and not h_complete:
        sig.append(["incomplete", "hyperdrc"])
    if h_acc and not any(r == "control" for r, _, _, _ in h_rules):
        sig.append(["control", "missing"])
    if not h_acc and any(name for name, _, _, _ in h_rules):
        sig.append(["applied_on_error", "hyperdrc"])
    # After a parse error both tracks must violate the board minimum.
    # Two empty reports or two hits on one track cannot prove fallback.
    if not k_acc and (len({row[3] for row in k_rules}) != 2 or
                      [row[:3] for row in k_rules] != [("", "error", 0.25)] * 2):
        sig.append(["fallback", "missing"])
    if k_rules != h_rules:
        sig.append(["rules", "mismatch"])
    status = "ok" if not sig else ("incomplete" if sig == [["incomplete", "hyperdrc"]] else "mismatch")
    return {
        "status": status,
        "kicad_accepted": k_acc,
        "ours_accepted": h_acc,
        "kicad_rules": [list(x) for x in k_rules],
        "ours_rules": [list(x) for x in h_rules],
        "signature": sig,
    }


def check_seed(seed, hyperdrc, cli, out, runner=subprocess.run):
    """Generate and check one seed with kicad-cli and hyperdrc."""
    dru_text = generate(seed)
    label = mutation_for(seed)
    tmp = tempfile.mkdtemp(prefix="hd-rule-%d-" % seed)
    try:
        board = write_case(tmp, dru_text)
        krep = os.path.join(tmp, "kicad.json")
        hrep = os.path.join(tmp, "hyperdrc.json")
        try:
            bench.run_kicad(cli, board, krep, runner)
            kicad = bench.read_report(krep, kicad_board=board)
        except (OSError, RuntimeError, ValueError) as e:
            res = {"seed": seed, "mutation": label, "status": "error", "error": "kicad: %s" % e,
                   "signature": [["error", "kicad"]]}
            _save_failure(out, seed, dru_text, krep, hrep, res)
            return res
        bench.fresh(hrep)
        p = runner([hyperdrc, "--input", board, "--report", hrep, "-q", "--threads", "1", "--severity-all"],
                   capture_output=True, text=True)
        if p.returncode not in (0, 2, 3) or not os.path.exists(hrep):
            res = {"seed": seed, "mutation": label, "status": "error",
                   "error": "hyperdrc exit %s: %s" % (p.returncode, (p.stderr or "").strip()[-2000:]),
                   "signature": [["error", "hyperdrc"]]}
            _save_failure(out, seed, dru_text, krep, hrep, res)
            return res
        try:
            ours = bench.read_report(hrep)
            res = compare_rule_reports(kicad, ours)
        except (OSError, ValueError) as e:
            res = {"status": "error", "error": "compare: %s" % e, "signature": [["error", "compare"]]}
        res["seed"] = seed
        res["mutation"] = label
        if res["status"] != "ok":
            _save_failure(out, seed, dru_text, krep, hrep, res)
        return res
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def _save_failure(out, seed, dru_text, krep, hrep, res):
    dest = os.path.join(out, "seed-%d" % seed)
    write_case(dest, dru_text)
    for src, name in ((krep, "kicad.json"), (hrep, "hyperdrc.json")):
        if os.path.exists(src):
            shutil.copyfile(src, os.path.join(dest, name))
    with open(os.path.join(dest, "result.json"), "w", encoding="utf-8") as f:
        json.dump(res, f, indent=2, sort_keys=True)


def parse_seeds(text):
    """'0:200' (start:stop), '5' or '1,7,9'."""
    if ":" in text:
        a, b = text.split(":", 1)
        return list(range(int(a), int(b)))
    return [int(s) for s in text.split(",") if s.strip()]


def run(seeds, hyperdrc, cli, out, jobs=1, time_limit=None, runner=subprocess.run,
        clock=time.monotonic, log=None):
    """Check every seed in parallel. Returns a summary dictionary."""
    os.makedirs(out, exist_ok=True)
    started = datetime.now(timezone.utc).date().isoformat()
    start, rows, stopped = clock(), [], False
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        pending, it, seed_of = set(), iter(seeds), {}
        while True:
            while len(pending) < max(1, jobs) and not stopped:
                if time_limit is not None and clock() - start > time_limit:
                    stopped = True
                    break
                s = next(it, None)
                if s is None:
                    break
                f = pool.submit(check_seed, s, hyperdrc, cli, out, runner)
                seed_of[f] = s
                pending.add(f)
            if not pending:
                break
            done, pending = concurrent.futures.wait(pending, return_when=concurrent.futures.FIRST_COMPLETED)
            for f in done:
                try:
                    r = f.result()
                except Exception as e:  # noqa: BLE001 - report unexpected worker errors
                    r = {"seed": seed_of[f], "status": "error", "error": "%s: %s" % (type(e).__name__, e),
                         "signature": [["error", "rule_parity"]]}
                rows.append(r)
                if log and r["status"] != "ok":
                    log("rule seed %d (%s): %s %s" % (r["seed"], r.get("mutation"), r["status"], r.get("signature")))
    rows.sort(key=lambda r: r["seed"])
    counts = {}
    accepted = rejected = 0
    for r in rows:
        counts[r["status"]] = counts.get(r["status"], 0) + 1
        if r.get("kicad_accepted") is True:
            accepted += 1
        elif r.get("kicad_accepted") is False:
            rejected += 1
    failing = [r for r in rows if r["status"] != "ok"]
    return {
        "date": started,
        "seeds_asked": len(seeds),
        "seeds_run": len(rows),
        "accepted": accepted,
        "rejected": rejected,
        "stopped_by_time_limit": stopped,
        "seconds": round(clock() - start, 1),
        "counts": counts,
        "failures": failing,
    }


def summary_markdown(summary):
    lines = [
        "Rule-file parity against KiCad: %d of %d seeds run in %s s (%d accepted, %d rejected)%s." % (
            summary["seeds_run"], summary["seeds_asked"], summary["seconds"],
            summary["accepted"], summary["rejected"],
            " (stopped by the time limit)" if summary["stopped_by_time_limit"] else "",
        ),
        "",
        "| Outcome | Seeds |",
        "|---|---:|",
    ]
    for k in sorted(summary["counts"]):
        lines.append("| %s | %d |" % (k, summary["counts"][k]))
    if summary["failures"]:
        lines += ["", "| Seed | Mutation | Status | Signature |", "|---:|---|---|---|"]
        for f in summary["failures"][:50]:
            sig = ", ".join("%s %s" % tuple(s) for s in f.get("signature") or [])[:200]
            lines.append("| %d | %s | %s | %s |" % (
                f["seed"], f.get("mutation") or "-", f["status"], sig or (f.get("error") or "")[:120]))
        if len(summary["failures"]) > 50:
            lines += ["", "... and %d more." % (len(summary["failures"]) - 50)]
    return "\n".join(lines)


def main(argv=None, runner=subprocess.run):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("gen", help="write the rule file and board of a seed")
    g.add_argument("seed", type=int)
    g.add_argument("--out", required=True)
    r = sub.add_parser("run", help="check rule-file seeds with hyperdrc and kicad-cli")
    r.add_argument("--hyperdrc", required=True)
    r.add_argument("--seeds", default="0:200", help="nonnegative seeds as start:stop or comma list (default 0:200)")
    r.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    r.add_argument("--out", default="rule-parity-out", help="folder for failing seeds")
    r.add_argument("--json", help="write the summary JSON here")
    r.add_argument("--markdown", help="write the summary Markdown here")
    r.add_argument("--time-limit", type=float, help="stop starting seeds after this many seconds (and fail)")
    a = ap.parse_args(argv)
    if a.cmd == "gen":
        board = write_case(a.out, generate(a.seed))
        print(board)
        return 0
    cli = bench.find_kicad_cli()
    if not cli:
        ap.error("kicad-cli not found: put it on the PATH or set KICAD_CLI")
    try:
        seeds = parse_seeds(a.seeds)
    except ValueError as e:
        ap.error(str(e))
    if not seeds or any(n < 0 for n in seeds):
        ap.error("supply at least one seed, all nonnegative")
    summary = run(seeds, a.hyperdrc, cli, a.out, a.jobs, a.time_limit,
                  runner=runner, log=lambda m: print(m, file=sys.stderr))
    md = summary_markdown(summary)
    print(md)
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump(summary, f, indent=2, sort_keys=True)
    if a.markdown:
        with open(a.markdown, "w", encoding="utf-8") as f:
            f.write(md + "\n")
    if summary["stopped_by_time_limit"]:
        print("the time limit stopped the run after %d of %d seeds" % (summary["seeds_run"], summary["seeds_asked"]),
              file=sys.stderr)
        return 1
    return 1 if summary["failures"] else 0


if __name__ == "__main__":
    sys.exit(main())
