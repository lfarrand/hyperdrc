#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""End-to-end tests of hyperdrc --baseline on every board of tests/kicad. Set HD_BIN to the
hyperdrc binary. Needs no KiCad."""
import collections
import copy
import glob
import json
import os
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BOARDS = sorted(glob.glob(os.path.join(ROOT, "tests", "kicad", "*.kicad_pcb")))


def without_run_fields(report):
    """The report less the fields that describe the run."""
    return {k: v for k, v in report.items() if k not in ("seconds", "threads", "timing")}


def places(violations):
    """How many findings there are of each type, on each items, at each place."""
    return collections.Counter((v["type"], tuple(sorted(i["uuid"] for i in v["items"])), v["layer"], tuple(v["pos"]))
                               for v in violations)


@unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
class BaselineTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.baseline = os.path.join(tmp.name, "baseline.json")

    def check(self, board, *args):
        """(exit code, report) of a run on `board`."""
        r = subprocess.run([os.path.abspath(os.environ["HD_BIN"]), "--input", board, "--report", "-"] + list(args),
                           capture_output=True, text=True, encoding="utf-8")
        self.assertIn(r.returncode, (0, 2, 3), r.stderr)
        return r.returncode, json.loads(r.stdout)

    def compare(self, board, baseline, *args):
        with open(self.baseline, "w", encoding="utf-8") as f:
            json.dump(baseline, f)
        return self.check(board, "--baseline", self.baseline, *args)

    def test_every_board(self):
        self.assertGreater(len(BOARDS), 50)
        with_findings = 0
        for board in BOARDS:
            with self.subTest(board=os.path.basename(board)):
                code, plain = self.check(board)
                found = plain["violations"]
                counted = [v for v in found if not v.get("excluded")]
                with_findings += bool(found)
                clean = 0 if plain["complete"] else 3
                self.assertEqual(code, 2 if counted else clean)

                # Its own report as the baseline: nothing is new, for any number of threads.
                reports = []
                for threads in ("1", "5"):
                    code, same = self.compare(board, plain, "--threads", threads)
                    self.assertEqual(code, clean)
                    self.assertEqual(same["baseline"], {"file": self.baseline, "new": 0, "known": len(counted)})
                    self.assertTrue(all(v["known"] is True for v in same["violations"]))
                    reports.append(without_run_fields(same))
                self.assertEqual(*reports)

                # Every third finding taken out of the baseline: those are the new ones. Two findings
                # can have the same items and place (track_angle, in KiCad's two orders): then one of
                # the two is new, no matter which.
                part = copy.deepcopy(plain)
                part["violations"] = [v for i, v in enumerate(found) if i % 3]
                code, some = self.compare(board, part)
                new = [v for v in some["violations"] if not v["known"]]
                self.assertEqual(places(new), places(found[::3]))
                new = [v for v in new if not v.get("excluded")]
                self.assertEqual(code, 2 if new else clean)
                self.assertEqual(some["baseline"], {"file": self.baseline, "new": len(new), "known": len(counted) - len(new)})

                # Less the marks, the report is the one without a baseline.
                del some["baseline"]
                for v in some["violations"]:
                    del v["known"]
                self.assertEqual(without_run_fields(some), without_run_fields(plain))
        self.assertGreater(with_findings, 40)


if __name__ == "__main__":
    unittest.main()
