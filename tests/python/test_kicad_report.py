#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for the report in KiCad's JSON format: against KiCad's schema (tests/schemas) and with
the reader that tools/bench.py uses for KiCad's own reports. Also tests for the two helpers,
tests/python/json_schema.py and tests/kicad/check_report.py. Runs without KiCad. Set HD_BIN to
include the cases that run HyperDRC."""
import copy
import glob
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, "tools"), os.path.join(ROOT, "tests", "kicad"), os.path.join(ROOT, "tests", "python")]
import bench  # noqa: E402
import check_report  # noqa: E402
import json_schema  # noqa: E402
import kicad_version  # noqa: E402

HD_BIN = os.environ.get("HD_BIN")
SCHEMA = os.path.join(ROOT, "tests", "schemas", "drc.v1.json")
BOARDS = sorted(glob.glob(os.path.join(ROOT, "tests", "kicad", "*.kicad_pcb")))


def schema():
    with open(SCHEMA, encoding="utf-8") as f:
        return json.load(f)


def uuid(n):
    return "00000000-0000-4000-8000-%012d" % n


def finding(kind="clearance", ids=(1, 2), text="Clearance violation ( clearance 0.2000 mm; actual 0.1000 mm)", severity="error"):
    return {"type": kind, "severity": severity, "description": text,
            "items": [{"uuid": uuid(n), "description": "Track [N%d] on F.Cu" % n, "pos": {"x": float(n), "y": 0.5}} for n in ids]}


def report(*findings, source="b.kicad_pcb"):
    return {"$schema": "https://schemas.kicad.org/drc.v1.json", "coordinate_units": "mm", "date": "2026-12-24T01:02:03",
            "ignored_checks": [{"key": "creepage", "description": "Creepage violation"}],
            "included_severities": ["error", "warning", "exclusion"], "kicad_version": kicad_version.recorded(),
            "schematic_parity": [], "source": source, "unconnected_items": [], "violations": list(findings)}


class SchemaTests(unittest.TestCase):
    def test_copy_is_kicads(self):
        with open(SCHEMA, "rb") as f:
            digest = hashlib.sha256(f.read()).hexdigest()
        with open(os.path.join(ROOT, "tests", "schemas", "README.md"), encoding="utf-8") as f:
            readme = f.read()
        self.assertIn(digest, readme)
        self.assertIn("KiCad " + kicad_version.recorded(), readme)

    def test_version_is_the_recorded_one(self):
        with open(os.path.join(ROOT, "include", "hd", "kicad_report.hpp"), encoding="utf-8") as f:
            self.assertEqual(re.search(r'kKicadVersion = "([^"]+)"', f.read()).group(1), kicad_version.recorded())

    def test_checked_types_are_those_of_the_scope_map(self):
        # src/kicad_report.cpp lists the types that HyperDRC checks: the same as tools/kicad_types.json.
        with open(os.path.join(ROOT, "src", "kicad_report.cpp"), encoding="utf-8") as f:
            rows = re.findall(r'^(?:    |constexpr TypeInfo \w+ = )\{"(\w+)", "[^"]*"(?:, (true|false))?(?:, List::\w+)?\}', f.read(), re.M)
        with open(os.path.join(ROOT, "tools", "kicad_types.json"), encoding="utf-8") as f:
            types = json.load(f)["types"]
        self.assertEqual({k for k, _ in rows}, set(types))
        self.assertEqual({k for k, checked in rows if checked == "true"}, {k for k, v in types.items() if v["status"] == "checked"})

    def test_good(self):
        excluded = dict(finding(), excluded=True, comment="by hand")
        self.assertEqual(json_schema.errors(report(finding(), excluded), schema()), [])

    def test_bad(self):
        def wrong(change, expected):
            r = report(finding())
            change(r)
            found = json_schema.errors(r, schema())
            self.assertEqual(len(found), 1, found)
            self.assertIn(expected, found[0])
        wrong(lambda r: r.pop("date"), "date is missing")
        wrong(lambda r: r.update(date="24 December"), "is not a date and time")
        wrong(lambda r: r.update(complete=True), "complete is not allowed")
        wrong(lambda r: r.update(kicad_version="ten"), "does not match")
        wrong(lambda r: r.update(violations={}), "is not of type array")
        wrong(lambda r: r["violations"][0].update(severity="exclusion"), "is not one of")
        wrong(lambda r: r["violations"][0]["items"][1].update(uuid="7"), "$.violations[0].items[1].uuid")
        wrong(lambda r: r["violations"][0]["items"][0]["pos"].update(x=True), "is not of type number")
        wrong(lambda r: r["ignored_checks"][0].pop("key"), "key is missing")

    def test_refuses_what_it_does_not_know(self):
        for s, value in (({"minimum": 3}, 1), ({"$ref": "other.json#/a"}, 1), ({"type": "string", "format": "uri"}, "x")):
            with self.assertRaises(ValueError):
                json_schema.errors(value, s)


class CheckReportTests(unittest.TestCase):
    def test_clipped_silk_text(self):
        item = finding("silk_over_copper", (1,), "Clipped", "warning")
        text = ("** Found 1 DRC violations **\n[silk_over_copper]: Clipped\n    Local override; warning\n"
                "    @(1.0000 mm, 0.5000 mm): Track [N1] on F.Cu\n\n** Found 0 unconnected pads **")
        check_report.check_silk_text(report(item), text)
        for changed in ("", text.replace("warning", "error"), text.replace("0.5000", "0.5001")):
            with self.assertRaises(ValueError):
                check_report.check_silk_text(report(item), changed)
        with self.assertRaises(RuntimeError):
            bench.silk_text_report("hd", "b.kicad_pcb", lambda *a, **kw: subprocess.CompletedProcess([], 1))

    def test_text_limits(self):
        board = os.path.join(ROOT, "tests", "kicad", "text_copper.kicad_pcb")

        def run(cmd, input, **kwargs):
            self.assertIn("(gr_text", input)
            known = "--baseline" in cmd
            data = dict(counts={"clearance": 3}, removed={"clearance": 2},
                        violations=[dict(type="clearance", known=known)])
            with open(cmd[cmd.index("--report") + 1], "w", encoding="utf-8") as f:
                json.dump(data, f)
            summary = "0 new violations, 3 known in the baseline" if known else "3 violations (clearance: 3)"
            return subprocess.CompletedProcess(cmd, 3 if known else 2, summary, "")

        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "limited.json")
            reports = bench.limited_text_reports("hd", board, path, "baseline", run)
            with self.assertRaises(RuntimeError):
                bench.limited_text_reports("hd", board, path, "baseline", lambda *a, **kw: subprocess.CompletedProcess([], 1))
        kicad = report(*[finding("clearance") for _ in range(3)])
        check_report.check_limited_text(kicad, reports)
        for key in ("counts", "removed", "violations"):
            bad = copy.deepcopy(reports)
            bad[0][0][key].clear()
            with self.assertRaisesRegex(ValueError, "counts"):
                check_report.check_limited_text(kicad, bad)
        with self.assertRaisesRegex(ValueError, "summary"):
            check_report.check_limited_text(kicad, [(reports[0][0], "")])
        reports[1][0]["violations"][0]["known"] = False
        with self.assertRaisesRegex(ValueError, "baseline"):
            check_report.check_limited_text(kicad, reports)

    def test_surface_types_and_severities(self):
        def run(cmd, **kwargs):
            self.assertIn("--only", cmd)
            rows = results
            if "--baseline" in cmd:
                self.assertEqual(cmd[-1], "full.json")
                rows = [dict(row, baselineState=state) for row in results] * copies
            return subprocess.CompletedProcess(cmd, 2, json.dumps({"runs": [{"results": rows}]}))

        results = [{"ruleId": "silk_overlap", "level": "warning"}]
        kicad = report(finding("silk_overlap", severity="warning"), finding("track_width"))
        state, copies = "unchanged", 1
        check_report.check_surface("silk", "hd", kicad, "full.json", run)
        for state, copies in [("new", 1), ("unchanged", 0)]:
            with self.assertRaisesRegex(ValueError, "full report"):
                check_report.check_surface("silk", "hd", kicad, "full.json", run)
        results.append(results[0])
        with self.assertRaises(ValueError):
            check_report.check_surface("silk", "hd", kicad, "full.json", run)
        with self.assertRaises(RuntimeError):
            check_report.check_surface("silk", "hd", kicad, "full.json", lambda *a, **kw: subprocess.CompletedProcess([], 1, "", "bad"))

    def test_table(self):
        header = "rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n"
        row = '"r,x",N1,N2,3,3,-0.000000,F.Cu\n'
        data = report(finding("creepage", text="Creepage violation (rule 'r,x' creepage 3 mm; actual 3 mm)"))
        check_report.check_table(io.StringIO(header + row + "r,A,B,3,more than 4,more than 1,B.Cu\n"), data)
        for bad in ["", header, header + row.replace("-", ""), header + row.replace("-0", "-1")]:
            with self.assertRaises(ValueError):
                check_report.check_table(io.StringIO(bad), data)

    def same(self, kicad, ours):
        return check_report.differences(report(*kicad), report(*ours))

    def test_same(self):
        f = finding()
        moved = dict(f, description="Clearance violation ( clearance 0.2000 mm; actual 0.1001 mm)")
        self.assertEqual(self.same([f], [moved]), (1, []))
        self.assertTrue(check_report.differences(report(f), report(moved), exact=True)[1])
        # A pair can have one finding on each of two layers; an extra finding is bench.py's.
        self.assertEqual(self.same([f, f], [f, f, f]), (2, []))
        self.assertEqual(self.same([], [f]), (0, []))
        # Length, skew and via-count items come from KiCad's std::set<BOARD_CONNECTED_ITEM*>,
        # so their order depends on heap addresses; exact items still match in either order.
        for kind in ("length_out_of_range", "skew_out_of_range", "too_many_vias"):
            lf = dict(f, type=kind, description="Track length out of range (rule 'r' max length 5.0000 mm; actual 6.0000 mm)")
            self.assertEqual(self.same([lf], [dict(lf, items=lf["items"][::-1])]), (1, []))

    def test_uncoupled_witness_order_is_fixed_only_between_nets(self):
        f = finding(bench.UNCOUPLED)
        def reversed_items():
            return dict(f, items=f["items"][::-1])
        self.assertTrue(self.same([f], [reversed_items()])[1])
        f["items"][0]["description"] = "Track [D[0]+] on F.Cu"
        f["items"][1]["description"] = "Track [D[1]+] on F.Cu"
        self.assertTrue(self.same([f], [reversed_items()])[1])
        f["items"][1]["description"] = "Track [D[0]+] on B.Cu"
        self.assertEqual(self.same([f], [reversed_items()]), (1, []))
        moved = copy.deepcopy(reversed_items())
        moved["items"][0]["pos"]["x"] += 1
        self.assertTrue(self.same([f], [moved])[1])

    def test_different(self):
        f = finding()
        for change in (dict(severity="warning"), dict(description="Clearance violation (rule 'x' clearance 0.2000 mm; actual 0.1000 mm)"),
                       dict(items=f["items"][::-1])):
            n, diffs = self.same([f], [dict(f, **change)])
            self.assertEqual((n, len(diffs)), (1, 1), change)
        item = copy.deepcopy(f)
        item["items"][0]["pos"]["x"] = 9.0
        self.assertEqual(len(self.same([f], [item])[1]), 1)
        other = report(f)
        other["kicad_version"] = "10.0.8"
        self.assertIn("kicad_version", check_report.differences(report(f), other)[1][0])

    def test_leftover_item_mismatches_are_reported(self):
        # Footprint-zone item count mismatch on zones_intersect must not be silently skipped.
        zi_one = finding("zones_intersect", (1,), "Copper zones intersect (intersecting zones must have distinct priorities)")
        zi_two = finding("zones_intersect", (1, 2), "Copper zones intersect (intersecting zones must have distinct priorities)")
        zi_none = finding("zones_intersect", (), "Copper zones intersect (intersecting zones must have distinct priorities)")
        self.assertEqual((1, 1), (lambda r: (r[0], len(r[1])))(self.same([zi_one], [zi_two])))
        self.assertEqual((1, 1), (lambda r: (r[0], len(r[1])))(self.same([zi_none], [zi_two])))
        self.assertEqual(self.same([zi_none], [zi_none]), (1, []))
        # connection_width picks 2 of N witnesses from an unordered_set: match severity & description.
        cw_a = finding("connection_width", (1, 2),
                       "Copper connection too narrow (board setup constraints minimum connection width 0.2000 mm; actual 0.1200 mm) (B.Cu)")
        cw_b = finding("connection_width", (1, 3),
                       "Copper connection too narrow (board setup constraints minimum connection width 0.2000 mm; actual 0.1200 mm) (B.Cu)")
        self.assertEqual(self.same([cw_a], [cw_b]), (1, []))
        cw_bad = dict(cw_b, severity="warning")
        self.assertEqual((1, 1), (lambda r: (r[0], len(r[1])))(self.same([cw_a], [cw_bad])))

    def test_variable_witnesses(self):
        for kind in ("generic_error", "generic_warning", "unresolved_variable"):
            sheet = finding(kind, (), "message")
            text = finding(kind, (1,), "message")
            self.assertEqual(self.same([sheet, text], [text, sheet]), (2, []))
            count, diffs = self.same([sheet], [text])
            self.assertEqual((count, len(diffs)), (1, 1))

    def test_creepage_items_are_not_compared(self):
        a = finding("creepage", (1, 2), "Creepage violation (rule 'c' creepage 3.0000 mm; actual 1.0000 mm)")
        b = copy.deepcopy(a)
        a["items"][0]["description"] = "PCB text box '[V]' on F.Cu"
        b["items"][0]["description"] = "Segment [<no net>] on F.Cu"
        b["items"][0]["uuid"] = uuid(8)
        b["items"].reverse()
        self.assertEqual(self.same([a], [b]), (1, []))
        b["severity"] = "warning"
        self.assertEqual(len(self.same([a], [b])[1]), 1)

    def test_schematic_parity_differences(self):
        mf = {"type": "missing_footprint", "severity": "error", "description": "Missing footprint R3 (3k3)", "items": []}
        nc = finding("net_conflict", (1,), "Pad net (B) doesn't match net given by schematic (A)", severity="warning")
        kr = dict(report(), schematic_parity=[mf, nc])
        hr = dict(report(), schematic_parity=[mf, nc])
        self.assertEqual(check_report.differences(kr, hr), (2, []))
        wrapped = dict(report(), schematic_parity=[dict(mf, description="Missing footprint (Missing footprint R3 (3k3))"), nc])
        n, diffs = check_report.differences(kr, wrapped)
        self.assertEqual((n, len(diffs)), (2, 1))
        self.assertIn("missing_footprint:", diffs[0])

    def test_creepage_compares_the_whole_net(self):
        a = finding("creepage", (1, 2), "Creepage violation (rule 'c' creepage 3.0000 mm; actual 1.0000 mm)")
        a["items"][0]["description"] = "Track [DATA[0]/EN] on F.Cu"
        b = copy.deepcopy(a)
        b["items"][0]["description"] = "Pad 1 [DATA[0]/EN] of P1"
        self.assertEqual(self.same([a], [b]), (1, []))
        b["items"][0]["description"] = "Pad 1 [DATA[0]/CLK] of P1"
        self.assertEqual(self.same([a], [b]), (0, []))
        b["items"][0]["description"] = "Pad 1"
        rc, _, error = self.run_main(report(a), report(b))
        self.assertEqual(rc, 2)
        self.assertIn("net not understood", error)

    def run_main(self, kicad, ours, code=2, netlist=None):
        with tempfile.TemporaryDirectory() as tmp:
            if kicad is not None:
                with open(os.path.join(tmp, "b.kicad.json"), "w", encoding="utf-8") as f:
                    json.dump(kicad, f)
            if netlist is not None:
                with open(os.path.join(tmp, "b.net"), "w", encoding="utf-8") as f:
                    f.write(netlist)

            seen_cmd = []

            def runner(cmd, **_):
                seen_cmd[:] = cmd
                self.assertIn("--severity-all", cmd)
                if ours is not None:
                    with open(cmd[cmd.index("--creepage-table") + 1], "w", encoding="utf-8") as f:
                        f.write("rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n")
                    with open(cmd[cmd.index("--report") + 1], "w", encoding="utf-8") as f:
                        json.dump(ours, f)
                return subprocess.CompletedProcess(cmd, code, "", "no board")
            out, err = io.StringIO(), io.StringIO()
            with redirect_stdout(out), redirect_stderr(err):
                rc = check_report.main(["--hyperdrc", "hd", tmp, os.path.join(tmp, "b.kicad_pcb")], runner=runner)
            self._last_cmd = seen_cmd
            return rc, out.getvalue(), err.getvalue()

    def test_baseline_results(self):
        tip = dict(finding("copper_sliver", ()), excluded=True)
        ref = report(tip, tip)
        result = dict(ruleId="copper_sliver", level="error", suppressions=[{}], baselineState="unchanged")
        def check(*items):
            check_report.check_baseline(ref, {"runs": [{"results": list(items)}]})
        check(result, result)
        for changed in (dict(level="warning"), dict(suppressions=[]), dict(baselineState="new"), dict(ruleId="other")):
            with self.assertRaises(ValueError):
                check(result, dict(result, **changed))
        with self.assertRaises(ValueError):
            check(result)
        with self.assertRaises(ValueError):
            check({})

    def test_main(self):
        good = report(finding())
        self.assertEqual(self.run_main(good, good)[:2], (0, "check_report: 1 findings on 1 boards, 0 differences\n"))
        rc, out, _ = self.run_main(good, report(finding(severity="warning")))
        self.assertEqual(rc, 1)
        self.assertIn("b: clearance:", out)
        rc, _, err = self.run_main(good, dict(good, complete=True))
        self.assertEqual(rc, 2)
        self.assertIn("complete is not allowed", err)
        for partial in [dict(good, included_severities=["error", "warning"]), dict(good, source="other.kicad_pcb")]:
            for left, right in [(partial, good), (good, partial)]:
                rc, _, err = self.run_main(left, right)
                self.assertEqual(rc, 2)
                self.assertIn("complete KiCad DRC header", err)
        # Nothing to compare is not a pass.
        self.assertEqual(self.run_main(report(), report())[0], 2)
        self.assertEqual(self.run_main(None, good)[0], 2)
        self.assertEqual(self.run_main(good, None)[0], 2)
        self.assertIn("exit 1: no board", self.run_main(good, good, code=1)[2])
        self.assertEqual(self.run_main(dict(good, kicad_version="10.0.8"), good)[0], 2)
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            check_report.main(["--hyperdrc", "hd", "reports"])
        # Schematic parity reports forward the companion .net file and fail closed if it is missing.
        mf = {"type": "missing_footprint", "severity": "error", "description": "Missing footprint R3 (3k3)", "items": []}
        parity = dict(report(), schematic_parity=[mf])
        rc, out, _ = self.run_main(parity, parity, netlist="(export)")
        self.assertEqual((rc, out), (0, "check_report: 1 findings on 1 boards, 0 differences\n"))
        self.assertIn("--netlist", self._last_cmd)
        rc, _, err = self.run_main(parity, parity, netlist=None)
        self.assertEqual(rc, 2)
        self.assertIn("missing netlist", err)


@unittest.skipUnless(HD_BIN, "HD_BIN not set")
class HyperdrcReportTests(unittest.TestCase):
    def make(self, board, fmt="kicad-json", extra=()):
        p = subprocess.run([HD_BIN, "--input", board, "--format", fmt, "--report", "-", "-q"] + list(extra),
                           capture_output=True, encoding="utf-8")
        self.assertIn(p.returncode, (0, 2, 3), p.stderr)
        return p.stdout

    def test_agrees_with_the_schema(self):
        found = 0
        for board in BOARDS:
            data = json.loads(self.make(board))
            self.assertEqual(json_schema.errors(data, schema()), [], board)
            found += len(data["violations"])
        self.assertGreater(found, 100)

    def test_bench_reads_it_as_kicads(self):
        board = os.path.join(ROOT, "tests", "kicad", "custom_rules.kicad_pcb")
        with open(board, encoding="utf-8") as f:
            scope = bench.checked_uuids(f.read())
        with tempfile.TemporaryDirectory() as tmp:
            paths = {fmt: os.path.join(tmp, fmt) for fmt in ("json", "kicad-json")}
            for fmt, path in paths.items():
                with open(path, "w", encoding="utf-8") as f:
                    f.write(self.make(board, fmt))
            as_kicad = bench.kicad_findings(bench.read_report(paths["kicad-json"]), scope)
            own = bench.hyperdrc_findings(bench.read_report(paths["json"]))
            self.assertTrue(own)
            self.assertEqual(as_kicad, {f for f in own if f[0] != "creepage"})
            # The strict reader wants all severities. The default has no exclusions, as KiCad's.
            with self.assertRaisesRegex(ValueError, "all severities"):
                bench.read_report(paths["kicad-json"], kicad_board=board)
            with open(paths["kicad-json"], "w", encoding="utf-8") as f:
                f.write(self.make(board, extra=["--severity-all"]))
            full = bench.read_report(paths["kicad-json"], kicad_board=board)
            self.assertEqual(bench.kicad_findings(full, scope), as_kicad)

    def test_severity_selection(self):
        board = os.path.join(ROOT, "tests", "kicad", "severities.kicad_pcb")
        for flag, selected in [("error", ["error"]), ("warning", ["warning"]), ("exclusions", ["exclusion"]),
                               ("all", ["error", "warning", "exclusion"])]:
            data = json.loads(self.make(board, extra=["--severity-" + flag]))
            self.assertEqual(data["included_severities"], selected)
            self.assertCountEqual(["exclusion" if f.get("excluded") else f["severity"]
                                   for f in data["violations"]], selected)
            text = self.make(board, "kicad-report", ["--severity-" + flag])
            self.assertIn("** Found %d DRC violations **" % len(selected), text)
            self.assertEqual("(excluded)" in text, "exclusion" in selected)

    def test_baseline_comparison(self):
        with tempfile.TemporaryDirectory() as tmp:
            boards = []
            for name in bench.BASELINE_BOARDS:
                board = os.path.join(ROOT, "tests", "kicad", name + ".kicad_pcb")
                boards.append(board)
                bench.run_hyperdrc(HD_BIN, board, os.path.join(tmp, name + ".hyperdrc.json"))
                data = self.make(board, extra=["--severity-all", "--all-track-errors", "--creepage-kicad"])
                with open(os.path.join(tmp, name + ".kicad.json"), "w", encoding="utf-8") as f:
                    f.write(data)
            args = ["--hyperdrc", HD_BIN, tmp] + boards
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                self.assertEqual(check_report.main(args), 0)
                os.remove(os.path.join(tmp, bench.BASELINE_BOARDS[0] + ".hyperdrc.json"))
                self.assertEqual(check_report.main(args), 2)

    def test_hole_clearance_item_order(self):
        # KiCad 10.0.9 names copper first. Check the pad pair, the slot and
        # both via pairs from the layer-specific rules against its reports.
        for name, expected in [("exclusion_pads", ["000000000146"]), ("creep_slot_sides", ["39628efe7bf7"]),
                               ("layer_severity", ["2577fc33a8b6", "91cf6813ab61"])]:
            board = os.path.join(ROOT, "tests", "kicad", name + ".kicad_pcb")
            data = json.loads(self.make(board, extra=["--severity-all", "--all-track-errors", "--creepage-kicad"]))
            first = [v["items"][0]["uuid"][-12:] for v in data["violations"] if v["type"] == "hole_clearance"]
            for uuid_tail in expected:
                self.assertIn(uuid_tail, first, name)

    def test_any_thread_count(self):
        def undated(text):
            return re.sub(r'("date": |Created on )\S+', "", text)
        board = os.path.join(ROOT, "tests", "kicad", "custom_rules.kicad_pcb")
        for fmt in ("kicad-json", "kicad-report"):
            one, two, eight = (undated(self.make(board, fmt, ["--threads", n])) for n in ("1", "2", "8"))
            self.assertEqual(one, two)
            self.assertEqual(one, eight)


if __name__ == "__main__":
    unittest.main()
