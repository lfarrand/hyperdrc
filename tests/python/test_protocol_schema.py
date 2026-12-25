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
        for token in ("hello", "check", "quit", "handshake_required", "unsupported_version",
                      "invalid_request", "unknown_op", "check_failed", "65,536",
                      "report.schema.json", "serve-request.schema.json", "serve-reply.schema.json"):
            self.assertIn(token, doc)


@unittest.skipUnless(HAS_JSONSCHEMA, "jsonschema is not installed")
class SchemaValidationTests(unittest.TestCase):
    def test_request_schema_valid_and_invalid(self):
        for msg in (
            {"op": "hello", "version": 1},
            {"op": "check", "input": "board.kicad_pcb"},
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
            {"op": "quit", "extra": 0},
            {"op": "unknown"},
            [],
        ):
            self.assertTrue(check_schema.validate_instance(bad, check_schema.REQUEST_SCHEMA), bad)

    def test_reply_schema_valid_and_invalid(self):
        for msg in (
            {"ok": True, "op": "hello", "version": 1, "hyperdrc_version": "0.1.0"},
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


if __name__ == "__main__":
    unittest.main()
