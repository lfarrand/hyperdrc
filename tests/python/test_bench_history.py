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
from pathlib import Path
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bench  # noqa: E402
import bench_history as bh  # noqa: E402
import edit_bench  # noqa: E402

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
        if cmd[0] == "sysctl":
            return subprocess.CompletedProcess(cmd, 0, "test processor\n", "")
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
        self.assertEqual(cmd[:2], ["valgrind", "--tool=callgrind"])
        self.assertTrue(cmd[2].startswith("--callgrind-out-file="))
        self.assertNotEqual(cmd[2].split("=", 1)[1], self.path("p"))
        self.assertEqual(cmd[3], "hd")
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


class EditRecordTests(Case):
    def setUp(self):
        super().setUp()
        self.rec = self.path("perf.json")
        self.edits = self.path("edit-bench.json")
        self.args = ["record", "--hyperdrc", "hd", "--bench", self.path("bench.json"),
                     "--edit-bench", self.edits, "--out", self.rec, "--profiles", self.path("prof"),
                     "--demos", self.demos]

        def measure(binary, path, repeats, **kwargs):
            name = os.path.splitext(os.path.basename(path))[0]
            offset = 10 if name == "vme-wren" else 0
            edits = {}
            for i, kind in enumerate(edit_bench.EDIT_TYPES):
                edits[kind] = edit_bench.summarize_samples([
                    {"wall_ms": offset + i + n, "check_ms": n, "total_ms": n + 1, "complete": n >= i}
                    for n in range(repeats)])
            return {"board": name, "initial": {"exit_code": 2, "complete": True}, "edits": edits}

        with mock.patch.object(edit_bench, "DEMO_ROOTS", [self.demos]), \
                mock.patch.object(edit_bench, "benchmark_board", side_effect=measure), redirect_stdout(io.StringIO()):
            self.assertEqual(edit_bench.main(["--hyperdrc", __file__, "--demos", "--threads", "8", "--repeats", "3",
                                              "--json", self.edits], runner=Tools()), 0)
        with open(self.edits, encoding="utf-8") as f:
            self.data = json.load(f)

    def test_record_includes_both_demos_and_keeps_the_count_gate(self):
        self.assertEqual(self.main(*self.args)[0], 0)
        record = bh.load(self.rec, "record")
        self.assertEqual(record["edit_loop"], {"schema_version": 1, "threads": 8, "repeats": 3,
                                               "boards": self.data["bench_record"]})
        boards = record["edit_loop"]["boards"]
        self.assertEqual(set(boards), {"jetson-agx-thor-baseboard", "vme-wren"})
        for edits in boards.values():
            self.assertEqual(set(edits), {"move_track", "add_via", "delete_footprint", "zone_refill"})
            for count, kind in enumerate(edit_bench.EDIT_TYPES):
                self.assertEqual(edits[kind]["incomplete_samples"], count)
        self.assertEqual(boards["vme-wren"]["zone_refill"]["wall_p95_ms"], 14.9)
        self.assertEqual(boards["jetson-agx-thor-baseboard"]["move_track"]["wall_median_ms"], 1)
        legacy = self.record()
        self.assertNotIn("edit_loop", legacy)
        self.assertEqual(record["stage_seconds"], legacy["stage_seconds"])
        self.assertEqual(bh.updated_budget(record, None), bh.updated_budget(legacy, None))
        budget = self.write("budget.json", bh.updated_budget(legacy, None))
        self.assertEqual(self.main("check", "--record", self.rec, "--budget", budget)[0], 0)
        self.write("perf.json", self.scaled(record, 1.05, "video"))
        self.assertEqual(self.main("check", "--record", self.rec, "--budget", budget)[0], 1)

    def test_short_commit_and_server_without_total_times(self):
        self.data["commit"] = "abc"
        self.data.pop("bench_record")
        stats = self.data["boards"][0]["edits"]["move_track"]
        stats.update(total_ms=None, total_median_ms=None, total_p95_ms=None)
        self.write("edit-bench.json", self.data)
        self.assertEqual(self.main(*self.args)[0], 0)
        self.assertEqual(bh.load(self.rec, "record")["edit_loop"]["boards"], edit_bench.to_bench_record(self.data))

    def assert_rejected(self):
        self.write("perf.json", {"stale": True})
        run = Tools()
        rc, _, err = self.main(*self.args, runner=run)
        self.assertEqual(rc, 2)
        self.assertIn("edit times", err)
        self.assertFalse(os.path.exists(self.rec))
        self.assertFalse(any(cmd[0] == "valgrind" for cmd in run.calls))

    def test_empty_incomplete_duplicate_or_stale_input(self):
        os.remove(self.edits)
        self.assert_rejected()
        with open(self.edits, "w", encoding="utf-8"):
            pass
        self.assert_rejected()
        first, second = self.data["boards"]
        for field, value in (("boards", []), ("boards", [first]), ("boards", [second, second]),
                             ("boards", [first, dict(second, edits={})]), ("schema_version", 2),
                             ("commit", "fff"), ("repeats", 0), ("threads", True), ("bench_record", {})):
            with self.subTest(field=field, value=value):
                self.write("edit-bench.json", dict(self.data, **{field: value}))
                self.assert_rejected()

    def test_bad_samples_or_summary(self):
        self.data.pop("bench_record")
        for field, value in (("samples", 0), ("wall_ms", []), ("check_ms", [0, -1, 2]),
                             ("total_ms", None), ("wall_p95_ms", float("inf")), ("check_median_ms", True),
                             ("wall_median_ms", float("nan")), ("total_p95_ms", 42)):
            with self.subTest(field=field, value=value):
                data = copy.deepcopy(self.data)
                data["boards"][1]["edits"]["add_via"][field] = value
                self.write("edit-bench.json", data)
                self.assert_rejected()

    def test_missing_malformed_or_inconsistent_completion(self):
        def reject(data):
            self.write("edit-bench.json", data)
            runner = Tools()
            rc, _, err = self.main(*self.args, runner=runner)
            self.assertEqual(rc, 2)
            self.assertIn("edit times", err)
            self.assertEqual(runner.calls, [])

        for bad in (False, 0.0, 1, None):
            data = copy.deepcopy(self.data)
            name = data["boards"][0]["board"]
            data["bench_record"][name]["move_track"]["incomplete_samples"] = bad
            reject(data)
        self.data.pop("bench_record")
        for field, bad in (("complete", None), ("complete", True), ("complete", [True, False]),
                           ("complete", [1, True, True]), ("complete", [True, True, False]),
                           ("incomplete_samples", False), ("incomplete_samples", 0.0),
                           ("incomplete_samples", 3), ("incomplete_samples", None)):
            data = copy.deepcopy(self.data)
            stats = data["boards"][0]["edits"]["move_track"]
            if bad is None:
                del stats[field]
            else:
                stats[field] = bad
            with self.subTest(field=field, bad=bad):
                reject(data)
        for code, flag in ((2, "true"), (0, False), (3, True), (2.0, True)):
            self.data["boards"][0]["initial"] = {"exit_code": code, "complete": flag}
            reject(self.data)

    def test_edit_board_in_another_folder_is_an_input_even_when_samples_are_bad(self):
        board = self.write("copy.kicad_pcb", {})
        project = self.write("copy.kicad_pro", {"project": True})
        self.data["boards"][0]["path"] = board
        for repeats in (3, 0):
            self.write("edit-bench.json", dict(self.data, repeats=repeats))
            runner = Tools()
            rc, _, err = self.main(*self.args, "--out", project, runner=runner)
            self.assertEqual(rc, 2)
            self.assertIn("cannot overwrite", err)
            self.assertEqual(runner.calls, [])
            self.assertEqual(json.loads(Path(project).read_text()), {"project": True})

    def test_record_and_profiles_cannot_overwrite_the_edit_file(self):
        os.link(self.edits, self.rec)
        self.assertEqual(self.main(*self.args)[0], 2)
        self.assertTrue(os.path.samefile(self.edits, self.rec))
        os.unlink(self.rec)
        os.mkdir(self.path("prof"))
        profile = self.path("prof", "video.callgrind")
        os.rename(self.edits, profile)
        self.assertEqual(self.main(*self.args, "--edit-bench", profile)[0], 2)
        with open(profile, encoding="utf-8") as f:
            self.assertEqual(json.load(f), self.data)


class RecordPathTests(Case):
    def setUp(self):
        super().setUp()
        self.exe = self.write("hd", {"binary": True})
        self.rec = self.path("perf.json")
        self.stage = self.path("bench.json")
        self.prof = self.path("prof")
        self.profile = self.path("prof", "video.callgrind")
        self.args = ["record", "--hyperdrc", self.exe, "--bench", self.stage,
                     "--profiles", self.prof, "--demos", self.demos, "--out", self.rec]
        self.boards = bench.demo_boards([self.demos])
        for board in self.boards:
            bh.write_json(board.replace(".kicad_pcb", ".kicad_dru"), {"rules": board})

    def reject(self, *args):
        runner = Tools()
        rc, _, err = self.main(*self.args, *args, runner=runner)
        self.assertEqual(rc, 2, err)
        self.assertEqual(runner.calls, [])
        return err

    def test_every_board_project_rules_and_measurement_is_reserved(self):
        os.mkdir(self.prof)
        for source in [self.exe, self.stage] + [p for b in self.boards for p in bh.board_files(b)]:
            with self.subTest(source=source):
                before = Path(source).read_bytes()
                self.assertIn("cannot overwrite", self.reject("--out", source))
                for alias in (self.rec, self.profile):
                    os.link(source, alias)
                    self.assertIn("cannot overwrite", self.reject())
                    self.assertTrue(os.path.samefile(alias, source))
                    os.unlink(alias)
                self.assertEqual(Path(source).read_bytes(), before)
        self.assertIn("cannot overwrite", self.reject("--out", self.profile))

    def test_absent_sidecar_and_its_directory_are_reserved(self):
        sidecar = self.boards[-1].replace(".kicad_pcb", ".kicad_dru")
        os.remove(sidecar)
        for path in (sidecar, os.path.join(os.path.dirname(sidecar), ".", os.path.basename(sidecar))):
            self.assertIn("cannot overwrite", self.reject("--out", path))
        self.assertIn("cannot overwrite", self.reject("--profiles", os.path.join(sidecar, "nested")))
        # Windows resolves ".." before makedirs can create the missing sidecar.
        parent = Path(sidecar) / ".."
        profiles = str(parent / "nested")
        if parent.is_dir():
            rc, _, err = self.main(*self.args, "--profiles", profiles)
            self.assertEqual(rc, 0, err)
            self.assertTrue((Path(sidecar).parent / "nested" / "video.callgrind").is_file())
        else:
            self.assertIn("cannot overwrite", self.reject("--profiles", profiles))
        self.assertFalse(os.path.lexists(sidecar))
        self.assertFalse(os.path.exists(self.prof))

    def test_protect_the_executable_found_on_path(self):
        with mock.patch.object(shutil, "which", return_value=self.exe):
            self.assertIn("cannot overwrite", self.reject("--hyperdrc", "hd", "--out", self.exe))
        self.assertTrue(os.path.isfile(self.exe))

    def test_symbolic_links_and_missing_targets(self):
        os.mkdir(self.prof)
        board = self.boards[0]
        sidecar = board.replace(".kicad_pcb", ".kicad_dru")
        os.remove(sidecar)
        try:
            os.symlink(board, self.profile)
        except OSError:
            self.skipTest("symbolic links unavailable")
        self.assertIn("cannot overwrite", self.reject())
        self.assertTrue(os.path.islink(self.profile))
        os.unlink(self.profile)
        os.symlink(sidecar, self.rec)
        self.assertIn("cannot overwrite", self.reject())
        self.assertTrue(os.path.islink(self.rec))
        self.assertFalse(os.path.exists(sidecar))

    def test_missing_or_invalid_inputs_do_not_delete_boards_or_start_tools(self):
        board = self.boards[0]
        before = Path(board).read_bytes()
        for flag in ("--bench", "--edit-bench"):
            for path in (self.path("missing"), self.write("bad.json", {})):
                self.reject(flag, path, "--out", board)
                self.assertEqual(Path(board).read_bytes(), before)
                self.assertIn("cannot read", self.reject(flag, path))
        os.remove(self.boards[-1])
        self.assertIn("not installed", self.reject("--out", board))
        self.assertEqual(Path(board).read_bytes(), before)
        self.assertFalse(os.path.exists(self.prof))

    def test_malformed_stage_rows_are_rejected_before_measurement(self):
        for rows in (None, ["wrong"], [{"path": 5}], [{"hyperdrc_timing": {"total": 1.5}}]):
            self.write("bench.json", {"rows": rows})
            self.assertIn("cannot read", self.reject())

    def test_unreadable_input_and_path_errors_stop_before_tools(self):
        source = self.boards[-1].replace(".kicad_pcb", ".kicad_pro")
        real_open = open

        def fail_read(name, *args, **kwargs):
            if name == source:
                raise PermissionError("blocked read")
            return real_open(name, *args, **kwargs)

        with mock.patch("builtins.open", side_effect=fail_read):
            self.assertIn("blocked read", self.reject())
        with mock.patch.object(os.path, "samefile", side_effect=PermissionError("blocked stat")):
            self.assertIn("blocked stat", self.reject())
        self.assertFalse(os.path.exists(self.prof))

    def test_also_protect_other_demos_and_boards_in_stage_times(self):
        board = self.write("extra.kicad_pcb", {})
        self.write("bench.json", {"rows": self.rows + [{"board": "extra", "path": board}]})
        self.assertIn("cannot overwrite", self.reject("--out", board))
        extra = self.path("demos", "ecc83", "ecc83-pp.kicad_pcb")
        os.makedirs(os.path.dirname(extra))
        bh.write_json(extra, {})
        self.assertIn("cannot overwrite", self.reject("--out", extra))

    def test_late_links_never_receive_the_profile_or_record(self):
        source = self.boards[-1].replace(".kicad_pcb", ".kicad_pro")
        before = Path(source).read_bytes()
        os.mkdir(self.prof)
        for when, alias in (("git", self.profile), ("measure", self.profile),
                            ("measure", self.path("prof", "vme-wren.callgrind")), ("version", self.rec)):
            tools = Tools()

            def redirect(cmd, **kwargs):
                first = "--tool=callgrind" in cmd and cmd[cmd.index("--input") + 1].endswith("video.kicad_pcb")
                if ((when == "git" and cmd[0] == "git") or (when == "measure" and first) or
                        (when == "version" and cmd[0] == "c++")):
                    os.link(source, alias)
                return tools(cmd, **kwargs)

            with self.subTest(when=when, alias=alias):
                rc, _, err = self.main(*self.args, runner=redirect)
                self.assertEqual(rc, 2, err)
                self.assertIn("cannot overwrite", err)
                self.assertTrue(os.path.samefile(source, alias))
                self.assertEqual(Path(source).read_bytes(), before)
                if when == "git":
                    self.assertEqual([cmd[0] for cmd in tools.calls], ["git"])
                os.unlink(alias)
        # A normal rerun replaces stale profiles and writes a usable record.
        self.assertEqual(self.main(*self.args)[0], 0)
        self.assertEqual(bh.load(self.rec, "record")["boards"]["video"]["instructions"], COUNTS["video"])
        self.assertEqual(bh.parse_callgrind(Path(self.profile).read_text()), COUNTS["video"])

    def test_link_created_at_the_final_open_cannot_truncate_an_input(self):
        source = self.boards[0]
        before = Path(source).read_bytes()
        real_open = open
        for target in (self.profile, self.rec):
            def insert_link(path, mode="r", **kw):
                if path == target and mode.startswith("x"):
                    os.link(source, target)
                return real_open(path, mode, **kw)

            with mock.patch("builtins.open", side_effect=insert_link):
                self.assertEqual(self.main(*self.args)[0], 2)
            self.assertTrue(os.path.samefile(source, target))
            self.assertEqual(Path(source).read_bytes(), before)
            os.unlink(target)

    def test_count_cannot_replace_its_own_board(self):
        runner = Tools()
        with self.assertRaisesRegex(bh.PerfError, "cannot overwrite"):
            bh.count_instructions(self.exe, self.boards[0], self.boards[0], runner)
        self.assertFalse(runner.calls)
        os.remove(self.boards[0])
        with self.assertRaises(FileNotFoundError):
            bh.inputs_digest(self.boards[0])

    def test_input_change_during_callgrind_cannot_certify_a_count(self):
        tools = Tools()

        def change(cmd, **kwargs):
            if "--tool=callgrind" in cmd:
                Path(cmd[cmd.index("--input") + 1]).write_text("changed")
            return tools(cmd, **kwargs)

        rc, _, err = self.main(*self.args, runner=change)
        self.assertEqual(rc, 2)
        self.assertIn("inputs changed", err)
        self.assertFalse(os.path.exists(self.rec))

    def test_earlier_board_must_still_match_at_publication(self):
        rules = Path(self.demos, "video", "video.kicad_dru")
        for when in ("vme-wren", "c++", "valgrind"):
            tools = Tools()

            def change(cmd, **kwargs):
                if ("--input" in cmd and Path(cmd[cmd.index("--input") + 1]).stem == when
                        or "--version" in cmd and cmd[0] == when):
                    rules.write_text(when)
                return tools(cmd, **kwargs)

            with self.subTest(when=when):
                rc, _, err = self.main(*self.args, "--jobs", "1", runner=change)
                self.assertEqual(rc, 2)
                self.assertIn("video: board inputs changed", err)
                self.assertFalse(os.path.exists(self.rec))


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
        edits = job[job.index("python3 tools/edit_bench.py"):at[0]]
        self.assertIn("--demos", edits)
        self.assertIn("--json edit-bench.json", edits)
        self.assertIn("--edit-bench edit-bench.json", job[at[0]:at[1]])
        self.assertNotIn("continue-on-error", job)
        upload = job[job.index("upload-artifact"):]
        for name in ("perf.json", "perf-out/", "edit-bench.json"):
            self.assertIn(name, upload)


if __name__ == "__main__":
    unittest.main()
