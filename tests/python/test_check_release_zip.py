#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/check_release_zip.py."""
import io
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
import warnings
import zipfile
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import check_release_zip as crz  # noqa: E402

PAD_RULES = os.path.join(ROOT, "tests", "kicad", "pad_rules.kicad_pcb")
PAD_SHAPES = os.path.join(ROOT, "tests", "kicad", "pad_shapes.kicad_pcb")


def find_hyperdrc():
    env_bin = os.environ.get("HD_BIN")
    if env_bin and os.path.isfile(env_bin):
        return env_bin
    for rel in ("build/hyperdrc", "build/Release/hyperdrc.exe", "build/hyperdrc.exe"):
        path = os.path.join(ROOT, rel)
        if os.path.isfile(path):
            return path
    return None


def write_zip_entries(path, entries):
    """Write a ZIP from [(name, data_bytes, mode_or_none), ...]."""
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for name, data, mode in entries:
            info = zipfile.ZipInfo(name)
            if mode is not None:
                info.external_attr = mode << 16
            zf.writestr(info, data)
    return path


def valid_report_dict(violations=None, **overrides):
    vlist = [] if violations is None else list(violations)
    counts = {"clearance": len(vlist)} if vlist else {}
    data = {
        "hyperdrc_version": "0.1.0",
        "source": "pad_rules.kicad_pcb",
        "units": "mm",
        "complete": True,
        "stats": {"shapes": 4},
        "counts": counts,
        "violations": vlist,
    }
    data.update(overrides)
    return data


def make_fake_runner(report_data, rc=0, version_rc=0, version_out="hyperdrc 0.1.0\n",
                     version_err="", board_err="", raw_report=None):
    """Build a fake subprocess.run that answers --version and --input/--report."""
    def fake_run(cmd, capture_output=True, text=True, timeout=60.0):
        if "--version" in cmd:
            return subprocess.CompletedProcess(cmd, version_rc, version_out, version_err)
        if "--report" in cmd:
            out_path = cmd[cmd.index("--report") + 1]
            if raw_report is not None:
                with open(out_path, "w", encoding="utf-8") as f:
                    f.write(raw_report)
            elif report_data is not None:
                with open(out_path, "w", encoding="utf-8") as f:
                    json.dump(report_data, f)
        return subprocess.CompletedProcess(cmd, rc, "", board_err)
    return fake_run


class HelperTests(unittest.TestCase):
    def test_host_platform(self):
        self.assertEqual(crz.host_platform("linux"), "linux")
        self.assertEqual(crz.host_platform("linux2"), "linux")
        self.assertEqual(crz.host_platform("darwin"), "macos")
        self.assertEqual(crz.host_platform("win32"), "windows")
        self.assertEqual(crz.host_platform("cygwin"), "windows")
        self.assertEqual(crz.host_platform("msys"), "windows")
        self.assertEqual(crz.host_platform("freebsd14"), "unknown")
        self.assertIn(crz.host_platform(), ("linux", "macos", "windows", "unknown"))

    def test_detect_kind(self):
        self.assertEqual(crz.detect_kind("anything.zip", {}, "plugin"), "plugin")
        self.assertEqual(crz.detect_kind("hyperdrc-kicad-plugin-v0.2.0-linux.zip", {}), "plugin")
        self.assertEqual(crz.detect_kind("bundle.zip", {"hyperdrc/action.py": None}), "plugin")
        self.assertEqual(crz.detect_kind("hyperdrc-v0.2.0-linux.zip", {"hyperdrc": None}), "cli")

    def test_detect_platform(self):
        self.assertEqual(crz.detect_platform("x.zip", {}, "macos"), "macos")
        self.assertEqual(crz.detect_platform("hyperdrc-v0.2.0-windows-x86_64.zip", {}), "windows")
        self.assertEqual(crz.detect_platform("hyperdrc-win64.zip", {}), "windows")
        self.assertEqual(crz.detect_platform("hyperdrc-v0.2.0-linux-x86_64.zip", {}), "linux")
        self.assertEqual(crz.detect_platform("hyperdrc-v0.2.0-macos-arm64.zip", {}), "macos")
        self.assertEqual(crz.detect_platform("hyperdrc-darwin.zip", {}), "macos")
        self.assertEqual(crz.detect_platform("bundle.zip", {"hyperdrc.exe": None}), "windows")
        self.assertEqual(crz.detect_platform("bundle.zip", {"hyperdrc": None}), "posix")

    def test_normalize_member_name(self):
        self.assertEqual(crz.normalize_member_name("hyperdrc"), ("hyperdrc", False))
        self.assertEqual(crz.normalize_member_name("hyperdrc/"), ("hyperdrc", True))
        self.assertEqual(crz.normalize_member_name("hyperdrc\\action.py"), ("hyperdrc/action.py", False))
        bad = [
            "",
            "a\x00b",
            "/etc/passwd",
            "\\windows\\system32",
            "C:evil.exe",
            "C:/evil.exe",
            "../evil",
            "hyperdrc/../../evil",
            "./hyperdrc",
            "a//b",
            ".",
        ]
        for path in bad:
            with self.subTest(path=path):
                with self.assertRaises(ValueError):
                    crz.normalize_member_name(path)
        with self.assertRaises(ValueError):
            crz.normalize_member_name("/")

    def test_normalize_trailing_slash_only(self):
        # Craft a non-leading-slash case that becomes empty after stripping trailing slash: not
        # possible with standard strings except "./" which hits '.' first; confirm "./" raises.
        with self.assertRaises(ValueError):
            crz.normalize_member_name("./")

    def test_is_junk_and_allowed_doc(self):
        for junk in ("__MACOSX/a", "hyperdrc/__pycache__/a.pyc", ".DS_Store", "Thumbs.db",
                     ".env", "hyperdrc/.hidden", "foo.pyc", "foo.tmp", "foo.bak", "foo.orig"):
            self.assertTrue(crz.is_junk_path(junk), junk)
        self.assertFalse(crz.is_junk_path("hyperdrc/action.py"))
        self.assertTrue(crz.is_allowed_doc("LICENSE"))
        self.assertTrue(crz.is_allowed_doc("NOTICE"))
        self.assertTrue(crz.is_allowed_doc("README.md"))
        self.assertTrue(crz.is_allowed_doc("NOTES.txt"))
        self.assertFalse(crz.is_allowed_doc("sub/README.md"))
        self.assertFalse(crz.is_allowed_doc("hyperdrc"))

    def test_should_execute(self):
        self.assertFalse(crz.should_execute("linux", "linux", inspect_only=True))
        self.assertTrue(crz.should_execute("windows", "linux", force_run=True))
        self.assertTrue(crz.should_execute("macos", "macos"))
        self.assertTrue(crz.should_execute("posix", "linux"))
        self.assertTrue(crz.should_execute("posix", "macos"))
        self.assertFalse(crz.should_execute("posix", "windows"))
        self.assertFalse(crz.should_execute("windows", "macos"))

    def test_safe_extract_escape_guard(self):
        with tempfile.TemporaryDirectory() as td:
            zp = write_zip_entries(os.path.join(td, "x.zip"), [("a.txt", b"hi", 0o100644)])
            with zipfile.ZipFile(zp, "r") as zf:
                info = zf.infolist()[0]
                with self.assertRaises(ValueError):
                    crz.safe_extract(zf, {"../escape": info}, os.path.join(td, "out"))


class ArchiveTests(unittest.TestCase):
    def setUp(self):
        self.td = tempfile.TemporaryDirectory()
        self.addCleanup(self.td.cleanup)

    def _path(self, name):
        return os.path.join(self.td.name, name)

    def _cli_entries(self, exe="hyperdrc", bin_mode=0o100755):
        return [
            (exe, b"binary-bytes", bin_mode),
            ("LICENSE", b"AGPL-3.0-or-later\n", 0o100644),
            ("NOTICE", b"Copyright 2026 Lee Farrand\n", 0o100644),
            ("README.md", b"# HyperDRC\n", 0o100644),
        ]

    def _plugin_entries(self, exe="hyperdrc", bin_mode=0o100755, action_src=b"x = 1\n"):
        return [
            ("hyperdrc/", b"", 0o040755),
            ("hyperdrc/bin/", b"", 0o040755),
            ("hyperdrc/bin/" + exe, b"binary-bytes", bin_mode),
            ("hyperdrc/__init__.py", b"from . import action\n", 0o100644),
            ("hyperdrc/action.py", action_src, 0o100644),
            ("LICENSE", b"AGPL-3.0-or-later\n", 0o100644),
            ("NOTICE", b"Copyright 2026 Lee Farrand\n", 0o100644),
        ]

    def test_missing_and_corrupt_zip(self):
        res = crz.check_zip(self._path("missing.zip"), inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertIn("ZIP file not found", res["errors"][0])

        bad = self._path("bad.zip")
        with open(bad, "wb") as f:
            f.write(b"not a zip file")
        res = crz.check_zip(bad, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertIn("cannot open ZIP file", res["errors"][0])

    def test_corrupt_crc_and_testzip_exception(self):
        # Use ZIP_STORED so flipping a payload byte deterministically causes testzip() to return
        # the corrupt member name rather than a zlib decompression error.
        zp = self._path("hyperdrc-v0.2.0-linux-x86_64.zip")
        with zipfile.ZipFile(zp, "w", compression=zipfile.ZIP_STORED) as zf:
            for name, data, mode in self._cli_entries():
                info = zipfile.ZipInfo(name)
                info.external_attr = mode << 16
                zf.writestr(info, data)
        with open(zp, "rb") as f:
            raw = bytearray(f.read())
        idx = raw.find(b"AGPL-3.0")
        self.assertNotEqual(idx, -1)
        raw[idx] ^= 0xFF
        with open(zp, "wb") as f:
            f.write(raw)
        res = crz.check_zip(zp, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("corrupt ZIP member: LICENSE" in e for e in res["errors"]), res["errors"])

        zp2 = write_zip_entries(self._path("hyperdrc-v0.2.0-linux-x86_64-exc.zip"), self._cli_entries())
        with mock.patch.object(zipfile.ZipFile, "testzip", side_effect=RuntimeError("encrypted")):
            res2 = crz.check_zip(zp2, inspect_only=True)
        self.assertFalse(res2["ok"])
        self.assertIn("corrupt ZIP archive", res2["errors"][0])

    def test_empty_zip(self):
        zp = write_zip_entries(self._path("empty.zip"), [])
        res = crz.check_zip(zp, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertIn("ZIP archive is empty", res["errors"][0])

    def test_zip_slip_symlink_and_duplicates(self):
        zp_slip = write_zip_entries(self._path("slip.zip"), self._cli_entries() + [("../evil", b"x", 0o100644)])
        res = crz.check_zip(zp_slip, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("unsafe archive path" in e for e in res["errors"]))

        zp_link = write_zip_entries(
            self._path("link.zip"),
            self._cli_entries() + [("README2.md", b"target", stat.S_IFLNK | 0o777)],
        )
        res_link = crz.check_zip(zp_link, inspect_only=True)
        self.assertFalse(res_link["ok"])
        self.assertTrue(any("symlink not allowed" in e for e in res_link["errors"]))

        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)
            zp_dup = write_zip_entries(
                self._path("dup.zip"),
                self._cli_entries() + [("LICENSE", b"dup", 0o100644)],
            )
        res_dup = crz.check_zip(zp_dup, inspect_only=True)
        self.assertFalse(res_dup["ok"])
        self.assertTrue(any("duplicate archive member" in e for e in res_dup["errors"]))

    def test_layout_errors(self):
        # Missing binary and empty LICENSE
        zp = write_zip_entries(self._path("hyperdrc-v0.2.0-linux-x86_64.zip"), [
            ("LICENSE", b"", 0o100644),
            ("NOTICE", b"notice", 0o100644),
            ("README.md", b"readme", 0o100644),
        ])
        res = crz.check_zip(zp, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("missing required file: hyperdrc" in e for e in res["errors"]))
        self.assertTrue(any("required file is empty: LICENSE" in e for e in res["errors"]))

        # Unexpected junk directory and file, plus stray file in CLI archive
        zp_junk_dir = write_zip_entries(
            self._path("hyperdrc-v0.2.0-linux-x86_64-junkdir.zip"),
            self._cli_entries() + [("__MACOSX/", b"", 0o040755)],
        )
        res_junk_dir = crz.check_zip(zp_junk_dir, inspect_only=True)
        self.assertFalse(res_junk_dir["ok"])
        self.assertTrue(any("unexpected junk directory: __MACOSX" in e for e in res_junk_dir["errors"]))

        zp_junk = write_zip_entries(
            self._path("hyperdrc-v0.2.0-linux-x86_64-junk.zip"),
            self._cli_entries() + [(".DS_Store", b"x", 0o100644), ("extra.bin", b"x", 0o100644)],
        )
        res_junk = crz.check_zip(zp_junk, inspect_only=True)
        self.assertFalse(res_junk["ok"])
        self.assertTrue(any("unexpected junk file: .DS_Store" in e for e in res_junk["errors"]))
        self.assertTrue(any("unexpected file in cli archive: extra.bin" in e for e in res_junk["errors"]))

        # Non-executable POSIX binary
        zp_noexec = write_zip_entries(
            self._path("hyperdrc-v0.2.0-linux-x86_64-noexec.zip"),
            self._cli_entries(bin_mode=0o100644),
        )
        res_noexec = crz.check_zip(zp_noexec, inspect_only=True)
        self.assertFalse(res_noexec["ok"])
        self.assertTrue(any("lacks POSIX executable permission" in e for e in res_noexec["errors"]))

        # Plugin archive allows extra hyperdrc/*.py and rejects other files
        zp_plug_ok = write_zip_entries(
            self._path("hyperdrc-kicad-plugin-v0.2.0-windows-x86_64.zip"),
            self._plugin_entries(exe="hyperdrc.exe", bin_mode=0) + [("hyperdrc/helper.py", b"y = 2\n", 0)],
        )
        res_plug_ok = crz.check_zip(zp_plug_ok, host="macos")
        self.assertTrue(res_plug_ok["ok"], res_plug_ok["errors"])
        self.assertFalse(res_plug_ok["ran"])
        self.assertIn("skipped run: archive windows, host macos", res_plug_ok["summary"])

        zp_plug_bad = write_zip_entries(
            self._path("hyperdrc-kicad-plugin-v0.2.0-linux-x86_64-bad.zip"),
            self._plugin_entries() + [("hyperdrc/extra.txt", b"nope", 0o100644)],
        )
        res_plug_bad = crz.check_zip(zp_plug_bad, inspect_only=True)
        self.assertFalse(res_plug_bad["ok"])
        self.assertTrue(any("unexpected file in plugin archive" in e for e in res_plug_bad["errors"]))

    def test_plugin_syntax_error(self):
        zp = write_zip_entries(
            self._path("hyperdrc-kicad-plugin-v0.2.0-macos-arm64.zip"),
            self._plugin_entries(action_src=b"def broken(:\n"),
        )
        res = crz.check_zip(zp, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("invalid Python file hyperdrc/action.py" in e for e in res["errors"]))


class ExecutionTests(unittest.TestCase):
    def setUp(self):
        self.td = tempfile.TemporaryDirectory()
        self.addCleanup(self.td.cleanup)

    def _path(self, name):
        return os.path.join(self.td.name, name)

    def _make_mock_cli_zip(self, name="hyperdrc-v0.2.0-linux-x86_64.zip"):
        return write_zip_entries(self._path(name), [
            ("hyperdrc", b"#!/bin/sh\n", 0o100755),
            ("LICENSE", b"AGPL\n", 0o100644),
            ("NOTICE", b"Notice\n", 0o100644),
            ("README.md", b"# README\n", 0o100644),
        ])

    def test_validate_report_edge_cases(self):
        rp = self._path("report.json")
        # Missing report file + wrong exit code
        errs, data = crz.validate_report(rp, 3)
        self.assertIsNone(data)
        self.assertTrue(any("unexpected exit code 3 (expected 0 or 2)" in e for e in errs))
        self.assertTrue(any("invalid JSON report" in e for e in errs))

        # Non-object JSON root
        with open(rp, "w", encoding="utf-8") as f:
            f.write("[1, 2, 3]")
        errs, data = crz.validate_report(rp, 0, expect_exit=2)
        self.assertIsNone(data)
        self.assertTrue(any("unexpected exit code 0 (expected 2)" in e for e in errs))
        self.assertTrue(any("JSON report root is not an object" in e for e in errs))

        # Missing / invalid fields
        with open(rp, "w", encoding="utf-8") as f:
            json.dump({
                "hyperdrc_version": "",
                "source": 123,
                "units": "inch",
                "complete": False,
                "stats": [],
                "counts": {"clearance": True},
                "violations": "none",
            }, f)
        errs, _ = crz.validate_report(rp, 0)
        for want in (
            "missing or invalid hyperdrc_version",
            "missing or invalid source",
            "unexpected units",
            "report is not complete",
            "missing or invalid stats",
            "missing or invalid counts",
            "missing or invalid violations",
        ):
            self.assertTrue(any(want in e for e in errs), (want, errs))

        # Counts mismatch, exit 0 with violations, and min_violations check
        with open(rp, "w", encoding="utf-8") as f:
            json.dump(valid_report_dict(violations=[{"type": "clearance"}], counts={"clearance": 2}), f)
        errs, _ = crz.validate_report(rp, 0, min_violations=3)
        self.assertTrue(any("counts sum (2) does not match violations (1)" in e for e in errs))
        self.assertTrue(any("exit code 0 but report has 1 violations" in e for e in errs))
        self.assertTrue(any("expected at least 3 violations, got 1" in e for e in errs))

        # Exit 2 with 0 violations
        with open(rp, "w", encoding="utf-8") as f:
            json.dump(valid_report_dict(violations=[]), f)
        errs, _ = crz.validate_report(rp, 2)
        self.assertTrue(any("exit code 2 but report has 0 violations" in e for e in errs))

    def test_run_extracted_binary_errors(self):
        fake_bin = self._path("hyperdrc")
        with open(fake_bin, "wb") as f:
            f.write(b"x")
        if os.name != "nt":
            os.chmod(fake_bin, 0o644)
            errs, _ = crz.run_extracted_binary(fake_bin, PAD_RULES, self.td.name)
            self.assertIn("extracted binary is not executable", errs[0])
            os.chmod(fake_bin, 0o755)

        errs, _ = crz.run_extracted_binary(fake_bin, self._path("nope.kicad_pcb"), self.td.name)
        self.assertIn("board file not found", errs[0])

        def raise_oserror(cmd, **kw):
            raise OSError("exec format error")
        errs, _ = crz.run_extracted_binary(fake_bin, PAD_RULES, self.td.name, run=raise_oserror)
        self.assertIn("failed to run --version", errs[0])

        bad_ver = make_fake_runner(valid_report_dict(), version_rc=1, version_out="", version_err="boom")
        errs, _ = crz.run_extracted_binary(fake_bin, PAD_RULES, self.td.name, run=bad_ver)
        self.assertIn("--version check failed", errs[0])

        def timeout_on_board(cmd, **kw):
            if "--version" in cmd:
                return subprocess.CompletedProcess(cmd, 0, "hyperdrc 0.1.0\n", "")
            raise subprocess.TimeoutExpired(cmd, 1.0)
        errs, _ = crz.run_extracted_binary(fake_bin, PAD_RULES, self.td.name, run=timeout_on_board)
        self.assertIn("failed to run board check", errs[0])

        bad_board = make_fake_runner(None, rc=1, board_err="bad input", raw_report="not json")
        errs, _ = crz.run_extracted_binary(fake_bin, PAD_RULES, self.td.name, run=bad_board)
        self.assertTrue(any("invalid JSON report" in e for e in errs))
        self.assertTrue(any("binary stderr: bad input" in e for e in errs))

    def test_force_run_and_mock_success(self):
        zp = self._make_mock_cli_zip("hyperdrc-v0.2.0-macos-arm64.zip")
        runner = make_fake_runner(valid_report_dict(violations=[{"type": "clearance"}]), rc=2)
        res = crz.check_zip(zp, board=PAD_RULES, expect_exit=2, min_violations=1,
                            force_run=True, host="linux", run=runner)
        self.assertTrue(res["ok"], res["errors"])
        self.assertTrue(res["ran"])
        self.assertIn("1 violations", res["summary"])

        bad_runner = make_fake_runner(valid_report_dict(violations=[]), rc=1, board_err="failed")
        res_fail = crz.check_zip(zp, board=PAD_RULES, force_run=True, host="linux", run=bad_runner)
        self.assertFalse(res_fail["ok"])
        self.assertTrue(res_fail["ran"])
        self.assertTrue(any("unexpected exit code 1" in e for e in res_fail["errors"]))

    def test_real_hyperdrc_cli_and_plugin_zips(self):
        hd_bin = find_hyperdrc()
        if hd_bin is None:
            self.skipTest("hyperdrc binary not built (set HD_BIN)")

        plat = crz.host_platform()
        exe = "hyperdrc.exe" if plat == "windows" else "hyperdrc"
        tag = "v0.2.0-test"

        # Package CLI and plugin ZIPs exactly as .github/workflows/release.yml does.
        cli_dir = self._path("cli")
        plugin_dir = self._path("plugin")
        os.makedirs(cli_dir)
        os.makedirs(os.path.join(plugin_dir, "hyperdrc", "bin"))
        shutil.copy2(hd_bin, os.path.join(cli_dir, exe))
        for doc in ("README.md", "LICENSE", "NOTICE"):
            shutil.copy2(os.path.join(ROOT, doc), os.path.join(cli_dir, doc))
        for doc in ("LICENSE", "NOTICE"):
            shutil.copy2(os.path.join(ROOT, doc), os.path.join(plugin_dir, doc))
        for py in ("__init__.py", "action.py"):
            shutil.copy2(
                os.path.join(ROOT, "kicad_plugin", "hyperdrc", py),
                os.path.join(plugin_dir, "hyperdrc", py),
            )
        shutil.copy2(hd_bin, os.path.join(plugin_dir, "hyperdrc", "bin", exe))

        cli_zip = shutil.make_archive(self._path("hyperdrc-%s-%s" % (tag, plat)), "zip", cli_dir)
        plugin_zip = shutil.make_archive(
            self._path("hyperdrc-kicad-plugin-%s-%s" % (tag, plat)), "zip", plugin_dir
        )

        # CLI ZIP on pad_rules.kicad_pcb (>= 14 HyperDRC findings, exit 2)
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = crz.main([
                cli_zip, "--board", PAD_RULES, "--expect-exit", "2", "--min-violations", "14",
            ])
        self.assertEqual(rc, 0, err.getvalue())
        self.assertIn("OK:", out.getvalue())
        m = re.search(r"\b(\d+) violations\b", out.getvalue())
        self.assertIsNotNone(m, out.getvalue())
        self.assertGreaterEqual(int(m.group(1)), 14)

        # Plugin ZIP on pad_shapes.kicad_pcb (0 violations, exit 0)
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = crz.main(["--zip", plugin_zip, "--board", PAD_SHAPES, "--expect-exit", "0"])
        self.assertEqual(rc, 0, err.getvalue())
        self.assertIn("OK:", out.getvalue())
        self.assertIn("0 violations", out.getvalue())


class MainTests(unittest.TestCase):
    def setUp(self):
        self.td = tempfile.TemporaryDirectory()
        self.addCleanup(self.td.cleanup)

    def test_usage_errors(self):
        for argv, msg in (
            ([], "at least one ZIP path is required"),
            (["a.zip", "--min-violations", "-1"], "--min-violations must be >= 0"),
            (["a.zip", "--timeout", "0"], "--timeout must be > 0"),
        ):
            out, err = io.StringIO(), io.StringIO()
            with redirect_stdout(out), redirect_stderr(err):
                rc = crz.main(argv)
            self.assertEqual(rc, 2)
            self.assertIn(msg, err.getvalue())

    def test_mixed_pass_and_fail_and_sys_argv(self):
        ok_zip = write_zip_entries(os.path.join(self.td.name, "hyperdrc-v0.2.0-windows-x86_64.zip"), [
            ("hyperdrc.exe", b"MZ", 0),
            ("LICENSE", b"AGPL\n", 0),
            ("NOTICE", b"Notice\n", 0),
            ("README.md", b"# README\n", 0),
        ])
        missing = os.path.join(self.td.name, "missing.zip")
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = crz.main([ok_zip, "--zip", missing, "--inspect-only"], host="linux")
        self.assertEqual(rc, 1)
        self.assertIn("OK:", out.getvalue())
        self.assertIn("FAIL:", err.getvalue())

        with mock.patch.object(sys, "argv", ["check_release_zip.py", "--inspect-only", ok_zip]):
            out2, err2 = io.StringIO(), io.StringIO()
            with redirect_stdout(out2), redirect_stderr(err2):
                rc2 = crz.main(host="linux")
        self.assertEqual(rc2, 0, err2.getvalue())
        self.assertIn("OK:", out2.getvalue())


if __name__ == "__main__":
    unittest.main()
