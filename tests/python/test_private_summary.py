#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""The private job can publish counts on an incomplete run. It must still fail."""
from contextlib import redirect_stderr, redirect_stdout
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import private_summary as summary  # noqa: E402

# Synthetic strings only. Use different values for each possible source.
PATH = "/private/reference/project.kicad_pcb"
NET = "fake-net|\n### leaked"
UUID = "e72eeadf-0f23-4227-b888-ef03da7fc37b"
POINT = "123.456789"
TOTALS = ("Types not checked 2, items not checked 7, unread copper 3, "
          "creepage copper omitted 8, arcs unchecked 4, outlines unchecked 5, "
          "bores unchecked 6, unsettled groove pairs 9, broad-phase pairs tested 12345, "
          "check 0.000012 s.")


class PrivateCounters(unittest.TestCase):
    def setUp(self):
        self.stats = dict(items_not_checked=7, unread_copper=3, creepage_copper_omitted=8,
                          creepage_arcs_unchecked=4, creepage_outlines_unchecked=5,
                          creepage_bores_unchecked=6, creepage_groove_unsettled=9, pairs_tested=12345)
        self.report = dict(complete=False, checks=dict(not_checked=[NET, UUID]), stats=self.stats,
                           seconds=0.000012, source=PATH, notes=[NET, "creepage not fully checked: " + POINT],
                           violations=[dict(items=[dict(uuid=UUID, net=NET)], pos=[float(POINT), 0])])

    def run_job(self, mode, code=3, error=False):
        def run(*args, **kwargs):
            print(NET)
            print(PATH, file=sys.stderr)
            if error:
                raise ValueError(UUID)
            if mode == "compare":
                return dict(hyperdrc_exit_code=code, diagnostic=NET)
            return code, self.report, 0.75, 100

        out = io.StringIO()
        with patch.object(Path, "rglob", return_value=[Path(PATH)]), \
                patch.object(summary.bench, "bench_board", side_effect=run), \
                patch.object(summary.bench, "read_report", return_value=self.report), \
                patch.object(summary.creepage_summary, "run", side_effect=run), \
                redirect_stdout(out), redirect_stderr(out):
            self.assertEqual(summary.main(mode), 1)
        text = out.getvalue()
        for value in (NET, PATH, UUID, POINT, "leaked", "fake-net"):
            self.assertNotIn(value, text)
        return text

    def test_incomplete_rows_have_only_fixed_labels_and_numbers(self):
        for code in (2, 3):
            self.assertEqual(self.run_job("compare", code),
                             "".join(f"### {name}\nComparison incomplete. {TOTALS}\n" for name in ("Pinned", "Live")))
            lines = self.run_job("creepage", code).splitlines()
            self.assertEqual(lines[2:], [
                f"| {name} | {model} | incomplete | | | | 0.75 | 100 | | {TOTALS} |"
                for name in ("Pinned", "Live") for model in ("KiCad's model", "physical")])
            self.assertTrue(all(line.count("|") == 11 for line in lines))

    def test_bad_counters_and_exceptions_never_reach_the_summary(self):
        for mode in ("compare", "creepage"):
            self.assertIn("check failed", self.run_job(mode, error=True))
            for key in self.stats:
                for value in (True, -1, 0.25, NET, [PATH], {UUID: 1}, None, 2**64):
                    with self.subTest(mode=mode, key=key, value=value), patch.dict(self.stats, {key: value}):
                        self.assertIn("check failed", self.run_job(mode))
                with patch.dict(self.stats):
                    del self.stats[key]
                    self.assertIn("check failed", self.run_job(mode))
            for value in (False, -1, float("nan"), float("inf"), PATH, 10**400):
                with patch.dict(self.report, seconds=value):
                    self.assertIn("check failed", self.run_job(mode))
            for value in (NET, [123], None):
                with patch.dict(self.report["checks"], not_checked=value):
                    self.assertIn("check failed", self.run_job(mode))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_omitted_arc_is_counted_on_an_incomplete_board_with_findings(self):
        board = ROOT / "tests/kicad/creep_arc_hole.kicad_pcb"
        proc = subprocess.run([os.environ["HD_BIN"], "--input", board, "--report", "-", "-q",
                               "--creepage-kicad", "--timing"], capture_output=True, text=True)
        self.assertEqual(proc.returncode, 2)
        report = json.loads(proc.stdout)
        self.assertFalse(report["complete"])
        self.assertIn("creepage copper omitted 0, arcs unchecked 1", summary.counters(report))

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_complete_board_reports_zero_omissions(self):
        board = ROOT / "tests/kicad/exclusions.kicad_pcb"
        proc = subprocess.run([os.environ["HD_BIN"], "--input", board, "--report", "-", "-q", "--timing"],
                              capture_output=True, text=True)
        self.assertEqual(proc.returncode, 2)
        report = json.loads(proc.stdout)
        self.assertTrue(summary.complete(report, proc.returncode))
        line = summary.counters(report)
        self.assertEqual(line, "Types not checked 0, items not checked 0, unread copper 0, "
                         "creepage copper omitted 0, arcs unchecked 0, outlines unchecked 0, "
                         "bores unchecked 0, unsettled groove pairs 0, broad-phase pairs tested %d, "
                         "check %.6f s." % (report["stats"]["pairs_tested"], report["seconds"]))


if __name__ == "__main__":
    unittest.main()
