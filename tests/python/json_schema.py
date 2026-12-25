# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Checks a JSON value against a JSON Schema (draft 7), for the tests of the report formats: Python
has no such module of its own. It knows the keywords that KiCad's drc.v1.json uses, and refuses
a schema with any other: a rule that is not applied must not look like a rule that is met."""

import datetime
import re

NOT_RULES = {"$schema", "$id", "title", "description", "default", "definitions"}
RULES = {"$ref", "type", "enum", "pattern", "format", "properties", "required", "additionalProperties", "items"}
TYPES = {"object": dict, "array": list, "string": str, "boolean": bool, "number": (int, float)}


def is_date_time(text):
    try:
        datetime.datetime.strptime(text, "%Y-%m-%dT%H:%M:%S")   # as KiCad writes it: no time zone
        return True
    except ValueError:
        return False


def errors(value, schema, root=None, path="$"):
    """["<path>: <what is wrong>"], empty when the value agrees with the schema."""
    root = schema if root is None else root
    unknown = set(schema) - NOT_RULES - RULES
    if unknown:
        raise ValueError("json_schema.py does not know %s at %s" % (sorted(unknown), path))
    if "$ref" in schema:
        prefix = "#/definitions/"
        if not schema["$ref"].startswith(prefix):
            raise ValueError("json_schema.py does not know the reference %s" % schema["$ref"])
        return errors(value, root["definitions"][schema["$ref"][len(prefix):]], root, path)
    out = []
    kind = schema.get("type")
    if kind is not None and (not isinstance(value, TYPES[kind]) or (kind == "number" and isinstance(value, bool))):
        return ["%s: %r is not of type %s" % (path, value, kind)]
    if "enum" in schema and value not in schema["enum"]:
        out.append("%s: %r is not one of %s" % (path, value, schema["enum"]))
    if isinstance(value, str):
        if "pattern" in schema and not re.search(schema["pattern"], value):
            out.append("%s: %r does not match %s" % (path, value, schema["pattern"]))
        if "format" in schema:
            if schema["format"] != "date-time":
                raise ValueError("json_schema.py does not know the format %s" % schema["format"])
            if not is_date_time(value):
                out.append("%s: %r is not a date and time" % (path, value))
    if isinstance(value, dict):
        known = schema.get("properties", {})
        out += ["%s: %s is missing" % (path, k) for k in schema.get("required", []) if k not in value]
        for k, v in value.items():
            if k in known:
                out += errors(v, known[k], root, "%s.%s" % (path, k))
            elif schema.get("additionalProperties") is False:
                out.append("%s: %s is not allowed" % (path, k))
    if isinstance(value, list) and "items" in schema:
        for i, v in enumerate(value):
            out += errors(v, schema["items"], root, "%s[%d]" % (path, i))
    return out
