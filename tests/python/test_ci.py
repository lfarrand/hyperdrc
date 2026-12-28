#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Check the hook and the examples in docs/CI.md. CI coverage installs PyYAML."""
import io
import json
import os
from pathlib import Path
import re
import runpy
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest.mock import patch

try:
    import yaml
except ImportError:
    yaml = None

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import pre_commit as hook  # noqa: E402

HD_BIN = os.environ.get("HD_BIN")
GUIDE = (ROOT / "docs/CI.md").read_text(encoding="utf-8")
MANIFEST = (ROOT / ".pre-commit-hooks.yaml").read_text(encoding="utf-8")
BOARDS = ROOT / "tests/kicad"


def examples(language):
    return re.findall(r"^```" + language + r"\n(.*?)^```", GUIDE, re.M | re.S)


class FuzzWorkflowTests(unittest.TestCase):
    @unittest.skipUnless(yaml, "PyYAML needed")
    def test_courtyard_is_built_and_run(self):
        workflow = yaml.safe_load((ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8"))
        commands = [step["run"] for step in workflow["jobs"]["fuzz"]["steps"] if "run" in step]
        build, = [i for i, cmd in enumerate(commands) if cmd.startswith("cmake --build")
                  and "--target" in cmd and "fuzz_courtyard" in shlex.split(cmd.split("--target", 1)[1])]
        run, = [i for i, cmd in enumerate(commands) if cmd.startswith("build/fuzz/fuzz_courtyard ")]
        self.assertLess(build, run)
        self.assertIn("-max_total_time=60", shlex.split(commands[run]))


class HookTests(unittest.TestCase):
    def test_runs_each_board_and_keeps_first_failure(self):
        boards = ["a b.kicad_pcb", "-c.kicad_pcb", "d.kicad_pcb"]
        results = [subprocess.CompletedProcess([], n) for n in (3, 2, 0)]
        with patch.object(hook.subprocess, "run", side_effect=results) as run, redirect_stdout(io.StringIO()):
            self.assertEqual(hook.main(boards), 3)
            self.assertEqual([c.args[0] for c in run.call_args_list],
                             [["hyperdrc", "--input", board] for board in boards])

    def test_entry_point_returns_the_checker_status(self):
        script = str(ROOT / "tools/pre_commit.py")
        with patch.object(sys, "argv", [script, "a.kicad_pcb"]), redirect_stdout(io.StringIO()), \
                patch.object(hook.subprocess, "run", return_value=subprocess.CompletedProcess([], 64)) as run, \
                self.assertRaises(SystemExit) as exit_code:
            runpy.run_path(script, run_name="__main__")
        run.assert_called_once_with(["hyperdrc", "--input", "a.kicad_pcb"])
        self.assertEqual(exit_code.exception.code, 64)

    def test_missing_program(self):
        with patch.object(hook.subprocess, "run", side_effect=FileNotFoundError("missing")), \
                redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()) as err:
            self.assertEqual(hook.main(["board.kicad_pcb"]), 1)
            self.assertIn("Cannot start hyperdrc", err.getvalue())

    @unittest.skipUnless(yaml, "PyYAML needed")
    def test_manifest_and_hook_example(self):
        entry, = yaml.safe_load(MANIFEST)
        self.assertEqual(entry["id"], "hyperdrc")
        self.assertTrue(entry["name"])
        self.assertEqual(entry["language"], "script")
        self.assertEqual(entry["entry"], "tools/pre_commit.py")
        self.assertTrue(entry.get("pass_filenames", True))
        self.assertTrue(entry["require_serial"])
        self.assertEqual(entry["types"], ["file"])
        self.assertRegex("a/b c.kicad_pcb", entry["files"])
        for name in ("a.kicad_pro", "a.kicad_dru", "a.kicad_pcb.bak", "aXkicad_pcb", "a.kicad_pcb\n"):
            self.assertNotRegex(name, entry["files"])
        repo, = yaml.safe_load(examples("yaml")[0])["repos"]
        self.assertEqual(repo["repo"], "https://github.com/lfarrand/hyperdrc")
        self.assertEqual(repo["hooks"], [{"id": entry["id"]}])
        self.assertIn(repo["rev"], GUIDE.split("```yaml")[0])
        self.assertIn("pre-commit run hyperdrc --all-files", examples("sh")[0])


@unittest.skipUnless(HD_BIN, "HD_BIN not set")
class ExampleTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        binary = Path(HD_BIN).resolve()
        self.env = dict(os.environ, PATH=str(binary.parent) + os.pathsep + os.environ["PATH"])
        (self.root / "hardware").mkdir()
        for suffix in (".kicad_pcb", ".kicad_pro", ".kicad_dru"):
            shutil.copyfile(BOARDS / ("severities" + suffix), self.root / "hardware" / ("board" + suffix))

    def test_hook_command(self):
        script = ROOT / re.search(r"^  entry: (\S+)$", MANIFEST, re.M)[1]
        clean = BOARDS / "severity_exclusion.kicad_pcb"
        for files, code in [([clean], 0), (["hardware/board.kicad_pcb", clean], 2)]:
            run = subprocess.run([sys.executable, script, *files], cwd=self.root, env=self.env,
                                 capture_output=True, text=True)
            self.assertEqual(run.returncode, code, run.stderr)
            for path in files:
                self.assertIn(str(path), run.stdout)
            self.assertIn("0 violations", run.stdout)

    def test_baseline_commands(self):
        commands = [c for c in examples("sh") if c.startswith("hyperdrc ")]
        self.assertEqual(len(commands), 2)
        for command, code in zip(commands, (2, 0)):
            program, *args = shlex.split(command)
            self.assertEqual(program, "hyperdrc")
            # On Windows, CreateProcess searches the parent PATH before it sets the child environment.
            run = subprocess.run([Path(HD_BIN).resolve(), *args], cwd=self.root, env=self.env, capture_output=True)
            self.assertEqual(run.returncode, code, run.stderr)
        report = json.loads((self.root / "board.sarif").read_text(encoding="utf-8"))
        states = [r["baselineState"] for r in report["runs"][0]["results"]]
        self.assertEqual(states.count("unchanged"), 3)

    @unittest.skipUnless(yaml and os.name == "posix", "PyYAML and a POSIX shell needed")
    def test_upload_after_findings_and_no_upload_after_input_error(self):
        workflow = yaml.safe_load(examples("yaml")[1])
        self.assertEqual(workflow["permissions"]["security-events"], "write")
        check, upload = workflow["jobs"]["drc"]["steps"][-2:]
        self.assertEqual(check["id"], "check")
        self.assertIn("github/codeql-action/upload-sarif@", upload["uses"])
        self.assertEqual(upload["with"]["sarif_file"], "${{ runner.temp }}/board.sarif")
        self.assertEqual(upload["if"], "${{ !cancelled() && steps.check.outputs.report == 'ready' }}")
        (self.root / "build").mkdir()
        (self.root / "build/hyperdrc").symlink_to(Path(HD_BIN).resolve())
        for code in (2, 1):
            with tempfile.TemporaryDirectory() as tmp:
                output = Path(tmp) / "output"
                env = dict(self.env, RUNNER_TEMP=tmp, GITHUB_OUTPUT=str(output))
                run = subprocess.run(["sh", "-e", "-c", check["run"]], cwd=self.root, env=env, capture_output=True)
                self.assertEqual(run.returncode, code, run.stderr)
                self.assertEqual(output.exists(), code == 2)
                if code == 2:
                    self.assertEqual(output.read_text().strip(), "report=ready")
                    self.assertTrue(json.loads((Path(tmp) / "board.sarif").read_text())["runs"][0]["results"])
                    (self.root / "hardware/board.kicad_pcb").unlink()


if __name__ == "__main__":
    unittest.main()
