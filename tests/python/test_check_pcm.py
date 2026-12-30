#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/check_pcm.py and KiCad PCM packaging (item 50)."""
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
import zlib
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

from macho_fixtures import ARM, X64, fake_macho, invalid_images, universal

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "kicad_plugin"))
import check_pcm as cp  # noqa: E402

PAD_RULES = os.path.join(ROOT, "tests", "kicad", "pad_rules.kicad_pcb")


def find_hyperdrc():
    env_bin = os.environ.get("HD_BIN")
    if env_bin and os.path.isfile(env_bin):
        return env_bin
    cur_host = cp.host_platform()
    for rel in ("build/hyperdrc", "build/Release/hyperdrc.exe", "build/hyperdrc.exe"):
        path = os.path.join(ROOT, rel)
        if os.path.isfile(path) and cur_host:
            with open(path, "rb") as f:
                if not cp.validate_binary_header(cur_host, f.read()):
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


FAKE_HEADERS = {
    "windows-x86_64": fake_pe_x86_64(),
    "linux-x86_64": fake_elf_x86_64(),
    "macos-arm64": fake_macho(ARM),
    "macos-x86_64": fake_macho(X64),
}


def png_chunk(tag, data=b""):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))


def make_png(width, height, bad_crc=False):
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    header = png_chunk(b"IHDR", ihdr)
    if bad_crc:
        header = header[:-1] + bytes([header[-1] ^ 1])
    pixels = zlib.compress(bytes((width * 4 + 1) * height))
    return b"\x89PNG\r\n\x1a\n" + header + png_chunk(b"IDAT", pixels) + png_chunk(b"IEND")


def valid_meta():
    with open(cp.PCM_TEMPLATE, encoding="utf-8") as f:
        return json.load(f)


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


def write_zip_entries(path, entries, compression=zipfile.ZIP_DEFLATED):
    with zipfile.ZipFile(path, "w", compression=compression) as zf:
        for name, data, mode in entries:
            info = zipfile.ZipInfo(name)
            if mode is not None:
                info.external_attr = (stat.S_IFREG | mode) << 16
            zf.writestr(info, data)
    return path


class HelperTests(unittest.TestCase):
    def test_local_build_must_match_host(self):
        with tempfile.TemporaryDirectory() as root, mock.patch.dict(os.environ, {"HD_BIN": ""}), \
                mock.patch.object(sys.modules[__name__], "ROOT", root), \
                mock.patch.object(cp, "host_platform", return_value="windows-x86_64"):
            os.makedirs(os.path.join(root, "build", "Release"))
            with open(os.path.join(root, "build", "hyperdrc"), "wb") as f:
                f.write(FAKE_HEADERS["linux-x86_64"])
            self.assertIsNone(find_hyperdrc())
            exe = os.path.join(root, "build", "Release", "hyperdrc.exe")
            with open(exe, "wb") as f:
                f.write(FAKE_HEADERS["windows-x86_64"])
            self.assertTrue(os.path.samefile(find_hyperdrc(), exe))

    def test_host_platform(self):
        self.assertEqual(cp.host_platform("win32", "AMD64"), "windows-x86_64")
        self.assertEqual(cp.host_platform("cygwin", "x86_64"), "windows-x86_64")
        self.assertIsNone(cp.host_platform("win32", "arm64"))
        self.assertEqual(cp.host_platform("linux", "x86_64"), "linux-x86_64")
        self.assertIsNone(cp.host_platform("linux", "aarch64"))
        self.assertEqual(cp.host_platform("darwin", "arm64"), "macos-arm64")
        self.assertEqual(cp.host_platform("darwin", "x86_64"), "macos-x86_64")
        self.assertIsNone(cp.host_platform("darwin", "ppc64"))
        self.assertIsNone(cp.host_platform("freebsd14", "amd64"))

    def test_normalize_member_name_and_junk(self):
        self.assertEqual(cp.normalize_member_name("plugins/action.py"), ("plugins/action.py", False))
        self.assertEqual(cp.normalize_member_name("plugins/"), ("plugins", True))
        for bad in ("", "a\x00b", "/abs", "\\abs", "C:drive/x", "../escape", "plugins/C:bad", "a/../b", "a/./b", "a//b"):
            with self.assertRaises(ValueError):
                cp.normalize_member_name(bad)
        for junk in ("__MACOSX/x", "plugins/__pycache__/a.pyc", ".DS_Store", "plugins/Thumbs.db", "a.tmp", "a.bak"):
            self.assertTrue(cp.is_junk_path(junk), junk)
        self.assertFalse(cp.is_junk_path("plugins/action.py"))

    def test_validate_png_64x64(self):
        with open(cp.PCM_ICON, "rb") as f:
            self.assertEqual(cp.validate_png_64x64(f.read()), [])
        self.assertEqual(cp.validate_png_64x64(make_png(64, 64)), [])
        self.assertTrue(cp.validate_png_64x64(b"not a png"))
        self.assertTrue(cp.validate_png_64x64(b"\x89PNG\r\n\x1a\n" + struct.pack(">I", 5) + b"XXXX" + b"\0" * 20))
        self.assertTrue(cp.validate_png_64x64(make_png(64, 64, bad_crc=True)))
        self.assertTrue(cp.validate_png_64x64(make_png(32, 32)))

    def test_png_chunk_order_length_and_crc(self):
        png = make_png(64, 64)
        header, data, end = png[:33], png[33:-12], png[-12:]
        text = png_chunk(b"tEXt", b"key\0value")
        palette = png_chunk(b"PLTE", bytes(3))
        split = png_chunk(b"IDAT", data[8:12]) + png_chunk(b"IDAT", data[12:-4])
        self.assertEqual(cp.validate_png_64x64(header + text + split + text + end), [])
        self.assertEqual(cp.validate_png_64x64(header + palette + data + end), [])
        for n in range(len(png)):
            self.assertTrue(cp.validate_png_64x64(png[:n]), n)
        for bad in (header + end, header + png_chunk(b"IDAT") + end, png + b"x",
                    header + data + png_chunk(b"IEND", b"x"),
                    header + data + text + data + end,
                    header + data + palette + end, header + palette * 2 + data + end,
                    header + png_chunk(b"PLTE", bytes(4)) + data + end,
                    header + data[:-1] + bytes([data[-1] ^ 1]) + end,
                    png[:-1] + bytes([png[-1] ^ 1]),
                    header + b"\xff" * 4 + data[4:] + end,
                    header[:8] + data + end, header + png[8:],
                    header + png_chunk(b"BAD!") + data + end,
                    header + png_chunk(b"abcd") + data + end,
                    header + png_chunk(b"ABCD") + data + end):
            self.assertTrue(cp.validate_png_64x64(bad), bad)

    def test_validate_binary_header_strict(self):
        for plat, head in FAKE_HEADERS.items():
            self.assertEqual(cp.validate_binary_header(plat, head), [], plat)
        # Wrong-arch and wrong-OS rejections (Defect 4).
        self.assertTrue(cp.validate_binary_header("macos-arm64", FAKE_HEADERS["macos-x86_64"]))
        self.assertTrue(cp.validate_binary_header("macos-x86_64", FAKE_HEADERS["macos-arm64"]))
        self.assertTrue(cp.validate_binary_header("linux-x86_64", FAKE_HEADERS["macos-arm64"]))
        self.assertTrue(cp.validate_binary_header("windows-x86_64", FAKE_HEADERS["linux-x86_64"]))
        # Accept ET_EXEC, dynamic PIE (PT_INTERP), and static PIE (DF_1_PIE, even past 4 KiB).
        self.assertEqual(cp.validate_binary_header("linux-x86_64", fake_elf_x86_64(e_type=2, has_interp=False)), [])
        self.assertEqual(cp.validate_binary_header("linux-x86_64", fake_elf_x86_64(e_type=3, has_interp=True)), [])
        self.assertEqual(cp.validate_binary_header("linux-x86_64", fake_elf_x86_64(e_type=3, has_interp=False, has_pie_flag=True)), [])
        # Reject ELF64 ET_DYN shared libraries (libz.so.1, stripped .so, libc.so.6, truncated libc.so.6,
        # PT_DYNAMIC without DT_NULL, non-NUL/truncated PT_INTERP, missing exec PT_LOAD, truncated ET_EXEC).
        libz_like = fake_elf_x86_64(e_type=3, has_interp=False, has_soname=True)
        stripped_so = fake_elf_x86_64(e_type=3, has_interp=False, has_soname=False, has_pie_flag=False)
        libc_like = fake_elf_x86_64(e_type=3, has_interp=True, has_soname=True, dyn_offset=8192)
        libc_short = libc_like[:4096]
        no_dt_null = fake_elf_x86_64(e_type=3, has_interp=True, has_pie_flag=True)[:-16] + struct.pack("<QQ", 5, 0)
        valid_pie = fake_elf_x86_64(e_type=3, has_interp=True)
        no_interp_nul = valid_pie[:-1] + b"X"
        short_interp = valid_pie[:-1]
        empty_interp = fake_elf_x86_64(e_type=3, has_interp=True, interp_data=b"\x00abc\x00")
        no_exec_load = fake_elf_x86_64(e_type=2, has_interp=False, has_exec_load=False)
        short_exec = fake_elf_x86_64(e_type=2, has_interp=False, load_filesz=8192)
        for bad_elf in (libz_like, stripped_so, libc_like, libc_short, no_dt_null,
                        no_interp_nul, short_interp, empty_interp, no_exec_load, short_exec):
            self.assertTrue(cp.validate_binary_header("linux-x86_64", bad_elf))

        # Extended section numbering (e_shnum == 0, shdr[0].sh_size) and PN_XNUM (e_phnum == 0xFFFF).
        def with_shdr_table(base_elf, *, e_shnum, sh_size, sh_info=0, actual_sh_count=None,
                            e_phnum_override=None, e_shoff_override=None, e_shentsize=64):
            buf = bytearray(base_elf)
            sh_off = len(buf) if e_shoff_override is None else e_shoff_override
            struct.pack_into("<Q", buf, 40, sh_off)
            if e_phnum_override is not None:
                struct.pack_into("<H", buf, 56, e_phnum_override)
            struct.pack_into("<HH", buf, 58, e_shentsize, e_shnum)
            count = (sh_size if e_shnum == 0 else e_shnum) if actual_sh_count is None else actual_sh_count
            if sh_off >= len(buf) and count > 0:
                buf.extend(b"\0" * (sh_off - len(buf)))
                sh0 = bytearray(e_shentsize)
                struct.pack_into("<Q", sh0, 32, sh_size)
                struct.pack_into("<I", sh0, 44, sh_info)
                buf.extend(sh0)
                if count > 1:
                    buf.extend(b"\0" * ((count - 1) * e_shentsize))
            return bytes(buf)

        ext_ok = with_shdr_table(valid_pie, e_shnum=0, sh_size=4)
        self.assertEqual(cp.validate_binary_header("linux-x86_64", ext_ok), [])
        self.assertTrue(cp.validate_binary_header("linux-x86_64", ext_ok[:-1]))
        self.assertTrue(cp.validate_binary_header("linux-x86_64", with_shdr_table(valid_pie, e_shnum=0, sh_size=0, actual_sh_count=1)))
        self.assertTrue(cp.validate_binary_header("linux-x86_64", with_shdr_table(valid_pie, e_shnum=3, sh_size=0, e_shoff_override=0, actual_sh_count=0)))

        # Linux fs/binfmt_elf.c limits: exact e_phentsize == 56, 1 <= e_phnum <= 1170, reject PN_XNUM (0xFFFF).
        def with_ph_count(count, phentsize=56):
            ehdr = bytearray(64)
            ehdr[0:4] = b"\x7fELF"
            ehdr[4], ehdr[5], ehdr[6] = 2, 1, 1
            struct.pack_into("<HH", ehdr, 16, 2, 62)
            struct.pack_into("<Q", ehdr, 32, 64)
            struct.pack_into("<HH", ehdr, 54, phentsize, count)
            ph0 = struct.pack("<IIQQQQQQ", 1, 5, 0, 0, 0, 64, 64, 4096) + b"\0" * max(0, phentsize - 56)
            null_ph = b"\0" * phentsize
            return bytes(ehdr) + ph0 + null_ph * (count - 1)

        self.assertEqual(cp.validate_binary_header("linux-x86_64", with_ph_count(1170)), [])
        self.assertTrue(cp.validate_binary_header("linux-x86_64", with_ph_count(1171)))
        self.assertTrue(cp.validate_binary_header("linux-x86_64", with_ph_count(2, phentsize=64)))
        self.assertTrue(cp.validate_binary_header("linux-x86_64", with_shdr_table(valid_pie, e_shnum=1, sh_size=0, sh_info=2, e_phnum_override=0xFFFF)))
        # Reject 32-bit ELF, big-endian ELF, relocatable .o (ET_REL=1), ARM64 ELF (e_machine=183).
        self.assertTrue(cp.validate_binary_header("linux-x86_64", fake_elf_x86_64(ei_class=1)))
        self.assertTrue(cp.validate_binary_header("linux-x86_64", fake_elf_x86_64(ei_data=2)))
        self.assertTrue(cp.validate_binary_header("linux-x86_64", fake_elf_x86_64(e_type=1)))
        self.assertTrue(cp.validate_binary_header("linux-x86_64", fake_elf_x86_64(e_machine=183)))
        # Reject Mach-O objects, dylibs and malformed universal binaries.
        self.assertTrue(cp.validate_binary_header("macos-arm64", fake_macho(ARM, filetype=1)))
        self.assertTrue(cp.validate_binary_header("macos-arm64", fake_macho(ARM, filetype=6)))
        self.assertTrue(cp.validate_binary_header("macos-arm64", fake_macho(ARM, magic=b"\xca\xfe\xba\xbe")))
        # Reject PE DLL, PE32 (32-bit), non-executable PE, x86 machine.
        self.assertTrue(cp.validate_binary_header("windows-x86_64", fake_pe_x86_64(chars=0x2002)))
        self.assertTrue(cp.validate_binary_header("windows-x86_64", fake_pe_x86_64(chars=0x0000)))
        self.assertTrue(cp.validate_binary_header("windows-x86_64", fake_pe_x86_64(opt_magic=0x010B)))
        self.assertTrue(cp.validate_binary_header("windows-x86_64", fake_pe_x86_64(machine=0x014C)))
        self.assertTrue(cp.validate_binary_header("unknown-arch", b"\0" * 64))

    def test_normalize_pcm_version(self):
        self.assertEqual(cp.normalize_pcm_version("v0.2.0"), ("0.2.0", "stable"))
        self.assertEqual(cp.normalize_pcm_version("0.2.0-rc1"), ("0.2.0", "testing"))
        self.assertEqual(cp.normalize_pcm_version("V1.2"), ("1.2", "stable"))
        with self.assertRaises(ValueError):
            cp.normalize_pcm_version("not-a-version")

    def test_validate_metadata_exhaustive(self):
        self.assertEqual(cp.validate_metadata(valid_meta()), [])
        self.assertTrue(cp.validate_metadata([]))

        # Unknown root, contact, and version fields rejected (Defect 6).
        m = valid_meta()
        m["extra_root"] = 1
        self.assertTrue(cp.validate_metadata(m))

        m = valid_meta()
        m["author"]["extra"] = 1
        self.assertTrue(cp.validate_metadata(m))

        m = valid_meta()
        m["versions"][0]["extra_ver"] = 1
        self.assertTrue(cp.validate_metadata(m))

        # Missing or wrong $schema.
        m = valid_meta()
        del m["$schema"]
        self.assertTrue(cp.validate_metadata(m))
        m = valid_meta()
        m["$schema"] = "https://example.com/wrong"
        self.assertTrue(cp.validate_metadata(m))

        # Invalid identifier, type, license, text lengths, author/maintainer, category, resources, tags, keep_on_update.
        m = valid_meta()
        m["name"] = "   "
        m["identifier"] = "bad id!"
        m["type"] = "library"
        m["license"] = "bad license with spaces"
        m["category"] = "BAD_CAT"
        m["author"] = "not-a-dict"
        m["maintainer"] = {"name": "", "contact": {"BAD": ""}}
        m["resources"] = {"bad_key!": "not-a-url"}
        m["tags"] = ["drc", "drc"]
        m["keep_on_update"] = ["[invalid-regex"]
        errs = cp.validate_metadata(m)
        self.assertGreaterEqual(len(errs), 8)

        m = valid_meta()
        m["resources"] = {}
        m["tags"] = ["BAD_TAG"]
        m["keep_on_update"] = ["a", "a"]
        self.assertGreaterEqual(len(cp.validate_metadata(m)), 3)

        m = valid_meta()
        m["keep_on_update"] = [""]
        self.assertTrue(cp.validate_metadata(m))

        # Huge regex quantifier (OverflowError in re.compile) produces a clean validation error.
        m = valid_meta()
        m["keep_on_update"] = ["a{5000000000}"]
        errs = cp.validate_metadata(m)
        self.assertTrue(any("invalid regex" in e for e in errs), errs)

        # Nested unhashable / wrong-type metadata values must never raise TypeError or AttributeError.
        for bad_val in ([{}], {}, [[]], True, 123, None):
            for key in ("tags", "keep_on_update", "$schema", "name", "identifier", "type", "license", "author", "resources"):
                m = valid_meta()
                m[key] = bad_val
                errs = cp.validate_metadata(m)
                self.assertTrue(errs, (key, bad_val))
            for key in ("status", "runtime", "platforms", "keep_on_update", "version",
                        "kicad_version", "kicad_version_max", "download_sha256", "download_url"):
                m = valid_meta()
                m["versions"][0][key] = bad_val
                errs = cp.validate_metadata(m)
                self.assertTrue(errs, (key, bad_val))
        for bad_int in ([{}], {}, [[]], True, False, "123", None, -1):
            for key in ("version_epoch", "download_size", "install_size"):
                m = valid_meta()
                m["versions"][0][key] = bad_int
                errs = cp.validate_metadata(m)
                self.assertTrue(errs, (key, bad_int))

        # Version list and fields.
        m = valid_meta()
        m["versions"] = []
        self.assertTrue(cp.validate_metadata(m))
        m = valid_meta()
        m["versions"] = ["not-a-dict"]
        self.assertTrue(cp.validate_metadata(m))

        # kicad_version bounds, kicad_version_max < kicad_version, missing runtime/platforms.
        m = valid_meta()
        v = m["versions"][0]
        v["version"] = "bad"
        v["status"] = "beta"
        v["runtime"] = "wasm"
        v["kicad_version"] = "8.0"
        v["kicad_version_max"] = "bad"
        v["platforms"] = ["solaris"]
        v["download_sha256"] = "not-hex"
        v["download_url"] = "ftp://bad"
        v["version_epoch"] = True
        v["download_size"] = 0
        v["install_size"] = 0
        v["keep_on_update"] = []
        self.assertGreaterEqual(len(cp.validate_metadata(m)), 10)

        m = valid_meta()
        m["versions"][0]["kicad_version"] = "10.0"
        m["versions"][0]["kicad_version_max"] = "9.0"
        self.assertTrue(any("kicad_version_max" in e for e in cp.validate_metadata(m)))

        m = valid_meta()
        m["versions"][0]["runtime"] = "ipc"
        m["versions"][0]["kicad_version"] = "9.0"
        self.assertTrue(any("below minimum 10.0" in e for e in cp.validate_metadata(m)))

        m = valid_meta()
        m["versions"][0]["install_size"] = 100
        self.assertEqual(cp.validate_metadata(m, install_size=100), [])
        self.assertTrue(any("install_size" in e for e in cp.validate_metadata(m, install_size=200)))


class PcmArchiveTests(unittest.TestCase):
    def setUp(self):
        self.td = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.td.cleanup()

    def _path(self, name):
        return os.path.join(self.td.name, name)

    def _write_fake_bins(self, overrides=None):
        bins = {}
        for plat, head in FAKE_HEADERS.items():
            ext = ".exe" if plat.startswith("windows") else ""
            p = self._path("bin_" + plat + ext)
            data = overrides[plat] if overrides and plat in overrides else head
            with open(p, "wb") as f:
                f.write(data)
            os.chmod(p, 0o755)
            bins[plat] = p
        return bins

    def _build_default(self, name="hyperdrc-pcm-v0.2.0.zip", version="v0.2.0", **kwargs):
        out = self._path(name)
        bins = self._write_fake_bins()
        digest, sha_path = cp.build_pcm_archive(out, bins, version=version, **kwargs)
        return out, digest, sha_path

    def _build_ipc_archive(self, name="hyperdrc-pcm-ipc.zip", mutate=None):
        """Build a valid IPC PCM archive with plugins/plugin.json and plugins/hyperdrc/."""
        out = self._path(name)
        meta = valid_meta()
        meta["versions"][0]["runtime"] = "ipc"
        meta["versions"][0]["kicad_version"] = "10.0"
        meta["versions"][0]["version"] = "0.2.0"
        meta["versions"][0]["status"] = "stable"

        entries = []
        with open(cp.PCM_ICON, "rb") as f:
            entries.append(("resources/icon.png", f.read(), 0o644))
        for doc in ("LICENSE", "NOTICE"):
            with open(os.path.join(ROOT, doc), "rb") as f:
                entries.append(("plugins/" + doc, f.read(), 0o644))
        # Only the IPC layout is under test. This release ships the SWIG plugin.
        entries.extend([
            ("plugins/plugin.json", b'{"actions":[{"entrypoint":"toolbar.py"}]}', 0o644),
            ("plugins/toolbar.py", b"from hyperdrc import action\n", 0o644),
            ("plugins/requirements.txt", b"kicad-python\n", 0o644),
            ("plugins/hyperdrc.png", entries[0][1], 0o644),
        ])
        for mod in cp.PLUGIN_MODULES:
            with open(os.path.join(cp.PLUGIN_SRC, mod), "rb") as f:
                entries.append(("plugins/hyperdrc/" + mod, f.read(), 0o644))
        for plat, rel in sorted(cp.IPC_REQUIRED_BINARIES.items()):
            mode = 0o755 if plat in cp.POSIX_PLATFORMS else 0o644
            entries.append((rel, FAKE_HEADERS[plat], mode))

        other_size = sum(len(d) for _, d, _ in entries)
        size = other_size
        meta_bytes = b""
        for _ in range(4):
            meta["versions"][0]["install_size"] = size
            meta_bytes = (json.dumps(meta, indent=4) + "\n").encode("utf-8")
            if other_size + len(meta_bytes) == size:
                break
            size = other_size + len(meta_bytes)
        all_entries = [("metadata.json", meta_bytes, 0o644)] + entries
        if mutate:
            all_entries = mutate(all_entries)
        return write_zip_entries(out, all_entries)

    def test_build_and_check_swig_package_all_platforms(self):
        out, _digest, sha_path = self._build_default()
        # Verify inspect-only runs the package import and host lookup.
        res = cp.check_pcm(out, sha256_path=sha_path, inspect_only=True)
        self.assertTrue(res["ok"], res["errors"])
        self.assertFalse(res["ran"])

        # Verify mocked host execution for every platform.
        runner = make_fake_runner(valid_report_dict([{"type": "clearance"}]), rc=2)
        for plat in sorted(cp.REQUIRED_BINARIES):
            res = cp.check_pcm(out, sha256_path=sha_path, board=PAD_RULES, expect_exit=2,
                               min_violations=1, host=plat, run=runner)
            self.assertTrue(res["ok"], (plat, res["errors"]))
            self.assertTrue(res["ran"])

    def test_defect1_broken_plugin_import_and_missing_module_rejected(self):
        out, _, _ = self._build_default()
        # Removing the lookup module must fail layout validation.
        missing_mod = self._path("missing_lookup.zip")
        with zipfile.ZipFile(out, "r") as zin:
            entries = [(i.filename, zin.read(i.filename), (i.external_attr >> 16) & 0o777)
                       for i in zin.infolist() if i.filename != "plugins/findings.py"]
        entries = self._fix_install_size(entries)
        write_zip_entries(missing_mod, entries)
        res = cp.check_pcm(missing_mod, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("findings.py" in e for e in res["errors"]))

        # A runtime import error inside a plugin module must fail verify_plugin_package.
        bad_import = self._path("bad_import.zip")
        with zipfile.ZipFile(out, "r") as zin:
            entries = []
            for i in zin.infolist():
                data = zin.read(i.filename)
                if i.filename == "plugins/findings.py":
                    data = b"import _nonexistent_module_xyz\n"
                entries.append((i.filename, data, (i.external_attr >> 16) & 0o777))
        # Update install_size so metadata passes and we actually hit verify_plugin_package.
        entries = self._fix_install_size(entries)
        write_zip_entries(bad_import, entries)
        res = cp.check_pcm(bad_import, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("failed to import extracted plugin package" in e for e in res["errors"]))

    def _fix_install_size(self, entries):
        meta_idx = next(idx for idx, e in enumerate(entries) if e[0] == "metadata.json")
        meta = json.loads(entries[meta_idx][1].decode("utf-8"))
        other = sum(len(d) for idx, (_, d, _) in enumerate(entries) if idx != meta_idx)
        size = other
        meta_bytes = b""
        for _ in range(4):
            meta["versions"][0]["install_size"] = size
            meta_bytes = (json.dumps(meta, indent=4) + "\n").encode("utf-8")
            if other + len(meta_bytes) == size:
                break
            size = other + len(meta_bytes)
        out = list(entries)
        out[meta_idx] = ("metadata.json", meta_bytes, 0o644)
        return out

    def test_defect3_swig_vs_ipc_layout_consistency(self):
        # Valid IPC package passes inspect-only AND imports hyperdrc package cleanly.
        ipc_zip = self._build_ipc_archive()
        res = cp.check_pcm(ipc_zip, inspect_only=True)
        self.assertTrue(res["ok"], res["errors"])

        # SWIG archive containing IPC plugin.json must fail.
        swig_zip, _, _ = self._build_default()
        with zipfile.ZipFile(swig_zip, "r") as zin:
            entries = [(i.filename, zin.read(i.filename), (i.external_attr >> 16) & 0o777)
                       for i in zin.infolist()]
        entries.append(("plugins/plugin.json", b"{}", 0o644))
        entries = self._fix_install_size(entries)
        mixed_zip = self._path("swig_with_ipc.zip")
        write_zip_entries(mixed_zip, entries)
        res = cp.check_pcm(mixed_zip, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("must not contain IPC file" in e for e in res["errors"]))

        # Metadata claiming runtime="ipc" with SWIG-only flat layout must fail!
        with zipfile.ZipFile(swig_zip, "r") as zin:
            entries = [(i.filename, zin.read(i.filename), (i.external_attr >> 16) & 0o777)
                       for i in zin.infolist()]
        for idx, (n, d, m) in enumerate(entries):
            if n == "metadata.json":
                meta = json.loads(d.decode("utf-8"))
                meta["versions"][0]["runtime"] = "ipc"
                meta["versions"][0]["kicad_version"] = "10.0"
                entries[idx] = (n, (json.dumps(meta) + "\n").encode("utf-8"), m)
        entries = self._fix_install_size(entries)
        fake_ipc = self._path("fake_ipc.zip")
        write_zip_entries(fake_ipc, entries)
        res = cp.check_pcm(fake_ipc, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("must not place" in e or "missing required ipc" in e for e in res["errors"]))

        # IPC archive with broken plugin.json or missing entrypoint fails.
        def break_manifest(entries):
            out = [(n, b"not-json" if n == "plugins/plugin.json" else d, m) for n, d, m in entries]
            return self._fix_install_size(out)
        bad_m = self._build_ipc_archive("ipc_bad_json.zip", mutate=break_manifest)
        self.assertFalse(cp.check_pcm(bad_m, inspect_only=True)["ok"])

        def missing_entry(entries):
            bad = json.dumps({"actions": [{"entrypoint": "missing.py"}]}).encode("utf-8")
            out = [(n, bad if n == "plugins/plugin.json" else d, m) for n, d, m in entries]
            return self._fix_install_size(out)
        bad_e = self._build_ipc_archive("ipc_bad_entry.zip", mutate=missing_entry)
        res = cp.check_pcm(bad_e, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("entrypoint missing" in e for e in res["errors"]))

    def test_macho_build_and_inspection(self):
        for label, image in invalid_images():
            self.assertTrue(cp.validate_binary_header("macos-arm64", image), label)
        out = self._path("universal.zip")
        for wide in (False, True):
            image = universal(wide=wide, endian="<")
            bins = self._write_fake_bins({"macos-arm64": image, "macos-x86_64": image})
            cp.build_pcm_archive(out, bins, version="0.2.0")
            res = cp.check_pcm(out, inspect_only=True)
            self.assertTrue(res["ok"], res["errors"])
        truncated = fake_macho(ARM)[:16]
        bins = self._write_fake_bins({"macos-arm64": truncated})
        with self.assertRaisesRegex(ValueError, "Mach-O"):
            cp.build_pcm_archive(self._path("bad.zip"), bins, version="0.2.0")
        with zipfile.ZipFile(out) as zin:
            entries = [(i.filename, truncated if i.filename == cp.REQUIRED_BINARIES["macos-arm64"]
                        else zin.read(i), (i.external_attr >> 16) & 0o777) for i in zin.infolist()]
        write_zip_entries(out, self._fix_install_size(entries))
        self.assertIn("Mach-O", str(cp.check_pcm(out, inspect_only=True)["errors"]))

    def test_unreadable_checksum(self):
        out, _, sha = self._build_default()
        with open(sha, "wb") as f:
            f.write(b"\xff\xfe")
        err = io.StringIO()
        with redirect_stderr(err):
            self.assertEqual(cp.main(["--inspect-only", "--sha256", sha, out]), 1)
        self.assertIn("cannot read SHA-256 file", err.getvalue())
        self.assertNotIn("Traceback", err.getvalue())
        with mock.patch("builtins.open", side_effect=PermissionError("denied")):
            self.assertIn("denied", str(cp.verify_sha256_file(out, sha)))

    def test_pcm_icon_and_metadata_required(self):
        archive = self._path("missing.zip")
        with zipfile.ZipFile(archive, "w") as zf:
            zf.writestr("plugins/", b"")
        errors = str(cp.check_pcm(archive, inspect_only=True)["errors"])
        self.assertIn("resources/icon.png", errors)
        self.assertIn("metadata.json", errors)
        with zipfile.ZipFile(archive, "a") as zf:
            zf.writestr("metadata.json", b"\xff")
            zf.writestr("resources/icon.png", make_png(64, 64)[:33])
        errors = str(cp.check_pcm(archive, inspect_only=True)["errors"])
        self.assertIn("invalid metadata.json", errors)
        self.assertIn("IEND", errors)
        with zipfile.ZipFile(archive, "a") as zf:
            zf.writestr("plugins/__pycache__/", b"")
        self.assertIn("junk directory", str(cp.check_pcm(archive, inspect_only=True)["errors"]))

    def test_defect4_wrong_arch_binaries_rejected_in_build_and_check(self):
        # build_pcm_archive rejects swapped macOS architectures.
        swapped = self._write_fake_bins({
            "macos-arm64": FAKE_HEADERS["macos-x86_64"],
            "macos-x86_64": FAKE_HEADERS["macos-arm64"],
        })
        with self.assertRaises(ValueError):
            cp.build_pcm_archive(self._path("swapped.zip"), swapped, version="0.2.0")

        # check_pcm rejects wrong-arch binary inside a hand-crafted ZIP.
        out, _, _ = self._build_default()
        with zipfile.ZipFile(out, "r") as zin:
            entries = []
            for i in zin.infolist():
                data = FAKE_HEADERS["macos-x86_64"] if i.filename == cp.REQUIRED_BINARIES["macos-arm64"] else zin.read(i.filename)
                entries.append((i.filename, data, (i.external_attr >> 16) & 0o777))
        entries = self._fix_install_size(entries)
        wrong = self._path("wrong_arch.zip")
        write_zip_entries(wrong, entries)
        res = cp.check_pcm(wrong, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("macos-arm64" in e for e in res["errors"]))

        # Shared libraries (libz.so.1 style, and libc.so.6 style with PT_DYNAMIC past 4 KiB)
        # must be rejected both during --build and during check_pcm!
        for label, bad_elf in (
            ("libz.so.1", fake_elf_x86_64(e_type=3, has_interp=False, has_soname=True, dyn_offset=8192)),
            ("libc.so.6", fake_elf_x86_64(e_type=3, has_interp=True, has_soname=True, dyn_offset=8192)),
        ):
            bad_bins = self._write_fake_bins({"linux-x86_64": bad_elf})
            with self.assertRaises(ValueError, msg=label):
                cp.build_pcm_archive(self._path("bad_%s.zip" % label), bad_bins, version="0.2.0")
            with zipfile.ZipFile(out, "r") as zin:
                entries = [
                    (i.filename, bad_elf if i.filename == cp.REQUIRED_BINARIES["linux-x86_64"] else zin.read(i.filename),
                     (i.external_attr >> 16) & 0o777)
                    for i in zin.infolist()
                ]
            entries = self._fix_install_size(entries)
            tampered = self._path("tampered_%s.zip" % label)
            write_zip_entries(tampered, entries)
            res = cp.check_pcm(tampered, inspect_only=True)
            self.assertFalse(res["ok"], label)
            self.assertTrue(any("linux-x86_64" in e for e in res["errors"]), (label, res["errors"]))

        # Static PIE with PT_DYNAMIC past 4 KiB succeeds via seekable ZIP stream.
        static_pie = fake_elf_x86_64(e_type=3, has_interp=False, has_pie_flag=True, dyn_offset=8192)
        sp_bins = self._write_fake_bins({"linux-x86_64": static_pie})
        sp_zip = self._path("static_pie.zip")
        cp.build_pcm_archive(sp_zip, sp_bins, version="0.2.0")
        res = cp.check_pcm(sp_zip, inspect_only=True)
        self.assertTrue(res["ok"], res["errors"])

    def test_excluded_only_and_mixed_reports(self):
        out, _, _ = self._build_default()
        excl_rule_report = valid_report_dict(
            violations=[{"type": "clearance", "severity": "exclusion", "description": "excluded by rule"}],
            counts={},
        )
        res = cp.check_pcm(out, host="linux-x86_64", run=make_fake_runner(excl_rule_report, rc=0))
        self.assertTrue(res["ok"], res["errors"])
        self.assertIn("0 violations (1 excluded)", res["summary"])

        excl_proj_report = valid_report_dict(
            violations=[{"type": "clearance", "severity": "error", "excluded": True}],
            counts={},
            exclusions={"in_project": 1, "excluded": 1, "unconfirmed": 0},
        )
        res = cp.check_pcm(out, host="linux-x86_64", run=make_fake_runner(excl_proj_report, rc=0))
        self.assertTrue(res["ok"], res["errors"])

        mixed_report = valid_report_dict(
            violations=[
                {"type": "clearance", "severity": "exclusion"},
                {"type": "clearance", "severity": "error"},
            ],
            counts={"clearance": 1},
        )
        res = cp.check_pcm(out, host="linux-x86_64", expect_exit=2, min_violations=1,
                           run=make_fake_runner(mixed_report, rc=2))
        self.assertTrue(res["ok"], res["errors"])
        self.assertIn("1 violations (1 excluded)", res["summary"])

        # Excluded-only report with exit code 2 or invalid exclusions/violations is rejected.
        res_bad_rc = cp.check_pcm(out, host="linux-x86_64", run=make_fake_runner(excl_rule_report, rc=2))
        self.assertFalse(res_bad_rc["ok"])
        bad_ex = valid_report_dict(violations=[], counts={}, exclusions={"in_project": True, "excluded": 0, "unconfirmed": 0})
        self.assertFalse(cp.check_pcm(out, host="linux-x86_64", run=make_fake_runner(bad_ex, rc=0))["ok"])
        bad_v = valid_report_dict(violations=[123], counts={})
        self.assertFalse(cp.check_pcm(out, host="linux-x86_64", run=make_fake_runner(bad_v, rc=0))["ok"])

    def test_defect5_unsupported_host_fails_closed(self):
        out, _, _ = self._build_default()
        # Unsupported host without --inspect-only MUST fail closed!
        for bad_host in ("freebsd-amd64", "linux-aarch64", "unknown"):
            res = cp.check_pcm(out, host=bad_host, inspect_only=False)
            self.assertFalse(res["ok"], bad_host)
            self.assertFalse(res["ran"])
            self.assertTrue(any("unsupported host platform" in e for e in res["errors"]))
        # Also when host_platform() itself returns None (host=None).
        with mock.patch.object(cp, "host_platform", return_value=None):
            res = cp.check_pcm(out, inspect_only=False)
            self.assertFalse(res["ok"])
            self.assertFalse(res["ran"])
        # With --inspect-only, static inspection succeeds.
        res_static = cp.check_pcm(out, host="freebsd-amd64", inspect_only=True)
        self.assertTrue(res_static["ok"], res_static["errors"])

    def test_defect6_metadata_size_sha_and_version_mismatches(self):
        out, digest, sha_path = self._build_default()
        # Wrong install_size in metadata.json rejected.
        with zipfile.ZipFile(out, "r") as zin:
            entries = [(i.filename, zin.read(i.filename), (i.external_attr >> 16) & 0o777)
                       for i in zin.infolist()]
        bad_sz_entries = []
        for n, d, m in entries:
            if n == "metadata.json":
                meta = json.loads(d.decode("utf-8"))
                meta["versions"][0]["install_size"] = 1
                d = (json.dumps(meta) + "\n").encode("utf-8")
            bad_sz_entries.append((n, d, m))
        bad_sz = self._path("bad_install_size.zip")
        write_zip_entries(bad_sz, bad_sz_entries)
        res = cp.check_pcm(bad_sz, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("install_size" in e for e in res["errors"]))

        # Wrong download_size and download_sha256 in metadata.json rejected.
        bad_dl_entries = []
        for n, d, m in entries:
            if n == "metadata.json":
                meta = json.loads(d.decode("utf-8"))
                meta["versions"][0]["download_size"] = 1
                meta["versions"][0]["download_sha256"] = "0" * 64
                d = (json.dumps(meta) + "\n").encode("utf-8")
            bad_dl_entries.append((n, d, m))
        bad_dl_entries = self._fix_install_size(bad_dl_entries)
        bad_dl = self._path("bad_download_meta.zip")
        write_zip_entries(bad_dl, bad_dl_entries)
        res = cp.check_pcm(bad_dl, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("download_size" in e for e in res["errors"]))
        self.assertTrue(any("download_sha256" in e for e in res["errors"]))

        # Sidecar SHA-256 filename mismatch & digest mismatch & missing file & bad format.
        bad_sha_name = self._path("wrong_name.sha256")
        with open(bad_sha_name, "w", encoding="utf-8") as f:
            f.write("%s  other-file.zip\n" % digest)
        self.assertFalse(cp.check_pcm(out, sha256_path=bad_sha_name, inspect_only=True)["ok"])

        bad_sha_hex = self._path("wrong_hex.sha256")
        with open(bad_sha_hex, "w", encoding="utf-8") as f:
            f.write("%s  %s\n" % ("f" * 64, os.path.basename(out)))
        self.assertFalse(cp.check_pcm(out, sha256_path=bad_sha_hex, inspect_only=True)["ok"])

        bad_sha_fmt = self._path("bad_fmt.sha256")
        with open(bad_sha_fmt, "w", encoding="utf-8") as f:
            f.write("not-a-sha\n")
        self.assertFalse(cp.check_pcm(out, sha256_path=bad_sha_fmt, inspect_only=True)["ok"])
        self.assertFalse(cp.check_pcm(out, sha256_path=self._path("missing.sha256"), inspect_only=True)["ok"])

        # Checker version != metadata version rejected.
        runner_mismatch = make_fake_runner(valid_report_dict(hyperdrc_version="0.1.0"), rc=0, version_out="hyperdrc 0.1.0\n")
        res = cp.check_pcm(out, host="linux-x86_64", run=runner_mismatch)
        self.assertFalse(res["ok"])
        self.assertTrue(any("does not match PCM metadata" in e for e in res["errors"]))

        # --version stdout != JSON report hyperdrc_version rejected.
        runner_ver_diff = make_fake_runner(valid_report_dict(hyperdrc_version="0.2.0"), rc=0, version_out="hyperdrc 0.1.9\n")
        res = cp.check_pcm(out, host="linux-x86_64", run=runner_ver_diff)
        self.assertFalse(res["ok"])
        self.assertTrue(any("--version" in e for e in res["errors"]))

    def test_archive_safety_permissions_syntax_and_runner_errors(self):
        # Missing, corrupt, empty ZIPs.
        self.assertFalse(cp.check_pcm(self._path("missing.zip"))["ok"])
        bad_zip = self._path("not_zip.zip")
        with open(bad_zip, "wb") as f:
            f.write(b"not a zip")
        self.assertFalse(cp.check_pcm(bad_zip)["ok"])
        empty_zip = self._path("empty.zip")
        write_zip_entries(empty_zip, [])
        self.assertFalse(cp.check_pcm(empty_zip)["ok"])

        # Symlink, traversal, duplicate, junk, missing execute bit, syntax error.
        sym_zip = self._path("sym.zip")
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)
            with zipfile.ZipFile(sym_zip, "w") as zf:
                info = zipfile.ZipInfo("plugins/link")
                info.external_attr = (stat.S_IFLNK | 0o777) << 16
                zf.writestr(info, "target")
                zf.writestr("../escape.txt", b"x")
                zf.writestr("plugins/a.py", b"x")
                zf.writestr("plugins/a.py", b"x")
                zf.writestr("__MACOSX/foo", b"x")
        res = cp.check_pcm(sym_zip, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertGreaterEqual(len(res["errors"]), 4)

        out, _, _ = self._build_default()
        # Missing POSIX execute bit on linux binary.
        with zipfile.ZipFile(out, "r") as zin:
            entries = [(i.filename, zin.read(i.filename),
                        0o644 if i.filename == cp.REQUIRED_BINARIES["linux-x86_64"] else ((i.external_attr >> 16) & 0o777))
                       for i in zin.infolist()]
        no_exec = self._path("no_exec.zip")
        write_zip_entries(no_exec, entries)
        res = cp.check_pcm(no_exec, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("execute bit" in e for e in res["errors"]))

        # Python syntax error in plugin file.
        with zipfile.ZipFile(out, "r") as zin:
            entries = [(i.filename, b"def broken(:\n" if i.filename == "plugins/action.py" else zin.read(i.filename),
                        (i.external_attr >> 16) & 0o777)
                       for i in zin.infolist()]
        entries = self._fix_install_size(entries)
        bad_py = self._path("bad_py.zip")
        write_zip_entries(bad_py, entries)
        res = cp.check_pcm(bad_py, inspect_only=True)
        self.assertFalse(res["ok"])
        self.assertTrue(any("invalid Python file" in e for e in res["errors"]))

        # Report validation & run_host_binary errors.
        fake_bin = self._path("fake_bin")
        with open(fake_bin, "wb") as f:
            f.write(b"x")
        os.chmod(fake_bin, 0o755)
        self.assertTrue(cp.run_host_binary(fake_bin, self._path("no_board.kicad_pcb"), self.td.name)[0])
        self.assertTrue(cp.run_host_binary(fake_bin, PAD_RULES, self.td.name,
                                           run=make_fake_runner(None, version_rc=1, version_out="err"))[0])
        self.assertTrue(cp.run_host_binary(fake_bin, PAD_RULES, self.td.name,
                                           run=make_fake_runner(None, raw_report="not-json", rc=0))[0])
        self.assertTrue(cp.run_host_binary(fake_bin, PAD_RULES, self.td.name,
                                           run=make_fake_runner(valid_report_dict(complete=False), rc=0))[0])
        self.assertTrue(cp.run_host_binary(fake_bin, PAD_RULES, self.td.name,
                                           run=make_fake_runner(valid_report_dict([{"type": "clearance"}]), rc=0))[0])
        self.assertTrue(cp.run_host_binary(fake_bin, PAD_RULES, self.td.name,
                                           run=make_fake_runner(valid_report_dict([]), rc=2))[0])

        def timeout_run(cmd, **kw):
            raise subprocess.TimeoutExpired(cmd, 1.0)
        self.assertTrue(cp.run_host_binary(fake_bin, PAD_RULES, self.td.name, run=timeout_run)[0])

    def test_build_errors_and_cli_main(self):
        bins = self._write_fake_bins()
        with self.assertRaises(ValueError):
            cp.build_pcm_archive(self._path("x.zip"), {}, version="0.2.0")
        with self.assertRaises(ValueError):
            cp.build_pcm_archive(self._path("x.zip"), dict(bins, extra=bins["linux-x86_64"]), version="0.2.0")

        bad_tpl = self._path("bad_meta.json")
        with open(bad_tpl, "w", encoding="utf-8") as f:
            json.dump({"versions": [{"runtime": "ipc"}]}, f)
        with self.assertRaises(ValueError):
            cp.build_pcm_archive(self._path("x.zip"), bins, version="0.2.0", template=bad_tpl)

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

        for argv in ([], [out_zip, "--min-violations", "-1"], [out_zip, "--timeout", "0"]):
            with redirect_stderr(io.StringIO()):
                self.assertEqual(cp.main(argv), 2)
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            cp.main(["--build", out_zip, "--bin", "badarg"])

        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = cp.main(["--inspect-only", out_zip, self._path("nope.zip")])
        self.assertEqual(rc, 1)
        self.assertIn("OK:", out.getvalue())
        self.assertIn("FAIL:", err.getvalue())

        with mock.patch.object(sys, "argv", ["check_pcm.py", "--inspect-only", out_zip]), \
                redirect_stdout(io.StringIO()):
            self.assertEqual(cp.main(), 0)

    def test_end_to_end_real_hyperdrc_binary(self):
        real_bin = find_hyperdrc()
        cur_host = cp.host_platform()
        if not real_bin or cur_host not in cp.REQUIRED_BINARIES:
            self.skipTest("no compiled hyperdrc binary for supported host")
        bins = self._write_fake_bins()
        bins[cur_host] = real_bin
        out = self._path("hyperdrc-pcm-v0.2.0.zip")
        _digest, sha_path = cp.build_pcm_archive(out, bins, version="v0.2.0")
        res = cp.check_pcm(out, sha256_path=sha_path, board=PAD_RULES, expect_exit=2, min_violations=1)
        self.assertTrue(res["ok"], res["errors"])
        self.assertTrue(res["ran"])
        self.assertIn("0.2.0", res["summary"])


if __name__ == "__main__":
    unittest.main()
