#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/check_pcm.py and KiCad PCM packaging (item 50)."""
import io
import json
import os
import re
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
import warnings
import zipfile
import zlib
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "kicad_plugin"))
import check_pcm as cp  # noqa: E402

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


def fake_elf_x86_64():
    return b"\x7fELF\x02\x01\x01" + b"\0" * 9 + struct.pack("<HH", 2, 62) + b"\0" * 32


def fake_pe_x86_64():
    return b"MZ" + b"\0" * 58 + struct.pack("<I", 0x80) + b"\0" * 64 + b"PE\0\0" + struct.pack("<H", 0x8664) + b"\0" * 16


def fake_macho(cpu):
    return b"\xcf\xfa\xed\xfe" + struct.pack("<I", cpu) + b"\0" * 24


FAKE_HEADERS = {
    "windows-x86_64": fake_pe_x86_64(),
    "linux-x86_64": fake_elf_x86_64(),
    "macos-arm64": fake_macho(0x0100000C),
    "macos-x86_64": fake_macho(0x01000007),
}


def make_png(width, height, bad_crc=False):
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    crc = zlib.crc32(b"IHDR" + ihdr) & 0xFFFFFFFF
    if bad_crc:
        crc ^= 0xFF
    ihdr_chunk = struct.pack(">I", len(ihdr)) + b"IHDR" + ihdr + struct.pack(">I", crc)
    iend_chunk = struct.pack(">I", 0) + b"IEND" + struct.pack(">I", zlib.crc32(b"IEND") & 0xFFFFFFFF)
    return b"\x89PNG\r\n\x1a\n" + ihdr_chunk + iend_chunk


def valid_meta():
    with open(cp.PCM_TEMPLATE, encoding="utf-8") as f:
        return json.load(f)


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


def write_zip_entries(path, entries, compression=zipfile.ZIP_DEFLATED):
    with zipfile.ZipFile(path, "w", compression=compression) as zf:
        for name, data, mode in entries:
            info = zipfile.ZipInfo(name)
            if mode is not None:
                info.external_attr = mode << 16
            zf.writestr(info, data)
    return path


class HelperTests(unittest.TestCase):
    def test_host_platform(self):
        self.assertEqual(cp.host_platform("win32", "AMD64"), "windows-x86_64")
        self.assertEqual(cp.host_platform("msys", "x86_64"), "windows-x86_64")
        self.assertIsNone(cp.host_platform("win32", "arm64"))
        self.assertEqual(cp.host_platform("linux", "x86_64"), "linux-x86_64")
        self.assertIsNone(cp.host_platform("linux", "aarch64"))
        self.assertEqual(cp.host_platform("darwin", "arm64"), "macos-arm64")
        self.assertEqual(cp.host_platform("darwin", "x86_64"), "macos-x86_64")
        self.assertIsNone(cp.host_platform("darwin", "ppc64"))
        self.assertIsNone(cp.host_platform("freebsd", "x86_64"))

    def test_normalize_member_name(self):
        self.assertEqual(cp.normalize_member_name("metadata.json"), ("metadata.json", False))
        self.assertEqual(cp.normalize_member_name("plugins/"), ("plugins", True))
        self.assertEqual(cp.normalize_member_name("plugins\\action.py"), ("plugins/action.py", False))
        for bad in ("", "a\x00b", "/etc/passwd", "\\win", "C:a", "../evil", "./a", "a//b"):
            with self.assertRaises(ValueError, msg=bad):
                cp.normalize_member_name(bad)

    def test_is_junk_path(self):
        for junk in ("__MACOSX/a", "plugins/__pycache__/a.pyc", ".DS_Store", "Thumbs.db", "a.tmp", "a.bak"):
            self.assertTrue(cp.is_junk_path(junk), junk)
        self.assertFalse(cp.is_junk_path("plugins/action.py"))

    def test_png_validation(self):
        with open(cp.PCM_ICON, "rb") as f:
            self.assertEqual(cp.validate_png_64x64(f.read()), [])
        self.assertTrue(cp.validate_png_64x64(b"not a png"))
        self.assertTrue(cp.validate_png_64x64(b"\x89PNG\r\n\x1a\n" + struct.pack(">I", 13) + b"XXXX" + b"\0" * 17))
        self.assertTrue(cp.validate_png_64x64(make_png(64, 64, bad_crc=True)))
        self.assertTrue(cp.validate_png_64x64(make_png(32, 32)))

    def test_binary_headers(self):
        for plat, head in FAKE_HEADERS.items():
            self.assertEqual(cp.validate_binary_header(plat, head), [], plat)
            self.assertTrue(cp.validate_binary_header(plat, b"junk"), plat)
        # Wrong architecture caught
        self.assertTrue(cp.validate_binary_header("macos-x86_64", FAKE_HEADERS["macos-arm64"]))
        self.assertTrue(cp.validate_binary_header("macos-arm64", FAKE_HEADERS["macos-x86_64"]))
        self.assertTrue(cp.validate_binary_header("linux-x86_64", FAKE_HEADERS["macos-arm64"]))
        self.assertTrue(cp.validate_binary_header("unknown-plat", b""))

    def test_normalize_pcm_version(self):
        self.assertEqual(cp.normalize_pcm_version("v0.2.0"), ("0.2.0", "stable"))
        self.assertEqual(cp.normalize_pcm_version("v0.2.0-rc1"), ("0.2.0", "testing"))
        self.assertEqual(cp.normalize_pcm_version("1.2"), ("1.2", "stable"))
        with self.assertRaises(ValueError):
            cp.normalize_pcm_version("not-a-version")

    def test_validate_metadata_errors(self):
        self.assertEqual(cp.validate_metadata(valid_meta()), [])
        self.assertTrue(cp.validate_metadata([]))

        m = valid_meta()
        del m["identifier"]
        self.assertTrue(any("missing required field" in e for e in cp.validate_metadata(m)))

        m = valid_meta()
        m["name"] = ""
        m["identifier"] = "1bad!"
        m["type"] = "library"
        m["license"] = " "
        m["category"] = "BAD"
        m["author"] = "not-obj"
        m["maintainer"] = {"name": "", "contact": {"BAD": 123}}
        m["resources"] = {"1bad": 42}
        m["tags"] = ["dup", "dup"]
        m["versions"] = []
        errs = cp.validate_metadata(m)
        self.assertGreaterEqual(len(errs), 8, errs)

        # Contact not dict, invalid tags element, non-dict version
        m2 = valid_meta()
        m2["author"] = {"name": "Lee", "contact": "nope"}
        m2["resources"] = "nope"
        m2["tags"] = ["BAD_TAG"]
        m2["versions"] = ["not-dict"]
        errs2 = cp.validate_metadata(m2)
        self.assertGreaterEqual(len(errs2), 4, errs2)

        # Version field errors
        m3 = valid_meta()
        m3["versions"] = [{
            "version": "bad",
            "status": "unknown",
            "kicad_version": "bad",
            "kicad_version_max": "bad",
            "runtime": "other",
            "platforms": ["dos"],
            "download_sha256": "xyz",
            "download_url": "ftp://bad",
            "version_epoch": True,
            "download_size": -1,
            "install_size": "x",
        }]
        errs3 = cp.validate_metadata(m3)
        self.assertGreaterEqual(len(errs3), 10, errs3)

    def test_safe_extract_escape_guard(self):
        with tempfile.TemporaryDirectory() as td:
            zp = write_zip_entries(os.path.join(td, "x.zip"), [("a.txt", b"hi", 0o100644)])
            with zipfile.ZipFile(zp, "r") as zf:
                with self.assertRaises(ValueError):
                    cp.safe_extract(zf, {"../escape": zf.infolist()[0]}, os.path.join(td, "out"))


class PcmArchiveTests(unittest.TestCase):
    def setUp(self):
        self.td = tempfile.TemporaryDirectory()
        self.addCleanup(self.td.cleanup)

    def _path(self, name):
        return os.path.join(self.td.name, name)

    def _write_fake_bins(self, host_override=None):
        bins = {}
        for plat, head in FAKE_HEADERS.items():
            if host_override and plat == host_override[0]:
                bins[plat] = host_override[1]
            else:
                p = self._path("bin_" + plat)
                with open(p, "wb") as f:
                    f.write(head)
                bins[plat] = p
        return bins

    def _valid_entries(self):
        with open(cp.PCM_ICON, "rb") as f:
            icon = f.read()
        with open(os.path.join(cp.PLUGIN_SRC, "__init__.py"), "rb") as f:
            init_py = f.read()
        with open(os.path.join(cp.PLUGIN_SRC, "action.py"), "rb") as f:
            action_py = f.read()
        entries = [
            ("metadata.json", json.dumps(valid_meta()).encode("utf-8"), 0o100644),
            ("resources/", b"", 0o040755),
            ("resources/icon.png", icon, 0o100644),
            ("plugins/__init__.py", init_py, 0o100644),
            ("plugins/action.py", action_py, 0o100644),
            ("plugins/LICENSE", b"AGPL\n", 0o100644),
            ("plugins/NOTICE", b"Notice\n", 0o100644),
        ]
        for plat, rel in cp.REQUIRED_BINARIES.items():
            mode = 0o100755 if plat in cp.POSIX_PLATFORMS else 0o100644
            entries.append((rel, FAKE_HEADERS[plat], mode))
        return entries

    def test_build_and_verify_with_real_hyperdrc(self):
        hd_bin = find_hyperdrc()
        cur_host = cp.host_platform()
        if hd_bin is None or cur_host is None:
            self.skipTest("hyperdrc binary not built or unsupported host")

        bins = self._write_fake_bins(host_override=(cur_host, hd_bin))
        out_zip = self._path("hyperdrc-pcm-v0.2.0.zip")
        digest, sha_path = cp.build_pcm_archive(out_zip, bins, version="v0.2.0")
        self.assertEqual(len(digest), 64)
        self.assertTrue(os.path.isfile(sha_path))

        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = cp.main([
                "--sha256", sha_path,
                "--board", PAD_RULES,
                "--expect-exit", "2",
                "--min-violations", "14",
                out_zip,
            ])
        self.assertEqual(rc, 0, err.getvalue())
        self.assertIn("OK:", out.getvalue())
        m = re.search(r"\b(\d+) violations\b", out.getvalue())
        self.assertIsNotNone(m, out.getvalue())
        self.assertGreaterEqual(int(m.group(1)), 14)

        # Also clean board (pad_shapes, exit 0)
        res = cp.check_pcm(out_zip, board=PAD_SHAPES, expect_exit=0)
        self.assertTrue(res["ok"], res["errors"])
        self.assertTrue(res["ran"])

    def test_incorrect_archives_and_sha256_errors(self):
        # 1. Missing and corrupt ZIP
        self.assertFalse(cp.check_pcm(self._path("missing.zip"), inspect_only=True)["ok"])
        bad = self._path("bad.zip")
        with open(bad, "wb") as f:
            f.write(b"not-zip")
        self.assertFalse(cp.check_pcm(bad, inspect_only=True)["ok"])

        # 2. Corrupt member CRC & testzip exception
        zp_crc = write_zip_entries(self._path("crc.zip"), self._valid_entries(), compression=zipfile.ZIP_STORED)
        with open(zp_crc, "rb") as f:
            raw = bytearray(f.read())
        idx = raw.find(b"HyperDRC")
        self.assertNotEqual(idx, -1)
        raw[idx] ^= 0xFF
        with open(zp_crc, "wb") as f:
            f.write(raw)
        res_crc = cp.check_pcm(zp_crc, inspect_only=True)
        self.assertFalse(res_crc["ok"])
        self.assertTrue(any("corrupt PCM ZIP member" in e for e in res_crc["errors"]))

        zp_exc = write_zip_entries(self._path("exc.zip"), self._valid_entries())
        with mock.patch.object(zipfile.ZipFile, "testzip", side_effect=RuntimeError("encrypted")):
            self.assertFalse(cp.check_pcm(zp_exc, inspect_only=True)["ok"])

        # 3. Empty ZIP
        self.assertFalse(cp.check_pcm(write_zip_entries(self._path("empty.zip"), []), inspect_only=True)["ok"])

        # 4. Zip Slip, symlink, duplicate, junk dir & junk file
        zp_slip = write_zip_entries(self._path("slip.zip"), self._valid_entries() + [("../evil", b"x", 0o100644)])
        self.assertTrue(any("unsafe archive path" in e for e in cp.check_pcm(zp_slip, inspect_only=True)["errors"]))

        zp_link = write_zip_entries(
            self._path("link.zip"),
            self._valid_entries() + [("plugins/link", b"x", stat.S_IFLNK | 0o777)],
        )
        self.assertTrue(any("symlink not allowed" in e for e in cp.check_pcm(zp_link, inspect_only=True)["errors"]))

        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)
            zp_dup = write_zip_entries(
                self._path("dup.zip"),
                self._valid_entries() + [("metadata.json", b"{}", 0o100644)],
            )
        self.assertTrue(any("duplicate archive member" in e for e in cp.check_pcm(zp_dup, inspect_only=True)["errors"]))

        zp_junk = write_zip_entries(
            self._path("junk.zip"),
            self._valid_entries() + [("__MACOSX/", b"", 0o040755), (".DS_Store", b"x", 0o100644)],
        )
        errs_junk = cp.check_pcm(zp_junk, inspect_only=True)["errors"]
        self.assertTrue(any("unexpected junk directory" in e for e in errs_junk))
        self.assertTrue(any("unexpected junk file" in e for e in errs_junk))

        # 5. Missing binary, empty file, missing execute bit, invalid metadata JSON, bad icon, bad python
        entries_bad = [
            (n, d, m) for (n, d, m) in self._valid_entries()
            if n != cp.REQUIRED_BINARIES["macos-x86_64"]
        ]
        entries_bad = [
            (n, (b"" if n == "plugins/NOTICE" else b"{bad" if n == "metadata.json" else b"badpng" if n == "resources/icon.png" else d),
             (0o100644 if n == cp.REQUIRED_BINARIES["linux-x86_64"] else m))
            for (n, d, m) in entries_bad
        ]
        zp_bad = write_zip_entries(self._path("bad_layout.zip"), entries_bad)
        errs_bad = cp.check_pcm(zp_bad, inspect_only=True)["errors"]
        self.assertTrue(any("missing required PCM file: plugins/bin/macos-x86_64/hyperdrc" in e for e in errs_bad))
        self.assertTrue(any("required PCM file is empty: plugins/NOTICE" in e for e in errs_bad))
        self.assertTrue(any("lacks execute bit" in e for e in errs_bad))
        self.assertTrue(any("invalid metadata.json" in e for e in errs_bad))
        self.assertTrue(any("not a valid PNG" in e for e in errs_bad))

        # 6. Invalid Python file in plugins/
        entries_py = [
            (n, (b"def broken(:\n" if n == "plugins/action.py" else d), m)
            for (n, d, m) in self._valid_entries()
        ]
        zp_py = write_zip_entries(self._path("bad_py.zip"), entries_py)
        self.assertTrue(any("invalid Python file" in e for e in cp.check_pcm(zp_py, inspect_only=True)["errors"]))

        # 7. SHA-256 verification errors
        zp_ok = write_zip_entries(self._path("ok.zip"), self._valid_entries())
        self.assertFalse(cp.check_pcm(zp_ok, sha256_path=self._path("no.sha256"), inspect_only=True)["ok"])
        bad_sha = self._path("bad.sha256")
        with open(bad_sha, "w") as f:
            f.write("not-a-hash  ok.zip\n")
        self.assertFalse(cp.check_pcm(zp_ok, sha256_path=bad_sha, inspect_only=True)["ok"])
        wrong_sha = self._path("wrong.sha256")
        with open(wrong_sha, "w") as f:
            f.write("0" * 64 + "  ok.zip\n")
        self.assertTrue(any("SHA-256 mismatch" in e for e in cp.check_pcm(zp_ok, sha256_path=wrong_sha, inspect_only=True)["errors"]))

    def test_plugin_lookup_and_execution_errors(self):
        zp_ok = write_zip_entries(self._path("ok.zip"), self._valid_entries())

        # Inspect-only and unsupported host skip run
        r1 = cp.check_pcm(zp_ok, inspect_only=True)
        self.assertTrue(r1["ok"])
        self.assertFalse(r1["ran"])
        self.assertIn("inspect-only", r1["summary"])

        r2 = cp.check_pcm(zp_ok, host="unsupported")
        self.assertTrue(r2["ok"])
        self.assertFalse(r2["ran"])

        # Plugin lookup failure (when host override mismatches actual host find_checker)
        cur_host = cp.host_platform()
        other_host = "linux-x86_64" if cur_host != "linux-x86_64" else "macos-arm64"
        r_mismatch = cp.check_pcm(zp_ok, host=other_host, run=make_fake_runner(valid_report_dict(), rc=0))
        self.assertFalse(r_mismatch["ok"])
        self.assertTrue(any("find_checker selected" in e for e in r_mismatch["errors"]))

        # Mocked run failure on matching host
        if cur_host in cp.REQUIRED_BINARIES:
            r_fail = cp.check_pcm(zp_ok, host=cur_host, run=make_fake_runner(valid_report_dict(), rc=1, board_err="boom"))
            self.assertFalse(r_fail["ok"])
            self.assertTrue(r_fail["ran"])
            self.assertTrue(any("unexpected exit code 1" in e for e in r_fail["errors"]))

        # verify_plugin_lookup with cur_host=None and existing pcbnew/wx modules
        with tempfile.TemporaryDirectory() as td:
            with zipfile.ZipFile(zp_ok, "r") as zf:
                files = {cp.normalize_member_name(i.filename)[0]: i for i in zf.infolist() if not i.is_dir()}
                ex = cp.safe_extract(zf, files, td)
            with mock.patch.dict(sys.modules, {"pcbnew": object(), "wx": object()}):
                self.assertEqual(cp.verify_plugin_lookup(ex, None), [])

    def test_validate_report_and_run_host_binary_edge_cases(self):
        rp = self._path("rep.json")
        errs, _ = cp.validate_report(rp, 3)
        self.assertTrue(any("expected 0 or 2" in e for e in errs))
        self.assertTrue(any("invalid JSON" in e for e in errs))

        with open(rp, "w") as f:
            f.write("[]")
        errs, _ = cp.validate_report(rp, 0, expect_exit=2)
        self.assertTrue(any("expected 2" in e for e in errs))
        self.assertTrue(any("not an object" in e for e in errs))

        with open(rp, "w") as f:
            json.dump({"hyperdrc_version": "", "units": "in", "complete": False, "counts": "x", "violations": "x"}, f)
        errs, _ = cp.validate_report(rp, 0)
        self.assertEqual(len(errs), 5)

        with open(rp, "w") as f:
            json.dump(valid_report_dict(violations=[{"type": "clearance"}], counts={"clearance": 2}), f)
        errs, _ = cp.validate_report(rp, 0, min_violations=3)
        self.assertEqual(len(errs), 3)

        with open(rp, "w") as f:
            json.dump(valid_report_dict(violations=[]), f)
        errs, _ = cp.validate_report(rp, 2)
        self.assertTrue(any("exit code 2" in e for e in errs))

        fake_bin = self._path("hd")
        with open(fake_bin, "wb") as f:
            f.write(b"x")
        if os.name != "nt":
            os.chmod(fake_bin, 0o644)
            self.assertTrue(cp.run_host_binary(fake_bin, PAD_RULES, self.td.name)[0])
            os.chmod(fake_bin, 0o755)
        self.assertTrue(cp.run_host_binary(fake_bin, self._path("missing.kicad_pcb"), self.td.name)[0])
        self.assertTrue(cp.run_host_binary(fake_bin, PAD_RULES, self.td.name,
                                           run=lambda *a, **k: (_ for _ in ()).throw(OSError("bad")))[0])
        self.assertTrue(cp.run_host_binary(fake_bin, PAD_RULES, self.td.name,
                                           run=make_fake_runner(valid_report_dict(), version_rc=1, version_out=""))[0])

        def timeout_board(cmd, **kw):
            if "--version" in cmd:
                return subprocess.CompletedProcess(cmd, 0, "hyperdrc 0.1.0\n", "")
            raise subprocess.TimeoutExpired(cmd, 1.0)
        self.assertTrue(cp.run_host_binary(fake_bin, PAD_RULES, self.td.name, run=timeout_board)[0])

    def test_build_errors_and_cli_main(self):
        bins = self._write_fake_bins()
        with self.assertRaises(ValueError):
            cp.build_pcm_archive(self._path("x.zip"), {}, version="0.2.0")
        with self.assertRaises(ValueError):
            cp.build_pcm_archive(self._path("x.zip"), dict(bins, extra=bins["linux-x86_64"]), version="0.2.0")

        # Invalid template metadata
        bad_tpl = self._path("bad_meta.json")
        with open(bad_tpl, "w") as f:
            json.dump({"versions": [{}]}, f)
        with self.assertRaises(ValueError):
            cp.build_pcm_archive(self._path("x.zip"), bins, version="0.2.0", template=bad_tpl)

        # CLI --build success & failure
        out_zip = self._path("cli_built.zip")
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = cp.main([
                "--build", out_zip, "--version", "v0.2.0-rc1",
                *(arg for k, v in bins.items() for arg in ("--bin", "%s=%s" % (k, v))),
            ])
        self.assertEqual(rc, 0, err.getvalue())
        self.assertIn("BUILT:", out.getvalue())

        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = cp.main(["--build", self._path("fail.zip"), "--version", "bad"])
        self.assertEqual(rc, 1)
        self.assertIn("build failed", err.getvalue())

        # CLI usage errors
        for argv in ([], [out_zip, "--min-violations", "-1"], [out_zip, "--timeout", "0"]):
            with redirect_stderr(io.StringIO()):
                self.assertEqual(cp.main(argv), 2)
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            cp.main(["--build", out_zip, "--bin", "badarg"])

        # CLI check pass + fail + sys.argv
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = cp.main(["--inspect-only", out_zip, self._path("nope.zip")])
        self.assertEqual(rc, 1)
        self.assertIn("OK:", out.getvalue())
        self.assertIn("FAIL:", err.getvalue())

        with mock.patch.object(sys, "argv", ["check_pcm.py", "--inspect-only", out_zip]), \
                redirect_stdout(io.StringIO()):
            self.assertEqual(cp.main(), 0)


if __name__ == "__main__":
    unittest.main()
