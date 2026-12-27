#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Compares HyperDRC's SARIF reports of all the boards in tests/kicad with the SARIF 2.1.0 schema
of OASIS (tests/sarif), and with HyperDRC's JSON reports. Needs HD_BIN and the Python package
jsonschema: without one of them the test is skipped. The coverage job of CI has both."""
import copy
import glob
import json
import os
import subprocess
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor

try:
    import jsonschema
except ImportError:
    jsonschema = None

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCHEMA = os.path.join(ROOT, "tests", "sarif", "sarif-schema-2.1.0.json")
HD_BIN = os.path.abspath(os.environ["HD_BIN"]) if os.environ.get("HD_BIN") else None


def report(board, *options):
    """(exit code, the report's text) of one board, run in its folder."""
    p = subprocess.run([HD_BIN, "--input", os.path.basename(board), "--report", "-", *options],
                       capture_output=True, cwd=os.path.dirname(board))
    return p.returncode, p.stdout.decode("utf-8")


def check_locations(case, places, items, board):
    """Compare SARIF locations with JSON items: line > 0 emits region.startLine, line == 0 omits region."""
    if not items:
        case.assertEqual(places, [{"physicalLocation": {"artifactLocation": {
            "uri": os.path.basename(board), "uriBaseId": "%SRCROOT%"}}}])
        return
    case.assertEqual(len(places), len(items))
    for p, i in zip(places, items):
        loc = p["physicalLocation"]
        if i["line"] > 0:
            case.assertIn("region", loc)
        else:
            case.assertNotIn("region", loc)
    case.assertEqual([(p["properties"]["uuid"], p["physicalLocation"].get("region", {}).get("startLine", 0)) for p in places],
                     [(i["uuid"], i["line"]) for i in items])


class SarifLocationTests(unittest.TestCase):
    def test_locations_handle_items_with_and_without_source_line(self):
        board_loc = {"physicalLocation": {"artifactLocation": {"uri": "outline_none.kicad_pcb", "uriBaseId": "%SRCROOT%"}},
                     "properties": {"uuid": ""}}
        line_loc = {"physicalLocation": {"artifactLocation": {"uri": "outline_none.kicad_pcb", "uriBaseId": "%SRCROOT%"},
                                         "region": {"startLine": 42}},
                    "properties": {"uuid": "u1"}}
        check_locations(self, [board_loc], [{"uuid": "", "line": 0}], "outline_none.kicad_pcb")
        check_locations(self, [board_loc, line_loc], [{"uuid": "", "line": 0}, {"uuid": "u1", "line": 42}], "outline_none.kicad_pcb")
        check_locations(self, [{"physicalLocation": {"artifactLocation": {"uri": "b.kicad_pcb", "uriBaseId": "%SRCROOT%"}}}],
                        [], "b.kicad_pcb")
        with self.assertRaises(AssertionError):
            check_locations(self, [line_loc], [{"uuid": "u1", "line": 0}], "outline_none.kicad_pcb")
        with self.assertRaises(AssertionError):
            check_locations(self, [board_loc], [{"uuid": "", "line": 5}], "outline_none.kicad_pcb")
        with self.assertRaises(AssertionError):
            check_locations(self, [line_loc], [{"uuid": "u1", "line": 43}], "outline_none.kicad_pcb")


@unittest.skipUnless(HD_BIN and jsonschema, "HD_BIN and jsonschema needed")
class SarifTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with open(SCHEMA, encoding="utf-8") as f:
            schema = json.load(f)
        kind = jsonschema.validators.validator_for(schema)
        kind.check_schema(schema)
        cls.validator = kind(schema, format_checker=kind.FORMAT_CHECKER)

        def both(board):
            return board, report(board, "--format", "sarif"), report(board)
        with ThreadPoolExecutor(2) as pool:
            cls.reports = list(pool.map(both, sorted(glob.glob(os.path.join(ROOT, "tests", "kicad", "*.kicad_pcb")))))

    def errors(self, log):
        return ["%s: %s" % (e.json_path, e.message[:200]) for e in self.validator.iter_errors(log)]

    def test_every_report_agrees_with_the_schema(self):
        self.assertGreater(len(self.reports), 50)
        for board, (_, text), _ in self.reports:
            with self.subTest(board=os.path.basename(board)):
                self.assertEqual(self.errors(json.loads(text)), [])

    def test_the_schema_finds_errors(self):
        # The test above proves nothing if the validator accepts everything.
        log = next(log for log in (json.loads(s[1]) for _, s, _ in self.reports) if log["runs"][0]["results"])
        for change in (lambda run: run.pop("tool"), lambda run: run["results"][0].pop("message"),
                       lambda run: run["results"][0].update(level="exclusion"), lambda run: run["results"][0].update(extra=1)):
            bad = copy.deepcopy(log)
            change(bad["runs"][0])
            self.assertNotEqual(self.errors(bad), [])

    def test_the_results_are_the_findings_of_the_json_report(self):
        found = excluded = 0
        for board, (rc, text), (json_rc, json_text) in self.reports:
            with self.subTest(board=os.path.basename(board)):
                run, ours = json.loads(text)["runs"][0], json.loads(json_text)
                self.assertEqual(rc, json_rc)
                self.assertEqual(run["invocations"][0]["executionSuccessful"], ours["complete"])
                notes = [n for n in run["invocations"][0]["toolExecutionNotifications"] if n["level"] == "note"]
                self.assertEqual([self.plain(n) for n in notes], ours["notes"])
                self.assertEqual(len(run["results"]), len(ours["violations"]))
                prints = [r["partialFingerprints"]["primaryLocationLineHash"] for r in run["results"]]
                self.assertEqual(len(set(prints)), len(prints))
                for r, v in zip(run["results"], ours["violations"]):
                    self.assertEqual((r["ruleId"], r["properties"]["rule"], r["properties"]["layer"], r["properties"]["pos"]),
                                     (v["type"], v["rule"], v["layer"], v["pos"]))
                    self.assertEqual(self.plain(r), v["description"])
                    self.assertEqual(r["level"], v["severity"])
                    self.assertEqual([s.get("justification", "") for s in r.get("suppressions", [])],
                                     [v["comment"]] if v.get("excluded") else [])
                    self.assertEqual(r["properties"].get("rule_index"), v.get("rule_index"))
                    self.assertEqual(r["properties"].get("exclusion_unconfirmed"), v.get("exclusion_unconfirmed"))
                    self.assertNotIn("baselineState", r)
                    excluded += bool(v.get("comment"))
                    places = r["locations"] + r.get("relatedLocations", [])
                    if v["type"] == "missing_tuning_profile":
                        self.assertEqual(v["items"], [])
                    check_locations(self, places, v["items"], board)
                    if not v["items"]:
                        continue
                    found += 1
        self.assertGreater(found, 400)
        self.assertGreater(excluded, 3)  # with a comment

    def test_a_baseline_gives_each_result_a_state(self):
        board = os.path.join(ROOT, "tests", "kicad", "exclusions.kicad_pcb")
        ours = json.loads(report(board)[1])
        first = ours["violations"].pop(0)
        with tempfile.TemporaryDirectory() as tmp:
            baseline = os.path.join(tmp, "baseline.json")
            with open(baseline, "w", encoding="utf-8") as f:
                json.dump(ours, f)
            log = json.loads(report(board, "--format", "sarif", "--baseline", baseline)[1])
        self.assertEqual(self.errors(log), [])
        states = [r["baselineState"] for r in log["runs"][0]["results"]]
        self.assertEqual(states, ["new"] + ["unchanged"] * len(ours["violations"]))
        self.assertEqual(log["runs"][0]["results"][0]["ruleId"], first["type"])

    @staticmethod
    def plain(owner):
        """The text of a message as a SARIF reader shows it."""
        return owner["message"]["text"].replace("{{", "{").replace("}}", "}")


if __name__ == "__main__":
    unittest.main()
