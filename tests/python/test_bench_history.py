#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/bench_history.py and tools/perf_budget.json. Valgrind, the C compiler and
hyperdrc are replaced by a false runner, so this needs none of them."""
import copy
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bench  # noqa: E402
import bench_history as bh  # noqa: E402

COUNTS = {"video": 1000000, "vme-wren": 20000000, "jetson-agx-thor-baseboard": 30000000}
PROFILE = "# callgrind format\nversion: 1\nevents: Ir\nsummary: %d\n\nfn=(1) main\n0 5\n\ntotals: %d\n"


class Tools:
    """A false subprocess.run: valgrind counts COUNTS (plus the slowdown that it is asked for)."""

    def __init__(self, counts=COUNTS, rc=0, report=True, profile=PROFILE, cc_rc=0, raises=None, slow=1.0):
        self.counts, self.rc, self.report, self.profile = counts, rc, report, profile
        self.cc_rc, self.raises, self.slow = cc_rc, raises or {}, slow
        self.calls, self.envs = [], []

    def __call__(self, cmd, capture_output=True, text=True, timeout=None, env=None):
        self.calls.append(cmd)
        self.envs.append(env)
        if cmd[0] in self.raises:
            raise self.raises[cmd[0]]
        if "--version" in cmd:
            return subprocess.CompletedProcess(cmd, 0, "%s 1.2\nmore\n" % cmd[0], "")
        if cmd[0] == "git":
            return subprocess.CompletedProcess(cmd, 0, "abc123\n", "")
        if cmd[0] == "cc":
            return subprocess.CompletedProcess(cmd, self.cc_rc, "", "cc: bad")
        n = self.counts[os.path.splitext(os.path.basename(cmd[cmd.index("--input") + 1]))[0]]
        n += int(self.slow * int((env or {}).get("HD_SLOWDOWN_INSTRUCTIONS", 0)))
        if self.report:
            with open(cmd[cmd.index("--report") + 1], "w", encoding="utf-8") as f:
                f.write("{}")
        out = next(c for c in cmd if c.startswith("--callgrind-out-file=")).split("=", 1)[1]
        if self.profile is not None:
            with open(out, "w", encoding="utf-8") as f:
                f.write(self.profile % (n, n) if "%" in self.profile else self.profile)
        return subprocess.CompletedProcess(cmd, self.rc, "", "valgrind says")


class Case(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.tmp)
        self.demos = self.path("demos")
        for d in bench.DEMOS:
            if os.path.basename(d) in bh.BOARDS:
                os.makedirs(os.path.dirname(os.path.join(self.demos, d)))
                for ext in (".kicad_pcb", ".kicad_pro"):
                    with open(os.path.join(self.demos, d + ext), "w", encoding="utf-8") as f:
                        f.write(d + ext)
        self.rows = [{"board": b, "hyperdrc_timing": {"total": 1.5, "scan": 0.5}} for b in bh.BOARDS]
        self.rows += [{"board": "small", "hyperdrc_timing": {"total": 0.1}}, {"board": "bad", "error": "x"}]
        self.write("bench.json", {"rows": self.rows})

    def path(self, *parts):
        return os.path.join(self.tmp, *parts)

    def write(self, name, data):
        bh.write_json(self.path(name), data)
        return self.path(name)

    def record(self, runner=None, **kw):
        kw.setdefault("cpus", 4)
        kw.setdefault("env", {})
        return bh.make_record("hd", self.rows, self.path("prof"), self.demos, runner=runner or Tools(), **kw)

    def main(self, *argv, runner=None):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err), mock.patch.object(os, "cpu_count", return_value=4):
            rc = bh.main(list(argv), runner=runner or Tools())
        return rc, out.getvalue(), err.getvalue()

    def scaled(self, record, factor, board=None):
        r = copy.deepcopy(record)
        for b in [board] if board else bh.BOARDS:
            r["boards"][b]["instructions"] = int(r["boards"][b]["instructions"] * factor)
        return r


class MeasureTests(Case):
    def test_parse_callgrind(self):
        self.assertEqual(bh.parse_callgrind(PROFILE % (7, 7)), 7)
        for text in ("", "events: Ir\n", "totals: 7\n", "events: Ir\ntotals: 0\n", "events: Ir Dr\ntotals: 7 8\n",
                     "events: Ir\ntotals: 7\ntotals: 8\n", "events: Ir\ntotals: x\n"):
            with self.assertRaises(bh.PerfError, msg=text):
                bh.parse_callgrind(text)

    def test_digest_covers_the_three_files(self):
        b = self.path("b.kicad_pcb")
        seen = set()
        for name, text in (("b.kicad_pcb", "1"), ("b.kicad_pcb", "2"), ("b.kicad_pro", ""), ("b.kicad_pro", "1"),
                           ("b.kicad_dru", "1")):
            with open(self.path(name), "w", encoding="utf-8") as f:
                f.write(text)
            seen.add(bh.inputs_digest(b))
        self.assertEqual(len(seen), 5)
        self.assertEqual(bh.inputs_digest(b), bh.inputs_digest(b))

    def test_command(self):
        run = Tools()
        n = bh.count_instructions("hd", "/d/video.kicad_pcb", self.path("p"), run)
        self.assertEqual(n, COUNTS["video"])
        cmd = run.calls[0]
        self.assertEqual(cmd[:4], ["valgrind", "--tool=callgrind", "--callgrind-out-file=" + self.path("p"), "hd"])
        self.assertEqual(cmd[-2:], ["--threads", "1"])
        self.assertIn("--creepage-kicad", cmd)
        self.assertTrue(os.path.exists(self.path("p")))  # kept, to find the cause of a slowdown

    def test_completed_checks_have_exit_codes_0_2_3(self):
        for rc in (0, 2, 3):
            self.assertEqual(bh.count_instructions("hd", "video.kicad_pcb", self.path("p"), Tools(rc=rc)), 1000000)
        for rc in (1, 64, 137, -9):
            with self.assertRaisesRegex(bh.PerfError, "exit code %d.*valgrind says" % rc):
                bh.count_instructions("hd", "video.kicad_pcb", self.path("p"), Tools(rc=rc))

    def test_failures_are_errors(self):
        with open(self.path("p"), "w", encoding="utf-8") as f:
            f.write(PROFILE % (5, 5))  # left by an earlier run: must not be read
        for run, words in ((Tools(report=False), "failed"), (Tools(profile=None), "video"),
                           (Tools(profile="events: Ir\n"), "one instruction count"),
                           (Tools(raises={"valgrind": FileNotFoundError("valgrind")}), "could not start valgrind"),
                           (Tools(raises={"valgrind": subprocess.TimeoutExpired("x", 1)}), "did not end")):
            with self.assertRaisesRegex(bh.PerfError, words):
                bh.count_instructions("hd", "video.kicad_pcb", self.path("p"), run)

    def test_first_line(self):
        self.assertEqual(bh.first_line(["c++", "--version"], Tools()), "c++ 1.2")
        self.assertIsNone(bh.first_line(["c++", "--version"], Tools(raises={"c++": OSError()})))
        for p in (subprocess.CompletedProcess([], 1, "x", ""), subprocess.CompletedProcess([], 0, "", "")):
            self.assertIsNone(bh.first_line(["x"], lambda *a, **k: p))


class RecordTests(Case):
    def test_record(self):
        env = {"GITHUB_RUN_ID": "9", "GITHUB_REPOSITORY": "o/r", "GITHUB_REF": "refs/heads/main"}
        r = self.record(env=env, jobs=2)
        self.assertEqual({b: v["instructions"] for b, v in r["boards"].items()}, COUNTS)
        self.assertEqual((r["schema"], r["commit"], r["ref"]), (1, "abc123", "refs/heads/main"))
        self.assertEqual(r["run"], "https://github.com/o/r/actions/runs/9")
        self.assertEqual((r["tools"]["compiler"], r["tools"]["valgrind"]), ("c++ 1.2", "valgrind 1.2"))
        self.assertEqual(r["machine"]["cpus"], 4)
        # the stage times of every board that has them, not only the three
        self.assertEqual(set(r["stage_seconds"]), set(bh.BOARDS) | {"small"})
        self.assertEqual(r["stage_seconds"]["video"]["scan"], 0.5)
        self.assertEqual(sorted(os.listdir(self.path("prof"))), sorted(b + ".callgrind" for b in bh.BOARDS))

    def test_commit_from_the_environment_without_git(self):
        r = self.record(Tools(raises={"git": OSError()}), env={"GITHUB_SHA": "fff"})
        self.assertEqual((r["commit"], r["run"]), ("fff", None))

    def test_one_processor_is_refused(self):
        for cpus in (0, 1):
            with self.assertRaisesRegex(bh.PerfError, "one processor"):
                self.record(cpus=cpus)

    def test_stage_times_must_be_there(self):
        self.rows[0]["hyperdrc_timing"] = None
        with self.assertRaisesRegex(bh.PerfError, "no stage times for video"):
            self.record()

    def test_a_missing_demo_board_is_an_error(self):
        os.remove(os.path.join(self.demos, "video", "video.kicad_pcb"))
        with self.assertRaisesRegex(bh.PerfError, "not installed: video"):
            self.record()

    def test_one_failed_board_fails_the_record(self):
        run = Tools()

        def fail_wren(cmd, **kw):
            p = run(cmd, **kw)
            return subprocess.CompletedProcess(cmd, 137, "", "killed") if "vme-wren" in " ".join(cmd) else p
        with self.assertRaisesRegex(bh.PerfError, "vme-wren"):
            self.record(fail_wren, jobs=2)


class BudgetCase(Case):
    def setUp(self):
        super().setUp()
        self.rec = self.record()
        self.budget = bh.updated_budget(self.rec, None)


class CompareTests(BudgetCase):
    def test_equal(self):
        for r in bh.compare(self.rec, self.budget):
            self.assertEqual((r["change"], r["over"], r["under"]), (0, False, False))

    def test_the_limit_is_exact(self):
        for n, over, under in ((1020000, False, False), (1020001, True, False), (980000, False, False),
                               (979999, False, True)):
            self.rec["boards"]["video"]["instructions"] = n
            row = bh.compare(self.rec, self.budget)[0]
            self.assertEqual((row["over"], row["under"]), (over, under), n)

    def test_five_percent_on_one_board_is_over(self):
        for b in bh.BOARDS:
            rows = bh.compare(self.scaled(self.rec, 1.05, b), self.budget)
            self.assertEqual([r["board"] for r in rows if r["over"]], [b])

    def test_no_comparison_is_an_error(self):
        for what in ("record", "budget"):
            rec, bud = copy.deepcopy(self.rec), copy.deepcopy(self.budget)
            del {"record": rec, "budget": bud}[what]["boards"]["vme-wren"]
            with self.assertRaisesRegex(bh.PerfError, "the %s has no count for vme-wren" % what):
                bh.compare(rec, bud)
        self.budget["boards"]["video"]["inputs_sha256"] = "other"
        with self.assertRaisesRegex(bh.PerfError, "video: the files"):
            bh.compare(self.rec, self.budget)
        self.budget["arch"] = "other"
        with self.assertRaisesRegex(bh.PerfError, "the budget is for other"):
            bh.compare(self.rec, self.budget)

    def test_tools_note(self):
        self.assertIsNone(bh.tools_note(self.rec, self.budget))
        self.budget["tools"] = dict(self.budget["tools"], compiler="c++ 9")
        self.assertIn("compiler: c++ 1.2, budget c++ 9", bh.tools_note(self.rec, self.budget))

    def test_table(self):
        r = self.scaled(self.scaled(self.rec, 1.05, "video"), 0.5, "vme-wren")
        text = bh.table(bh.compare(r, self.budget), 2)
        self.assertIn("| video | 1.1 | 1.0 | +5.00% | **over the budget** |", text)
        self.assertIn("| vme-wren | 10.0 | 20.0 | -50.00% | below: lower the budget |", text)
        self.assertIn("| jetson-agx-thor-baseboard | 30.0 | 30.0 | +0.00% | ok |", text)

    def test_load_refuses_what_it_cannot_use(self):
        good = self.budget
        self.assertEqual(bh.load(self.write("b.json", good), "budget"), good)
        bad = [[], {}, dict(good, schema=2), dict(good, boards=[]), dict(good, tolerance_percent=None),
               dict(good, tolerance_percent=True), dict(good, tolerance_percent=-1), dict(good, tolerance_percent=100)]
        for entry in (None, {}, {"instructions": 0, "inputs_sha256": "x"}, {"instructions": True, "inputs_sha256": "x"},
                      {"instructions": 1.5, "inputs_sha256": "x"}, {"instructions": 5}):
            bad.append(dict(good, boards={"video": entry}))
        for data in bad:
            with self.assertRaises(bh.PerfError, msg=repr(data)):
                bh.load(self.write("b.json", data), "budget")
        with open(self.path("b.json"), "w", encoding="utf-8") as f:
            f.write("{")
        for p in (self.path("b.json"), self.path("none.json")):
            with self.assertRaisesRegex(bh.PerfError, "cannot read the budget"):
                bh.load(p, "budget")


class UpdateTests(BudgetCase):
    def test_first_budget(self):
        self.assertEqual(self.budget["tolerance_percent"], 2)
        self.assertEqual(self.budget["measured_at"], "abc123")
        self.assertEqual(self.budget["boards"], self.rec["boards"])

    def test_a_decrease_needs_no_cause_and_keeps_an_old_one(self):
        self.budget["boards"]["video"]["cause"] = "old"
        new = bh.updated_budget(self.scaled(self.rec, 0.9), self.budget)
        self.assertEqual(new["boards"]["video"]["instructions"], 900000)
        self.assertEqual(new["boards"]["video"]["cause"], "old")
        self.assertNotIn("cause", new["boards"]["vme-wren"])

    def test_an_increase_needs_a_cause(self):
        slow = self.scaled(self.rec, 1.01, "vme-wren")
        for cause in (None, "", "  "):
            with self.assertRaisesRegex(bh.PerfError, "vme-wren.*--cause"):
                bh.updated_budget(slow, self.budget, cause)
        new = bh.updated_budget(slow, dict(self.budget, tolerance_percent=1), " item 7: clusters, +1% ")
        self.assertEqual(new["boards"]["vme-wren"]["cause"], "item 7: clusters, +1%")
        self.assertNotIn("cause", new["boards"]["video"])
        self.assertEqual(new["tolerance_percent"], 1)

    def test_other_files_need_a_cause(self):
        self.budget["boards"]["video"]["inputs_sha256"] = "other"
        with self.assertRaisesRegex(bh.PerfError, "video"):
            bh.updated_budget(self.rec, self.budget)

    def test_a_record_from_another_processor_is_refused(self):
        self.rec["machine"]["arch"] = "other"
        with self.assertRaisesRegex(bh.PerfError, "from other"):
            bh.updated_budget(self.scaled(self.rec, 0.9), self.budget)

    def test_the_record_must_have_each_board(self):
        del self.rec["boards"]["video"]
        with self.assertRaisesRegex(bh.PerfError, "no count for video"):
            bh.updated_budget(self.rec, None)


class SelfTestTests(Case):
    def setUp(self):
        super().setUp()
        self.rec = self.record()

    def test_the_slowdown_is_found(self):
        run = Tools()
        found, msg = bh.self_test("hd", self.rec, 2, self.demos, run, env={"A": "b"})
        self.assertTrue(found)
        self.assertIn("+5.00%", msg)
        self.assertEqual([c[0] for c in run.calls], ["cc", "valgrind"])
        env = run.envs[1]
        self.assertEqual((env["A"], env["HD_SLOWDOWN_INSTRUCTIONS"]), ("b", "50000"))
        self.assertEqual(env["LD_PRELOAD"], run.calls[0][run.calls[0].index("-o") + 1])

    def test_a_slowdown_that_did_not_happen_or_is_too_large_fails(self):
        for slow in (0, 0.5, 2.0):
            found, msg = bh.self_test("hd", self.rec, 2, self.demos, Tools(slow=slow), env={})
            self.assertFalse(found)
            self.assertIn("not 5%", msg)

    def test_a_gate_that_does_not_find_it_fails(self):
        # a budget file with a tolerance that is too large
        found, msg = bh.self_test("hd", self.rec, 6, self.demos, Tools(), env={})
        self.assertFalse(found)
        self.assertIn("NOT found", msg)

    def test_errors(self):
        for run, words in ((Tools(cc_rc=1), "does not compile: cc: bad"),
                           (Tools(raises={"cc": OSError("no cc")}), "could not start the C compiler")):
            with self.assertRaisesRegex(bh.PerfError, words):
                bh.self_test("hd", self.rec, 2, self.demos, run)
        with self.assertRaisesRegex(bh.PerfError, "no count for video"):
            bh.self_test("hd", dict(self.rec, boards={}), 2, self.demos, Tools())

    @unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("cc"), "needs Linux and a C compiler")
    def test_the_source_compiles_and_loads(self):
        lib = self.path("s.so")
        subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-O2", "-shared", "-fPIC", "-o", lib, bh.SLOWDOWN_SOURCE],
                       check=True)
        for n in ("0", "1", "2", "1000"):
            p = subprocess.run(["true"], env=dict(os.environ, LD_PRELOAD=lib, HD_SLOWDOWN_INSTRUCTIONS=n),
                               capture_output=True, text=True, timeout=20)
            self.assertEqual((p.returncode, p.stderr), (0, ""))


class MainTests(Case):
    def test_the_whole_sequence(self):
        rec, bud = self.path("perf.json"), self.path("budget.json")
        record = ["record", "--hyperdrc", "hd", "--bench", self.path("bench.json"), "--out", rec,
                  "--profiles", self.path("prof"), "--demos", self.demos, "--jobs", "2"]
        rc, out, err = self.main(*record)
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("video: 1,000,000 instructions", out)
        self.assertEqual(self.main("check", "--record", rec, "--budget", bud)[0], 2)  # no budget is not a pass
        self.assertEqual(self.main("update", "--record", rec, "--budget", bud)[0], 0)
        rc, out, err = self.main("check", "--record", rec, "--budget", bud)
        self.assertEqual((rc, err), (0, ""))
        self.assertNotIn("The tools are not", out)
        rc, out, _ = self.main("self-test", "--hyperdrc", "hd", "--record", rec, "--budget", bud, "--demos", self.demos)
        self.assertEqual(rc, 0)
        self.assertIn("put in on purpose on video is found", out)
        # a commit that is 5% slower
        slower = Tools({b: n * 105 // 100 for b, n in COUNTS.items()})
        self.assertEqual(self.main(*record, runner=slower)[0], 0)
        rc, out, err = self.main("check", "--record", rec, "--budget", bud)
        self.assertEqual(rc, 1)
        self.assertIn("**over the budget**", out)
        self.assertIn("video, vme-wren, jetson-agx-thor-baseboard", err)
        rc, _, err = self.main("update", "--record", rec, "--budget", bud)
        self.assertEqual(rc, 2)
        self.assertIn("--cause", err)
        self.assertEqual(self.main("update", "--record", rec, "--budget", bud, "--cause", "why")[0], 0)
        self.assertEqual(self.main("check", "--record", rec, "--budget", bud)[0], 0)

    def test_self_test_failure_is_exit_1(self):
        rec = self.write("perf.json", self.record())
        rc, out, err = self.main("self-test", "--hyperdrc", "hd", "--record", rec, "--demos", self.demos,
                                 runner=Tools(slow=0))
        self.assertEqual((rc, out), (1, ""))
        self.assertIn("not 5%", err)

    def test_other_tools_are_named(self):
        r = self.record()
        rec, bud = self.write("perf.json", r), self.write("budget.json", bh.updated_budget(r, None))
        self.write("perf.json", dict(r, tools={"compiler": "new"}))
        rc, out, _ = self.main("check", "--record", rec, "--budget", bud)
        self.assertEqual(rc, 0)
        self.assertIn("compiler: new, budget c++ 1.2", out)

    def test_an_unreadable_bench_file(self):
        for name, data in (("x.json", []), ("y.json", {})):
            rc, _, err = self.main("record", "--hyperdrc", "hd", "--bench", self.write(name, data), "--out",
                                   self.path("o.json"))
            self.assertEqual(rc, 2)
            self.assertIn("cannot read", err)
        self.assertFalse(os.path.exists(self.path("o.json")))

    def test_a_failed_run_leaves_no_older_record(self):
        rec = self.write("perf.json", self.record())
        rc, _, err = self.main("record", "--hyperdrc", "hd", "--bench", self.path("bench.json"), "--out", rec,
                               "--profiles", self.path("prof"), "--demos", self.demos, runner=Tools(rc=137))
        self.assertEqual(rc, 2)
        self.assertIn("exit code 137", err)
        self.assertFalse(os.path.exists(rec))

    def test_reads_sys_argv(self):
        with mock.patch.object(sys, "argv", ["bench_history.py", "check", "--record", self.path("none.json")]):
            with redirect_stderr(io.StringIO()):
                self.assertEqual(bh.main(), 2)
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            bh.main([])


class RepositoryTests(unittest.TestCase):
    """The budget of this repository, and the steps of ci.yml that use it."""

    def test_the_budget(self):
        budget = bh.load(bh.BUDGET, "budget")
        self.assertEqual(sorted(budget["boards"]), sorted(bh.BOARDS))
        self.assertEqual((budget["tolerance_percent"], budget["arch"]), (2, "x86_64"))
        for b in budget["boards"].values():
            self.assertRegex(b["inputs_sha256"], r"^[0-9a-f]{64}$")

    def test_the_boards_are_demo_boards(self):
        self.assertLessEqual(set(bh.BOARDS), {os.path.basename(d) for d in bench.DEMOS})

    def test_ci_records_checks_and_proves_the_gate(self):
        with open(os.path.join(ROOT, ".github", "workflows", "ci.yml"), encoding="utf-8") as f:
            job = re.search(r"^  kicad-compare:\n(.*?)^  mps-token:", f.read(), re.S | re.M).group(1)
        at = [job.index("bench_history.py " + c) for c in ("record", "check", "self-test")]
        self.assertEqual(at, sorted(at))
        self.assertGreater(at[0], job.index("--json bench.json"))
        self.assertNotIn("continue-on-error", job)
        upload = job[job.index("upload-artifact"):]
        for name in ("perf.json", "perf-out/"):
            self.assertIn(name, upload)


if __name__ == "__main__":
    unittest.main()
