#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/rule_parity.py and parity_fuzz.py rules (docs/PLAN.md, item 70)."""
import io
import json
import os
import shutil
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

from fake_drc import kicad_report

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import parity_fuzz as pf  # noqa: E402
import rule_parity as rp  # noqa: E402


class Proc:
    def __init__(self, rc=0, out="", err=""):
        self.returncode, self.stdout, self.stderr = rc, out, err


class FakeRuleRunner:
    """Fake kicad-cli and hyperdrc runner for deterministic rule_parity tests."""

    def __init__(self, k_acc=True, h_acc=True, k_rules=None, h_rules=None,
                 k_ok=True, h_rc=0, h_writes=True, h_applied=True, bad_desc=False):
        self.k_acc = k_acc
        self.h_acc = h_acc
        self.k_rules = k_rules if k_rules is not None else (
            [("base", "error", 0.35), ("control", "error", 0.5)] if k_acc else [])
        self.h_rules = h_rules if h_rules is not None else (
            [("base", "error", 0.35), ("control", "error", 0.5)] if h_acc else [])
        self.k_ok = k_ok
        self.h_rc = h_rc
        self.h_writes = h_writes
        self.h_applied = h_applied
        self.bad_desc = bad_desc
        self.calls = []

    def __call__(self, cmd, capture_output=True, text=True, env=None):
        self.calls.append(cmd)
        if cmd[1:3] == ["pcb", "drc"]:
            if not self.k_ok:
                return Proc(1, err="kicad failed")
            report, board = cmd[cmd.index("--output") + 1], cmd[-1]
            violations = []
            for rule, sev, req in self.k_rules:
                desc = "Track width (bad format)" if self.bad_desc else (
                    "Track width (rule '%s' min width %.4f mm; actual 0.2000 mm)" % (rule, req))
                violations.append({"type": "track_width", "severity": sev, "description": desc,
                                   "items": [{"uuid": "09f8b6c0-77e3-5a29-95e2-3f183129090e"}]})
            violations.append({"type": "track_dangling", "severity": "warning", "description": "dangling",
                               "items": [{"uuid": "09f8b6c0-77e3-5a29-95e2-3f183129090e"}]})
            with open(report, "w", encoding="utf-8") as f:
                json.dump(kicad_report(board, violations=violations), f)
            return Proc(0)
        report = cmd[cmd.index("--report") + 1]
        if self.h_writes:
            rules_meta = [
                {"name": "syntax", "status": "not checked"},
                {"name": "base", "status": "applied" if self.h_applied else "not applied"},
                {"name": "control", "status": "applied" if self.h_applied else "not applied"},
            ]
            data = {
                "complete": self.h_acc and self.h_applied,
                "custom_rules": {
                    "complete": self.h_acc and self.h_applied,
                    "errors": [] if self.h_acc else ["line 1: error"],
                    "rules": rules_meta,
                },
                "violations": [
                    {"type": "track_width", "rule": rule, "severity": sev, "required": req,
                     "items": [{"uuid": "09f8b6c0-77e3-5a29-95e2-3f183129090e"}]}
                    for rule, sev, req in self.h_rules
                ],
            }
            with open(report, "w", encoding="utf-8") as f:
                json.dump(data, f)
        return Proc(self.h_rc, err="boom" if self.h_rc not in (0, 2, 3) else "")


class Tmp(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="rp-test-")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)


class GeneratorTests(Tmp):
    def test_deterministic_and_covers_every_error_kind(self):
        n_err = len(rp.ERRORS)
        self.assertGreaterEqual(n_err, 70)
        self.assertEqual(len(set(rp.ERRORS.values())), n_err)
        seen = set()
        for seed in range(n_err * 2):
            a, b = rp.generate(seed), rp.generate(seed)
            self.assertEqual(a, b)
            label = rp.mutation_for(seed)
            if seed % 2 == 0:
                self.assertIsNone(label)
            else:
                self.assertIn(label, rp.ERRORS)
                seen.add(label)
                if label != "missing version":
                    self.assertIn(rp.ERRORS[label], a)
        self.assertEqual(seen, set(rp.ERRORS))

    def test_valid_grammar_coverage(self):
        texts = [rp.generate(s) for s in range(0, 600, 2)]
        joined = "\n".join(texts)
        for token in ("(version 1.5)", "(version -1)", '(condition "")', "(condition \"A.Type == 'Track\")",
                      '(condition "A.Bad") (condition ', '(layer "*") (layer outer)', '(layer "*?*") (layer F.Cu)',
                      "(layer Rescue)", "(layer F.Silkscreen)", "(severity exclusion)",
                      "(severity warning) (severity error)", "1fs + 0.1mm", "1mm / 0", "within_diff_pairs",
                      "zone_connection", "min_resolved_spokes", "assertion", "disallow", "existsOnLayer('')",
                      "fromTo('', '')", "${COMMENT1}", "${FOO:BAR}", "${CLASS:HV}"):
            self.assertIn(token, joined, token)

    def test_parse_seeds(self):
        self.assertEqual(rp.parse_seeds("0:4"), [0, 1, 2, 3])
        self.assertEqual(rp.parse_seeds("5"), [5])
        self.assertEqual(rp.parse_seeds("1, 3,7,"), [1, 3, 7])


class CompareTests(Tmp):
    def _kicad(self, rules):
        return {"violations": [
            {"type": "track_width", "severity": s, "items": [{"uuid": str(i)}],
             "description": "Track width (rule '%s' min width %.4f mm; actual 0.2000 mm)" % (r, v)}
            for i, (r, s, v) in enumerate(rules)
        ]}

    def _ours(self, accepted, rules, applied=True):
        return {
            "complete": accepted and applied,
            "custom_rules": {
                "complete": accepted and applied,
                "errors": [] if accepted else ["err"],
                "rules": [{"name": "control", "status": "applied" if applied else "not applied"}],
            },
            "violations": [
                {"type": "track_width", "rule": r, "severity": s, "required": v, "items": [{"uuid": str(i)}]}
                for i, (r, s, v) in enumerate(rules)
            ],
        }

    def test_matches_accepted_and_rejected(self):
        rules = [("base", "error", 0.35), ("control", "error", 0.5)]
        r_ok = rp.compare_rule_reports(self._kicad(rules), self._ours(True, rules))
        self.assertEqual(r_ok["status"], "ok")
        r_rej = rp.compare_rule_reports(self._kicad([]), self._ours(False, []))
        self.assertIn(["fallback", "missing"], r_rej["signature"])
        swapped = self._ours(True, rules)
        a, b = swapped["violations"]
        a["items"], b["items"] = b["items"], a["items"]
        self.assertEqual(rp.compare_rule_reports(self._kicad(rules), swapped)["status"], "mismatch")
        with self.assertRaises(ValueError):
            rp.width_track({"items": []})

    def test_excluded_rule(self):
        rules = [("base", "error", 0.35), ("control", "error", 0.5)]
        ref, ours = self._kicad(rules), self._ours(True, rules)
        ref["violations"][0]["excluded"] = True
        self.assertEqual(rp.compare_rule_reports(ref, ours)["status"], "mismatch")
        ours["violations"][0]["excluded"] = True
        self.assertEqual(rp.compare_rule_reports(ref, ours)["status"], "ok")

    def test_implicit_width_fallback(self):
        implicit = {"type": "track_width", "severity": "error",
                    "description": "Track width (board setup constraints min width 0.2500 mm; actual 0.2000 mm)"}
        ref = {"violations": [dict(implicit, items=[{"uuid": str(i)}]) for i in range(2)]}
        rules = [("", "error", 0.25)] * 2
        self.assertEqual(rp.compare_rule_reports(ref, self._ours(False, rules))["status"], "ok")
        self.assertEqual(rp.compare_rule_reports(ref, self._ours(False, rules[:1]))["status"], "mismatch")

    def test_detects_planted_differences(self):
        rules = [("base", "error", 0.35), ("control", "error", 0.5)]
        # Acceptance mismatch (each direction)
        d1 = rp.compare_rule_reports(self._kicad(rules), self._ours(False, []))
        self.assertEqual(d1["status"], "mismatch")
        self.assertIn(["acceptance", "kicad=True hyperdrc=False"], d1["signature"])
        d2 = rp.compare_rule_reports(self._kicad([]), self._ours(True, rules))
        self.assertEqual(d2["status"], "mismatch")
        self.assertIn(["acceptance", "kicad=False hyperdrc=True"], d2["signature"])
        # Rule / severity / required value mismatch
        for bad in (
            [("other", "error", 0.35), ("control", "error", 0.5)],
            [("base", "warning", 0.35), ("control", "error", 0.5)],
            [("base", "error", 0.4), ("control", "error", 0.5)],
        ):
            d = rp.compare_rule_reports(self._kicad(rules), self._ours(True, bad))
            self.assertEqual(d["status"], "mismatch")
            self.assertIn(["rules", "mismatch"], d["signature"])
        # Missing control rule on accepted file
        d3 = rp.compare_rule_reports(self._kicad(rules), self._ours(True, [("base", "error", 0.35)]))
        self.assertIn(["control", "missing"], d3["signature"])
        # Applied rules on rejected file
        d4 = rp.compare_rule_reports(self._kicad([]), self._ours(False, rules))
        self.assertIn(["applied_on_error", "hyperdrc"], d4["signature"])
        # Incomplete check on accepted file
        d5 = rp.compare_rule_reports(self._kicad(rules), self._ours(True, rules, applied=False))
        self.assertEqual(d5["status"], "incomplete")
        self.assertEqual(d5["signature"], [["incomplete", "hyperdrc"]])


class RunnerAndCliTests(Tmp):
    def test_check_seed_ok_and_error_paths(self):
        r = rp.check_seed(0, "hd", "kicad-cli", self.tmp, runner=FakeRuleRunner(True, True))
        self.assertEqual(r["status"], "ok")
        self.assertFalse(os.path.exists(os.path.join(self.tmp, "seed-0")))
        r_k = rp.check_seed(1, "hd", "kicad-cli", self.tmp, runner=FakeRuleRunner(k_ok=False))
        self.assertEqual(r_k["status"], "error")
        self.assertTrue(os.path.exists(os.path.join(self.tmp, "seed-1", "result.json")))
        r_h = rp.check_seed(2, "hd", "kicad-cli", self.tmp, runner=FakeRuleRunner(h_rc=1))
        self.assertEqual(r_h["status"], "error")
        r_m = rp.check_seed(3, "hd", "kicad-cli", self.tmp, runner=FakeRuleRunner(h_writes=False))
        self.assertEqual(r_m["status"], "error")
        r_b = rp.check_seed(4, "hd", "kicad-cli", self.tmp, runner=FakeRuleRunner(bad_desc=True))
        self.assertEqual(r_b["status"], "error")
        self.assertEqual(r_b["signature"], [["error", "compare"]])

    def test_run_summary_time_limit_and_worker_exception(self):
        logs = []
        s = rp.run([0, 1], "hd", "kicad-cli", self.tmp, jobs=2,
                   runner=FakeRuleRunner(True, False), log=logs.append)
        self.assertEqual(len(s["failures"]), 2)
        self.assertEqual(len(logs), 2)
        md = rp.summary_markdown(s)
        self.assertIn("Rule-file parity against KiCad", md)
        self.assertIn("| Seed | Mutation | Status | Signature |", md)

        # Truncation when > 50 failures
        many = dict(s, failures=[{"seed": i, "status": "mismatch", "signature": [["rules", "mismatch"]]} for i in range(55)])
        self.assertIn("... and 5 more.", rp.summary_markdown(many))

        # Time limit stops early
        ticks = iter([0.0, 0.0, 10.0, 10.0])
        st = rp.run([0, 1, 2], "hd", "kicad-cli", self.tmp, jobs=1, time_limit=1.0,
                    runner=FakeRuleRunner(True, True), clock=lambda: next(ticks))
        self.assertTrue(st["stopped_by_time_limit"])
        self.assertIn("stopped by the time limit", rp.summary_markdown(st))

        # Worker exception is caught and reported
        def boom(*args, **kwargs):
            raise RuntimeError("worker crash")
        se = rp.run([0], "hd", "kicad-cli", self.tmp, jobs=1, runner=boom)
        self.assertEqual(se["failures"][0]["status"], "error")

    def test_cli_gen_run_and_parity_fuzz_rules(self):
        out = io.StringIO()
        with redirect_stdout(out):
            rc = rp.main(["gen", "4", "--out", os.path.join(self.tmp, "g")])
        self.assertEqual(rc, 0)
        self.assertTrue(os.path.exists(os.path.join(self.tmp, "g", "check.kicad_dru")))

        jpath = os.path.join(self.tmp, "sum.json")
        mpath = os.path.join(self.tmp, "sum.md")
        with mock.patch("bench.find_kicad_cli", return_value="kicad-cli"), redirect_stdout(io.StringIO()):
            rc = rp.main(["run", "--hyperdrc", "hd", "--seeds", "0,1", "--jobs", "1",
                          "--out", os.path.join(self.tmp, "r"), "--json", jpath, "--markdown", mpath],
                         runner=FakeRuleRunner(True, True))
        self.assertEqual(rc, 0)
        self.assertTrue(os.path.exists(jpath))
        self.assertTrue(os.path.exists(mpath))

        # Delegated via parity_fuzz.py rules
        with mock.patch("bench.find_kicad_cli", return_value="kicad-cli"), redirect_stdout(io.StringIO()):
            rc = pf.main(["rules", "--hyperdrc", "hd", "--seeds", "0:2", "--jobs", "1",
                          "--out", os.path.join(self.tmp, "rf"), "--json", jpath,
                          "--markdown", mpath, "--time-limit", "60"],
                         runner=FakeRuleRunner(True, True))
        self.assertEqual(rc, 0)

        # Missing kicad-cli, bad seeds, negative seed, time limit failure
        with mock.patch("bench.find_kicad_cli", return_value=None), redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                rp.main(["run", "--hyperdrc", "hd"])
        with mock.patch("bench.find_kicad_cli", return_value="kicad-cli"), redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                rp.main(["run", "--hyperdrc", "hd", "--seeds", "bad"])
            with self.assertRaises(SystemExit):
                rp.main(["run", "--hyperdrc", "hd", "--seeds", "-1"])
        with mock.patch("bench.find_kicad_cli", return_value="kicad-cli"), \
             redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            rc = rp.main(["run", "--hyperdrc", "hd", "--seeds", "0:5", "--jobs", "1",
                          "--out", os.path.join(self.tmp, "tl"), "--time-limit", "-1"],
                         runner=FakeRuleRunner(True, True))
        self.assertEqual(rc, 1)

    def test_hyperdrc_accepts_even_and_rejects_odd_seeds(self):
        hd = os.environ.get("HD_BIN")
        if not hd or not os.path.exists(hd):
            self.skipTest("HD_BIN not set")
        import subprocess
        for seed in range(len(rp.ERRORS) * 2):
            folder = os.path.join(self.tmp, "hd-%d" % seed)
            board = rp.write_case(folder, rp.generate(seed))
            rep = os.path.join(folder, "h.json")
            p = subprocess.run([hd, "--input", board, "--report", rep, "-q", "--threads", "1"],
                               capture_output=True, text=True)
            self.assertIn(p.returncode, (0, 2, 3), (seed, p.stderr))
            with open(rep, encoding="utf-8") as f:
                data = json.load(f)
            acc, applied, rules = rp.extract_hyperdrc_rules(data)
            if seed % 2 == 0:
                self.assertTrue(acc, (seed, data.get("custom_rules")))
                self.assertTrue(applied, (seed, data.get("custom_rules")))
                self.assertTrue(any(r == "control" for r, _, _, _ in rules), (seed, rules))
            else:
                self.assertFalse(acc, (seed, rp.mutation_for(seed)))
                self.assertEqual([row[:3] for row in rules], [("", "error", 0.25)] * 2, (seed, rp.mutation_for(seed)))


if __name__ == "__main__":
    unittest.main()
