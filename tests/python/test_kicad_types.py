#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/kicad_types.py and for the scope map tools/kicad_types.json. KiCad is
replaced by a fake module. Needs neither KiCad nor the hyperdrc binary.

MapTests hold the map to the rest of the repository. When one of them fails, the message says
what to change: a check that lands must update the map in the same pull request."""
import io
import json
import os
import shutil
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bench  # noqa: E402
import kicad_types as kt  # noqa: E402
import kicad_version  # noqa: E402
import plan_graph  # noqa: E402

HOW = "update tools/kicad_types.json, then run tools/kicad_types.py --write (the steps are in its docstring)"


def small():
    """A map with one type of each status, and one that KiCad does not write into a project."""
    return {"kicad_version": "10.0.9", "types": {
        "clearance": {"status": "checked"},
        "via_dangling": {"status": "planned", "item": 7},
        "lib_footprint_issues": {"status": "out of scope", "cause": "no libraries"},
        "generic_error": {"status": "planned", "item": 56, "note": "from text", "in_project": False}}}


IN_PROJECT = {"clearance", "via_dangling", "lib_footprint_issues"}


def report(board, *violations):
    return {"$schema": "https://schemas.kicad.org/drc.v1.json", "source": board + ".kicad_pcb",
            "kicad_version": kicad_version.recorded(), "date": "2026-12-24T00:00:00", "coordinate_units": "mm",
            "included_severities": ["error", "warning", "exclusion"], "ignored_checks": [],
            "violations": [finding(kind) for kind in violations], "unconnected_items": [], "schematic_parity": []}


def finding(kind):
    return {"type": kind, "severity": "error",
            "items": [{"uuid": "12345678-1111-2222-3333-%012d" % n} for n in (1, 2)]}


class FakeKicad:
    """pcbnew, as far as kicad_types.py uses it."""

    def __init__(self, keys=IN_PROJECT, saves=True):
        self.keys, self.saves, self.path = keys, saves, None

    def NewBoard(self, path):
        self.path = path
        return "board"

    def SaveBoard(self, path, board):
        assert (path, board) == (self.path, "board")
        if self.saves:
            with open(os.path.splitext(path)[0] + ".kicad_pro", "w", encoding="utf-8") as f:
                json.dump({"board": {"design_settings": {"rule_severities": {k: "error" for k in self.keys}}}}, f)
        return self.saves


class TempCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.tmp)

    def write(self, name, content):
        path = os.path.join(self.tmp, name)
        with open(path, "w", encoding="utf-8") as f:
            f.write(content if isinstance(content, str) else json.dumps(content))
        return path


class MapTests(unittest.TestCase):
    def setUp(self):
        self.data = kt.load()
        with open(os.path.join(ROOT, "docs", "PLAN.md"), encoding="utf-8") as f:
            self.plan = f.read()

    def test_physical_constraints_use_existing_finding_types(self):
        expected = {name: {"status": "checked", "type": kind} for name, kind in bench.PHYSICAL_TYPES.items()}
        self.assertEqual(self.data["constraints"], expected)
        self.assertTrue(set(bench.PHYSICAL_TYPES.values()) <= set(bench.TYPES))

    def test_each_of_the_67_types_has_a_status(self):
        self.assertEqual(len(self.data["types"]), 67)
        self.assertEqual(sum(len(kt.with_status(self.data, s)) for s in kt.STATUS_FIELD), 67)

    def test_the_checked_types_are_those_that_bench_compares(self):
        self.assertEqual(sorted(kt.with_status(self.data, "checked")), sorted(bench.TYPES), HOW)

    def test_bench_knows_no_type_that_the_map_does_not_have(self):
        named = set(bench.FAMILY_OF) | set(bench.KICAD_LIMITS)
        self.assertEqual(named - set(self.data["types"]), set())

    def test_no_type_waits_for_an_item_that_is_done(self):
        items = plan_graph.read_items(self.plan)
        for name in kt.with_status(self.data, "planned"):
            item = self.data["types"][name]["item"]
            self.assertIn(item, items, name)
            self.assertNotEqual(plan_graph.state(item, items), "done",
                                "%s waits for item %d, and that item is done: %s" % (name, item, HOW))

    def test_the_map_is_of_the_kicad_that_ci_compares_with(self):
        self.assertEqual(self.data["kicad_version"], kicad_version.recorded(),
                         "read drc_item.cpp at the new tag again, then change the map")

    def test_the_roadmap_holds_the_table(self):
        self.assertEqual(kt.update_roadmap(kt.ROADMAP, kt.block(self.data), False), [])

    def test_types_without_a_severity_in_the_project(self):
        # DRC_ITEM::GetItemsWithSeverities at 10.0.9: the last group of allItemTypes is left out,
        # and two types are not in that list.
        self.assertEqual({n for n, e in self.data["types"].items() if not e.get("in_project", True)},
                         {"padstack_invalid", "generic_error", "generic_warning", "via_diameter", "assertion_failure"})

    def test_every_checked_type_has_a_declared_reach(self):
        import re
        with open(os.path.join(ROOT, "include", "hd", "drc.hpp"), encoding="utf-8") as f:
            hdr = f.read()
        vt_map = dict(re.findall(r'inline constexpr const char\*\s+(k\w+)\s*=\s*"([^"]+)"', hdr))
        with open(os.path.join(ROOT, "src", "drc.cpp"), encoding="utf-8") as f:
            src = f.read()
        m = re.search(r"kCheckSpecs\s*=\s*\{\{(.*?)\}\};", src, re.DOTALL)
        self.assertIsNotNone(m, "kCheckSpecs table missing in src/drc.cpp")
        rows = re.findall(
            r"\{\{vt::(k\w+)\s*,\s*CheckReach::(PairDistance|Net|FullBoard)\}\s*,\s*CheckGroup::(\w+)\}",
            m.group(1),
        )
        names = [vt_map[sym] for sym, _, _ in rows]
        self.assertEqual(len(names), len(set(names)), "duplicate finding type in kCheckSpecs")
        self.assertEqual(sorted(names), sorted(bench.TYPES),
                         "every checked type in tools/bench.py TYPES must declare its CheckReach in src/drc.cpp")


class ValidateTests(TempCase):
    def test_good(self):
        self.assertEqual(kt.load(self.write("m.json", small())), small())
        self.assertEqual(kt.with_status(small(), "planned"), ["via_dangling", "generic_error"])

    def test_bad_top_level(self):
        for bad in ([], {}, {"kicad_version": 10, "types": {"a": {"status": "checked"}}},
                    {"kicad_version": "10.0.9"}, {"kicad_version": "10.0.9", "types": {}},
                    {"kicad_version": "10.0.9", "types": ["a"]}):
            with self.assertRaises(kt.MapError, msg=bad):
                kt.validate(bad)

    def test_bad_entries(self):
        for bad in ("checked", {}, {"status": "done"},
                    {"status": "checked", "item": 7}, {"status": "checked", "cause": "x"},
                    {"status": "planned"}, {"status": "planned", "item": "7"}, {"status": "planned", "item": 0},
                    {"status": "planned", "item": True}, {"status": "planned", "item": 7, "cause": "x"},
                    {"status": "out of scope"}, {"status": "out of scope", "cause": " "},
                    {"status": "out of scope", "cause": "a | b"}, {"status": "out of scope", "cause": 3},
                    {"status": "checked", "note": "two\nlines"}, {"status": "checked", "in_project": "no"},
                    {"status": "checked", "itme": 7}):
            with self.assertRaisesRegex(kt.MapError, "^some_type: ", msg=bad):
                kt.validate({"kicad_version": "10.0.9", "types": {"some_type": bad}})

    def test_a_type_that_is_there_twice(self):
        text = '{"kicad_version": "1", "types": {"a": {"status": "checked"}, "a": {"status": "checked"}}}'
        with self.assertRaisesRegex(kt.MapError, "'a' is there twice"):
            kt.load(self.write("m.json", text))


class TableTests(unittest.TestCase):
    def test_block(self):
        lines = kt.block(small()).splitlines()
        self.assertEqual((lines[0], lines[-1]), (kt.BEGIN, kt.END))
        self.assertIn("KiCad 10.0.9 has 4 finding types: 1 checked, 2 planned, 1 out of scope.", lines)
        self.assertEqual([x for x in lines if x.startswith("| `")], [
            "| `clearance` | checked |", "| `via_dangling` | item 7 |",
            "| `lib_footprint_issues` | out of scope: no libraries |", "| `generic_error` | item 56 (from text) |"])

    def test_replace_block(self):
        old = "before\n%s\nold\n%s\nafter\n" % (kt.BEGIN, kt.END)
        self.assertEqual(kt.replace_block(old, "NEW"), "before\nNEW\nafter\n")
        for bad in ("no markers", kt.BEGIN, kt.END + kt.BEGIN):
            with self.assertRaises(kt.MapError):
                kt.replace_block(bad, "NEW")


class CompareTests(TempCase):
    def test_project_agrees(self):
        self.assertEqual(kt.compare_project(small(), set(IN_PROJECT)), [])

    def test_project_differs(self):
        self.assertEqual(kt.compare_project(small(), IN_PROJECT | {"new_type"}),
                         ["KiCad has the type new_type, and the map does not"])
        self.assertEqual(kt.compare_project(small(), IN_PROJECT - {"clearance"}),
                         ["the map has the type clearance, and KiCad's project does not"])
        self.assertEqual(kt.compare_project(small(), IN_PROJECT | {"generic_error"}),
                         ["KiCad's project has the type generic_error, and the map says \"in_project\": false"])

    def test_severity_keys_must_be_there(self):
        for bad in ({}, [], {"board": None}, {"board": {"design_settings": {}}},
                    {"board": {"design_settings": {"rule_severities": {}}}}):
            with self.assertRaises(kt.MapError, msg=bad):
                kt.severity_keys(self.write("p.kicad_pro", bad))

    def test_installed_keys(self):
        kicad = FakeKicad()
        self.assertEqual(kt.installed_keys(kicad), IN_PROJECT)
        self.assertFalse(os.path.exists(os.path.dirname(kicad.path)))  # nothing is left behind
        with self.assertRaises(kt.MapError):
            kt.installed_keys(FakeKicad(saves=False))

    def test_reports(self):
        a = report("a", "clearance", "new_type")
        a["unconnected_items"] = [finding("unconnected_items")]
        self.write("a.kicad.json", a)
        self.write("b.kicad.json", report("b", "new_type"))
        self.write("b.hyperdrc.json", {"violations": [{"type": "not KiCad's"}]})
        count, found = kt.report_types(self.tmp)
        self.assertEqual((count, found), (2, {"clearance": {"a"}, "new_type": {"a", "b"}, "unconnected_items": {"a"}}))
        self.assertEqual(kt.compare_reports(small(), found),
                         ["KiCad gives the type new_type (a, b), and the map does not have it",
                          "KiCad gives the type unconnected_items (a), and the map does not have it"])
        self.assertEqual(kt.compare_reports(small(), {"clearance": {"a"}}), [])

    def test_required_lists(self):
        valid = report("a")
        for key in bench.KICAD_LISTS:
            incomplete = valid.copy()
            del incomplete[key]
            self.write("a.kicad.json", incomplete)
            with self.assertRaisesRegex(ValueError, key):
                kt.report_types(self.tmp)
            for wrong in (None, {}, False, 0, "", "text", [None], [{}], [{"type": ["invalid"]}]):
                self.write("a.kicad.json", dict(valid, **{key: wrong}))
                with self.assertRaisesRegex(ValueError, key):
                    kt.report_types(self.tmp)
        self.write("a.kicad.json", valid)
        self.assertEqual(kt.report_types(self.tmp), (1, {}))

    def test_no_reports_is_not_a_pass(self):
        with self.assertRaises(kt.MapError):
            kt.report_types(self.tmp)


class MainTests(TempCase):
    def run_main(self, *argv, pcbnew=None):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = kt.main(["--map", self.map, "--roadmap", self.roadmap] + list(argv), pcbnew)
        return rc, out.getvalue(), err.getvalue()

    def setUp(self):
        super().setUp()
        self.map = self.write("m.json", small())
        self.roadmap = self.write("r.md", "a\n%s\n%s\nb\n" % (kt.BEGIN, kt.END))

    def test_print(self):
        rc, out, err = self.run_main()
        self.assertEqual((rc, out, err), (0, kt.block(small()) + "\n", ""))

    def test_check_and_write(self):
        rc, _, err = self.run_main("--check")
        self.assertEqual(rc, 1)
        self.assertIn("is not current; run tools/kicad_types.py --write", err)
        self.assertEqual(self.run_main("--write"), (0, "", ""))
        with open(self.roadmap, encoding="utf-8") as f:
            self.assertEqual(f.read(), "a\n%s\nb\n" % kt.block(small()))
        self.assertEqual(self.run_main("--check"), (0, "", ""))
        self.assertEqual(self.run_main("--write"), (0, "", ""))

    def test_kicad(self):
        rc, out, err = self.run_main("--kicad", pcbnew=FakeKicad())
        self.assertEqual((rc, err), (0, ""))
        self.assertEqual(out, "KiCad's new project has 3 finding types; the map has 4\n")
        rc, _, err = self.run_main("--kicad", pcbnew=FakeKicad(IN_PROJECT | {"new_type"}))
        self.assertEqual(rc, 1)
        self.assertIn("KiCad has the type new_type", err)

    def test_kicad_is_imported_when_it_is_not_given(self):
        with mock.patch.dict(sys.modules, {"pcbnew": FakeKicad()}):
            self.assertEqual(self.run_main("--kicad")[0], 0)
        with mock.patch.dict(sys.modules, {"pcbnew": None}):  # the import fails
            rc, _, err = self.run_main("--kicad")
        self.assertEqual(rc, 2)
        self.assertIn("pcbnew", err)

    def test_reports(self):
        self.assertEqual(self.run_main("--reports", self.tmp)[0], 2)  # no report in it
        self.write("a.kicad.json", report("a", "clearance"))
        self.assertEqual(self.run_main("--reports", self.tmp), (0, "1 KiCad reports have 1 finding types\n", ""))
        self.write("b.kicad.json", report("b", "new_type"))
        rc, _, err = self.run_main("--reports", self.tmp)
        self.assertEqual(rc, 1)
        self.assertIn("KiCad gives the type new_type (b)", err)

    def test_bad_report_is_not_a_pass(self):
        valid = report("empty")
        for bad in ({}, [], dict.fromkeys(bench.KICAD_LISTS, []), dict(valid, kicad_version="10.0.8"),
                    report("other"), {**valid, **dict.fromkeys(bench.KICAD_LISTS)}):
            self.write("empty.kicad.json", bad)
            rc, out, err = self.run_main("--reports", self.tmp)
            self.assertEqual((rc, out), (2, ""))
            self.assertIn("empty.kicad.json", err)

    def test_invalid_status_is_a_map_error(self):
        for status in ([], {}, None):
            self.map = self.write("m.json", {"kicad_version": "10.0.9", "types": {"track_angle": {"status": status}}})
            rc, out, err = self.run_main("--write")
            self.assertEqual((rc, out), (2, ""))
            self.assertIn("track_angle: the status", err)

    def test_files_that_cannot_be_read(self):
        self.map = os.path.join(self.tmp, "absent.json")
        self.assertEqual(self.run_main()[0], 2)
        self.map = self.write("bad.json", "{")
        self.assertEqual(self.run_main()[0], 2)
        self.map = self.write("m.json", small())
        self.roadmap = self.write("r.md", "no markers")
        self.assertEqual(self.run_main("--write")[0], 2)


if __name__ == "__main__":
    unittest.main()
