#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Release gate: build a release only from a commit the ci workflow passed.

  python3 tools/release_gate.py --repo OWNER/NAME --sha COMMIT [--wait-minutes 120]

Asks GitHub (through the gh CLI, with GH_TOKEN) for the ci workflow's runs on the commit. Goes
ahead (exit 0) once one of them has completed with success. While none has and one is still
queued or running (pushing the tag starts one), waits and asks again, up to --wait-minutes.
Stops (exit 1) when every run ended without success, when there is none, or when the wait runs
out.
"""
import argparse
import json
import subprocess
import sys
import time

PENDING = {"queued", "in_progress", "waiting", "requested", "pending"}


def verdict(runs, sha):
    """("go" | "wait" | "stop", message) for the ci runs on `sha` (GitHub's workflow run
    objects: status, conclusion, html_url)."""
    short = sha[:7]
    good = [r for r in runs if r.get("status") == "completed" and r.get("conclusion") == "success"]
    if good:
        return "go", "ci passed on %s: %s" % (short, good[0].get("html_url", ""))
    pending = [r for r in runs if r.get("status") in PENDING]
    if pending:
        return "wait", "ci is %s on %s: %s" % (pending[0]["status"], short, pending[0].get("html_url", ""))
    if not runs:
        return "stop", "no ci run on %s: push the commit to a branch and let ci pass before tagging it" % short
    ended = sorted({str(r.get("conclusion") or r.get("status")) for r in runs})
    return "stop", "no ci run on %s completed with success (%s): fix it, then tag a commit ci passed" % (
        short, ", ".join(ended))


def fetch_runs(repo, sha, run=subprocess.run):
    """The ci workflow's runs on `sha`, through `gh api`."""
    p = run(["gh", "api", "repos/%s/actions/workflows/ci.yml/runs?head_sha=%s&per_page=100" % (repo, sha)],
            capture_output=True, text=True)
    if p.returncode != 0:
        raise RuntimeError("gh api failed: %s" % (p.stderr or p.stdout).strip())
    return json.loads(p.stdout).get("workflow_runs", [])


def main(argv=None, fetch=fetch_runs, sleep=time.sleep, clock=time.monotonic):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--repo", required=True)
    ap.add_argument("--sha", required=True)
    ap.add_argument("--wait-minutes", type=float, default=120)
    ap.add_argument("--interval", type=float, default=60, help="seconds between checks (default 60)")
    a = ap.parse_args(sys.argv[1:] if argv is None else argv)
    deadline = clock() + a.wait_minutes * 60
    while True:
        try:
            state, msg = verdict(fetch(a.repo, a.sha), a.sha)
        except (RuntimeError, ValueError) as e:
            print("release gate: %s" % e, file=sys.stderr)
            return 1
        if state == "go":
            print(msg)
            return 0
        if state == "stop":
            print("release gate: %s" % msg, file=sys.stderr)
            return 1
        if clock() >= deadline:
            print("release gate: still waiting after %g minutes; %s" % (a.wait_minutes, msg), file=sys.stderr)
            return 1
        print(msg + "; checking again in %g s" % a.interval, flush=True)
        sleep(a.interval)


if __name__ == "__main__":
    sys.exit(main())
