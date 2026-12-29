#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Verify HyperDRC release ZIP archives.

  python3 tools/check_release_zip.py [--board BOARD] [--inspect-only | --run] ZIP [ZIP ...]

Checks each release ZIP archive for structure, safety (no Zip Slip, no symlinks, no junk
files), required files (including all SWIG plugin modules), POSIX executable permissions,
and strict OS/architecture executable headers. Extracts each archive to a temporary
directory, imports plugin packages to verify syntax and binary lookup, and runs the
extracted `hyperdrc` binary on a fixture board when the archive matches the host OS and
architecture. Checks release labels against the layout and the running checker's version.
Fails closed on unsupported hosts or platform-arch mismatches unless
`--inspect-only` is given. Exit codes: 0 when all archives pass, 1 on failure, 2 on bad args.
"""
import argparse
import importlib
import importlib.util
import json
import os
import platform as py_platform
import re
import stat
import struct
import subprocess
import sys
import tempfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "kicad_plugin"))
from hyperdrc.findings import macho_platforms  # noqa: E402

DEFAULT_BOARD = os.path.join(ROOT, "tests", "kicad", "pad_rules.kicad_pcb")

JUNK_NAMES = frozenset({"__MACOSX", "__pycache__", ".DS_Store", "Thumbs.db"})
JUNK_SUFFIXES = (".pyc", ".pyo", ".tmp", ".bak", ".orig")
DOC_FILES = frozenset({"LICENSE", "NOTICE"})
DOC_SUFFIXES = (".md", ".txt")
PLUGIN_MODULES = (
    "__init__.py",
    "action.py",
    "background.py",
    "findings.py",
    "ipc_action.py",
    "serve_client.py",
)
SUPPORTED_TARGETS = frozenset({"linux-x86_64", "windows-x86_64", "macos-arm64", "macos-x86_64"})
TARGET_SIMULATED_HOSTS = {
    "windows-x86_64": ("win32", "AMD64"),
    "linux-x86_64": ("linux", "x86_64"),
    "macos-arm64": ("darwin", "arm64"),
    "macos-x86_64": ("darwin", "x86_64"),
}


def host_platform(sys_platform=None, machine=None):
    """Return the normalized host platform-arch key, or None if unsupported."""
    p = (sys.platform if sys_platform is None else sys_platform).lower()
    arch = (py_platform.machine() if machine is None else machine).lower()
    if p.startswith("linux"):
        return "linux-x86_64" if arch in ("x86_64", "amd64") else None
    if p == "darwin":
        if arch in ("arm64", "aarch64"):
            return "macos-arm64"
        if arch in ("x86_64", "amd64"):
            return "macos-x86_64"
        return None
    if p in ("win32", "cygwin", "msys"):
        return "windows-x86_64" if arch in ("amd64", "x86_64", "x64") else None
    return None


PLATFORM_SUFFIXES = (
    ("-windows-x86_64", "windows-x86_64"),
    ("-windows-amd64", "windows-x86_64"),
    ("-windows-x64", "windows-x86_64"),
    ("-windows", "windows-x86_64"),
    ("-win-x86_64", "windows-x86_64"),
    ("-win64", "windows-x86_64"),
    ("-linux-x86_64", "linux-x86_64"),
    ("-linux-amd64", "linux-x86_64"),
    ("-linux", "linux-x86_64"),
    ("-macos-arm64", "macos-arm64"),
    ("-macos-aarch64", "macos-arm64"),
    ("-darwin-arm64", "macos-arm64"),
    ("-darwin-aarch64", "macos-arm64"),
    ("-osx-arm64", "macos-arm64"),
    ("-osx-aarch64", "macos-arm64"),
    ("-macos-x86_64", "macos-x86_64"),
    ("-macos-x64", "macos-x86_64"),
    ("-macos-amd64", "macos-x86_64"),
    ("-darwin-x86_64", "macos-x86_64"),
    ("-darwin-x64", "macos-x86_64"),
    ("-darwin-amd64", "macos-x86_64"),
    ("-osx-x86_64", "macos-x86_64"),
    ("-osx-x64", "macos-x86_64"),
    ("-osx-amd64", "macos-x86_64"),
)


RELEASE_VERSION = re.compile(r"^hyperdrc-(?:kicad-plugin-)?v?([0-9]+\.[0-9]+\.[0-9]+)(?:-|\.zip$)")


def detect_kind(zip_path, names, kind="auto"):
    """Release names declare the layout. Only infer it for unlabelled archives."""
    base = os.path.basename(zip_path).lower()
    if base.startswith("hyperdrc-kicad-plugin-"):
        return "plugin"
    if base.startswith("hyperdrc-"):
        return "cli"
    if kind != "auto":
        return kind
    return "plugin" if "hyperdrc/action.py" in names else "cli"


def detect_platform(zip_path, names, platform="auto"):
    """Return the target platform-arch key ('linux-x86_64', 'windows-x86_64', 'macos-arm64',
    'macos-x86_64') or None if the target cannot be determined."""
    if platform != "auto":
        if platform == "linux":
            return "linux-x86_64"
        if platform == "windows":
            return "windows-x86_64"
        if platform in SUPPORTED_TARGETS:
            return platform
        return None
    base = os.path.basename(zip_path).lower()
    stem = base[:-4] if base.endswith(".zip") else base
    for suffix, target in PLATFORM_SUFFIXES:
        if stem.endswith(suffix):
            return target
    if any(name.endswith("hyperdrc.exe") for name in names):
        return "windows-x86_64"
    return None


ELF_PT_LOAD = 1
ELF_PT_DYNAMIC = 2
ELF_PT_INTERP = 3
ELF_PF_X = 1
ELF_PHDR_SIZE = 56
ELF_DT_NULL = 0
ELF_DT_SONAME = 14
ELF_DT_FLAGS_1 = 0x6FFFFFFB
ELF_DF_1_PIE = 0x08000000
ELF_MAX_PHNUM = 65536 // ELF_PHDR_SIZE  # Linux fs/binfmt_elf.c limit (1170)
ELF_MAX_DYN_BYTES = 1024 * 1024


def _read_slice(head, offset, size, reader=None):
    """Read [offset:offset+size] from head or seekable reader callback."""
    if offset < 0 or size <= 0:
        return b""
    if offset + size <= len(head):
        return head[offset:offset + size]
    if reader is not None:
        try:
            return reader(offset, size)
        except (OSError, ValueError, OverflowError):
            return b""
    return b""


def _within_bounds(head, end, reader=None, file_size=None):
    """Return True if byte range [0, end) fits within the ELF file."""
    if end < 0:
        return False
    if end == 0:
        return True
    if file_size is not None:
        return end <= file_size
    if end <= len(head):
        return True
    if reader is not None:
        try:
            return len(reader(end - 1, 1)) == 1
        except (OSError, ValueError, OverflowError):
            return False
    return False


def _is_elf64_x86_64_executable(head, reader=None, file_size=None):
    """Return True if an ELF64 x86-64 binary is an executable (ET_EXEC or PIE ET_DYN).

    Enforces Linux fs/binfmt_elf.c program-header limits (e_phentsize == 56,
    1 <= e_phnum <= 1170, rejecting PN_XNUM), validates program and section table
    bounds (including extended section numbering e_shnum == 0), requires an
    executable PT_LOAD segment, validates NUL-terminated non-empty PT_INTERP
    strings, and rejects shared libraries (ET_DYN without PT_INTERP/DF_1_PIE,
    or any binary carrying DT_SONAME) and truncated/unterminated PT_DYNAMIC.
    """
    if len(head) < 64 or head[:4] != b"\x7fELF" or head[4] != 2 or head[5] != 1:
        return False
    e_type, e_mach = struct.unpack_from("<HH", head, 16)
    if e_mach != 62 or e_type not in (2, 3):
        return False

    e_phoff, e_shoff = struct.unpack_from("<QQ", head, 32)
    e_phentsize, e_phnum, e_shentsize, e_shnum = struct.unpack_from("<HHHH", head, 54)

    if e_shoff == 0:
        if e_shnum != 0:
            return False
    else:
        if e_shoff < 64 or e_shentsize < 64:
            return False
        if e_shnum == 0:
            if not _within_bounds(head, e_shoff + e_shentsize, reader=reader, file_size=file_size):
                return False
            shdr0 = _read_slice(head, e_shoff, 64, reader=reader)
            if len(shdr0) < 64:
                return False
            shnum = struct.unpack_from("<Q", shdr0, 32)[0]
        else:
            shnum = e_shnum
        if shnum == 0:
            return False
        if not _within_bounds(head, e_shoff + shnum * e_shentsize, reader=reader, file_size=file_size):
            return False

    if e_phoff < 64 or e_phentsize != ELF_PHDR_SIZE or e_phnum == 0 or e_phnum > ELF_MAX_PHNUM:
        return False
    ph_total = e_phnum * ELF_PHDR_SIZE
    if not _within_bounds(head, e_phoff + ph_total, reader=reader, file_size=file_size):
        return False
    phdrs = _read_slice(head, e_phoff, ph_total, reader=reader)
    if len(phdrs) < ph_total:
        return False

    has_exec_load = False
    has_interp = False
    dyn_segments = []
    for i in range(e_phnum):
        p_type, p_flags, p_offset, _vaddr, _paddr, p_filesz, _memsz, _align = struct.unpack_from(
            "<IIQQQQQQ", phdrs, i * e_phentsize,
        )
        if p_filesz > 0 and not _within_bounds(head, p_offset + p_filesz, reader=reader, file_size=file_size):
            return False
        if p_type == ELF_PT_LOAD and (p_flags & ELF_PF_X) and p_filesz > 0:
            has_exec_load = True
        elif p_type == ELF_PT_INTERP:
            if p_filesz < 2 or p_filesz > 4096:
                return False
            interp = _read_slice(head, p_offset, p_filesz, reader=reader)
            if len(interp) < p_filesz:
                return False
            nul = interp.find(b"\x00")
            if nul <= 0 or interp[-1] != 0:
                return False
            has_interp = True
        elif p_type == ELF_PT_DYNAMIC:
            if p_filesz < 16 or p_filesz > ELF_MAX_DYN_BYTES:
                return False
            dyn_segments.append((p_offset, p_filesz))

    if not has_exec_load:
        return False

    has_soname = False
    has_pie_flag = False
    for d_off, d_sz in dyn_segments:
        dyn = _read_slice(head, d_off, d_sz, reader=reader)
        if len(dyn) < d_sz:
            return False
        found_null = False
        limit = len(dyn) - (len(dyn) % 16)
        for off in range(0, limit, 16):
            d_tag, d_val = struct.unpack_from("<QQ", dyn, off)
            if d_tag == ELF_DT_NULL:
                found_null = True
                break
            if d_tag == ELF_DT_SONAME:
                has_soname = True
            elif d_tag == ELF_DT_FLAGS_1 and (d_val & ELF_DF_1_PIE):
                has_pie_flag = True
        if not found_null:
            return False

    if has_soname:
        return False
    if e_type == 2:
        return True
    return has_interp or has_pie_flag


def validate_binary_header(target, head, reader=None, file_size=None):
    """Verify the executable header strictly matches the target OS and 64-bit architecture."""
    if target == "windows-x86_64":
        if len(head) >= 64 and head[:2] == b"MZ":
            pe_off = struct.unpack_from("<I", head, 0x3C)[0]
            if pe_off + 26 <= len(head) and head[pe_off:pe_off + 4] == b"PE\0\0":
                mach = struct.unpack_from("<H", head, pe_off + 4)[0]
                chars = struct.unpack_from("<H", head, pe_off + 22)[0]
                opt_magic = struct.unpack_from("<H", head, pe_off + 24)[0]
                if mach == 0x8664 and (chars & 0x0002) and not (chars & 0x2000) and opt_magic == 0x020B:
                    return []
        return ["windows-x86_64 binary is not a valid PE32+ x86-64 executable"]
    if target == "linux-x86_64":
        if _is_elf64_x86_64_executable(head, reader=reader, file_size=file_size):
            return []
        return ["linux-x86_64 binary is not a valid 64-bit ELF x86-64 executable"]
    if target in ("macos-arm64", "macos-x86_64"):
        if target in macho_platforms(head, reader, file_size):
            return []
        return ["%s binary is not a valid 64-bit Mach-O executable for %s" % (target, target)]
    return ["unknown or ambiguous target platform: %r" % (target,)]


def normalize_member_name(name):
    """Validate and normalize a ZIP member path. Raise ValueError on unsafe paths."""
    if not name or "\x00" in name:
        raise ValueError("empty or NUL path")
    if name.startswith("/") or name.startswith("\\"):
        raise ValueError("absolute path: %s" % name)
    normalized = name.replace("\\", "/")
    parts = normalized.split("/")
    if ":" in parts[0]:
        raise ValueError("drive prefix in path: %s" % name)
    is_dir = normalized.endswith("/")
    if is_dir:
        parts = parts[:-1]
    clean = []
    for part in parts:
        if part in ("", "."):
            raise ValueError("invalid path segment in: %s" % name)
        if part == "..":
            raise ValueError("parent traversal in path: %s" % name)
        clean.append(part)
    return "/".join(clean), is_dir


def is_junk_path(norm_name):
    """Return True if the normalized archive path is unexpected junk."""
    parts = norm_name.split("/")
    for part in parts:
        if part in JUNK_NAMES or part.startswith("."):
            return True
    return norm_name.lower().endswith(JUNK_SUFFIXES)


def is_allowed_doc(norm_name):
    """Return True if the path is a root-level licence, notice, or text doc."""
    if "/" in norm_name:
        return False
    return norm_name in DOC_FILES or norm_name.lower().endswith(DOC_SUFFIXES)


def validate_archive_layout(kind, target, files_by_name):
    """Validate required files, allowed layout, and POSIX execute bits."""
    is_win = target == "windows-x86_64"
    exe = "hyperdrc.exe" if is_win else "hyperdrc"
    binary_path = exe if kind == "cli" else "hyperdrc/bin/" + exe
    if kind == "cli":
        required = (binary_path, "LICENSE", "NOTICE", "README.md")
    else:
        required = (binary_path, "LICENSE", "NOTICE", *("hyperdrc/" + m for m in PLUGIN_MODULES))

    errors = []
    for req in required:
        info = files_by_name.get(req)
        if info is None:
            errors.append("missing required file: %s" % req)
        elif info.file_size <= 0:
            errors.append("required file is empty: %s" % req)

    for name in sorted(files_by_name):
        if is_junk_path(name):
            errors.append("unexpected junk file: %s" % name)
            continue
        if name == binary_path or is_allowed_doc(name):
            continue
        if kind == "plugin":
            parts = name.split("/")
            if len(parts) == 2 and parts[0] == "hyperdrc" and parts[1] in PLUGIN_MODULES:
                continue
        errors.append("unexpected file in %s archive: %s" % (kind, name))

    bin_info = files_by_name.get(binary_path)
    if bin_info is not None and not is_win:
        mode = bin_info.external_attr >> 16
        if not (mode & stat.S_IXUSR):
            errors.append("binary %s lacks POSIX executable permission (mode %#o)" % (binary_path, mode))

    return binary_path, errors


def safe_extract(zf, files_by_name, dest_dir):
    """Extract validated files into dest_dir and restore POSIX mode bits."""
    dest_real = os.path.realpath(dest_dir)
    for norm_name in sorted(files_by_name):
        info = files_by_name[norm_name]
        target = os.path.realpath(os.path.join(dest_real, *norm_name.split("/")))
        if os.path.commonpath([dest_real, target]) != dest_real:
            raise ValueError("extracted path escapes destination: %s" % norm_name)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with zf.open(info, "r") as src, open(target, "wb") as dst:
            while True:
                chunk = src.read(65536)
                if not chunk:
                    break
                dst.write(chunk)
        if os.name != "nt":
            mode = (info.external_attr >> 16) & 0o777
            if mode:
                os.chmod(target, mode)
    return dest_real


def check_plugin_sources(extract_dir, files_by_name, target=None):
    """Compile plugin Python files, import the package, and verify host binary resolution."""
    errors = []
    for norm_name in sorted(files_by_name):
        if not norm_name.endswith(".py"):
            continue
        path = os.path.join(extract_dir, *norm_name.split("/"))
        try:
            with open(path, encoding="utf-8") as f:
                source = f.read()
            compile(source, norm_name, "exec")
        except (OSError, UnicodeDecodeError, SyntaxError) as exc:
            errors.append("invalid Python file %s: %s" % (norm_name, exc))
    if errors or target not in TARGET_SIMULATED_HOSTS:
        return errors

    pkg_dir = os.path.join(extract_dir, "hyperdrc")
    pkg_name = "_hyperdrc_zip_pkg"
    spec = importlib.util.spec_from_file_location(
        pkg_name, os.path.join(pkg_dir, "__init__.py"), submodule_search_locations=[pkg_dir],
    )
    saved = {k: sys.modules.get(k) for k in ("pcbnew", "wx", pkg_name)}
    for k in list(sys.modules):
        if k.startswith(pkg_name + "."):
            saved[k] = sys.modules[k]
            sys.modules.pop(k, None)
    sys.modules["pcbnew"] = None
    sys.modules["wx"] = None
    pkg_mod = importlib.util.module_from_spec(spec)
    sys.modules[pkg_name] = pkg_mod
    try:
        importlib.invalidate_caches()
        spec.loader.exec_module(pkg_mod)
        loaded = {}
        for mod_file in PLUGIN_MODULES:
            if mod_file == "__init__.py":
                continue
            mod_name = mod_file[:-3]
            loaded[mod_name] = importlib.import_module(pkg_name + "." + mod_name)
        sim_plat, sim_mach = TARGET_SIMULATED_HOSTS[target]
        exe = "hyperdrc.exe" if target == "windows-x86_64" else "hyperdrc"
        want = os.path.abspath(os.path.join(pkg_dir, "bin", exe))
        got = loaded["findings"].find_checker(
            env={}, here=pkg_dir, which=lambda _: None, sys_platform=sim_plat, machine=sim_mach,
        )
        if got != want:
            errors.append("plugin find_checker selected %r instead of %r for %s" % (got, want, target))
    except Exception as exc:
        errors.append("failed to import plugin package: %s: %s" % (type(exc).__name__, exc))
    finally:
        for k in list(sys.modules):
            if k == pkg_name or k.startswith(pkg_name + "."):
                sys.modules.pop(k, None)
        for k, v in saved.items():
            if v is None:
                sys.modules.pop(k, None)
            else:
                sys.modules[k] = v
    return errors


def _check_nonneg_int(val):
    return isinstance(val, int) and not isinstance(val, bool) and val >= 0


def _is_excluded_violation(v):
    """Return True if a report violation entry is excluded by rule severity or project exclusions."""
    if v.get("excluded") is True:
        return True
    sev = v.get("severity")
    return isinstance(sev, str) and sev.lower() == "exclusion"


def validate_report(report_path, rc, expect_exit=None, min_violations=0):
    """Validate the exit code and JSON report produced by hyperdrc."""
    errors = []
    if expect_exit is not None:
        if rc != expect_exit:
            errors.append("unexpected exit code %d (expected %d)" % (rc, expect_exit))
    elif rc not in (0, 2):
        errors.append("unexpected exit code %d (expected 0 or 2)" % rc)

    try:
        with open(report_path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError) as exc:
        errors.append("invalid JSON report: %s" % exc)
        return errors, None

    if not isinstance(data, dict):
        errors.append("JSON report root is not an object")
        return errors, None

    version = data.get("hyperdrc_version")
    if not isinstance(version, str) or not version.strip():
        errors.append("missing or invalid hyperdrc_version")
    if not isinstance(data.get("source"), str) or not data["source"]:
        errors.append("missing or invalid source")
    if data.get("units") != "mm":
        errors.append("unexpected units: %r" % (data.get("units"),))
    if data.get("complete") is not True:
        errors.append("report is not complete: %r" % (data.get("complete"),))
    if not isinstance(data.get("stats"), dict):
        errors.append("missing or invalid stats")

    counts = data.get("counts")
    violations = data.get("violations")
    counts_ok = isinstance(counts, dict) and all(
        isinstance(k, str) and _check_nonneg_int(v) for k, v in counts.items()
    )
    if not counts_ok:
        errors.append("missing or invalid counts")
    if "exclusions" in data:
        ex = data["exclusions"]
        if (not isinstance(ex, dict)
                or not all(_check_nonneg_int(ex.get(k)) for k in ("in_project", "excluded", "unconfirmed"))):
            errors.append("invalid exclusions summary")
    if not isinstance(violations, list) or not all(isinstance(v, dict) for v in violations):
        errors.append("missing or invalid violations")
    else:
        active = [v for v in violations if not _is_excluded_violation(v)]
        if counts_ok and sum(counts.values()) != len(active):
            errors.append("counts sum (%d) does not match active violations (%d)" % (
                sum(counts.values()), len(active)))
        if rc == 0 and active:
            errors.append("exit code 0 but report has %d active violations" % len(active))
        if rc == 2 and not active:
            errors.append("exit code 2 but report has 0 active violations")
        if len(active) < min_violations:
            errors.append("expected at least %d active violations, got %d" % (min_violations, len(active)))

    return errors, data


def run_extracted_binary(bin_path, board_path, tmp_dir, expect_exit=None, min_violations=0,
                         timeout=60.0, run=subprocess.run):
    """Run the extracted hyperdrc binary on a fixture board and check the JSON report."""
    if not os.path.isfile(board_path):
        return ["board file not found: %s" % board_path], None
    if os.name != "nt" and not bin_path.lower().endswith(".exe") and not os.access(bin_path, os.X_OK):
        return ["extracted binary is not executable: %s" % bin_path], None

    try:
        ver = run([bin_path, "--version"], capture_output=True, text=True, timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return ["failed to run --version: %s" % exc], None
    if ver.returncode != 0 or "hyperdrc" not in ver.stdout.lower():
        detail = (ver.stderr or ver.stdout).strip()
        return ["--version check failed (exit %d): %s" % (ver.returncode, detail)], None

    report_path = os.path.join(tmp_dir, "report.json")
    cmd = [bin_path, "--input", board_path, "--report", report_path, "-q"]
    try:
        proc = run(cmd, capture_output=True, text=True, timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return ["failed to run board check: %s" % exc], None

    errors, data = validate_report(report_path, proc.returncode, expect_exit=expect_exit,
                                   min_violations=min_violations)
    if not errors and ver.stdout.strip() != "hyperdrc " + data["hyperdrc_version"]:
        errors.append("--version (%r) does not match JSON report hyperdrc_version (%r)" % (
            ver.stdout.strip(), data["hyperdrc_version"]))
    if errors and proc.stderr.strip():
        errors.append("binary stderr: %s" % proc.stderr.strip())
    return errors, data


def check_zip(zip_path, *, kind="auto", platform="auto", board=DEFAULT_BOARD,
              expect_exit=None, min_violations=0, inspect_only=False, force_run=False,
              timeout=60.0, host=None, run=subprocess.run):
    """Inspect one release ZIP archive and run its binary (failing closed on host mismatch)."""
    result = {
        "zip": zip_path,
        "kind": kind,
        "platform": platform,
        "binary": None,
        "ran": False,
        "ok": False,
        "errors": [],
        "summary": "",
    }
    if inspect_only and force_run:
        result["errors"].append("cannot combine --inspect-only and --run")
        return result
    if not os.path.isfile(zip_path):
        result["errors"].append("ZIP file not found: %s" % zip_path)
        return result

    try:
        zf_ctx = zipfile.ZipFile(zip_path, "r")
    except (zipfile.BadZipFile, OSError) as exc:
        result["errors"].append("cannot open ZIP file: %s" % exc)
        return result

    with zf_ctx as zf:
        try:
            bad = zf.testzip()
        except (zipfile.BadZipFile, OSError, RuntimeError) as exc:
            result["errors"].append("corrupt ZIP archive: %s" % exc)
            return result
        if bad is not None:
            result["errors"].append("corrupt ZIP member: %s" % bad)
            return result

        infos = zf.infolist()
        if not infos:
            result["errors"].append("ZIP archive is empty")
            return result

        files_by_name = {}
        for info in infos:
            try:
                norm_name, is_dir = normalize_member_name(info.filename)
            except ValueError as exc:
                result["errors"].append("unsafe archive path: %s" % exc)
                continue
            mode = info.external_attr >> 16
            if stat.S_ISLNK(mode):
                result["errors"].append("symlink not allowed in release ZIP: %s" % norm_name)
                continue
            if is_dir or info.is_dir():
                if is_junk_path(norm_name):
                    result["errors"].append("unexpected junk directory: %s" % norm_name)
                continue
            if norm_name in files_by_name:
                result["errors"].append("duplicate archive member: %s" % norm_name)
                continue
            files_by_name[norm_name] = info

        if result["errors"]:
            return result

        det_kind = detect_kind(zip_path, files_by_name, kind)
        det_platform = detect_platform(zip_path, files_by_name, platform)
        result["kind"] = det_kind
        result["platform"] = det_platform
        if kind != "auto" and kind != det_kind:
            result["errors"].append("archive name declares %s, expected %s" % (det_kind, kind))
        base = os.path.basename(zip_path).lower()
        label = RELEASE_VERSION.match(base)
        if base.startswith("hyperdrc-") and not label:
            result["errors"].append("invalid release version in archive name: %s" % base)
        if det_platform not in SUPPORTED_TARGETS:
            result["errors"].append(
                "cannot determine target platform-arch for %s (specify --platform)" % os.path.basename(zip_path)
            )
            return result

        binary_path, layout_errors = validate_archive_layout(det_kind, det_platform, files_by_name)
        result["binary"] = binary_path
        result["errors"].extend(layout_errors)
        if binary_path in files_by_name:
            with zf.open(files_by_name[binary_path], "r") as bf:
                head = bf.read(4096)

                def _reader(off, sz, stream=bf):
                    stream.seek(off)
                    return stream.read(sz)

                result["errors"].extend(validate_binary_header(
                    det_platform, head, reader=_reader, file_size=files_by_name[binary_path].file_size,
                ))
        if result["errors"]:
            return result

        cur_host = host_platform() if host is None else host

        with tempfile.TemporaryDirectory(prefix="hyperdrc-zip-check-") as tmp_dir:
            extract_dir = safe_extract(zf, files_by_name, os.path.join(tmp_dir, "pkg"))
            if det_kind == "plugin":
                result["errors"].extend(check_plugin_sources(extract_dir, files_by_name, target=det_platform))
            if result["errors"]:
                return result

            if inspect_only:
                result["ok"] = True
                result["summary"] = "%s (%s/%s, inspected; skipped run: inspect-only)" % (
                    os.path.basename(zip_path), det_kind, det_platform,
                )
                return result

            if cur_host != det_platform:
                result["errors"].append(
                    "host %r does not match archive target %s: cannot execute binary "
                    "(use --inspect-only for cross-platform static inspection)" % (cur_host, det_platform)
                )
                return result

            extracted_bin = os.path.join(extract_dir, *binary_path.split("/"))
            run_errors, data = run_extracted_binary(
                extracted_bin, board, tmp_dir,
                expect_exit=expect_exit, min_violations=min_violations,
                timeout=timeout, run=run,
            )
            result["ran"] = True
            result["errors"].extend(run_errors)
            if not run_errors and label and data["hyperdrc_version"] != label[1]:
                result["errors"].append("checker version (%s) does not match archive version (%s)" % (
                    data["hyperdrc_version"], label[1]))
            if not result["errors"]:
                result["ok"] = True
                active_n = sum(1 for v in data["violations"] if not _is_excluded_violation(v))
                excl_n = len(data["violations"]) - active_n
                vtext = "%d violations (%d excluded)" % (active_n, excl_n) if excl_n else "%d violations" % active_n
                result["summary"] = "%s (%s/%s, ran on %s, %s, version %s)" % (
                    os.path.basename(zip_path), det_kind, det_platform,
                    os.path.basename(board), vtext, data["hyperdrc_version"],
                )

    return result


def parse_args(argv):
    """Parse command-line arguments."""
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("zips", nargs="*", help="release ZIP archive path(s)")
    ap.add_argument("--zip", dest="extra_zips", action="append", default=[],
                    help="release ZIP archive path (repeatable)")
    ap.add_argument("--kind", choices=("auto", "cli", "plugin"), default="auto",
                    help="required archive kind (default: infer from release name, then contents)")
    ap.add_argument("--platform", choices=("auto", "linux", "windows",
                                           "linux-x86_64", "windows-x86_64",
                                           "macos-arm64", "macos-x86_64"),
                    default="auto", help="archive target platform-arch (default: auto)")
    ap.add_argument("--board", default=DEFAULT_BOARD,
                    help="fixture .kicad_pcb board for running the extracted binary")
    ap.add_argument("--expect-exit", type=int, default=None,
                    help="required exit code from hyperdrc (default: 0 or 2)")
    ap.add_argument("--min-violations", type=int, default=0,
                    help="minimum expected violation count (default: 0)")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--inspect-only", action="store_true",
                      help="validate archive contents without running the binary")
    mode.add_argument("--run", dest="force_run", action="store_true",
                      help="require running the extracted binary on a matching host (default)")
    ap.add_argument("--timeout", type=float, default=60.0,
                    help="timeout in seconds for each binary call (default: 60)")
    return ap.parse_args(argv)


def main(argv=None, run=subprocess.run, host=None):
    """CLI entry point."""
    args = parse_args(sys.argv[1:] if argv is None else argv)
    zip_paths = list(args.zips) + list(args.extra_zips)
    if not zip_paths:
        print("check_release_zip: at least one ZIP path is required", file=sys.stderr)
        return 2
    if args.min_violations < 0:
        print("check_release_zip: --min-violations must be >= 0", file=sys.stderr)
        return 2
    if args.timeout <= 0:
        print("check_release_zip: --timeout must be > 0", file=sys.stderr)
        return 2

    failed = 0
    for zip_path in zip_paths:
        res = check_zip(
            zip_path,
            kind=args.kind,
            platform=args.platform,
            board=args.board,
            expect_exit=args.expect_exit,
            min_violations=args.min_violations,
            inspect_only=args.inspect_only,
            force_run=args.force_run,
            timeout=args.timeout,
            host=host,
            run=run,
        )
        if res["ok"]:
            print("OK: %s" % res["summary"])
        else:
            failed += 1
            print("FAIL: %s" % zip_path, file=sys.stderr)
            for err in res["errors"]:
                print("  - %s" % err, file=sys.stderr)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
