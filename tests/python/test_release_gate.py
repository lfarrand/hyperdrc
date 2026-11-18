#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/release_gate.py, with GitHub's answers faked."""
import io
import json
import os
import subprocess
import sys
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import release_gate as rg  # noqa: E402

SHA = "0be2c28aaaabbbbccccddddeeeeffff000011112"


def run_(status, conclusion=None, url="https://x/1"):
    return {"status": status, "conclusion": conclusion, "html_url": url}


class VerdictTests(unittest.TestCase):
    def test_go_when_any_run_passed(self):
        runs = [run_("completed", "failure", "https://x/1"), run_("completed", "success", "https://x/2")]
        self.assertEqual(rg.verdict(runs, SHA), ("go", "ci passed on 0be2c28: https://x/2"))
        # a pass wins over a run still going
        self.assertEqual(rg.verdict([run_("in_progress"), run_("completed", "success")], SHA)[0], "go")

    def test_wait_while_running(self):
        for status in sorted(rg.PENDING):
            self.assertEqual(rg.verdict([run_("completed", "failure"), run_(status)], SHA),
                             ("wait", "ci is %s on 0be2c28: https://x/1" % status))

    def test_stop_without_runs(self):
        state, msg = rg.verdict([], SHA)
        self.assertEqual(state, "stop")
        self.assertIn("no ci run on 0be2c28", msg)

    def test_stop_when_every_run_failed(self):
        runs = [run_("completed", "failure"), run_("completed", "cancelled"), run_("completed", "failure"),
                run_("completed", None)]
        self.assertEqual(rg.verdict(runs, SHA),
                         ("stop", "no ci run on 0be2c28 completed with success (cancelled, completed, failure): "
                                  "fix it, then tag a commit ci passed"))
        # startup_failure and skipped are not a pass
        for c in ("startup_failure", "skipped", "neutral", "timed_out", "action_required"):
            self.assertEqual(rg.verdict([run_("completed", c)], SHA)[0], "stop")

    def test_missing_url(self):
        self.assertEqual(rg.verdict([{"status": "completed", "conclusion": "success"}], SHA), ("go", "ci passed on 0be2c28: "))
        self.assertEqual(rg.verdict([{"status": "queued"}], SHA), ("wait", "ci is queued on 0be2c28: "))


class FetchTests(unittest.TestCase):
    def test_fetch(self):
        seen = []

        def run(cmd, capture_output=True, text=True):
            seen.append(cmd)
            return subprocess.CompletedProcess(cmd, 0, json.dumps({"workflow_runs": [run_("completed", "success")]}), "")
        self.assertEqual(rg.fetch_runs("o/r", SHA, run), [run_("completed", "success")])
        self.assertEqual(seen, [["gh", "api", "repos/o/r/actions/workflows/ci.yml/runs?head_sha=%s&per_page=100" % SHA]])

    def test_fetch_no_runs_key(self):
        run = lambda cmd, **k: subprocess.CompletedProcess(cmd, 0, "{}", "")  # noqa: E731
        self.assertEqual(rg.fetch_runs("o/r", SHA, run), [])

    def test_fetch_failure(self):
        run = lambda cmd, **k: subprocess.CompletedProcess(cmd, 1, "", "HTTP 404\n")  # noqa: E731
        with self.assertRaisesRegex(RuntimeError, "gh api failed: HTTP 404"):
            rg.fetch_runs("o/r", SHA, run)


class Clock:
    def __init__(self):
        self.t = 0.0

    def __call__(self):
        return self.t

    def sleep(self, s):
        self.t += s


class MainTests(unittest.TestCase):
    def main(self, answers, argv=None, clock=None):
        """Runs main with fetch answering from `answers` in turn (the last one repeats)."""
        clock = clock or Clock()
        calls = []

        def fetch(repo, sha):
            calls.append((repo, sha))
            a = answers[min(len(calls) - 1, len(answers) - 1)]
            if isinstance(a, Exception):
                raise a
            return a
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = rg.main(argv or ["--repo", "o/r", "--sha", SHA, "--wait-minutes", "10", "--interval", "60"],
                         fetch=fetch, sleep=clock.sleep, clock=clock)
        return rc, out.getvalue(), err.getvalue(), calls, clock

    def test_go_at_once(self):
        rc, out, err, calls, _ = self.main([[run_("completed", "success")]])
        self.assertEqual((rc, err, calls), (0, "", [("o/r", SHA)]))
        self.assertIn("ci passed", out)

    def test_waits_then_goes(self):
        rc, out, _, calls, clock = self.main([[run_("queued")], [run_("in_progress")], [run_("completed", "success")]])
        self.assertEqual(rc, 0)
        self.assertEqual(len(calls), 3)
        self.assertEqual(clock.t, 120)
        self.assertIn("ci is queued on 0be2c28: https://x/1; checking again in 60 s", out)

    def test_waits_then_stops_on_failure(self):
        rc, _, err, calls, _ = self.main([[run_("in_progress")], [run_("completed", "failure")]])
        self.assertEqual((rc, len(calls)), (1, 2))
        self.assertIn("completed with success (failure)", err)

    def test_wait_runs_out(self):
        rc, _, err, calls, clock = self.main([[run_("in_progress")]])
        self.assertEqual(rc, 1)
        self.assertEqual(clock.t, 600)        # ten minutes of 60 s waits
        self.assertEqual(len(calls), 11)
        self.assertIn("still waiting after 10 minutes; ci is in_progress", err)

    def test_no_runs(self):
        rc, _, err, _, _ = self.main([[]])
        self.assertEqual(rc, 1)
        self.assertIn("release gate: no ci run on 0be2c28", err)

    def test_fetch_errors(self):
        rc, _, err, _, _ = self.main([RuntimeError("gh api failed: HTTP 401")])
        self.assertEqual(rc, 1)
        self.assertIn("release gate: gh api failed: HTTP 401", err)
        rc, _, err, _, _ = self.main([ValueError("Expecting value")])
        self.assertEqual(rc, 1)
        self.assertIn("Expecting value", err)

    def test_reads_sys_argv(self):
        with mock.patch.object(sys, "argv", ["release_gate.py", "--repo", "o/r", "--sha", SHA]), \
                redirect_stdout(io.StringIO()):
            rc = rg.main(fetch=lambda repo, sha: [run_("completed", "success")])
        self.assertEqual(rc, 0)

    def test_required_arguments(self):
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            rg.main(["--repo", "o/r"], fetch=lambda r, s: [])


if __name__ == "__main__":
    unittest.main()
