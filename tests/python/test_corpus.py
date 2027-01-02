#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Offline tests for the two board sets and their weekly issue."""
import http.client
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import urllib.error
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

from fake_drc import kicad_report

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import corpus  # noqa: E402
import kicad_version  # noqa: E402


class FakeResponse:
    def __init__(self, body):
        self._body = body if isinstance(body, bytes) else body.encode("utf-8")

    def read(self):
        return self._body

    def __enter__(self):
        return self

    def __exit__(self, *args):
        return False


class FakeOpener:
    """Offline URL opener returning mapped payloads or HTTP errors."""

    def __init__(self, files=None, errors=None):
        self.files = dict(files or {})
        self.errors = dict(errors or {})
        self.urls = []

    def __call__(self, req, timeout=None):
        url = req.full_url if hasattr(req, "full_url") else req
        self.urls.append(url)
        if url in self.errors:
            raise self.errors[url]
        if url in self.files:
            return FakeResponse(self.files[url])
        raise urllib.error.HTTPError(url, 404, "Not Found", {}, io.BytesIO())


class FakeAPI:
    def __init__(self, issues=None):
        self.issues = list(issues or [])
        self.calls = []
        self.next_number = 50

    def __call__(self, method, path, body=None):
        self.calls.append((method, path, body))
        if method == "GET" and "/issues?" in path:
            if "labels=" in path:
                return [i for i in self.issues if corpus.ISSUE_LABEL in i.get("labels", [])]
            return list(self.issues)
        if method == "POST" and path.endswith("/issues"):
            n = self.next_number
            self.next_number += 1
            return {"number": n}
        return {}


MIN_PCB = (
    '(kicad_pcb (version 20241229) (generator "test")\n'
    ' (layers (0 "F.Cu" signal) (25 "Edge.Cuts" user))\n'
    ' (net 0 "") (net 1 "N1")\n'
    ' (segment (start 0 0) (end 5 0) (width 0.2) (layer "F.Cu") (net 1) '
    '(uuid "00000000-0000-4000-8000-000000000001"))\n'
    ' (segment (start 0 1) (end 5 1) (width 0.2) (layer "F.Cu") (net 1) '
    '(uuid "00000000-0000-4000-8000-000000000002"))\n'
    ')\n'
)

UUID1 = "00000000-0000-4000-8000-000000000001"
UUID2 = "00000000-0000-4000-8000-000000000002"


def sample_entry(**overrides):
    e = {
        "name": "demo-board",
        "repo": "https://github.com/example/open-hw",
        "commit": "a" * 40,
        "path": "hw/my board.kicad_pcb",
        "license": "MIT",
        "format": 20241229,
    }
    e.update(overrides)
    return e


def fake_runner(kicad_violations=None, our_violations=None, complete=True, fail_hd=False, version=None):
    ver = kicad_version.recorded() if version is None else version
    calls = []

    def run(cmd, capture_output=True, text=True):
        calls.append(cmd)
        if cmd[1:2] == ["version"]:
            return subprocess.CompletedProcess(cmd, 0, ver + "\n", "")
        if cmd[1:3] == ["pcb", "drc"]:
            out = cmd[cmd.index("--output") + 1]
            board = cmd[-1]
            with open(out, "w", encoding="utf-8") as f:
                json.dump(kicad_report(board, violations=kicad_violations or []), f)
            return subprocess.CompletedProcess(cmd, 0, "", "")
        if fail_hd:
            return subprocess.CompletedProcess(cmd, 1, "", "hyperdrc error")
        out = cmd[cmd.index("--report") + 1]
        with open(out, "w", encoding="utf-8") as f:
            json.dump({
                "complete": complete,
                "seconds": 0.01,
                "violations": our_violations or [],
                "notes": [] if complete else ["not checked yet: 1 zones (not filled)"],
            }, f)
        rc = 2 if our_violations else (0 if complete else 3)
        return subprocess.CompletedProcess(cmd, rc, "", "")

    run.calls = calls
    return run


class Tmp(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="corpus-test-")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def write_manifest(self, data):
        p = os.path.join(self.tmp, "corpus.json")
        with open(p, "w", encoding="utf-8") as f:
            json.dump(data, f)
        return p


class RepositoryManifestTests(unittest.TestCase):
    """Verify the real tools/corpus.json and .github/workflows/corpus-weekly.yml offline."""

    def test_repository_manifest_valid_and_diverse(self):
        boards = corpus.load_manifest()
        self.assertGreaterEqual(len(boards), 30)
        repos = {b["repo"].lower() for b in boards}
        self.assertGreaterEqual(len(repos), 30)
        forbidden = ("kicad/kicad", "kicad-demos", "tinytapeout-demo")
        for b in boards:
            self.assertNotEqual(b["license"], "NOASSERTION", b["name"])
            self.assertIn("format", b)
            for bad in forbidden:
                self.assertNotIn(bad, b["repo"].lower(), b["name"])
                self.assertNotIn(bad, b["path"].lower(), b["name"])

    def test_weekly_workflow_structure(self):
        path = os.path.join(ROOT, ".github", "workflows", "corpus-weekly.yml")
        with open(path, encoding="utf-8") as f:
            text = f.read()
        code = "\n".join(line for line in text.splitlines() if not line.lstrip().startswith("#"))
        self.assertIn("schedule:", code)
        self.assertIn("workflow_dispatch:", code)
        self.assertIn("lfarrand/kicad-packages@", code)
        self.assertIn('version: "%s"' % kicad_version.recorded(), code)
        self.assertIn("python3 tools/kicad_version.py", code)
        self.assertIn("python3 tools/corpus.py run", code)
        self.assertIn("python3 tools/corpus.py issue", code)
        self.assertIn("github.event_name != 'pull_request'", code)
        self.assertIn("- tools/kicad_qa.json", code)
        self.assertIn("- tools/bench.py", code)
        self.assertIn("--manifest tools/kicad_qa.json", code)
        self.assertIn("--summary corpus.json --qa-summary qa.json", code)
        self.assertIn("!inputs.boards", code)
        self.assertIn('if [ "$hardware" != 0 ] || [ "$qa" != 0 ]', code)
        self.assertNotIn("add-apt-repository", code)
        self.assertNotIn("ppa:", code)


class ManifestValidationTests(Tmp):
    def test_valid_manifest(self):
        no_fmt = sample_entry(name="no-fmt", path="hw/other.kicad_pcb")
        del no_fmt["format"]
        p = self.write_manifest({"boards": [sample_entry(no_creepage=True), no_fmt]})
        rows = corpus.load_manifest(p)
        self.assertEqual(len(rows), 2)
        self.assertTrue(rows[0]["no_creepage"])
        self.assertNotIn("format", rows[1])

    def test_invalid_manifests(self):
        e = sample_entry()
        bad_cases = [
            [],
            {"boards": []},
            {"boards": ["not-a-dict"]},
            {"boards": [{k: v for k, v in e.items() if k != "license"}]},
            {"boards": [sample_entry(license="   ")]},
            {"boards": [sample_entry(name="Bad Name")]},
            {"boards": [e, sample_entry(path="hw/other.kicad_pcb")]},
            {"boards": [sample_entry(repo="http://github.com/a/b")]},
            {"boards": [sample_entry(repo="https://gitlab.com/a/b")]},
            {"boards": [sample_entry(commit="ABCDEF" + "0" * 34)]},
            {"boards": [sample_entry(commit="1234")]},
            {"boards": [sample_entry(path="/abs.kicad_pcb")]},
            {"boards": [sample_entry(path="hw\\win.kicad_pcb")]},
            {"boards": [sample_entry(path="../escape.kicad_pcb")]},
            {"boards": [sample_entry(path="hw/board.kicad_sch")]},
            {"boards": [sample_entry(format="20241229")]},
            {"boards": [sample_entry(format=20171130)]},
            {"boards": [sample_entry(no_creepage="yes")]},
            {"boards": [e, sample_entry(name="other-name")]},
        ]
        for bad in bad_cases:
            with self.subTest(bad=bad):
                p = self.write_manifest(bad)
                with self.assertRaises(ValueError):
                    corpus.load_manifest(p)


class FetchTests(Tmp):
    def test_raw_url(self):
        self.assertEqual(
            corpus.raw_url("https://github.com/a/b", "0" * 40, "dir/my board.kicad_pcb"),
            "https://raw.githubusercontent.com/a/b/" + "0" * 40 + "/dir/my%20board.kicad_pcb",
        )
        with self.assertRaises(ValueError):
            corpus.raw_url("https://example.com/a/b", "0" * 40, "a.kicad_pcb")

    def test_download_file_optional_and_error(self):
        err500 = urllib.error.HTTPError("https://x/err", 500, "Err", {}, io.BytesIO())
        opener = FakeOpener(files={"https://x/a": b"hello"}, errors={"https://x/err": err500})
        dest = os.path.join(self.tmp, "sub", "a.txt")
        self.assertTrue(corpus.download_file("https://x/a", dest, opener=opener))
        with open(dest, "rb") as f:
            self.assertEqual(f.read(), b"hello")
        self.assertFalse(corpus.download_file("https://x/missing", dest + ".opt", opener=opener, optional=True))
        with self.assertRaises(urllib.error.HTTPError) as ctx1:
            corpus.download_file("https://x/missing", dest + ".req", opener=opener, optional=False)
        ctx1.exception.close()
        with self.assertRaises(urllib.error.HTTPError) as ctx2:
            corpus.download_file("https://x/err", dest + ".err", opener=opener, optional=True)
        ctx2.exception.close()

    def test_download_file_cleans_temp_on_replace_error(self):
        opener = FakeOpener(files={"https://x/a": b"hello"})
        dest = os.path.join(self.tmp, "a.txt")
        with mock.patch("os.replace", side_effect=OSError("disk full")):
            with self.assertRaises(OSError):
                corpus.download_file("https://x/a", dest, opener=opener)
        self.assertEqual(os.listdir(self.tmp), [])

    def test_fetch_board_downloads_and_caches(self):
        e = sample_entry()
        u_pcb = corpus.raw_url(e["repo"], e["commit"], e["path"])
        u_pro = corpus.raw_url(e["repo"], e["commit"], "hw/my board.kicad_pro")
        opener = FakeOpener(files={u_pcb: MIN_PCB, u_pro: "{}"})
        cache = os.path.join(self.tmp, "cache")
        pcb = corpus.fetch_board(e, cache, opener=opener)
        self.assertTrue(os.path.isfile(pcb))
        self.assertTrue(os.path.isfile(pcb[:-10] + ".kicad_pro"))
        self.assertFalse(os.path.exists(pcb[:-10] + ".kicad_dru"))
        self.assertEqual(len(opener.urls), 3)
        # Second call hits cache without network.
        self.assertEqual(corpus.fetch_board(e, cache, opener=opener), pcb)
        self.assertEqual(len(opener.urls), 3)


class KiCadQATests(Tmp):
    def setUp(self):
        super().setUp()
        with open(corpus.QA_MANIFEST, encoding="utf-8") as f:
            self.manifest = json.load(f)
        self.boards = corpus.load_manifest(corpus.QA_MANIFEST)
        self.arc, self.keepout, self.classes, self.skew, self.mask = self.boards

    def test_release_and_files(self):
        self.assertEqual(len(corpus.load_manifest()), 37)
        self.assertEqual(self.manifest["kicad_version"], "10.0.9")
        self.assertEqual({e["commit"] for e in self.boards}, {"dbb37d93a26b6d60541c95be4c5ef2bf992c1ab3"})
        self.assertEqual({e["repo"] for e in self.boards}, {"https://github.com/KiCad/kicad-source-mirror"})
        self.assertEqual({e["license"] for e in self.boards}, {"GPL-3.0-or-later"})
        self.assertEqual([(e["name"], e["project"], e["rules"], e["check"], e["require_finding"])
                          for e in self.boards], [
            ("drc_arc_arc_edge_clearance", True, False, "copper_edge_clearance", True),
            ("keepout_disallow", True, False, "items_not_allowed", True),
            ("component_classes_drc", True, True, "assertion_failure", False),
            ("drc_skew", True, True, "skew_out_of_range", False),
            ("net_tie_drc", False, False, "solder_mask_bridge", False),
        ])

    def test_invalid_qa_manifest(self):
        for change in ({"commit": "10.0.9"}, {"kicad_version": "10.0.8"}, {"license": ""},
                       {"boards": []}, {"boards": [self.arc, dict(self.arc, name="copy")]},
                       *({"boards": [dict(self.arc, **bad)]} for bad in (
                           {"check": "no_such_check"}, {"check": None}, {"why": " "}, {"rules": 1},
                           {"project": None}, {"require_finding": "no"}))):
            with self.subTest(change=change), self.assertRaises(ValueError):
                corpus.load_manifest(self.write_manifest(dict(self.manifest, **change)))
        with self.assertRaisesRegex(ValueError, "no boards"):
            self.run_boards([])

    def files(self, entry):
        stem = os.path.splitext(entry["path"])[0]
        url = corpus.raw_url(entry["repo"], entry["commit"], stem)
        files = {url + ".kicad_pcb": MIN_PCB}
        if entry["project"]:
            files[url + ".kicad_pro"] = "{}"
        if entry["rules"]:
            files[url + ".kicad_dru"] = "(version 1)"
        return files

    def run_boards(self, boards, runner=None, opener=None):
        files = {url: data for entry in boards for url, data in self.files(entry).items()}
        return corpus.run_corpus(boards, "hd", "cli", self.tmp, os.path.join(self.tmp, "out"),
                                 runner=runner or fake_runner(), opener=opener or FakeOpener(files))

    def test_required_files_and_cache(self):
        files = self.files(self.classes)
        for url in files:
            with self.subTest(url=url):
                remaining = dict(files)
                del remaining[url]
                result = self.run_boards([self.classes], runner=self.fail, opener=FakeOpener(remaining))
                self.assertEqual(result["counts"], {"error": 1})
                self.assertIn("404", result["failures"][0]["error"])
                self.assertNotIn("findings", result["rows"][0])
                self.assertIn("404", corpus.summary_markdown(result))
        pcb = corpus.fetch_board(self.classes, self.tmp, opener=FakeOpener(files))
        self.assertEqual(corpus.fetch_board(self.classes, self.tmp, opener=self.fail), pcb)
        os.remove(os.path.splitext(pcb)[0] + ".kicad_dru")
        result = self.run_boards([self.classes], runner=self.fail, opener=FakeOpener())
        self.assertEqual(result["counts"], {"error": 1})

    def test_failed_download(self):
        url, = self.files(self.mask)
        for opener in (FakeOpener({url: b""}), FakeOpener(errors={url: urllib.error.URLError("offline")}),
                       FakeOpener(errors={url: http.client.IncompleteRead(b"partial")})):
            with self.subTest(opener=opener):
                result = self.run_boards([self.mask], runner=self.fail, opener=opener)
                self.assertIn("fetch:", result["failures"][0]["error"])

    def test_no_project_and_same_saved_input(self):
        runner = fake_runner()
        opener = FakeOpener(self.files(self.mask))
        result = self.run_boards([self.mask], runner, opener)
        self.assertEqual(result["failures"], [])
        self.assertEqual(opener.urls, list(self.files(self.mask)))
        hd, cli = runner.calls
        pcb = hd[hd.index("--input") + 1]
        self.assertEqual(cli[-1], pcb)
        self.assertNotIn("--refill-zones", cli)
        self.assertNotIn("--save-board", cli)
        with open(os.path.splitext(pcb)[0] + ".kicad_pro", "w") as f:
            f.write("{}")
        with self.assertRaisesRegex(ValueError, "unexpected cached file"):
            corpus.fetch_board(self.mask, self.tmp, opener=self.fail)

    def test_zero_and_unchecked(self):
        result = self.run_boards(self.boards)
        self.assertEqual(result["counts"], {"ok": 3, "no evidence": 2})
        self.assertEqual([r["name"] for r in result["failures"]], [self.arc["name"], self.keepout["name"]])
        md = corpus.summary_markdown(result)
        self.assertIn("`skew_out_of_range` 0", md)
        self.assertIn("`assertion_failure` 0", md)
        self.assertNotIn("`solder_mask_bridge` unchecked", md)
        self.assertIn("`solder_mask_bridge` 0", md)
        self.assertEqual(result["rows"][-1]["findings"]["solder_mask_bridge"]["in_scope"], 0)

    def test_intended_type_required(self):
        hit = {"type": "items_not_allowed", "severity": "error", "items": [{"uuid": UUID1}]}
        result = self.run_boards([self.arc, self.keepout], fake_runner([hit], [hit]))
        self.assertEqual(result["counts"], {"no evidence": 1, "ok": 1})
        self.assertEqual(result["failures"][0]["name"], self.arc["name"])

    def test_incomplete_and_invalid_reports_fail(self):
        result = self.run_boards([self.skew], fake_runner(complete=False))
        self.assertEqual(result["failures"][0]["status"], "incomplete")
        self.assertIn("incomplete", corpus.summary_markdown(result))
        with mock.patch(__name__ + ".kicad_report", return_value={"violations": []}):
            result = self.run_boards([self.skew])
        self.assertEqual(result["failures"][0]["status"], "error")

    def test_ignored_type_is_unchecked(self):
        for item, status in (({"key": "skew_out_of_range"}, "ok"), ({}, "error")):
            report = kicad_report(self.skew["path"], ignored_checks=[item])
            with mock.patch(__name__ + ".kicad_report", return_value=report):
                result = self.run_boards([self.skew])
            self.assertEqual(result["counts"], {status: 1})
            if status == "ok":
                self.assertIn("`skew_out_of_range` unchecked", corpus.summary_markdown(result))

    def test_lower_bounds_include_both_parts_of_a_split_count(self):
        hit = {"type": "items_not_allowed", "severity": "error", "items": [{"uuid": UUID1}]}
        outside = dict(hit, items=[{"uuid": "00000000-0000-4000-8000-000000000003"}])
        other = dict(hit, type="lib_footprint_issues")
        report = [hit] + [outside] * 198 + [other] * 199
        result = self.run_boards([self.keepout], fake_runner(report, [hit]))
        self.assertEqual(result["failures"], [])
        row = result["rows"][0]
        self.assertEqual(row["findings"]["items_not_allowed"],
                         {"in_scope": 1, "outside_scope": 198, "lower_bound": True, "reported": 199})
        md = corpus.summary_markdown(result)
        for text in ("`items_not_allowed` ≥1", "`items_not_allowed` ≥198", "`items_not_allowed` ≥199",
                     "`lib_footprint_issues` ≥199"):
            self.assertIn(text, md)
        for count in (498, 499):
            findings = [dict(hit, type="clearance", items=[{"uuid": UUID1}, {"uuid": UUID2}])] * count
            result = self.run_boards([self.skew], fake_runner(findings))
            self.assertEqual(result["rows"][0]["findings"]["clearance"]["lower_bound"], count == 499)


class RunAndSummaryTests(Tmp):
    def make_opener(self, entry):
        return FakeOpener(files={corpus.raw_url(entry["repo"], entry["commit"], entry["path"]): MIN_PCB})

    def test_check_one_outcomes(self):
        e = sample_entry()
        cache = os.path.join(self.tmp, "cache")
        out = os.path.join(self.tmp, "out")
        # ok
        r = corpus.check_one(e, "hd", "kicad-cli", cache, out, runner=fake_runner(), opener=self.make_opener(e))
        self.assertEqual(r["status"], "ok")
        self.assertTrue(r["complete"])
        # incomplete (complete=False, 0 missed/extra)
        e_inc = sample_entry(name="inc-board")
        del e_inc["format"]
        r = corpus.check_one(e_inc, "hd", "kicad-cli", cache, out, runner=fake_runner(complete=False),
                             opener=self.make_opener(e_inc))
        self.assertEqual(r["status"], "incomplete")
        self.assertNotIn("format", r)
        # mismatch
        e_mis = sample_entry(name="mis-board")
        kv = [{"type": "clearance", "severity": "error", "items": [{"uuid": UUID1}, {"uuid": UUID2}]}]
        r = corpus.check_one(e_mis, "hd", "kicad-cli", cache, out, runner=fake_runner(kicad_violations=kv),
                             opener=self.make_opener(e_mis))
        self.assertEqual(r["status"], "mismatch")
        self.assertEqual(r["compare"]["missed"], 1)
        # fetch error
        e_fe = sample_entry(name="fetch-err")
        r = corpus.check_one(e_fe, "hd", "kicad-cli", cache, out, runner=fake_runner(), opener=FakeOpener())
        self.assertEqual(r["status"], "error")
        self.assertIn("fetch:", r["error"])
        # checker error
        e_ce = sample_entry(name="check-err")
        r = corpus.check_one(e_ce, "hd", "kicad-cli", cache, out, runner=fake_runner(fail_hd=True),
                             opener=self.make_opener(e_ce))
        self.assertEqual(r["status"], "error")
        self.assertIn("hyperdrc failed", r["error"])

    def test_run_corpus_and_markdown(self):
        e_ok = sample_entry(name="b-ok")
        e_err = sample_entry(name="b-err", path="hw/missing.kicad_pcb")
        e_mis = sample_entry(name="b-mis", path="hw/mis.kicad_pcb")
        opener = FakeOpener(files={
            corpus.raw_url(e_ok["repo"], e_ok["commit"], e_ok["path"]): MIN_PCB,
            corpus.raw_url(e_mis["repo"], e_mis["commit"], e_mis["path"]): MIN_PCB,
        })
        kv = [{"type": "clearance", "severity": "error", "items": [{"uuid": UUID1}, {"uuid": UUID2}]}]

        def runner(cmd, capture_output=True, text=True):
            is_mis = "b-mis" in cmd[-1]
            return fake_runner(kicad_violations=kv if is_mis else [])(cmd, capture_output=capture_output, text=text)

        ticks = iter([10.0, 12.5])
        summary = corpus.run_corpus([e_ok, e_err, e_mis], "hd", "kicad-cli", os.path.join(self.tmp, "c"),
                                    os.path.join(self.tmp, "o"), jobs=2, runner=runner, opener=opener,
                                    clock=lambda: next(ticks))
        self.assertEqual(summary["boards_total"], 3)
        self.assertEqual(summary["counts"], {"ok": 1, "error": 1, "mismatch": 1})
        self.assertEqual(len(summary["failures"]), 2)
        md = corpus.summary_markdown(summary, run_url="https://example.com/run/1")
        self.assertIn("| b-ok | ok |", md)
        self.assertIn("- **b-err**: error", md)
        self.assertIn("- **b-mis**: missed=1, extra=0, severity_diff=0", md)
        self.assertIn("Run: https://example.com/run/1", md)


class IssueTests(unittest.TestCase):
    def test_github_api_helper(self):
        seen = []

        def opener(req):
            seen.append((req.get_method(), req.full_url, req.data))
            return FakeResponse('{"ok": true}' if req.get_method() == "GET" else "")

        api = corpus.github_api("tok", base="https://api.test", opener=opener)
        self.assertEqual(api("GET", "/x"), {"ok": True})
        self.assertIsNone(api("POST", "/y", {"a": 1}))
        self.assertEqual(seen[0][0], "GET")
        self.assertEqual(seen[1][2], b'{"a": 1}')

    def test_find_and_report_issue(self):
        ok_summary = {"set": "KiCad QA", "kicad_version": "10.0.9", "date": "2026-12-25", "boards_total": 1, "seconds": 1.0, "counts": {"ok": 1},
                      "rows": [], "failures": []}
        api = FakeAPI()
        self.assertEqual(corpus.report_issue(ok_summary, ok_summary, "o/r", api), ("none", None))
        self.assertEqual(api.calls, [])

        bad_summary = {
            "set": "Open hardware",
            "date": "2026-12-25",
            "kicad_version": "10.0.9",
            "boards_total": 2,
            "seconds": 3.0,
            "counts": {"ok": 1, "error": 1},
            "rows": [{"name": "b1", "status": "error", "error": "boom"}],
            "failures": [{"name": "b1", "status": "error", "error": "boom"}],
        }
        # Opens one issue
        action, num = corpus.report_issue(bad_summary, ok_summary, "o/r", api, run_url="https://run/1")
        self.assertEqual((action, num), ("opened", 50))
        self.assertTrue(any(m == "POST" and p == "/repos/o/r/issues" for m, p, _ in api.calls))
        self.assertTrue(any(m == "POST" and p == "/repos/o/r/issues/50/comments" and "https://run/1" in b["body"]
                            for m, p, b in api.calls))

        # Finds by marker when label was removed and ignores pull requests
        api2 = FakeAPI(issues=[
            {"number": 5, "body": corpus.ISSUE_MARKER, "pull_request": {}},
            {"number": 12, "body": corpus.ISSUE_MARKER + "\nold"},
            {"number": 9, "body": corpus.ISSUE_MARKER + "\nolder"},
        ])
        action2, num2 = corpus.report_issue(bad_summary, ok_summary, "o/r", api2)
        self.assertEqual((action2, num2), ("updated", 9))
        self.assertTrue(any(m == "PATCH" and p == "/repos/o/r/issues/9" for m, p, _ in api2.calls))

        # Finds by label directly
        api3 = FakeAPI(issues=[{"number": 7, "labels": [corpus.ISSUE_LABEL], "body": "no marker"}])
        self.assertEqual(corpus.find_issue("o/r", api3), 7)


class MainTests(Tmp):
    def run_main(self, argv, **kwargs):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = corpus.main(argv, **kwargs)
        return rc, out.getvalue(), err.getvalue()

    def test_select_entries(self):
        e1, e2 = sample_entry(name="a"), sample_entry(name="b", path="hw/b.kicad_pcb")
        self.assertEqual(corpus.select_entries([e1, e2], ""), [e1, e2])
        self.assertEqual(corpus.select_entries([e1, e2], "b"), [e2])
        self.assertEqual(corpus.select_entries([e1, e2], " b, a "), [e2, e1])
        with self.assertRaises(ValueError):
            corpus.select_entries([e1, e2], "nope")

    def test_invalid_selection_stops_before_fetch_or_comparison(self):
        manifest = self.write_manifest({"boards": [sample_entry()]})
        for names, message in [(" , ", "at least one"), (" ", "at least one"),
                               ("demo-board, demo-board ", "duplicate board name")]:
            for command in (["fetch", "--cache", self.tmp], ["run", "--hyperdrc", "hd", "--jobs", "2"]):
                with self.subTest(names=names, command=command):
                    rc, out, err = self.run_main(command + ["--manifest", manifest, "--boards", names],
                                                 runner=self.fail, opener=self.fail)
                    self.assertEqual(rc, 2)
                    self.assertEqual(out, "")
                    self.assertIn(message, err)

    def test_main_fetch(self):
        e = sample_entry()
        m = self.write_manifest({"boards": [e]})
        opener = FakeOpener(files={corpus.raw_url(e["repo"], e["commit"], e["path"]): MIN_PCB})
        rc, out, _ = self.run_main(["fetch", "--manifest", m, "--cache", os.path.join(self.tmp, "c")], opener=opener)
        self.assertEqual(rc, 0)
        self.assertIn("demo-board ->", out)

    def test_main_run_ok_and_failure_and_errors(self):
        e = sample_entry()
        m = self.write_manifest({"boards": [e]})
        opener = FakeOpener(files={corpus.raw_url(e["repo"], e["commit"], e["path"]): MIN_PCB})
        jpath, mpath = os.path.join(self.tmp, "s.json"), os.path.join(self.tmp, "s.md")
        with mock.patch.object(corpus.bench, "find_kicad_cli", return_value=None):
            rc, _, err = self.run_main(["run", "--manifest", m, "--hyperdrc", "hd"])
            self.assertEqual(rc, 2)
            self.assertIn("kicad-cli not found", err)
        with mock.patch.object(corpus.bench, "find_kicad_cli", return_value="kicad-cli"):
            rc, _, err = self.run_main(["run", "--manifest", m, "--hyperdrc", "hd"],
                                       runner=fake_runner(version="9.0.0"), opener=opener)
            self.assertEqual(rc, 2)
            self.assertIn("9.0.0", err)
            rc, out, _ = self.run_main([
                "run", "--manifest", m, "--hyperdrc", "hd",
                "--cache", os.path.join(self.tmp, "c"),
                "--out", os.path.join(self.tmp, "o"),
                "--json", jpath, "--markdown", mpath,
            ], runner=fake_runner(), opener=opener)
            self.assertEqual(rc, 0)
            self.assertIn("| demo-board | ok |", out)
            self.assertTrue(os.path.isfile(jpath))
            self.assertTrue(os.path.isfile(mpath))
            # Failure exits 1, with --no-version-check skipping version check
            rc, _, _ = self.run_main([
                "run", "--manifest", m, "--hyperdrc", "hd", "--no-version-check",
                "--cache", os.path.join(self.tmp, "c2"), "--out", os.path.join(self.tmp, "o2"),
            ], runner=fake_runner(fail_hd=True), opener=opener)
            self.assertEqual(rc, 1)

    def test_main_issue(self):
        sp, qp = (os.path.join(self.tmp, name) for name in ("open.json", "qa.json"))
        args = ["issue", "--summary", sp, "--qa-summary", qp, "--repo", "o/r"]

        def write(path, manifest, name, mismatch=False):
            rows = [{"name": b["name"], "status": "ok"} for b in corpus.load_manifest(manifest)]
            if mismatch:
                rows[0].update(status="mismatch", repo="https://github.com/o/r", commit="a" * 40,
                               compare={"missed": 1, "extra": 0, "severity_diff": 0})
            with open(path, "w", encoding="utf-8") as f:
                json.dump({"set": name, "date": "2026-12-25", "kicad_version": "10.0.9",
                           "boards_total": len(rows), "seconds": 1, "counts": {}, "rows": rows,
                           "failures": rows[:1] if mismatch else []}, f)

        write(sp, corpus.DEFAULT_MANIFEST, "Open hardware")
        write(qp, corpus.QA_MANIFEST, "KiCad QA")
        with mock.patch.dict(os.environ, {}, clear=True):
            rc, _, err = self.run_main(args)
            self.assertEqual(rc, 1)
            self.assertIn("GITHUB_TOKEN", err)
        with mock.patch.dict(os.environ, {"GITHUB_TOKEN": "tok"}):
            rc, out, _ = self.run_main(args, opener=FakeOpener())
            self.assertEqual(rc, 0)
            self.assertIn("issue: none", out)
        for qa_fails in (False, True):
            write(sp, corpus.DEFAULT_MANIFEST, "Open hardware", not qa_fails)
            write(qp, corpus.QA_MANIFEST, "KiCad QA", qa_fails)
            api = FakeAPI([{"number": 7, "labels": [corpus.ISSUE_LABEL]}])
            rc, out, _ = self.run_main(args + ["--run-url", "https://r"], api=api)
            self.assertEqual(rc, 0)
            self.assertIn("issue: updated #7", out)
            patch, = [body for method, _, body in api.calls if method == "PATCH"]
            self.assertNotIn("state", patch)
            self.assertIn("## Open hardware", patch["body"])
            self.assertIn("## KiCad QA", patch["body"])
            self.assertIn("missed=1", patch["body"])
            self.assertIn("1 failure(s) out of 42", api.calls[-1][2]["body"])
        with open(qp, "w", encoding="utf-8") as f:
            json.dump({"rows": []}, f)
        rc, _, err = self.run_main(args, api=self.fail)
        self.assertEqual(rc, 2)
        self.assertIn("incomplete result", err)


if __name__ == "__main__":
    unittest.main()
