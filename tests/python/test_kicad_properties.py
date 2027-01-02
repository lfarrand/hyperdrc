# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Check the rule property list against the parser and generated fixture."""
import io
import json
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests/kicad"))
import kicad_properties as kp  # noqa: E402
import make_boards  # noqa: E402
import parity_fuzz  # noqa: E402


class PropertyTests(unittest.TestCase):
    def setUp(self):
        self.data = json.loads(kp.MAP.read_text(encoding="utf-8"))
        self.parser = kp.DRU.read_text(encoding="utf-8")
        self.fixture = kp.FIXTURE.read_text(encoding="utf-8")

    def test_map_and_fixture(self):
        self.assertEqual(len(self.data["properties"]), 263)
        with redirect_stdout(io.StringIO()):
            self.assertEqual(kp.main([]), 0)
        for generate in (make_boards.rule_properties, make_boards.rule_edge_properties,
                         make_boards.rule_rect_properties, make_boards.rule_arc_properties, make_boards.rule_arc_legacy,
                         make_boards.thermal_properties):
            board = generate()
            path = kp.FIXTURE.with_name(generate.__name__ + ".kicad_dru")
            self.assertEqual(path.read_text(encoding="utf-8"), board.dru)
            self.assertEqual(path.with_suffix(".kicad_pcb").read_text(encoding="utf-8"), board.pcb())
            self.assertEqual(json.loads(path.with_suffix(".kicad_pro").read_text(encoding="utf-8")), board.project())

    def test_missing_status_cause_or_registration(self):
        self.data["kicad_version"] = "old"
        rows = self.data["properties"]
        rows.append(dict(rows[0]))
        del rows[1]["status"]
        next(r for r in rows if r.get("cause"))["cause"] = " "
        errors = kp.check(self.data, self.parser, self.fixture, set())
        self.assertEqual(sum("status or cause" in e for e in errors), 2)
        for problem in ("versions", "duplicate property", "registrations"):
            self.assertTrue(any(problem in e for e in errors))

    def test_parser_and_rule_drift(self):
        errors = kp.check(self.data, self.parser.replace('{"Pin_Name",', '{"Wrong",'),
                          self.fixture.replace('A.Pin_Type', 'A.Pin_Name').replace('(rule "Shape"', '(changed "Shape"'))
        self.assertEqual(len(errors), 3)
        self.assertIn("kProps", errors[0])
        self.assertIn("fixture", errors[1])
        self.assertIn("Pin_Type", errors[2])

    def test_source_reader(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "pcbnew").mkdir()
            path = root / "pcbnew/item.cpp"
            path.write_text('''// new PROPERTY<X, bool>( _HKI( "Unused" ) )
                new PROPERTY_ENUM<PAD, PAD_ATTRIB>( _HKI( "Pad Type" ),
                new PROPERTY<PCB_TEXT, bool, BOARD_ITEM>( _HKI( "Knockout" ),
                new PROPERTY<PAD, std::optional<int>>( _HKI( "Clearance Override" ),''', encoding="utf-8")
            self.assertEqual(kp.registrations(root), {("PAD", "Pad Type", "PAD_ATTRIB"),
                             ("PCB_TEXT", "Knockout", "bool"), ("PAD", "Clearance Override", "std::optional<int>")})
            with redirect_stdout(io.StringIO()):
                self.assertEqual(kp.main(["--source", tmp]), 1)
            path.write_text("new PROPERTY<X, bool>( variable,", encoding="utf-8")
            with self.assertRaises(ValueError):
                kp.registrations(root)

    # The later assertion and disabled-layer rules use the rule count in their names.
    @mock.patch.multiple(parity_fuzz.Gen, mask=lambda self: None, saved_glyph=lambda self, r: None,
                         assertion_rules=lambda self: None, disabled_layers=lambda self: None)
    def test_property_conditions_in_fuzzer(self):
        rules = set()
        for seed in range(200):
            with mock.patch.object(parity_fuzz.Gen, "property_rules", lambda self: None):
                before = parity_fuzz.generate(seed)
            after = parity_fuzz.generate(seed)
            self.assertEqual(before.items, after.items)
            # A groove or drawing rule can follow either kind of property rule.
            prefixes = ("(rule property ", "(rule arc_ends ")
            self.assertEqual(before.dru, [r for r in after.dru if not r.startswith(prefixes)])
            rules.update(r for r in after.dru if r.startswith(prefixes))
        arcs = {rule for rule in rules if rule.startswith("(rule arc_ends ")}
        self.assertEqual(len(arcs), 8)
        self.assertTrue(all("(layer outer)" in rule and "(constraint disallow graphic)" in rule for rule in arcs))
        for name in ("Start", "Center"):
            for axis in "XY":
                for op in "<>":
                    test = f"A.{name}_{axis} {op} A.End_{axis}"
                    self.assertTrue(any(test in rule for rule in arcs), test)
        rules -= arcs
        self.assertEqual(len(rules), 7)
        for name in ("Origin_Y", "Start_X", "Position_X", "Layer_Top", "Size_X", "Library_Link", "Hole_Shape"):
            self.assertTrue(any("A." + name in rule for rule in rules), name)


if __name__ == "__main__":
    unittest.main()
