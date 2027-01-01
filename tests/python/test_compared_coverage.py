#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/compared_coverage.py on a small source tree and small gcov output: they need no
KiCad, no compiler and no gcov."""
import io
import json
import ntpath
import os
import posixpath
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock
from unittest.mock import patch

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bench  # noqa: E402
import compared_coverage as cc  # noqa: E402


def lines(counts):
    return [{"line_number": n, "count": c} for n, c in counts.items()]


def function(name, first, last):
    return {"demangled_name": name, "start_line": first, "end_line": last}


class Tree(unittest.TestCase):
    """A repository with two source files and a header, a build of it, and KiCad's demo boards."""

    def setUp(self):
        self.tmp = os.path.realpath(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.tmp)
        self.root = os.path.join(self.tmp, "repo")
        self.build = os.path.join(self.root, "build")
        self.demos = os.path.join(self.tmp, "demos")
        self.baseline = os.path.join(self.tmp, "baseline.json")
        self.json = os.path.join(self.tmp, "out.json")
        for f in ("src/a.cpp", "src/b.cpp", "src/h.hpp", "tests/kicad/one.kicad_pcb", "tests/kicad/two.kicad_pcb"):
            self.write(os.path.join(self.root, f))
        self.write(os.path.join(self.root, "tests/kicad/expect.json"), json.dumps({"boards": {"one": {}, "two": {}}}))
        for d in bench.DEMOS:
            self.write(os.path.join(self.demos, d + ".kicad_pcb"))
        self.notes = {s: os.path.join(self.build, "CMakeFiles", target, "src", s + ".gcno")
                      for s, target in (("a.cpp", "hd_core.dir"), ("b.cpp", "hyperdrc.dir"))}
        for p in self.notes.values():
            self.write(p, "notes")
        src = os.path.join(self.root, "src")
        header = {"file": os.path.join(src, "h.hpp"), "functions": [function("hd::twice(int)", 1, 3)]}
        self.gcov = {
            "a.cpp": {"gcc_version": "13.3.0", "files": [
                # f: 2 of 5 lines not run, one of them in a lambda inside it. g: not run.
                {"file": os.path.join(src, "a.cpp"), "lines": lines({10: 1, 11: 4, 12: 0, 13: 0, 14: 1, 20: 0, 21: 0, 22: 0, 30: 0}),
                 "functions": [function("hd::(anonymous namespace)::f(int)::{lambda(int)#1}::operator()(int) const", 12, 13),
                               function("hd::(anonymous namespace)::f(int)", 10, 14), function("void hd::S::g<int>(int)", 20, 22)]},
                dict(header, lines=lines({1: 0, 2: 0, 3: 1})),
                {"file": "/usr/include/c++/13/vector", "lines": lines({5: 0}), "functions": []}]},
            "b.cpp": {"gcc_version": "13.3.0", "files": [
                {"file": os.path.join(src, "b.cpp"), "lines": lines({1: 1}), "functions": [function("main", 1, 1)]},
                dict(header, lines=lines({1: 1, 2: 0, 3: 0}))]}}
        self.boards = []
        self.comparisons = []
        self.hyperdrc_rc = 0
        self.gcov_result = None        # (exit code, stdout, stderr) in place of the JSON
        self.no_counters_for = None

    def write(self, path, text=""):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)

    def runner(self, cmd, env=None, capture_output=True, text=True):
        if cmd[0] == "gcov":
            # gcov needs the notes beside the counters.
            self.assertTrue(os.path.exists(cmd[-1]) and os.path.exists(cmd[-1][:-len(".gcda")] + ".gcno"))
            if self.gcov_result:
                return subprocess.CompletedProcess(cmd, *self.gcov_result)
            return subprocess.CompletedProcess(cmd, 0, json.dumps(self.gcov[os.path.basename(cmd[-1])[:-len(".gcda")]]), "")
        board = cmd[cmd.index("--input") + 1]
        if "--timing" in cmd:
            self.boards.append(board)
        else:
            self.comparisons.append((board, cmd[cmd.index("-q") + 1:]))
        if "--exit-code-violations" not in cmd and ("--timing" in cmd or "kicad-json" in cmd):
            self.assertIn("--creepage-kicad", cmd)
            self.assertIn("--all-track-errors", cmd)
        self.assertNotIn("GCOV_PREFIX_STRIP", env)
        for source, p in self.notes.items():
            if source != self.no_counters_for:
                self.write(cc.counter_path(os.path.realpath(p), env["GCOV_PREFIX"]), "counters")
        self.write(cmd[cmd.index("--report") + 1], "{}")
        return subprocess.CompletedProcess(cmd, self.hyperdrc_rc, "", "it broke")

    def main(self, *extra):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = cc.main(["--build", self.build, "--demos", self.demos, "--baseline", self.baseline, "--json", self.json]
                         + list(extra), runner=self.runner, root=self.root)
        return rc, out.getvalue(), err.getvalue()

    def set_baseline(self, n, **files):
        self.write(self.baseline, json.dumps({"schema": 1, "lines_not_run": n, "gcc": "13.3.0",
                                              "files": {k.replace("_", "."): v for k, v in files.items()}}))

    def assertNoNumber(self, message, *extra):
        """Exit code 2, the cause on stderr, nothing on stdout and no result file."""
        self.write(self.json, "old")
        rc, out, err = self.main(*extra)
        self.assertEqual((rc, out), (2, ""))
        self.assertIn(message, err)
        self.assertFalse(os.path.exists(self.json))


class GateTests(Tree):
    def test_export_once_per_schematic_for_both_comparisons(self):
        boards = [os.path.join(self.tmp, folder, "same name.kicad_pcb") for folder in ("a", "b", "c")]
        exports, checks = {}, []
        for board in boards:
            self.write(board)
            self.write(os.path.splitext(board)[0] + ".net", "stale")
        for board in boards[:2]:
            self.write(os.path.splitext(board)[0] + ".kicad_sch", "(kicad_sch)")
        self.write(os.path.splitext(boards[0])[0] + ".kicad_dru", "(rule r (constraint creepage (min 1mm)))")

        def run(cmd, **kw):
            if cmd[0] == "cli":
                self.assertEqual(cmd[1:5], ["sch", "export", "netlist", "--output"])
                board = os.path.splitext(cmd[-1])[0] + ".kicad_pcb"
                self.assertNotIn(board, exports)
                self.assertTrue(cmd[5].endswith(".net"))
                self.assertFalse(os.path.exists(cmd[5]))
                exports[board] = cmd[5]
                self.write(cmd[5], "fresh")
                return subprocess.CompletedProcess(cmd, 0)
            board = cmd[cmd.index("--input") + 1]
            if board in boards[:2] and "--creepage-kicad" in cmd:
                self.assertEqual(cmd.count("--netlist"), 1)
                self.assertEqual(cmd[cmd.index("--netlist") + 1], exports[board])
                self.assertTrue(os.path.isfile(exports[board]))
                checks.append((board, "--timing" in cmd))
            else:
                self.assertNotIn("--netlist", cmd)
            return self.runner(cmd, **kw)

        with mock.patch.dict(os.environ, KICAD_CLI="cli"):
            cc.run_boards("hd", boards, self.tmp, run, jobs=2)
        self.assertCountEqual(checks, [(b, timing) for b in boards[:2] for timing in (True, False)])
        self.assertEqual(len(set(exports.values())), 2)
        for path in exports.values():
            self.assertFalse(os.path.exists(path))
        for board in boards:
            with open(os.path.splitext(board)[0] + ".net", encoding="utf-8") as f:
                self.assertEqual(f.read(), "stale")

    def test_schematic_failure_cannot_give_a_partial_number(self):
        self.set_baseline(7, a_cpp=7)
        sheet = os.path.join(self.root, "tests/kicad/one.kicad_sch")
        self.write(sheet, "(kicad_sch)")
        with mock.patch.object(bench, "find_kicad_cli", return_value=None):
            self.assertNoNumber("kicad-cli is required")
        run = self.runner

        def export(cmd, **kw):
            if cmd[0] != "cli":
                return run(cmd, **kw)
            if change:
                self.write(cmd[5], "netlist")
                self.write(sheet, "(kicad_sch (version 1))")
            return subprocess.CompletedProcess(cmd, 0)

        self.runner = export
        with mock.patch.dict(os.environ, KICAD_CLI="cli"):
            change = False
            self.assertNoNumber("wrote no netlist", "--jobs", "1")
            change = True
            self.assertNoNumber("schematic changed")
            self.write(sheet, '(kicad_sch (sheet (property "Sheetfile" "missing.kicad_sch")))')
            self.assertNoNumber("missing.kicad_sch")
            self.write(sheet, "(invalid)")
            self.assertNoNumber("invalid schematic")

    def test_jobs_controls_board_parallelism(self):
        self.set_baseline(7, a_cpp=7)
        for args, jobs in [([], 2), (["--jobs", "1"], 1), (["--jobs", "4"], 4)]:
            with self.subTest(args=args), patch.object(cc, "ThreadPoolExecutor", wraps=cc.ThreadPoolExecutor) as pool:
                self.assertEqual(self.main(*args)[0], 0)
                pool.assert_called_once_with(jobs)

    def test_invalid_jobs_rejected_before_running_boards(self):
        for value in ("0", "-1", "1.5"):
            with self.subTest(value=value), self.assertRaises(SystemExit) as error:
                self.main("--jobs", value)
            self.assertEqual(error.exception.code, 2)
        self.assertEqual(self.boards, [])

    def test_equal_to_the_baseline(self):
        self.set_baseline(7, a_cpp=6, h_hpp=1)
        rc, out, err = self.main()
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("**7** of 13 lines (53.8%), on 15 boards. Baseline 7: equal to the baseline.", out)
        # The largest function first; the lambda's lines are f's.
        rows = [line for line in out.splitlines() if line.startswith("| `")]
        self.assertEqual(rows, ["| `S::g` | `src/a.cpp:20` | 3 | 3 |", "| `f` | `src/a.cpp:10` | 2 | 5 |",
                                "| `(no function)` | `src/a.cpp:0` | 1 | 1 |", "| `twice` | `src/h.hpp:1` | 1 | 3 |"])
        with open(self.json, encoding="utf-8") as f:
            data = json.load(f)
        self.assertEqual(data["files"]["a.cpp"], {"not_run": 6, "lines": 9, "where": "12-13, 20-22, 30"})
        self.assertEqual(data["files"]["h.hpp"], {"not_run": 1, "lines": 3, "where": "2"})  # run in one file is run
        self.assertEqual(list(data["files"]), ["a.cpp", "b.cpp", "h.hpp"])                  # not the C++ library

    def test_each_board_runs_once_in_each_compared_format(self):
        self.set_baseline(7, a_cpp=7)
        self.main()
        names = [os.path.splitext(os.path.basename(b))[0] for b in self.boards]
        self.assertEqual(sorted(names), sorted([os.path.basename(d) for d in bench.DEMOS] + ["one", "two"]))
        self.assertCountEqual([(b, args[:-2]) for b, args in self.comparisons],
                              [(b, bench.kicad_report_options(b)) for b in self.boards])
        for _, args in self.comparisons:
            self.assertEqual(args[-2], "--creepage-table")
            self.assertTrue(args[-1].endswith(".json.csv"))

    def test_baseline_reports_use_the_same_board(self):
        boards = [name + ".kicad_pcb" for name in bench.BASELINE_BOARDS]
        cc.run_boards("hd", boards + ["another.kicad_pcb"], self.tmp, self.runner, jobs=1)
        runs = [(b, args[:-1]) for b, args in self.comparisons if "--baseline" in args]
        self.assertEqual(runs, [(b, bench.BASELINE_OPTIONS) for b in boards])

    def test_silk_text_uses_the_matching_project(self):
        def run(cmd, **kwargs):
            if "kicad-report" in cmd:
                self.assertEqual(cmd[cmd.index("--project") + 1], "silk_dimensions.kicad_pro")
                self.assertEqual(cmd[-2:], ["--only", "silk_over_copper"])
                self.assertIn("GCOV_PREFIX", kwargs["env"])
                return subprocess.CompletedProcess(cmd, 2, "report", "")
            return self.runner(cmd, **kwargs)

        cc.run_boards("hd", ["silk_dimensions.kicad_pcb"], self.tmp, run)

    def test_surface_fixtures_run_the_selected_sarif_checks(self):
        cc.run_boards("hd", ["mask.kicad_pcb", "another.kicad_pcb"], self.tmp, self.runner, jobs=1)
        plain, marked = [(board, args) for board, args in self.comparisons if "sarif" in args]
        self.assertEqual(plain, ("mask.kicad_pcb", bench.SURFACE_OPTIONS))
        self.assertEqual(marked[0], plain[0])
        self.assertEqual(marked[1][:-1], bench.SURFACE_OPTIONS + ["--baseline"])
        self.assertTrue(marked[1][-1].endswith("0.json.baseline"))

    def test_severity_runs_only_on_the_two_compared_boards(self):
        boards = [name + ".kicad_pcb" for name in bench.SEVERITY_BOARDS]
        cc.run_boards("hd", boards + ["another.kicad_pcb"], self.tmp, self.runner, jobs=1)
        runs = [(b, args) for b, args in self.comparisons if "--exit-code-violations" in args]
        self.assertEqual(runs, [(b, opts + ["--exit-code-violations"]) for b in boards for opts in bench.SEVERITY_OPTIONS])

    def test_physical_creepage_runs_on_creepage_fixtures_only(self):
        slot = os.path.join(self.tmp, "creep_slot.kicad_pcb")
        notch = os.path.join(self.tmp, "creep_notch.kicad_pcb")
        plain = os.path.join(self.tmp, "plain.kicad_pcb")
        other = os.path.join(self.tmp, "other_rule.kicad_pcb")
        commented = os.path.join(self.tmp, "comment_only.kicad_pcb")
        for p in (slot, notch, plain, other, commented):
            self.write(p)
        self.write(os.path.join(self.tmp, "creep_notch.kicad_dru"), "(version 1) (rule r (constraint creepage (min 1mm)))\n")
        self.write(os.path.join(self.tmp, "creep_slot.kicad_dru"), "(version 1) (rule \"r#1\" (constraint creepage (min 1mm)))\n")
        self.write(os.path.join(self.tmp, "other_rule.kicad_dru"), "(version 1) (rule r (constraint clearance (min 0.2mm)))\n")
        self.write(os.path.join(self.tmp, "comment_only.kicad_dru"), "(version 1)\n# creepage is disabled here\n(rule r (constraint clearance (min 0.2mm)))\n")
        cc.run_boards("hd", [slot, notch, plain, other, commented], self.tmp, self.runner, jobs=1)
        self.assertEqual(self.boards, [slot, notch, plain, other, commented])
        phys = [(b, args) for b, args in self.comparisons if "kicad-json" not in args and "--exit-code-violations" not in args]
        self.assertEqual(phys, [
            (slot, ["--all-track-errors"]),
            (slot, ["--all-track-errors", "--creepage-groove-um", "250"]),
            (slot, ["--all-track-errors", "--pollution-degree", "2"]),
            (notch, ["--all-track-errors"]),
            (notch, ["--all-track-errors", "--creepage-groove-um", "250"]),
        ])
        # KiCad comparison runs remain strictly in --creepage-kicad mode.
        kicad_runs = [(b, args) for b, args in self.comparisons if "kicad-json" in args]
        self.assertEqual(len(kicad_runs), 5)
        for _, args in kicad_runs:
            self.assertIn("--creepage-kicad", args)

    def test_physical_groove_runs_require_their_fixture_rules(self):
        for name, count in (("creep_slot", 3), ("creep_notch", 2)):
            board = os.path.join(ROOT, "tests", "kicad", name + ".kicad_pcb")
            self.assertEqual(len(cc.physical_creepage_options(board)), count)
            copy = os.path.join(self.tmp, name + ".kicad_pcb")
            self.write(copy)
            self.write(os.path.splitext(copy)[0] + ".kicad_dru", "# creepage rule removed")
            with self.assertRaisesRegex(cc.CoverageError, name + " needs a creepage rule"):
                cc.run_boards("hd", [copy], self.tmp, self.runner, jobs=1)

    def test_invalid_json_report_fails_coverage(self):
        run = self.runner

        def bad_json(cmd, **kw):
            res = run(cmd, **kw)
            if "kicad-json" in cmd:
                self.write(cmd[cmd.index("--report") + 1], "{bad")
            return res
        self.runner = bad_json
        self.set_baseline(7, a_cpp=7)
        self.assertNoNumber("invalid report")

    def test_only_severity_runs_accept_exit_five(self):
        def use_five(cmd, **kw):
            result = self.runner(cmd, **kw)
            if "--exit-code-violations" in cmd or ("kicad-json" in cmd and bad):
                result.returncode = 5
            return result
        bad = False
        cc.run_boards("hd", ["severities.kicad_pcb"], self.tmp, use_five, jobs=1)
        bad = True
        with self.assertRaisesRegex(cc.CoverageError, "kicad-json.*exit 5"):
            cc.run_boards("hd", ["severities.kicad_pcb"], self.tmp, use_five, jobs=1)

    def test_no_stale_report_after_a_failed_second_run(self):
        run = self.runner

        def no_report(cmd, **kw):
            if "kicad-json" in cmd:
                return subprocess.CompletedProcess(cmd, 0, "", "")
            return run(cmd, **kw)
        self.runner = no_report
        self.set_baseline(7, a_cpp=7)
        self.assertNoNumber("no report")

    def test_above_the_baseline_fails_and_names_the_files(self):
        self.set_baseline(6, a_cpp=5, h_hpp=1)
        rc, out, err = self.main()
        self.assertEqual(rc, 1)
        self.assertIn("Baseline 6: **above the baseline**.", out)
        self.assertIn("More lines in: `a.cpp` (6, was 5).", out)
        self.assertIn("7 lines of src/ run on no compared board, the baseline is 6", err)
        self.assertTrue(os.path.exists(self.json))  # the artifact says which lines

    def test_below_the_baseline_passes_and_asks_for_a_new_one(self):
        self.set_baseline(8, a_cpp=8)
        rc, out, _ = self.main()
        self.assertEqual(rc, 0)
        self.assertIn("below the baseline: write a new one with `--update`", out)

    def test_another_compiler_is_named(self):
        self.set_baseline(7, a_cpp=7)
        for doc in self.gcov.values():
            doc["gcc_version"] = "14.2.0"
        self.assertIn("The baseline is from GCC 13.3.0, this number from GCC 14.2.0", self.main()[1])

    def test_the_counters_of_the_build_stay_as_they_are(self):
        self.set_baseline(7, a_cpp=7)
        old = self.notes["a.cpp"][:-len(".gcno")] + ".gcda"
        self.write(old, "unit tests")
        self.main()
        with open(old, encoding="utf-8") as f:
            self.assertEqual(f.read(), "unit tests")

    def test_invalid_json_report_fails_physical_creepage_run(self):
        self.write(os.path.join(self.root, "tests/kicad/one.kicad_dru"), "(version 1) (rule r (constraint creepage (min 1mm)))\n")
        run = self.runner

        def bad_json(cmd, **kw):
            res = run(cmd, **kw)
            if cmd[0] != "gcov" and "--timing" not in cmd and "--format" not in cmd:
                self.write(cmd[cmd.index("--report") + 1], "{bad")
            return res
        self.runner = bad_json
        self.set_baseline(7, a_cpp=7)
        self.assertNoNumber("invalid report")

    def test_physical_creepage_nonzero_exit_fails_coverage(self):
        self.write(os.path.join(self.root, "tests/kicad/one.kicad_dru"), "(version 1) (rule r (constraint creepage (min 1mm)))\n")
        run = self.runner

        def fail_phys(cmd, **kw):
            res = run(cmd, **kw)
            if cmd[0] != "gcov" and "--timing" not in cmd and "--format" not in cmd:
                return subprocess.CompletedProcess(cmd, 1, "", "phys failed")
            return res
        self.runner = fail_phys
        self.set_baseline(7, a_cpp=7)
        self.assertNoNumber("hyperdrc failed on")


class MissingDataTests(Tree):
    """A part of the data is never enough."""

    def setUp(self):
        super().setUp()
        self.set_baseline(100, a_cpp=100)

    def test_a_missing_demo_board(self):
        os.remove(os.path.join(self.demos, bench.DEMOS[3] + ".kicad_pcb"))
        self.assertNoNumber("demo boards are not installed: " + bench.DEMOS[3])
        self.assertEqual(self.boards, [])

    def test_no_demo_folder(self):
        shutil.rmtree(self.demos)
        self.assertNoNumber("demo boards are not installed")

    def test_a_missing_fixture(self):
        os.remove(os.path.join(self.root, "tests/kicad/two.kicad_pcb"))
        self.assertNoNumber("do not have the same boards: two")

    def test_a_fixture_that_is_not_in_expect_json(self):
        self.write(os.path.join(self.root, "tests/kicad/three.kicad_pcb"))
        self.assertNoNumber("do not have the same boards: three")

    def test_expect_json_cannot_be_read(self):
        self.write(os.path.join(self.root, "tests/kicad/expect.json"), "{")
        self.assertNoNumber("cannot read tests/kicad/expect.json")

    def test_no_fixtures(self):
        for n in ("one", "two"):
            os.remove(os.path.join(self.root, "tests/kicad", n + ".kicad_pcb"))
        self.write(os.path.join(self.root, "tests/kicad/expect.json"), '{"boards": {}}')
        self.assertNoNumber("do not have the same boards: none")

    def test_hyperdrc_fails(self):
        self.hyperdrc_rc = 1
        self.assertNoNumber("hyperdrc failed on")

    def test_no_sources(self):
        shutil.rmtree(os.path.join(self.root, "src"))
        self.assertNoNumber("no source files in")

    def test_a_source_file_without_notes(self):
        self.write(os.path.join(self.root, "src/new.cpp"))
        self.assertNoNumber("No .gcno file for new.cpp")

    def test_a_source_file_compiled_two_times(self):
        self.write(os.path.join(self.build, "CMakeFiles/other.dir/src/a.cpp.gcno"))
        self.assertNoNumber("a.cpp was compiled two times")

    def test_no_counters(self):
        self.no_counters_for = "b.cpp"
        self.assertNoNumber("no counters for b.cpp")

    def test_gcov_fails(self):
        for result, message in (((1, "", "bad file"), "gcov failed"), ((0, "not json", ""), "cannot read gcov's output"),
                                ((0, "[]", ""), "cannot read gcov's output"),
                                ((0, "{}", "a.gcda:stamp mismatch with notes file"), "from another build")):
            with self.subTest(message):
                self.gcov_result = result
                self.assertNoNumber(message)

    def test_gcov_is_not_installed(self):
        run = self.runner

        def no_gcov(cmd, **kw):
            if cmd[0] == "gcov":
                raise FileNotFoundError("gcov")
            return run(cmd, **kw)
        self.runner = no_gcov
        self.assertNoNumber("could not start gcov")

    def test_gcov_has_no_lines_for_a_file(self):
        self.gcov["b.cpp"]["files"][0]["lines"] = []
        self.assertNoNumber("gcov has no lines for b.cpp")

    def test_a_baseline_that_is_not_correct(self):
        good = {"schema": 1, "lines_not_run": 7, "gcc": "13.3.0", "files": {"a.cpp": 7}}
        for bad in ({"schema": 2}, {"lines_not_run": "7"}, {"lines_not_run": -1}, {"lines_not_run": 8}, {"files": None},
                    {"files": {"a.cpp": 7.0}}, {"lines_not_run": True, "files": {"a.cpp": 1}}):
            with self.subTest(bad):
                self.write(self.baseline, json.dumps(dict(good, **bad)))
                self.assertNoNumber("is not a correct baseline")
        self.write(self.baseline, "[]")
        self.assertNoNumber("is not a correct baseline")
        os.remove(self.baseline)
        self.assertNoNumber("cannot read the baseline")


class UpdateTests(Tree):
    def read(self):
        with open(self.baseline, encoding="utf-8") as f:
            return json.load(f)

    def test_the_first_baseline(self):
        self.assertEqual(self.main("--update")[0], 0)
        self.assertEqual(self.read(), {"schema": 1, "lines_not_run": 7, "gcc": "13.3.0", "files": {"a.cpp": 6, "h.hpp": 1}})
        self.assertEqual(self.main()[0], 0)

    def test_a_decrease_needs_no_cause(self):
        self.set_baseline(9, a_cpp=9)
        self.assertEqual(self.main("--update")[0], 0)
        self.assertEqual(self.read()["lines_not_run"], 7)

    def test_an_increase_needs_a_cause(self):
        self.set_baseline(6, a_cpp=6)
        for extra in ([], ["--cause", "  "]):
            rc, _, err = self.main("--update", *extra)
            self.assertEqual(rc, 2)
            self.assertIn("goes from 6 to 7 lines", err)
            self.assertEqual(self.read()["lines_not_run"], 6)
        self.assertEqual(self.main("--update", "--cause", "KiCad has no such check")[0], 0)
        self.assertEqual(self.read()["cause"], "KiCad has no such check")
        self.assertEqual(self.main("--update")[0], 0)  # no change: the cause stays
        self.assertEqual(self.read()["cause"], "KiCad has no such check")


class NameTests(unittest.TestCase):
    def test_short_name(self):
        for name, want in (
                ("main", "main"),
                ("hd::run_drc(hd::Board const&, int)", "run_drc"),
                ("hd::(anonymous namespace)::Checker::pads(std::vector<int, std::allocator<int> >&) const", "Checker::pads"),
                ("std::vector<int, std::allocator<int> > hd::f<int>(int)", "f"),
                ("double hd::creep::box_min<hd::G::cross(int)::{lambda(double)#1}&>(double)", "creep::box_min"),
                ("hd::Less::operator()(int, int) const", "Less::operator()"),
                ("hd::operator<(hd::A const&, hd::A const&)", "operator<"),
                ("std::ostream& hd::operator<<(std::ostream&, hd::A const&)", "operator<<"),
                ("hd::A::operator bool() const", "A::operator bool")):
            self.assertEqual(cc.short_name(name), want)

    def test_ranges(self):
        self.assertEqual(cc.ranges([9, 3, 5, 4]), "3-5, 9")
        self.assertEqual(cc.ranges([]), "")

    def test_counter_path_strips_windows_drive(self):
        self.assertEqual(
            cc.counter_path("/repo/build/a.cpp.gcno", "/tmp/gcov-1", pathmod=posixpath),
            "/tmp/gcov-1/repo/build/a.cpp.gcda",
        )
        self.assertEqual(
            cc.counter_path(r"C:\repo\build\a.cpp.gcno", r"C:\Users\runner\Temp\gcov-1", pathmod=ntpath),
            r"C:\Users\runner\Temp\gcov-1\repo\build\a.cpp.gcda",
        )


class RepositoryTests(unittest.TestCase):
    """The baseline and the coverage job of this repository."""

    def setUp(self):
        with open(os.path.join(ROOT, ".github", "workflows", "ci.yml"), encoding="utf-8") as f:
            ci = f.read()
        self.job = re.search(r"^  coverage:\n(.*?)^  \w[\w-]*:\n", ci, re.M | re.S).group(1)

    def test_the_baseline_is_correct(self):
        data = cc.load_baseline(cc.BASELINE)
        for name in data["files"]:
            self.assertTrue(os.path.exists(os.path.join(ROOT, "src", name)), name)

    def test_the_coverage_job_runs_the_gate(self):
        step = re.search(r"- name: Code that no compared board runs\n(.*?)(?=^      - |\Z)", self.job, re.M | re.S).group(1)
        self.assertIn("python3 tools/compared_coverage.py --build build", step)
        self.assertIn("set -o pipefail", step)               # tee must not hide the exit code
        self.assertIn('tee -a "$GITHUB_STEP_SUMMARY"', step)
        self.assertNotIn("--update", step)
        self.assertNotIn("--baseline", step)
        for escape in ("continue-on-error", "|| true", "if:"):
            self.assertNotIn(escape, step)

    def test_the_coverage_job_has_kicad_and_the_demo_boards(self):
        self.assertIn("packages: kicad kicad-demos", self.job)
        self.assertIn("runs-on: ubuntu-24.04", self.job)     # one compiler: another can change the number


if __name__ == "__main__":
    unittest.main()
