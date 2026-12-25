# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Exercise the measurement gate through the same program that CI runs."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SQUARE = "1 region 1 4 0 0 100 0 100 100 0 100"
LINE = "1 region 1 3 0 0 10 0 20 0"


def case(name, data, union, simple, items=1):
    return (f"case {name} {items}\nset input {data}\nset union {union}\n"
            f"set simplify {simple}\n")


class MeasurementTests(unittest.TestCase):
    def compare(self, cases, code, diagnostic=None):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "cases.txt"
            path.write_text("polyset-cases 1\n" + cases + "end\n", encoding="utf-8")
            result = subprocess.run([binary, str(path), "--repeat", "2", "--orders", "1", "--list"],
                                    text=True, capture_output=True)
        self.assertEqual(result.returncode, code, result.stderr)
        if code == 2:
            self.assertEqual(result.stdout, "")
            self.assertIn(diagnostic or ("no measurable polygon union" if cases else "no cases"), result.stderr)
        else:
            return json.loads(result.stdout)

    def test_empty_or_degenerate_file(self):
        self.compare("", 2)
        for name in ("Top/net1", "Top/all", "random0"):
            with self.subTest(name=name):
                self.compare(case(name, 0, 0, 0), 2)
                self.compare(case(name, LINE, 0, 0), 2)
        self.compare(case("random0", SQUARE, SQUARE, SQUARE, items=0), 2)

    def test_invalid_counts(self):
        valid = case("Top/net1", SQUARE, SQUARE, SQUARE)
        for token in ("-1", "-0", "4294967296", "1x"):
            bad = case("negative", SQUARE, SQUARE, SQUARE, items=token)
            for suite in (bad, valid + bad, bad + valid):
                self.compare(suite, 2, "invalid item count")
        for field, data in (("region", "-1"), ("ring", "1 region -1"), ("point", "1 region 1 -1")):
            self.compare(valid + case("bad", data, 0, 0), 2, "invalid " + field + " count")

    def test_both_references_must_cover_the_same_case(self):
        self.compare(case("random0", SQUARE, 0, SQUARE) + case("random1", SQUARE, SQUARE, 0), 2)

    def test_individual_empty_shapes_are_compared(self):
        empty = case("Top/net1", 0, 0, 0)
        valid = case("Top/net2", SQUARE, SQUARE, SQUARE)
        for cases in (empty + valid, valid + empty):
            result = self.compare(cases, 0)
            self.assertEqual(result["cases"], 2)
            self.assertEqual(result["points"], 4)
            self.assertEqual(result["kicad_union"]["different"], 0)

    def test_different_geometry_still_fails(self):
        other = SQUARE.replace("100", "200")
        result = self.compare(case("random0", SQUARE, other, SQUARE), 1)
        self.assertEqual(result["kicad_union"]["different"], 1)
        result = self.compare(case("random0", SQUARE, SQUARE, other), 1)
        self.assertEqual(result["kicad_simplify"]["different"], 1)

    def test_arguments(self):
        for args in ([], ["a", "b"], ["--unknown"], ["--orders", "-1"], ["--repeat", "0"],
                     ["--repeat", "1001"], ["--repeat", "1x"], ["--repeat"], ["--orders"]):
            result = subprocess.run([binary, *args], text=True, capture_output=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn("usage", result.stderr)


if __name__ == "__main__":
    binary = sys.argv.pop(1)
    unittest.main()
