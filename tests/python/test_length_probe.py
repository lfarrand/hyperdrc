#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""The live length comparison must distinguish alternate paths from wrong findings."""
import json
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "length"))
import check  # noqa: E402


def finding(actual, rule="route", net="A13", limit="17.5000"):
    return {"description": f"Track length out of range (rule '{rule}' max length {limit} mm; actual {actual} mm)",
            "items": [{"description": f"Track [/DDR4-PS.{net}] on In9.Cu"}]}


class LiveLengths(unittest.TestCase):
    def setUp(self):
        recorded = json.loads((check.HERE / "vme-wren.json").read_text(encoding="utf-8"))
        self.recorded = {"lengths": {check.A13: recorded["lengths"][check.A13]},
                         "reverse_changes": recorded["reverse_changes"]}
        self.cli = {"violations": [{"type": "length_out_of_range", "rule": "route",
                                   "items": [{"net": "/DDR4-PS.A13"}], "required": 17.5, "actual": 17.588287}]}

    def test_two_independent_bends(self):
        for value in ("17.5883", "17.6196", "17.6197", "17.6510"):
            check.check_live([finding(value)], self.cli, self.recorded)
        with self.assertRaisesRegex(ValueError, "unverified length"):
            check.check_live([finding("17.6198")], self.cli, self.recorded)

    def test_incomplete_or_duplicate_cli_input(self):
        for items in ([], self.cli["violations"] * 2):
            with self.assertRaises(ValueError):
                check.check_live([finding("17.6197")], {"violations": items}, self.recorded)

    def test_each_finding_once_under_its_own_rule_and_limit(self):
        a13 = finding("17.6197")
        dm1 = finding("32.0021", "length_DDR_Byte1", "DM1", "32.0000")
        check.check_live([dm1, a13], self.cli, self.recorded)
        for bad in ([], [{"description": "unreadable"}], [a13, a13],
                    [finding("17.6197", "other")], [finding("17.6197", limit="17.4000")],
                    [finding("17.6197", net="A7")], [finding("17.6197", net="DM1"), a13],
                    [finding("32.0022", "length_DDR_Byte1", "DM1", "32.0000"), a13]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                check.check_live(bad, self.cli, self.recorded)


if __name__ == "__main__":
    unittest.main()
