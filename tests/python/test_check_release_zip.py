#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/check_release_zip.py (item 111)."""
import io
import json
import os
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
import warnings
import zipfile
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

from macho_fixtures import ARM, X64, fake_macho, invalid_images, universal

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import check_release_zip as crz  # noqa: E402

PAD_RULES = os.path.join(ROOT, "tests", "kicad", "pad_rules.kicad_pcb")
PLUGIN_SRC = os.path.join(ROOT, "kicad_plugin", "hyperdrc")


def find_hyperdrc():
    env_bin = os.environ.get("HD_BIN")
    if env_bin and os.path.isfile(env_bin):
        return env_bin
    cur_host = crz.host_platform()
    for rel in ("build/hyperdrc", "build/Release/hyperdrc.exe", "build/hyperdrc.exe"):
        path = os.path.join(ROOT, rel)
        if os.path.isfile(path) and cur_host:
            with open(path, "rb") as f:
                if not crz.validate_binary_header(cur_host, f.read()):
                    return path
    return None


def fake_elf_x86_64(ei_class=2, ei_data=1, e_type=3, e_machine=62, *,
                    has_interp=True, has_soname=False, has_pie_flag=False,
                    dyn_offset=None, has_exec_load=True, load_filesz=64,
                    interp_data=b"/lib64/ld-linux-x86-64.so.2\0"):
    phdrs = []
    dyn_entries = []
    if has_soname:
        dyn_entries.append((14, 1))  # DT_SONAME
    if has_pie_flag:
        dyn_entries.append((0x6FFFFFFB, 0x08000000))  # DT_FLAGS_1 = DF_1_PIE
    if dyn_entries:
        dyn_entries.append((0, 0))  # DT_NULL
    dyn_bytes = b"".join(struct.pack("<QQ", t, v) for t, v in dyn_entries)

    n_ph = (1 if has_exec_load else 0) + (1 if has_interp else 0) + (1 if dyn_bytes else 0)
    e_phoff = 64 if n_ph else 0
    cursor = 64 + n_ph * 56

    if has_exec_load:
        phdrs.append(struct.pack("<IIQQQQQQ", 1, 5, 0, 0, 0, load_filesz, load_filesz, 4096))

    interp_off = cursor
    if has_interp:
        phdrs.append(struct.pack("<IIQQQQQQ", 3, 4, interp_off, interp_off, interp_off,
                                 len(interp_data), len(interp_data), 1))
        cursor += len(interp_data)

    d_off = cursor if dyn_offset is None else dyn_offset
    if dyn_bytes:
        phdrs.append(struct.pack("<IIQQQQQQ", 2, 6, d_off, d_off, d_off,
                                 len(dyn_bytes), len(dyn_bytes), 8))

    ehdr = bytearray(64)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = ei_class
    ehdr[5] = ei_data
    ehdr[6] = 1
    struct.pack_into("<HH", ehdr, 16, e_type, e_machine)
    struct.pack_into("<Q", ehdr, 32, e_phoff)
    struct.pack_into("<HH", ehdr, 54, 56, n_ph)

    buf = bytearray(ehdr)
    for ph in phdrs:
        buf.extend(ph)
    if has_interp:
        buf.extend(interp_data)
    if dyn_bytes:
        if len(buf) < d_off:
            buf.extend(b"\0" * (d_off - len(buf)))
        buf.extend(dyn_bytes)
    return bytes(buf)


def fake_pe_x86_64(machine=0x8664, chars=0x0022, opt_magic=0x020B):
    pe_off = 0x80
    head = bytearray(pe_off + 32)
    head[0:2] = b"MZ"
    struct.pack_into("<I", head, 0x3C, pe_off)
    head[pe_off:pe_off + 4] = b"PE\0\0"
    struct.pack_into("<H", head, pe_off + 4, machine)
    struct.pack_into("<H", head, pe_off + 22, chars)
    struct.pack_into("<H", head, pe_off + 24, opt_magic)
    return bytes(head)


HEADERS = {
    "linux-x86_64": fake_elf_x86_64(),
    "windows-x86_64": fake_pe_x86_64(),
    "macos-arm64": fake_macho(ARM),
    "macos-x86_64": fake_macho(X64),
}


def valid_report_dict(violations=None, **overrides):
    vlist = [] if violations is None else list(violations)
    counts = {"clearance": len(vlist)} if vlist else {}
    data = {
        "hyperdrc_version": "0.2.0",
        "source": "pad_rules.kicad_pcb",
        "units": "mm",
        "complete": True,
        "stats": {"shapes": 4},
        "counts": counts,
        "violations": vlist,
    }
    data.update(overrides)
    return data


def make_fake_runner(report_data, rc=0, version_rc=0, version_out="hyperdrc 0.2.0\n",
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


def write_zip(path, entries):
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for name, data, mode in entries:
            info = zipfile.ZipInfo(name)
            if mode is not None:
                info.external_attr = (stat.S_IFREG | mode) << 16
            zf.writestr(info, data)
    return path


class HelperTests(unittest.TestCase):
    def test_archive_tools_leave_the_editor_plugin_unloaded(self):
        for tool in ("check_pcm", "check_release_zip"):
            with self.subTest(tool=tool):
                proc = subprocess.run(
                    [sys.executable, "-c", "import sys, " + tool + "; sys.exit('hyperdrc' in sys.modules)"],
                    cwd=os.path.join(ROOT, "tools"), capture_output=True, text=True,
                )
                self.assertEqual(proc.returncode, 0, proc.stderr)

    def test_local_build_must_match_host(self):
        with tempfile.TemporaryDirectory() as root, mock.patch.dict(os.environ, {"HD_BIN": ""}), \
                mock.patch.object(sys.modules[__name__], "ROOT", root), \
                mock.patch.object(crz, "host_platform", return_value="windows-x86_64"):
            os.makedirs(os.path.join(root, "build", "Release"))
            with open(os.path.join(root, "build", "hyperdrc"), "wb") as f:
                f.write(HEADERS["linux-x86_64"])
            self.assertIsNone(find_hyperdrc())
            exe = os.path.join(root, "build", "Release", "hyperdrc.exe")
            with open(exe, "wb") as f:
                f.write(HEADERS["windows-x86_64"])
            self.assertTrue(os.path.samefile(find_hyperdrc(), exe))

    def test_host_and_detect_platform(self):
        self.assertEqual(crz.host_platform("linux", "x86_64"), "linux-x86_64")
        self.assertIsNone(crz.host_platform("linux", "aarch64"))
        self.assertEqual(crz.host_platform("darwin", "arm64"), "macos-arm64")
        self.assertEqual(crz.host_platform("darwin", "x86_64"), "macos-x86_64")
        self.assertIsNone(crz.host_platform("darwin", "ppc64"))
        self.assertEqual(crz.host_platform("win32", "AMD64"), "windows-x86_64")
        self.assertIsNone(crz.host_platform("freebsd14", "amd64"))

        self.assertEqual(crz.detect_platform("hyperdrc-v0.2.0-linux-x86_64.zip", {}), "linux-x86_64")
        self.assertEqual(crz.detect_platform("hyperdrc-v0.2.0-windows-x86_64.zip", {}), "windows-x86_64")
        self.assertEqual(crz.detect_platform("hyperdrc-v0.2.0-macos-arm64.zip", {}), "macos-arm64")
        self.assertEqual(crz.detect_platform("hyperdrc-v0.2.0-macos-x86_64.zip", {}), "macos-x86_64")
        # Candidate labels containing OS or plugin substrings must not override prefix/suffix matching.
        self.assertEqual(crz.detect_platform("hyperdrc-v0.2.0-linux-rc-macos-arm64.zip", {}), "macos-arm64")
        self.assertEqual(crz.detect_platform("hyperdrc-kicad-plugin-v0.2.0-linux-rc-macos-x86_64.zip", {}), "macos-x86_64")
        self.assertEqual(crz.detect_platform("hyperdrc-v0.2.0-windows-rc-linux-x86_64.zip", {}), "linux-x86_64")
        self.assertEqual(crz.detect_platform("hyperdrc-v0.2.0-macos-arm64-rc-windows-x86_64.zip", {}), "windows-x86_64")
        self.assertIsNone(crz.detect_platform("hyperdrc-v0.2.0-macos.zip", {}))
        self.assertIsNone(crz.detect_platform("hyperdrc-pcm-v0.2.0.zip", {}))
        self.assertEqual(crz.detect_platform("generic.zip", {"hyperdrc.exe": None}), "windows-x86_64")
        self.assertEqual(crz.detect_platform("x.zip", {}, platform="linux"), "linux-x86_64")
        self.assertEqual(crz.detect_platform("x.zip", {}, platform="windows"), "windows-x86_64")
        self.assertEqual(crz.detect_platform("x.zip", {}, platform="macos-arm64"), "macos-arm64")
        self.assertIsNone(crz.detect_platform("x.zip", {}, platform="bogus"))

    def test_detect_kind_and_paths(self):
        self.assertEqual(crz.detect_kind("hyperdrc-kicad-plugin-v0.2.0-linux-x86_64.zip", {}), "plugin")
        self.assertEqual(crz.detect_kind("hyperdrc-kicad-plugin-v0.2.0-linux-rc-macos-arm64.zip", {}), "plugin")
        self.assertEqual(crz.detect_kind("hyperdrc-v0.2.0-kicad-plugin-rc-linux-x86_64.zip", {}), "cli")
        self.assertEqual(crz.detect_kind("x.zip", {"hyperdrc/action.py": None}), "plugin")
        self.assertEqual(crz.detect_kind("hyperdrc-v0.2.0-linux-x86_64.zip", {}), "cli")
        self.assertEqual(crz.detect_kind("x.zip", {}, kind="plugin"), "plugin")

        self.assertEqual(crz.normalize_member_name("hyperdrc/action.py"), ("hyperdrc/action.py", False))
        for bad in ("", "a\x00b", "/abs", "C:x", "../a", "bin/C:bad", "a/./b"):
            with self.assertRaises(ValueError):
                crz.normalize_member_name(bad)
        self.assertTrue(crz.is_junk_path("__MACOSX/x"))
        self.assertTrue(crz.is_junk_path("a.pyc"))
        self.assertFalse(crz.is_junk_path("hyperdrc/action.py"))

    def test_validate_binary_header_strict(self):
        for target, head in HEADERS.items():
            self.assertEqual(crz.validate_binary_header(target, head), [])
        # Wrong-arch / wrong-OS / non-executable rejections.
        self.assertTrue(crz.validate_binary_header("macos-arm64", HEADERS["macos-x86_64"]))
        self.assertTrue(crz.validate_binary_header("macos-x86_64", HEADERS["macos-arm64"]))
        self.assertTrue(crz.validate_binary_header("linux-x86_64", fake_elf_x86_64(e_type=1)))
        self.assertTrue(crz.validate_binary_header("windows-x86_64", fake_pe_x86_64(chars=0x2002)))
        self.assertTrue(crz.validate_binary_header("macos-arm64", fake_macho(ARM, filetype=1)))
        self.assertTrue(crz.validate_binary_header("unknown", b"\0" * 64))


class ZipCheckTests(unittest.TestCase):
    def setUp(self):
        self.td = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.td.cleanup()

    def _path(self, name):
        return os.path.join(self.td.name, name)

    def _make_cli_zip(self, target, bin_bytes=None, name=None, mode=0o755):
        is_win = target == "windows-x86_64"
        exe = "hyperdrc.exe" if is_win else "hyperdrc"
        zname = name or ("hyperdrc-v0.2.0-%s.zip" % target)
        return write_zip(self._path(zname), [
            (exe, HEADERS[target] if bin_bytes is None else bin_bytes, 0o644 if is_win else mode),
            ("README.md", b"# HyperDRC\n", 0o644),
            ("LICENSE", b"AGPL\n", 0o644),
            ("NOTICE", b"Copyright\n", 0o644),
        ])

    def _make_plugin_zip(self, target, bin_bytes=None, omit=(), override_files=None):
        is_win = target == "windows-x86_64"
        exe = "hyperdrc.exe" if is_win else "hyperdrc"
        zname = "hyperdrc-kicad-plugin-v0.2.0-%s.zip" % target
        entries = [
            ("hyperdrc/bin/" + exe, HEADERS[target] if bin_bytes is None else bin_bytes, 0o644 if is_win else 0o755),
            ("LICENSE", b"AGPL\n", 0o644),
            ("NOTICE", b"Copyright\n", 0o644),
        ]
        for mod in crz.PLUGIN_MODULES:
            rel = "hyperdrc/" + mod
            if rel in omit:
                continue
            if override_files and rel in override_files:
                data = override_files[rel]
            else:
                with open(os.path.join(PLUGIN_SRC, mod), "rb") as f:
                    data = f.read()
            entries.append((rel, data, 0o644))
        return write_zip(self._path(zname), entries)

    def test_cli_and_plugin_zips_all_platforms(self):
        runner = make_fake_runner(valid_report_dict([{"type": "clearance"}]), rc=2)
        for target in sorted(crz.SUPPORTED_TARGETS):
            cli_z = self._make_cli_zip(target)
            res = crz.check_zip(cli_z, host=target, board=PAD_RULES, expect_exit=2, min_violations=1, run=runner)
            self.assertTrue(res["ok"], (target, res["errors"]))
            self.assertTrue(res["ran"])

            plug_z = self._make_plugin_zip(target)
            res = crz.check_zip(plug_z, host=target, board=PAD_RULES, expect_exit=2, min_violations=1, run=runner)
            self.assertTrue(res["ok"], (target, res["errors"]))
            self.assertTrue(res["ran"])

        # Candidate labels containing OS or plugin substrings must inspect and run with the right kind/platform.
        cand_mac = self._make_cli_zip("macos-arm64", name="hyperdrc-v0.2.0-linux-rc-macos-arm64.zip")
        res = crz.check_zip(cand_mac, host="macos-arm64", board=PAD_RULES, expect_exit=2, min_violations=1, run=runner)
        self.assertTrue(res["ok"], res["errors"])
        self.assertEqual((res["kind"], res["platform"]), ("cli", "macos-arm64"))

        cand_cli = self._make_cli_zip("linux-x86_64", name="hyperdrc-v0.2.0-kicad-plugin-rc-linux-x86_64.zip")
        res = crz.check_zip(cand_cli, host="linux-x86_64", board=PAD_RULES, expect_exit=2, min_violations=1, run=runner)
        self.assertTrue(res["ok"], res["errors"])
        self.assertEqual((res["kind"], res["platform"]), ("cli", "linux-x86_64"))

    def test_macho_slice_validation(self):
        for label, image in invalid_images():
            with self.subTest(label=label):
                archive = self._make_cli_zip("macos-arm64", bin_bytes=image)
                result = crz.check_zip(archive, inspect_only=True)
                self.assertFalse(result["ok"])
                self.assertIn("Mach-O", str(result["errors"]))
        for target in ("macos-arm64", "macos-x86_64"):
            archive = self._make_plugin_zip(target, bin_bytes=universal())
            result = crz.check_zip(archive, inspect_only=True)
            self.assertTrue(result["ok"], result["errors"])

    def test_plugin_directories_and_lookup(self):
        archive = self._make_plugin_zip("macos-arm64", bin_bytes=universal())
        with zipfile.ZipFile(archive, "a") as zf:
            zf.writestr("hyperdrc/", b"")
            zf.writestr("hyperdrc/bin/", b"")
        self.assertTrue(crz.check_zip(archive, inspect_only=True)["ok"])
        with zipfile.ZipFile(archive, "a") as zf:
            zf.writestr("hyperdrc/__pycache__/", b"")
        self.assertIn("junk directory", str(crz.check_zip(archive, inspect_only=True)["errors"]))

        with open(os.path.join(PLUGIN_SRC, "findings.py"), "rb") as source:
            broken = source.read() + b"\ndef find_checker(**kwargs): return None\n"
        archive = self._make_plugin_zip("macos-arm64", override_files={"hyperdrc/findings.py": broken})
        self.assertIn("find_checker selected", str(crz.check_zip(archive, inspect_only=True)["errors"]))

        archive = self._make_plugin_zip("macos-arm64", override_files={
            "hyperdrc/action.py": b"def find_checker(**kwargs): return None\n",
        })
        self.assertIn("action.find_checker selected", str(crz.check_zip(archive, inspect_only=True)["errors"]))

    def test_renamed_archives_and_version_labels(self):
        target = "linux-x86_64"
        runner = make_fake_runner(valid_report_dict())
        for make, actual, wrong in ((self._make_cli_zip, "cli", "hyperdrc-kicad-plugin"),
                                    (self._make_plugin_zip, "plugin", "hyperdrc")):
            renamed = self._path("%s-v0.2.0-%s.zip" % (wrong, target))
            os.replace(make(target), renamed)
            for kind in ("auto", actual):
                result = crz.check_zip(renamed, kind=kind, inspect_only=True)
                self.assertFalse(result["ok"])
                self.assertIn("missing required file", str(result["errors"]))
            os.remove(renamed)

            original = make(target)
            for tag in ("v0.1.0", "0.1.0-rc1", "v0.1.0-linux-rc"):
                renamed = original.replace("v0.2.0", tag)
                os.replace(original, renamed)
                result = crz.check_zip(renamed, host=target, run=runner)
                self.assertFalse(result["ok"])
                self.assertIn("checker version (0.2.0) does not match archive version (0.1.0)",
                              result["errors"])
                os.replace(renamed, original)
        for name in ("hyperdrc-0.2.0-rc1-linux.zip", "custom-linux.zip"):
            archive = self._make_cli_zip(target, name=name)
            self.assertTrue(crz.check_zip(archive, host=target, run=runner)["ok"])
        malformed = self._make_cli_zip(target, name="hyperdrc-v0.1.0oops-linux.zip")
        self.assertFalse(crz.check_zip(malformed, inspect_only=True)["ok"])

    def test_wrong_arch_binary_rejected_even_in_inspect_only(self):
        # macos-x86_64 binary inside macos-arm64 archive must be rejected!
        bad_cli = self._make_cli_zip("macos-arm64", bin_bytes=HEADERS["macos-x86_64"])
        res = crz.check_zip(bad_cli, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("macos-arm64" in e for e in res["errors"]))

        res = crz.check_zip(bad_cli, platform="macos-x86_64", inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertIn("archive name declares macos-arm64", str(res["errors"]))

        bad_plug = self._make_plugin_zip("linux-x86_64", bin_bytes=HEADERS["macos-arm64"])
        res = crz.check_zip(bad_plug, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("linux-x86_64" in e for e in res["errors"]))

    def test_host_mismatch_and_unsupported_host_fail_closed(self):
        arm_z = self._make_cli_zip("macos-arm64")
        # Mismatched host (macos-x86_64 or linux-x86_64) fails closed without --inspect-only.
        res = crz.check_zip(arm_z, host="macos-x86_64")
        self.assertFalse(res["ok"])
        self.assertFalse(res["ran"])
        self.assertTrue(any("does not match archive target" in e for e in res["errors"]))

        # Unsupported host (None / freebsd) fails closed without --inspect-only.
        with mock.patch.object(crz, "host_platform", return_value=None):
            res = crz.check_zip(arm_z)
            self.assertFalse(res["ok"])
            self.assertFalse(res["ran"])

        # Explicit --inspect-only succeeds.
        res_static = crz.check_zip(arm_z, host="linux-x86_64", inspect_only=True)
        self.assertTrue(res_static["ok"], res_static["errors"])
        self.assertFalse(res_static["ran"])

    def test_plugin_missing_module_and_bad_syntax(self):
        missing = self._make_plugin_zip("linux-x86_64", omit=("hyperdrc/findings.py",))
        res = crz.check_zip(missing, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("findings.py" in e for e in res["errors"]))

        bad_py = self._make_plugin_zip("linux-x86_64", override_files={"hyperdrc/action.py": b"def bad(:\n"})
        res = crz.check_zip(bad_py, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("invalid Python file" in e for e in res["errors"]))

        bad_imp = self._make_plugin_zip("linux-x86_64", override_files={"hyperdrc/findings.py": b"import _nope_xyz\n"})
        res = crz.check_zip(bad_imp, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("failed to import plugin package" in e for e in res["errors"]))

    def test_safety_layout_permissions_and_version_mismatch(self):
        self.assertFalse(crz.check_zip(self._path("missing.zip"))["ok"])
        not_zip = self._path("bad.zip")
        with open(not_zip, "wb") as f:
            f.write(b"not-zip")
        self.assertFalse(crz.check_zip(not_zip)["ok"])
        empty = write_zip(self._path("empty.zip"), [])
        self.assertFalse(crz.check_zip(empty)["ok"])

        # Ambiguous target platform (cannot determine arch).
        amb = self._make_cli_zip("macos-arm64", name="hyperdrc-v0.2.0-macos.zip")
        self.assertFalse(crz.check_zip(amb, inspect_only=True)["ok"])

        # Missing POSIX execute bit.
        no_exec = self._make_cli_zip("linux-x86_64", mode=0o644)
        res = crz.check_zip(no_exec, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("executable permission" in e for e in res["errors"]))

        # Symlink / traversal / duplicate / unexpected file.
        unsafe = self._path("unsafe.zip")
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)
            with zipfile.ZipFile(unsafe, "w") as zf:
                info = zipfile.ZipInfo("link")
                info.external_attr = (stat.S_IFLNK | 0o777) << 16
                zf.writestr(info, "dst")
                zf.writestr("../bad", b"x")
                zf.writestr("a", b"1")
                zf.writestr("a", b"2")
        self.assertFalse(crz.check_zip(unsafe, inspect_only=True)["ok"])

        # Unexpected junk directory, junk file, and extra file in CLI zip.
        junk_z = write_zip(self._path("hyperdrc-v0.2.0-linux-x86_64.zip"), [
            ("hyperdrc", HEADERS["linux-x86_64"], 0o755),
            ("README.md", b"r", 0o644),
            ("LICENSE", b"l", 0o644),
            ("NOTICE", b"n", 0o644),
            ("extra.bin", b"x", 0o644),
            (".DS_Store", b"x", 0o644),
        ])
        res = crz.check_zip(junk_z, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("unexpected file" in e for e in res["errors"]))
        self.assertTrue(any("junk" in e for e in res["errors"]))

        # Empty required file and missing required files.
        empty_req = write_zip(self._path("empty_req-linux-x86_64.zip"), [
            ("hyperdrc", b"", 0o755),
            ("LICENSE", b"l", 0o644),
        ])
        res = crz.check_zip(empty_req, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("empty" in e for e in res["errors"]))

        # validate_report and run_extracted_binary error paths.
        fake_bin = self._path("fake_hd")
        with open(fake_bin, "wb") as f:
            f.write(b"x")
        os.chmod(fake_bin, 0o644)
        if os.name != "nt":
            self.assertTrue(crz.run_extracted_binary(fake_bin, PAD_RULES, self.td.name)[0])
        os.chmod(fake_bin, 0o755)
        self.assertTrue(crz.run_extracted_binary(fake_bin, self._path("no_board.kicad_pcb"), self.td.name)[0])
        self.assertTrue(crz.run_extracted_binary(
            fake_bin, PAD_RULES, self.td.name,
            run=make_fake_runner(None, version_rc=1, version_out="err"))[0])
        self.assertTrue(crz.run_extracted_binary(
            fake_bin, PAD_RULES, self.td.name,
            run=make_fake_runner(None, raw_report="not-json", rc=0))[0])
        self.assertTrue(crz.run_extracted_binary(
            fake_bin, PAD_RULES, self.td.name,
            run=make_fake_runner([], rc=0))[0])
        self.assertTrue(crz.run_extracted_binary(
            fake_bin, PAD_RULES, self.td.name,
            run=make_fake_runner({"hyperdrc_version": "", "source": "", "units": "in",
                                  "complete": False, "stats": None, "counts": "bad",
                                  "violations": "bad"}, rc=3))[0])
        self.assertTrue(crz.run_extracted_binary(
            fake_bin, PAD_RULES, self.td.name,
            run=make_fake_runner(valid_report_dict([{"type": "clearance"}], counts={"clearance": 5}),
                                 rc=0, board_err="stderr msg"))[0])
        self.assertTrue(crz.run_extracted_binary(
            fake_bin, PAD_RULES, self.td.name, expect_exit=0,
            run=make_fake_runner(valid_report_dict([]), rc=2))[0])
        self.assertTrue(crz.run_extracted_binary(
            fake_bin, PAD_RULES, self.td.name,
            run=make_fake_runner(valid_report_dict([]), rc=0), min_violations=1)[0])

        def timeout_ver(cmd, **kw):
            raise subprocess.TimeoutExpired(cmd, 1.0)
        self.assertTrue(crz.run_extracted_binary(fake_bin, PAD_RULES, self.td.name, run=timeout_ver)[0])

        def timeout_board(cmd, **kw):
            if "--version" in cmd:
                return subprocess.CompletedProcess(cmd, 0, "hyperdrc 0.2.0\n", "")
            raise subprocess.TimeoutExpired(cmd, 1.0)
        self.assertTrue(crz.run_extracted_binary(fake_bin, PAD_RULES, self.td.name, run=timeout_board)[0])

        # --version mismatch against JSON report.
        z = self._make_cli_zip("linux-x86_64")
        runner_bad_ver = make_fake_runner(valid_report_dict(hyperdrc_version="0.2.0"), rc=0, version_out="hyperdrc 0.1.0\n")
        res = crz.check_zip(z, host="linux-x86_64", run=runner_bad_ver)
        self.assertFalse(res["ok"])
        self.assertTrue(any("--version" in e for e in res["errors"]))

        # force_run (--run) MUST NOT bypass the host platform/architecture check!
        runner_ok = make_fake_runner(valid_report_dict([]), rc=0)
        res = crz.check_zip(z, host="macos-arm64", force_run=True, run=runner_ok)
        self.assertFalse(res["ok"])
        self.assertFalse(res["ran"])
        self.assertTrue(any("does not match archive target" in e for e in res["errors"]))
        # Unsupported host with force_run also fails closed (platform-independent mock).
        with mock.patch.object(crz, "host_platform", return_value=None):
            res_u = crz.check_zip(z, host=None, force_run=True, run=runner_ok)
        self.assertFalse(res_u["ok"])
        self.assertFalse(res_u["ran"])
        # Incompatible inspect_only + force_run flags rejected both in Python and CLI.
        res_both = crz.check_zip(z, host="linux-x86_64", inspect_only=True, force_run=True, run=runner_ok)
        self.assertFalse(res_both["ok"])
        self.assertTrue(any("cannot combine" in e for e in res_both["errors"]))
        with redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as cm:
                crz.main(["--inspect-only", "--run", z])
            self.assertEqual(cm.exception.code, 2)
        # --run succeeds when host matches archive target.
        res_match = crz.check_zip(z, host="linux-x86_64", force_run=True, run=runner_ok)
        self.assertTrue(res_match["ok"], res_match["errors"])
        self.assertTrue(res_match["ran"])

        # ELF shared libraries (libz.so.1, libc.so.6), truncated/unterminated PT_DYNAMIC,
        # non-NUL/truncated PT_INTERP, missing exec PT_LOAD, and truncated ET_EXEC rejected;
        # ET_EXEC and static PIE accepted.
        libc_full = fake_elf_x86_64(e_type=3, has_interp=True, has_soname=True, dyn_offset=8192)
        no_dt_null = fake_elf_x86_64(e_type=3, has_interp=True, has_pie_flag=True)[:-16] + struct.pack("<QQ", 5, 0)
        valid_pie = fake_elf_x86_64(e_type=3, has_interp=True)
        for bad_so in (
            fake_elf_x86_64(e_type=3, has_interp=False, has_soname=True, dyn_offset=8192),
            fake_elf_x86_64(e_type=3, has_interp=False, has_soname=False, has_pie_flag=False),
            libc_full,
            libc_full[:4096],
            no_dt_null,
            valid_pie[:-1] + b"X",
            valid_pie[:-1],
            fake_elf_x86_64(e_type=2, has_interp=False, has_exec_load=False),
            fake_elf_x86_64(e_type=2, has_interp=False, load_filesz=8192),
        ):
            bad_z = self._make_cli_zip("linux-x86_64", bin_bytes=bad_so, name="bad-so-linux-x86_64.zip")
            res_so = crz.check_zip(bad_z, inspect_only=True)
            self.assertFalse(res_so["ok"])
            self.assertTrue(any("linux-x86_64" in e for e in res_so["errors"]))
        for good_elf in (
            fake_elf_x86_64(e_type=2, has_interp=False),
            fake_elf_x86_64(e_type=3, has_interp=False, has_pie_flag=True, dyn_offset=8192),
        ):
            ok_z = self._make_cli_zip("linux-x86_64", bin_bytes=good_elf, name="ok-elf-linux-x86_64.zip")
            self.assertTrue(crz.check_zip(ok_z, inspect_only=True)["ok"])

        # Extended section numbering (e_shnum == 0) and Linux fs/binfmt_elf.c program-header limits.
        ext_buf = bytearray(valid_pie)
        sh_off = len(ext_buf)
        struct.pack_into("<Q", ext_buf, 40, sh_off)
        struct.pack_into("<HH", ext_buf, 58, 64, 0)
        sh0 = bytearray(64)
        struct.pack_into("<Q", sh0, 32, 3)
        ext_buf.extend(sh0 + b"\0" * 128)
        self.assertTrue(crz.check_zip(self._make_cli_zip("linux-x86_64", bin_bytes=bytes(ext_buf), name="ext-ok-linux-x86_64.zip"), inspect_only=True)["ok"])
        self.assertFalse(crz.check_zip(self._make_cli_zip("linux-x86_64", bin_bytes=bytes(ext_buf[:-1]), name="ext-short-linux-x86_64.zip"), inspect_only=True)["ok"])

        def make_ph_exec(count, phentsize=56):
            ehdr = bytearray(64)
            ehdr[0:4] = b"\x7fELF"
            ehdr[4], ehdr[5], ehdr[6] = 2, 1, 1
            struct.pack_into("<HH", ehdr, 16, 2, 62)
            struct.pack_into("<Q", ehdr, 32, 64)
            struct.pack_into("<HH", ehdr, 54, phentsize, count)
            ph0 = struct.pack("<IIQQQQQQ", 1, 5, 0, 0, 0, 64, 64, 4096) + b"\0" * max(0, phentsize - 56)
            return bytes(ehdr) + ph0 + b"\0" * (phentsize * (count - 1))

        self.assertTrue(crz.check_zip(self._make_cli_zip("linux-x86_64", bin_bytes=make_ph_exec(1170), name="ph1170-linux-x86_64.zip"), inspect_only=True)["ok"])
        self.assertFalse(crz.check_zip(self._make_cli_zip("linux-x86_64", bin_bytes=make_ph_exec(1171), name="ph1171-linux-x86_64.zip"), inspect_only=True)["ok"])
        self.assertFalse(crz.check_zip(self._make_cli_zip("linux-x86_64", bin_bytes=make_ph_exec(2, phentsize=64), name="ph64-linux-x86_64.zip"), inspect_only=True)["ok"])
        pn_buf = bytearray(valid_pie)
        sh_off = len(pn_buf)
        struct.pack_into("<Q", pn_buf, 40, sh_off)
        struct.pack_into("<H", pn_buf, 56, 0xFFFF)
        struct.pack_into("<HH", pn_buf, 58, 64, 1)
        sh0_pn = bytearray(64)
        struct.pack_into("<I", sh0_pn, 44, 2)
        pn_buf.extend(sh0_pn)
        self.assertFalse(crz.check_zip(self._make_cli_zip("linux-x86_64", bin_bytes=bytes(pn_buf), name="pn-xnum-linux-x86_64.zip"), inspect_only=True)["ok"])

        # Excluded-only and mixed reports accepted; invalid exclusions/violations rejected.
        excl_rule = valid_report_dict(
            violations=[{"type": "clearance", "severity": "exclusion"}],
            counts={},
        )
        res_ex = crz.check_zip(z, host="linux-x86_64", run=make_fake_runner(excl_rule, rc=0))
        self.assertTrue(res_ex["ok"], res_ex["errors"])
        self.assertIn("0 violations (1 excluded)", res_ex["summary"])

        excl_proj = valid_report_dict(
            violations=[{"type": "clearance", "severity": "error", "excluded": True}],
            counts={},
            exclusions={"in_project": 1, "excluded": 1, "unconfirmed": 0},
        )
        self.assertTrue(crz.check_zip(z, host="linux-x86_64", run=make_fake_runner(excl_proj, rc=0))["ok"])

        mixed = valid_report_dict(
            violations=[
                {"type": "clearance", "severity": "exclusion"},
                {"type": "clearance", "severity": "error"},
            ],
            counts={"clearance": 1},
        )
        res_mix = crz.check_zip(z, host="linux-x86_64", expect_exit=2, min_violations=1,
                                run=make_fake_runner(mixed, rc=2))
        self.assertTrue(res_mix["ok"], res_mix["errors"])

        self.assertFalse(crz.check_zip(z, host="linux-x86_64", run=make_fake_runner(excl_rule, rc=2))["ok"])
        bad_ex = valid_report_dict(violations=[], counts={}, exclusions={"in_project": -1, "excluded": 0, "unconfirmed": 0})
        self.assertFalse(crz.check_zip(z, host="linux-x86_64", run=make_fake_runner(bad_ex, rc=0))["ok"])
        bad_v = valid_report_dict(violations=[123], counts={})
        self.assertFalse(crz.check_zip(z, host="linux-x86_64", run=make_fake_runner(bad_v, rc=0))["ok"])

        # CLI main tests including sys.argv default.
        for argv in ([], [z, "--min-violations", "-1"], [z, "--timeout", "0"]):
            with redirect_stderr(io.StringIO()):
                self.assertEqual(crz.main(argv), 2)
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = crz.main(["--inspect-only", z, self._path("nope.zip")])
        self.assertEqual(rc, 1)
        self.assertIn("OK:", out.getvalue())
        self.assertIn("FAIL:", err.getvalue())
        with mock.patch.object(sys, "argv", ["check_release_zip.py", "--inspect-only", z]), \
                redirect_stdout(io.StringIO()):
            self.assertEqual(crz.main(), 0)

    def test_end_to_end_real_hyperdrc_binary(self):
        real_bin = find_hyperdrc()
        cur_host = crz.host_platform()
        if not real_bin or cur_host not in crz.SUPPORTED_TARGETS:
            self.skipTest("no compiled hyperdrc binary for supported host")
        with open(real_bin, "rb") as f:
            payload = f.read()
        cli_z = self._make_cli_zip(cur_host, bin_bytes=payload)
        plug_z = self._make_plugin_zip(cur_host, bin_bytes=payload)
        for z in (cli_z, plug_z):
            res = crz.check_zip(z, board=PAD_RULES, expect_exit=2, min_violations=1)
            self.assertTrue(res["ok"], (z, res["errors"]))
            self.assertTrue(res["ran"])
            self.assertIn("0.2.0", res["summary"])


if __name__ == "__main__":
    unittest.main()
