#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Validate the HyperDRC JSON Schemas, tools/check_schema.py, and all fixture board reports."""
import contextlib
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import bench  # noqa: E402
import check_schema  # noqa: E402

try:
    import jsonschema  # noqa: F401
    HAS_JSONSCHEMA = True
except ImportError:
    HAS_JSONSCHEMA = False

BIN = os.environ.get("HD_BIN")


def cpp_violation_types():
    """Extract all vt::k* string constants from include/hd/drc.hpp."""
    text = (ROOT / "include" / "hd" / "drc.hpp").read_text(encoding="utf-8")
    return set(re.findall(r'inline constexpr const char\* k\w+\s*=\s*"([^"]+)"', text))


class SchemaStructureTests(unittest.TestCase):
    def test_schemas_load_and_have_ids(self):
        schemas = check_schema.load_schemas()
        self.assertEqual(set(schemas), set(check_schema.ALL_SCHEMAS))
        for name, schema in schemas.items():
            self.assertEqual(schema.get("$schema"), "https://json-schema.org/draft/2020-12/schema", name)
            self.assertTrue(schema.get("$id", "").endswith("/" + name), name)

    def test_violation_types_match_cpp_and_bench(self):
        report_schema = check_schema.load_schemas()[check_schema.REPORT_SCHEMA]
        schema_types = set(report_schema["$defs"]["violation_type"]["enum"])
        self.assertEqual(schema_types, cpp_violation_types())
        self.assertEqual(schema_types, set(bench.TYPES))

    def test_protocol_doc_mentions_all_ops_and_error_codes(self):
        doc = (ROOT / "docs" / "PROTOCOL.md").read_text(encoding="utf-8")
        for token in ("hello", "check", "check_text", "quit", "handshake_required", "unsupported_version",
                      "invalid_request", "unknown_op", "check_failed", "65,536",
                      "report.schema.json", "serve-request.schema.json", "serve-reply.schema.json"):
            self.assertIn(token, doc)


@unittest.skipUnless(HAS_JSONSCHEMA, "jsonschema is not installed")
class SchemaValidationTests(unittest.TestCase):
    def test_request_schema_valid_and_invalid(self):
        for msg in (
            {"op": "hello", "version": 1},
            {"op": "check", "input": "board.kicad_pcb"},
            {"op": "check_text", "bytes": 1, "project": None, "rules": None},
            {"op": "check_text", "bytes": 268435456, "project": "a.kicad_pro", "rules": "a.kicad_dru"},
            {"op": "quit"},
        ):
            self.assertEqual(check_schema.validate_instance(msg, check_schema.REQUEST_SCHEMA), [], msg)

        for bad in (
            {},
            {"op": "hello"},
            {"op": "hello", "version": 2},
            {"op": "hello", "version": "1"},
            {"op": "hello", "version": True},
            {"op": "hello", "version": 1, "extra": 0},
            {"op": "check"},
            {"op": "check", "input": ""},
            {"op": "check", "input": "a\x00b"},
            {"op": "check", "input": "a", "extra": 0},
            {"op": "check_text", "bytes": 0, "project": None, "rules": None},
            {"op": "check_text", "bytes": 268435457, "project": None, "rules": None},
            {"op": "check_text", "bytes": 4, "project": None},
            {"op": "check_text", "bytes": 4, "project": "", "rules": None},
            {"op": "check_text", "bytes": 4, "project": None, "rules": "a\x00b"},
            {"op": "quit", "extra": 0},
            {"op": "unknown"},
            [],
        ):
            self.assertTrue(check_schema.validate_instance(bad, check_schema.REQUEST_SCHEMA), bad)

    def test_reply_schema_valid_and_invalid(self):
        for msg in (
            {"ok": True, "op": "hello", "version": 1, "hyperdrc_version": "0.1.0"},
            {"ok": True, "op": "check_text", "ready": True, "bytes": 268435456},
            {"ok": True, "op": "quit"},
            {"ok": False, "op": "hello", "exit_code": 1, "code": "unsupported_version",
             "error": "unsupported", "supported_versions": [1]},
            {"ok": False, "exit_code": 1, "code": "handshake_required", "error": "send hello first"},
            {"ok": False, "op": "check", "exit_code": 1, "code": "check_failed", "error": "missing"},
            {"ok": False, "exit_code": 1, "code": "unknown_op", "error": "unknown"},
        ):
            self.assertEqual(check_schema.validate_instance(msg, check_schema.REPLY_SCHEMA), [], msg)

        for bad in (
            {},
            {"ok": True, "op": "hello", "version": 2, "hyperdrc_version": "0.1.0"},
            {"ok": True, "op": "check_text", "ready": False, "bytes": 1},
            {"ok": True, "op": "check_text", "ready": True, "bytes": 268435457},
            {"ok": True, "op": "check_text", "ready": True},
            {"ok": True, "op": "quit", "extra": 1},
            {"ok": False, "exit_code": 1, "code": "unsupported_version", "error": "missing versions"},
            {"ok": False, "exit_code": 0, "code": "invalid_request", "error": "bad exit"},
            {"ok": False, "exit_code": 1, "code": "bogus_code", "error": "bad code"},
            {"ok": False, "exit_code": 1, "code": "invalid_request", "error": ""},
        ):
            self.assertTrue(check_schema.validate_instance(bad, check_schema.REPLY_SCHEMA), bad)

    def test_cli_tool_errors_and_report_files(self):
        with self.assertRaises(SystemExit) as cm:
            with contextlib.redirect_stderr(io.StringIO()):
                check_schema.main([])
        self.assertEqual(cm.exception.code, 2)

        with self.assertRaises(SystemExit) as cm:
            with contextlib.redirect_stderr(io.StringIO()):
                check_schema.main(["board.kicad_pcb"])
        self.assertEqual(cm.exception.code, 2)

        with tempfile.TemporaryDirectory() as tmp:
            bad_report = Path(tmp) / "bad.json"
            bad_report.write_text('{"units":"inch"}', encoding="utf-8")
            broken_report = Path(tmp) / "broken.json"
            broken_report.write_text("{", encoding="utf-8")
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                rc = check_schema.main(["--report", str(bad_report), "--report", str(broken_report)])
            self.assertEqual(rc, 1)
            self.assertIn("bad.json", err.getvalue())
            self.assertIn("broken.json", err.getvalue())

            # Failing binary, invalid JSON stdout, and schema-violating stdout paths in check_boards.
            def fake_run(rc, stdout="", stderr=""):
                return mock.Mock(returncode=rc, stdout=stdout, stderr=stderr)

            with mock.patch.object(check_schema.subprocess, "run", return_value=fake_run(1, "", "boom")):
                fail_problems = check_schema.check_boards("fake", ["dummy.kicad_pcb"])
            self.assertEqual(len(fail_problems), 1)
            self.assertIn("hyperdrc failed", fail_problems[0])

            with mock.patch.object(check_schema.subprocess, "run", return_value=fake_run(0, "not json")):
                bad_json_problems = check_schema.check_boards("fake", ["dummy.kicad_pcb"])
            self.assertEqual(len(bad_json_problems), 1)
            self.assertIn("invalid JSON", bad_json_problems[0])

            with mock.patch.object(check_schema.subprocess, "run", return_value=fake_run(0, "{}")):
                schema_problems = check_schema.check_boards("fake", ["dummy.kicad_pcb"])
            self.assertTrue(schema_problems)

    @unittest.skipUnless(BIN, "HD_BIN is not set")
    def test_only_missing_profiles_have_no_board_item(self):
        board = ROOT / "tests" / "kicad" / "tuning.kicad_pcb"
        proc = subprocess.run([BIN, "--input", str(board), "--report", "-", "--threads", "1"],
                              capture_output=True, text=True, check=False)
        self.assertEqual(proc.returncode, 2, proc.stderr)
        report = json.loads(proc.stdout)
        validator = check_schema.make_validator(check_schema.REPORT_SCHEMA)
        self.assertTrue(validator.is_valid(report))
        self.assertEqual(report["stats"].pop("copper_graphics_not_checked"), 0)
        self.assertTrue(validator.is_valid(report))
        report["stats"]["copper_graphics_not_checked"] = -1
        self.assertFalse(validator.is_valid(report))
        report["stats"]["copper_graphics_not_checked"] = 1
        self.assertTrue(validator.is_valid(report))
        self.assertEqual(report["stats"].pop("annular_widths_unchecked"), 0)
        self.assertTrue(validator.is_valid(report))  # Reports before the combined pad check.
        report["stats"]["annular_widths_unchecked"] = -1
        self.assertFalse(validator.is_valid(report))
        report["stats"]["annular_widths_unchecked"] = 0
        missing = next(v for v in report["violations"] if v["type"] == "missing_tuning_profile")
        track = next(v for v in report["violations"] if v["type"] == "track_width")
        self.assertEqual(missing["items"], [])
        missing["items"] = track["items"]
        self.assertFalse(validator.is_valid(report))
        missing["items"] = []
        track["items"] = []
        self.assertFalse(validator.is_valid(report))

    @unittest.skipUnless(BIN, "HD_BIN is not set")
    def test_all_fixture_boards_validate_against_report_schema(self):
        boards = sorted(str(p) for p in (ROOT / "tests" / "kicad").glob("*.kicad_pcb"))
        self.assertGreater(len(boards), 50)
        out = io.StringIO()
        err = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = check_schema.main(["--hyperdrc", BIN, "--timing", "--creepage-kicad", *boards])
        self.assertEqual(rc, 0, err.getvalue())
        self.assertIn("Validated %d report(s)" % len(boards), out.getvalue())

        # Also validate a board without --timing / --creepage-kicad, and a report saved via --report.
        out_plain = io.StringIO()
        with contextlib.redirect_stdout(out_plain):
            self.assertEqual(check_schema.main(["--hyperdrc", BIN, boards[0]]), 0)
        self.assertIn("Validated 1 report(s)", out_plain.getvalue())

        with tempfile.TemporaryDirectory() as tmp:
            rep = Path(tmp) / "rep.json"
            proc = subprocess.run([BIN, "--input", boards[0], "--report", str(rep), "--threads", "1"],
                                  capture_output=True, text=True, check=False)
            self.assertIn(proc.returncode, (0, 2, 3), proc.stderr)
            out2 = io.StringIO()
            with contextlib.redirect_stdout(out2):
                self.assertEqual(check_schema.main(["--report", str(rep)]), 0)
            self.assertIn("Validated 1 report(s)", out2.getvalue())

    def test_batch3_exclusion_and_checks_fields_validate_against_report_schema(self):
        base_report = {
            "hyperdrc_version": "0.1.0",
            "source": "severity_exclusion.kicad_pcb",
            "file_version": "20241229",
            "units": "mm",
            "complete": True,
            "seconds": 0.001,
            "threads": 1,
            "stats": {
                "track_items": 2,
                "vias": 0,
                "track_joints_unchecked": 0,
                "net_lengths_unchecked": 0,
                "pair_gaps_unchecked": 0,
                "pair_lengths_unchecked": 0,
                "track_lengths_unchecked": 0,
                "outline_items": 0,
                "shapes": 2,
                "pairs_tested": 1,
                "footprints": 0,
                "pads": 0,
                "zones": 0,
                "zones_not_checked": 0,
                "creepage_pairs": 0,
                "creepage_searches": 0,
            },
            "rules": {
                "clearance": 0.2,
                "min_clearance": 0.2,
                "min_track_width": 0.2,
                "min_via_diameter": 0.0,
                "min_drill": 0.0,
                "min_annular": 0.0,
                "hole_to_hole": 0.25,
                "hole_clearance": 0.25,
                "edge_clearance": 0.5,
            },
            "custom_rules": {
                "file": "severity_exclusion.kicad_dru",
                "complete": True,
                "errors": [],
                "rules": [
                    {"name": "accept", "line": 2, "status": "applied", "severity": "exclusion", "why": []},
                ],
            },
            "checks": {
                "checked": ["clearance", "track_width"],
                "not_checked": ["unconnected_items"],
            },
            "counts": {},
            "max_per_type": 100,
            "removed": {"clearance": 1},
            "baseline": {"file": "base.json", "new": 0, "known": 1},
            "exclusions": {"in_project": 2, "excluded": 1, "unconfirmed": 1},
            "included_severities": ["error", "warning", "exclusion"],
            "severity_counts": {"error": 1, "warning": 0, "exclusion": 1},
            "notes": [],
            "violations": [
                {
                    "type": "clearance",
                    "severity": "exclusion",
                    "known": False,
                    "excluded": True,
                    "comment": "accepted clearance",
                    "actual": 0.15,
                    "gap": 0.15,
                    "required": 0.2,
                    "layer": "F.Cu",
                    "pos": [1.0, 2.0],
                    "rule": "accept",
                    "description": "clearance: 0.15 mm < 0.20 mm",
                    "items": [{"kind": "track", "net": "X1", "layer": "F.Cu", "uuid": "u1", "line": 10}],
                },
                {
                    "type": "items_not_allowed",
                    "severity": "error",
                    "exclusion_unconfirmed": True,
                    "exclusion_rule_index": 0,
                    "actual": 0.0,
                    "gap": 0.0,
                    "required": 0.0,
                    "layer": "F.Cu",
                    "pos": [3.0, 4.0],
                    "rule": "",
                    "rule_index": 0,
                    "description": "items_not_allowed: barred by accept",
                    "items": [{"kind": "zone", "net": "X1", "layer": "F.Cu", "uuid": "z1", "line": 20}],
                },
                {
                    "type": "missing_tuning_profile",
                    "severity": "error",
                    "actual": 0.0,
                    "gap": 0.0,
                    "required": 0.0,
                    "layer": "",
                    "pos": [0.0, 0.0],
                    "rule": "Missing tuning profile (Net Class: A, Tuning Profile: P)",
                    "description": "missing_tuning_profile: Missing tuning profile",
                    "net_class": "A",
                    "tuning_profile": "P",
                    "items": [],
                },
            ],
        }
        self.assertEqual(check_schema.validate_instance(base_report, check_schema.REPORT_SCHEMA), [])
        for exit_code in (0, 2, 3, 5):
            reply = {"ok": True, "op": "check", "exit_code": exit_code, "report": base_report}
            self.assertEqual(check_schema.validate_instance(reply, check_schema.REPLY_SCHEMA), [])
        bad_exit = {"ok": True, "op": "check", "exit_code": 4, "report": base_report}
        self.assertTrue(check_schema.validate_instance(bad_exit, check_schema.REPLY_SCHEMA))

        # Reject invalid types / unknown values in the new optional Batch 3 fields.
        for mutate in (
            lambda r: r["exclusions"].update({"excluded": -1}),
            lambda r: r["exclusions"].pop("unconfirmed"),
            lambda r: r["checks"]["checked"].append("bogus_type"),
            lambda r: r["custom_rules"]["rules"][0].update({"severity": "bogus"}),
            lambda r: r["violations"][1].update({"exclusion_rule_index": -1}),
            lambda r: r["violations"][1].update({"rule_index": -1}),
            lambda r: r["stats"].update({"pair_gaps_unchecked": -1}),
            lambda r: r["stats"].update({"pair_lengths_unchecked": -1}),
            lambda r: r["violations"][0].update({"excluded": "yes"}),
            lambda r: r["severity_counts"].update({"bogus": 1}),
            lambda r: r.update({"max_per_type": -1}),
        ):
            bad = json.loads(json.dumps(base_report))
            mutate(bad)
            self.assertTrue(check_schema.validate_instance(bad, check_schema.REPORT_SCHEMA))

        # Validate Batch 4/5 optional fields (partly applied rules, message, kicad_unnamed,
        # board/disabled item kinds, missing_footprint empty items, new stats and timing keys).
        b5_report = json.loads(json.dumps(base_report))
        b5_report["max_per_type"] = 0
        b5_report["stats"].update({
            "parity_unchecked": 1,
            "pads_not_checked": 2,
            "net_ties_not_checked": 1,
            "courtyards_not_checked": 1,
        })
        b5_report["custom_rules"]["rules"].append(
            {"name": "assert_rule", "line": 4, "status": "partly applied", "why": ["unread items"]}
        )
        b5_report["violations"].extend([
            {
                "type": "missing_footprint",
                "severity": "error",
                "actual": 0.0,
                "gap": 0.0,
                "required": 0.0,
                "layer": "",
                "pos": [0.0, 0.0],
                "rule": "",
                "description": "missing_footprint: R99",
                "message": "R99",
                "items": [],
            },
            {
                "type": "invalid_outline",
                "severity": "error",
                "actual": 0.0,
                "gap": 0.0,
                "required": 0.0,
                "layer": "Edge.Cuts",
                "pos": [0.0, 0.0],
                "rule": "",
                "description": "invalid_outline: (no edges found on Edge.Cuts layer)",
                "items": [{"kind": "board", "net": "", "layer": "", "uuid": "", "line": 0}],
            },
            {
                "type": "item_on_disabled_layer",
                "severity": "error",
                "actual": 0.0,
                "gap": 0.0,
                "required": 0.0,
                "layer": "In1.Cu",
                "pos": [1.0, 1.0],
                "rule": "",
                "description": "item_on_disabled_layer: In1.Cu",
                "items": [{"kind": "table_cell", "net": "", "layer": "In1.Cu", "uuid": "c1", "line": 30, "kicad_unnamed": True}],
            },
        ])
        self.assertEqual(check_schema.validate_instance(b5_report, check_schema.REPORT_SCHEMA), [])


if __name__ == "__main__":
    unittest.main()
