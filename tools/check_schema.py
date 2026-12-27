#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Validate HyperDRC reports and serve protocol messages against the JSON Schemas.

  python3 tools/check_schema.py --hyperdrc build/hyperdrc tests/kicad/*.kicad_pcb
  python3 tools/check_schema.py --report path/to/report.json
"""
import argparse
import json
import subprocess
import sys
from pathlib import Path

SCHEMA_DIR = Path(__file__).resolve().parent.parent / "docs" / "schema"
REPORT_SCHEMA = "report.schema.json"
REQUEST_SCHEMA = "serve-request.schema.json"
REPLY_SCHEMA = "serve-reply.schema.json"
ALL_SCHEMAS = (REPORT_SCHEMA, REQUEST_SCHEMA, REPLY_SCHEMA)


def load_schemas(schema_dir=SCHEMA_DIR):
    """Read all schema files from schema_dir as {filename: dict}."""
    out = {}
    for name in ALL_SCHEMAS:
        with open(Path(schema_dir) / name, encoding="utf-8") as f:
            out[name] = json.load(f)
    return out


def make_validator(name, schema_dir=SCHEMA_DIR):
    """Build a Draft 2020-12 jsonschema validator with local $ref resolution."""
    import jsonschema
    from referencing import Registry, Resource

    schemas = load_schemas(schema_dir)
    resources = []
    for schema in schemas.values():
        jsonschema.Draft202012Validator.check_schema(schema)
        resources.append((schema["$id"], Resource.from_contents(schema)))
    registry = Registry().with_resources(resources)
    return jsonschema.Draft202012Validator(schemas[name], registry=registry)


def format_errors(validator, instance):
    """Return sorted human-readable schema error strings for `instance`."""
    errors = sorted(validator.iter_errors(instance), key=lambda e: ([str(p) for p in e.absolute_path], e.message))
    return ["%s: %s" % ("/".join(str(p) for p in e.absolute_path) or "<root>", e.message) for e in errors]


def validate_instance(instance, schema_name, schema_dir=SCHEMA_DIR):
    """Return a list of validation error messages for `instance` against `schema_name`."""
    return format_errors(make_validator(schema_name, schema_dir), instance)


def check_boards(binary, boards, schema_dir=SCHEMA_DIR, extra_args=()):
    """Run hyperdrc on each board and validate its JSON report against report.schema.json."""
    validator = make_validator(REPORT_SCHEMA, schema_dir)
    problems = []
    for board in boards:
        cmd = [str(binary), "--input", str(board), "--report", "-", "--threads", "1", *extra_args]
        proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
        if proc.returncode not in (0, 2, 3):
            problems.append("%s: hyperdrc failed (exit %d): %s" % (board, proc.returncode, proc.stderr.strip()))
            continue
        try:
            report = json.loads(proc.stdout)
        except json.JSONDecodeError as exc:
            problems.append("%s: invalid JSON: %s" % (board, exc))
            continue
        for msg in format_errors(validator, report):
            problems.append("%s: %s" % (board, msg))
    return problems


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--hyperdrc", help="path to hyperdrc binary")
    ap.add_argument("--schema-dir", default=str(SCHEMA_DIR), help="folder containing the JSON Schemas")
    ap.add_argument("--timing", action="store_true", help="pass --timing when checking boards")
    ap.add_argument("--creepage-kicad", action="store_true", help="pass --creepage-kicad when checking boards")
    ap.add_argument("--report", action="append", default=[], help="existing JSON report file to validate")
    ap.add_argument("boards", nargs="*", help=".kicad_pcb files to check and validate")
    args = ap.parse_args(argv)

    if not args.report and not args.boards:
        ap.error("give at least one --report file or board path")
    if args.boards and not args.hyperdrc:
        ap.error("--hyperdrc is required when board paths are given")

    problems = []
    if args.report:
        validator = make_validator(REPORT_SCHEMA, args.schema_dir)
        for path in args.report:
            try:
                with open(path, encoding="utf-8") as f:
                    data = json.load(f)
            except (OSError, json.JSONDecodeError) as exc:
                problems.append("%s: %s" % (path, exc))
                continue
            for msg in format_errors(validator, data):
                problems.append("%s: %s" % (path, msg))

    if args.boards:
        extra = []
        if args.timing:
            extra.append("--timing")
        if args.creepage_kicad:
            extra.append("--creepage-kicad")
        problems.extend(check_boards(args.hyperdrc, args.boards, args.schema_dir, extra))

    for problem in problems:
        print(problem, file=sys.stderr)
    if not problems:
        total = len(args.report) + len(args.boards)
        print("Validated %d report(s) against %s" % (total, REPORT_SCHEMA))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
