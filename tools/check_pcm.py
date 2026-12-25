#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Verify (and build) KiCad PCM packages for HyperDRC (docs/PLAN.md, item 50).

  python3 tools/check_pcm.py [--board BOARD] [--sha256 FILE] [--inspect-only] ARCHIVE.zip
  python3 tools/check_pcm.py --build OUT.zip --version VER --bin windows-x86_64=PATH \\
      --bin linux-x86_64=PATH --bin macos-arm64=PATH --bin macos-x86_64=PATH

Checks a KiCad Plugin and Content Manager (PCM) ZIP archive against KiCad 10.0.9's
`pcm.v2.schema.json` rules, verifies required paths (`metadata.json`, `resources/icon.png` as
a 64x64 PNG, `plugins/` Python files, AGPL `LICENSE`/`NOTICE`, and all four platform binaries
in `plugins/bin/` with executable bits on POSIX and matching executable headers), rejects Zip
Slip, symlinks, duplicates, and junk files, verifies the plugin's binary selection, and runs
the host binary on a fixture board.
"""
import argparse
import hashlib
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
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BOARD = os.path.join(ROOT, "tests", "kicad", "pad_rules.kicad_pcb")
PCM_TEMPLATE = os.path.join(ROOT, "kicad_plugin", "pcm", "metadata.json")
PCM_ICON = os.path.join(ROOT, "kicad_plugin", "pcm", "resources", "icon.png")
PLUGIN_SRC = os.path.join(ROOT, "kicad_plugin", "hyperdrc")

REQUIRED_BINARIES = {
    "windows-x86_64": "plugins/bin/windows-x86_64/hyperdrc.exe",
    "linux-x86_64": "plugins/bin/linux-x86_64/hyperdrc",
    "macos-arm64": "plugins/bin/macos-arm64/hyperdrc",
    "macos-x86_64": "plugins/bin/macos-x86_64/hyperdrc",
}
POSIX_PLATFORMS = frozenset({"linux-x86_64", "macos-arm64", "macos-x86_64"})
JUNK_NAMES = frozenset({"__MACOSX", "__pycache__", ".DS_Store", "Thumbs.db"})
JUNK_SUFFIXES = (".pyc", ".pyo", ".tmp", ".bak", ".orig")

RE_IDENTIFIER = re.compile(r"^[a-zA-Z][-a-zA-Z0-9.]{0,98}[a-zA-Z0-9]$")
RE_LOWER_TOKEN = re.compile(r"^[a-z][-a-z0-9]{0,48}[a-z0-9]$")
RE_RESOURCE_KEY = re.compile(r"^[a-zA-Z][-a-zA-Z0-9 ]{0,48}[a-zA-Z0-9]$")
RE_CONTACT_KEY = re.compile(r"^[a-z][-a-z0-9 ]{0,48}[a-z0-9]$")
RE_VERSION = re.compile(r"^\d{1,4}(\.\d{1,4}(\.\d{1,6})?)?$")
RE_KICAD_VER = re.compile(r"^\d{1,2}(\.\d{1,2}(\.\d{1,2})?)?$")
RE_SHA256 = re.compile(r"^[a-f0-9]{64}$")
RE_URL = re.compile(r"^(https?://[^\s/$.?#].\S*)|(file://([a-zA-Z]:|/)[^\x00]+)$")
VALID_STATUSES = frozenset({"stable", "testing", "development", "deprecated"})
VALID_RUNTIMES = frozenset({"swig", "ipc"})
VALID_PLATFORMS = frozenset({"windows", "macos", "linux"})


def host_platform(sys_platform=None, machine=None):
    """Return the PCM platform-arch key for the host, or None if unsupported."""
    plat = (sys.platform if sys_platform is None else sys_platform).lower()
    arch = (py_platform.machine() if machine is None else machine).lower()
    if plat in ("win32", "cygwin", "msys"):
        return "windows-x86_64" if arch in ("amd64", "x86_64", "x64") else None
    if plat.startswith("linux"):
        return "linux-x86_64" if arch in ("x86_64", "amd64") else None
    if plat == "darwin":
        if arch in ("arm64", "aarch64"):
            return "macos-arm64"
        if arch in ("x86_64", "amd64"):
            return "macos-x86_64"
    return None


def sha256_file(path):
    """Return lowercase hex SHA-256 of a file."""
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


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
    """Return True if the path is unexpected junk."""
    for part in norm_name.split("/"):
        if part in JUNK_NAMES or part.startswith("."):
            return True
    return norm_name.lower().endswith(JUNK_SUFFIXES)


def validate_png_64x64(data):
    """Return a list of errors if data is not a valid 64x64 PNG image."""
    if len(data) < 33 or data[:8] != b"\x89PNG\r\n\x1a\n":
        return ["resources/icon.png is not a valid PNG file"]
    length = struct.unpack_from(">I", data, 8)[0]
    tag = data[12:16]
    if tag != b"IHDR" or length != 13 or len(data) < 33:
        return ["resources/icon.png has invalid IHDR chunk"]
    ihdr = data[16:29]
    stored_crc = struct.unpack_from(">I", data, 29)[0]
    if (zlib.crc32(b"IHDR" + ihdr) & 0xFFFFFFFF) != stored_crc:
        return ["resources/icon.png has bad IHDR CRC"]
    width, height = struct.unpack_from(">II", ihdr, 0)
    if (width, height) != (64, 64):
        return ["resources/icon.png must be 64x64 (got %dx%d)" % (width, height)]
    return []


def validate_binary_header(plat, head):
    """Verify the executable header matches the declared PCM platform-arch."""
    if plat == "windows-x86_64":
        if len(head) >= 64 and head[:2] == b"MZ":
            pe_off = struct.unpack_from("<I", head, 0x3C)[0]
            if pe_off + 6 <= len(head) and head[pe_off:pe_off + 4] == b"PE\0\0":
                mach = struct.unpack_from("<H", head, pe_off + 4)[0]
                if mach == 0x8664:
                    return []
        return ["windows-x86_64 binary is not a valid PE x86-64 executable"]
    if plat == "linux-x86_64":
        if len(head) >= 20 and head[:4] == b"\x7fELF" and head[5] == 1:
            mach = struct.unpack_from("<H", head, 18)[0]
            if mach == 62:
                return []
        return ["linux-x86_64 binary is not a valid ELF x86-64 executable"]
    if plat in ("macos-arm64", "macos-x86_64"):
        want_cpu = 0x0100000C if plat == "macos-arm64" else 0x01000007
        if len(head) >= 8 and head[:4] == b"\xcf\xfa\xed\xfe":
            cpu = struct.unpack_from("<I", head, 4)[0]
            if cpu == want_cpu:
                return []
        return ["%s binary is not a valid 64-bit Mach-O executable for %s" % (plat, plat)]
    return ["unknown platform: %s" % plat]


def _check_contact(obj, field):
    errors = []
    if not isinstance(obj, dict):
        return ["metadata.%s must be an object" % field]
    name = obj.get("name")
    if not isinstance(name, str) or not name or len(name) > 500:
        errors.append("metadata.%s.name must be a non-empty string (<= 500 chars)" % field)
    contact = obj.get("contact")
    if not isinstance(contact, dict):
        errors.append("metadata.%s.contact must be an object" % field)
    else:
        for k, v in contact.items():
            if not isinstance(k, str) or not RE_CONTACT_KEY.match(k):
                errors.append("metadata.%s.contact has invalid key: %r" % (field, k))
            if not isinstance(v, str) or len(v) > 500:
                errors.append("metadata.%s.contact[%r] must be a string (<= 500 chars)" % (field, k))
    return errors


def _check_nonneg_int(val):
    return isinstance(val, int) and not isinstance(val, bool) and val >= 0


def validate_metadata(meta):
    """Validate metadata.json against KiCad 10.0.9 pcm.v2.schema.json and install rules."""
    if not isinstance(meta, dict):
        return ["metadata.json root must be a JSON object"]
    errors = []
    required = (
        "name", "description", "description_full", "identifier",
        "type", "author", "license", "resources", "versions",
    )
    for key in required:
        if key not in meta:
            errors.append("metadata.json missing required field: %s" % key)
    if errors:
        return errors

    for key, limit in (("name", 200), ("description", 500), ("description_full", 5000)):
        val = meta[key]
        if not isinstance(val, str) or not val.strip() or len(val) > limit:
            errors.append("metadata.%s must be a non-empty string (<= %d chars)" % (key, limit))

    if not isinstance(meta["identifier"], str) or not RE_IDENTIFIER.match(meta["identifier"]):
        errors.append("metadata.identifier does not match PCM identifier pattern")
    if meta["type"] != "plugin":
        errors.append("metadata.type must be 'plugin' (got %r)" % (meta["type"],))
    if not isinstance(meta["license"], str) or not meta["license"].strip():
        errors.append("metadata.license must be a non-empty string")

    errors.extend(_check_contact(meta["author"], "author"))
    if "maintainer" in meta:
        errors.extend(_check_contact(meta["maintainer"], "maintainer"))
    if "category" in meta and (not isinstance(meta["category"], str) or not RE_LOWER_TOKEN.match(meta["category"])):
        errors.append("metadata.category does not match PCM pattern")

    resources = meta["resources"]
    if not isinstance(resources, dict):
        errors.append("metadata.resources must be an object")
    else:
        for k, v in resources.items():
            if not isinstance(k, str) or not RE_RESOURCE_KEY.match(k):
                errors.append("metadata.resources has invalid key: %r" % (k,))
            if not isinstance(v, str) or len(v) > 500:
                errors.append("metadata.resources[%r] must be a string (<= 500 chars)" % (k,))

    if "tags" in meta:
        tags = meta["tags"]
        if not isinstance(tags, list) or not tags or len(set(tags)) != len(tags):
            errors.append("metadata.tags must be a non-empty list of unique strings")
        elif any(not isinstance(t, str) or not RE_LOWER_TOKEN.match(t) for t in tags):
            errors.append("metadata.tags contains an invalid tag")

    versions = meta["versions"]
    if not isinstance(versions, list) or len(versions) != 1:
        errors.append("metadata.versions must contain exactly 1 version entry")
        return errors

    ver = versions[0]
    if not isinstance(ver, dict):
        errors.append("metadata.versions[0] must be an object")
        return errors

    if not isinstance(ver.get("version"), str) or not RE_VERSION.match(ver["version"]):
        errors.append("metadata.versions[0].version is missing or invalid")
    if ver.get("status") not in VALID_STATUSES:
        errors.append("metadata.versions[0].status is missing or invalid")
    if not isinstance(ver.get("kicad_version"), str) or not RE_KICAD_VER.match(ver["kicad_version"]):
        errors.append("metadata.versions[0].kicad_version is missing or invalid")
    if "kicad_version_max" in ver and (
        not isinstance(ver["kicad_version_max"], str) or not RE_KICAD_VER.match(ver["kicad_version_max"])
    ):
        errors.append("metadata.versions[0].kicad_version_max is invalid")
    if "runtime" in ver and ver["runtime"] not in VALID_RUNTIMES:
        errors.append("metadata.versions[0].runtime must be 'swig' or 'ipc'")
    if "platforms" in ver:
        plats = ver["platforms"]
        if not isinstance(plats, list) or not plats or len(set(plats)) != len(plats) or not set(plats).issubset(VALID_PLATFORMS):
            errors.append("metadata.versions[0].platforms must be a unique subset of windows/macos/linux")
    if "download_sha256" in ver and (
        not isinstance(ver["download_sha256"], str) or not RE_SHA256.match(ver["download_sha256"])
    ):
        errors.append("metadata.versions[0].download_sha256 is invalid")
    if "download_url" in ver and (not isinstance(ver["download_url"], str) or not RE_URL.match(ver["download_url"])):
        errors.append("metadata.versions[0].download_url is invalid")
    for int_field in ("version_epoch", "download_size", "install_size"):
        if int_field in ver and not _check_nonneg_int(ver[int_field]):
            errors.append("metadata.versions[0].%s must be a non-negative integer" % int_field)
    return errors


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


def verify_sha256_file(archive_path, sha_path):
    """Verify archive_path matches the SHA-256 digest in sha_path."""
    if not os.path.isfile(sha_path):
        return ["SHA-256 file not found: %s" % sha_path]
    with open(sha_path, encoding="utf-8") as f:
        text = f.read().strip()
    parts = text.split()
    if not parts or not RE_SHA256.match(parts[0].lower()):
        return ["invalid SHA-256 file format: %s" % sha_path]
    want = parts[0].lower()
    got = sha256_file(archive_path)
    if got != want:
        return ["SHA-256 mismatch: expected %s, got %s" % (want, got)]
    return []


def verify_plugin_lookup(extract_dir, cur_host):
    """Load extracted plugins/action.py and confirm find_checker selects the host binary."""
    action_path = os.path.join(extract_dir, "plugins", "action.py")
    spec = importlib.util.spec_from_file_location("_hyperdrc_pcm_action_check", action_path)
    mod = importlib.util.module_from_spec(spec)
    old_pcbnew = sys.modules.get("pcbnew")
    old_wx = sys.modules.get("wx")
    sys.modules["pcbnew"] = None
    sys.modules["wx"] = None
    try:
        spec.loader.exec_module(mod)
    finally:
        if old_pcbnew is None:
            sys.modules.pop("pcbnew", None)
        else:
            sys.modules["pcbnew"] = old_pcbnew
        if old_wx is None:
            sys.modules.pop("wx", None)
        else:
            sys.modules["wx"] = old_wx

    if cur_host is None:
        return []
    want = os.path.abspath(os.path.join(extract_dir, *REQUIRED_BINARIES[cur_host].split("/")))
    got = mod.find_checker(env={}, here=os.path.join(extract_dir, "plugins"), which=lambda _: None)
    if got != want:
        return ["plugin find_checker selected %r instead of %r" % (got, want)]
    return []


def validate_report(report_path, rc, expect_exit=None, min_violations=0):
    """Validate exit code and JSON report produced by hyperdrc."""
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

    if not isinstance(data.get("hyperdrc_version"), str) or not data["hyperdrc_version"].strip():
        errors.append("missing or invalid hyperdrc_version")
    if data.get("units") != "mm":
        errors.append("unexpected units: %r" % (data.get("units"),))
    if data.get("complete") is not True:
        errors.append("report is not complete: %r" % (data.get("complete"),))
    counts = data.get("counts")
    violations = data.get("violations")
    counts_ok = isinstance(counts, dict) and all(_check_nonneg_int(v) for v in counts.values())
    if not counts_ok:
        errors.append("missing or invalid counts")
    if not isinstance(violations, list):
        errors.append("missing or invalid violations")
    else:
        if counts_ok and sum(counts.values()) != len(violations):
            errors.append("counts sum (%d) does not match violations (%d)" % (sum(counts.values()), len(violations)))
        if rc == 0 and violations:
            errors.append("exit code 0 but report has %d violations" % len(violations))
        if rc == 2 and not violations:
            errors.append("exit code 2 but report has 0 violations")
        if len(violations) < min_violations:
            errors.append("expected at least %d violations, got %d" % (min_violations, len(violations)))
    return errors, data


def run_host_binary(bin_path, board_path, tmp_dir, expect_exit=None, min_violations=0,
                    timeout=60.0, run=subprocess.run):
    """Run the extracted host binary on a fixture board and validate the JSON report."""
    if not os.path.isfile(board_path):
        return ["board file not found: %s" % board_path], None
    if os.name != "nt" and not os.access(bin_path, os.X_OK):
        return ["extracted binary is not executable: %s" % bin_path], None

    try:
        ver = run([bin_path, "--version"], capture_output=True, text=True, timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return ["failed to run --version: %s" % exc], None
    if ver.returncode != 0 or "hyperdrc" not in ver.stdout.lower():
        detail = (ver.stderr or ver.stdout).strip()
        return ["--version check failed (exit %d): %s" % (ver.returncode, detail)], None

    report_path = os.path.join(tmp_dir, "report.json")
    try:
        proc = run([bin_path, "--input", board_path, "--report", report_path, "-q"],
                   capture_output=True, text=True, timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return ["failed to run board check: %s" % exc], None

    errors, data = validate_report(report_path, proc.returncode, expect_exit=expect_exit,
                                   min_violations=min_violations)
    if errors and proc.stderr.strip():
        errors.append("binary stderr: %s" % proc.stderr.strip())
    return errors, data


def check_pcm(zip_path, *, board=DEFAULT_BOARD, sha256_path=None, expect_exit=None,
              min_violations=0, inspect_only=False, timeout=60.0, host=None,
              run=subprocess.run):
    """Inspect a KiCad PCM ZIP archive and optionally run its host binary."""
    result = {
        "zip": zip_path,
        "host": None,
        "ran": False,
        "ok": False,
        "errors": [],
        "summary": "",
    }
    if not os.path.isfile(zip_path):
        result["errors"].append("PCM archive not found: %s" % zip_path)
        return result

    if sha256_path is not None:
        result["errors"].extend(verify_sha256_file(zip_path, sha256_path))
        if result["errors"]:
            return result

    try:
        zf_ctx = zipfile.ZipFile(zip_path, "r")
    except (zipfile.BadZipFile, OSError) as exc:
        result["errors"].append("cannot open PCM ZIP: %s" % exc)
        return result

    with zf_ctx as zf:
        try:
            bad = zf.testzip()
        except (zipfile.BadZipFile, OSError, RuntimeError) as exc:
            result["errors"].append("corrupt PCM ZIP: %s" % exc)
            return result
        if bad is not None:
            result["errors"].append("corrupt PCM ZIP member: %s" % bad)
            return result

        infos = zf.infolist()
        if not infos:
            result["errors"].append("PCM ZIP archive is empty")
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
                result["errors"].append("symlink not allowed in PCM ZIP: %s" % norm_name)
                continue
            if is_dir or info.is_dir():
                if is_junk_path(norm_name):
                    result["errors"].append("unexpected junk directory: %s" % norm_name)
                continue
            if norm_name in files_by_name:
                result["errors"].append("duplicate archive member: %s" % norm_name)
                continue
            if is_junk_path(norm_name):
                result["errors"].append("unexpected junk file: %s" % norm_name)
                continue
            files_by_name[norm_name] = info

        if result["errors"]:
            return result

        required = (
            "metadata.json",
            "resources/icon.png",
            "plugins/__init__.py",
            "plugins/action.py",
            "plugins/LICENSE",
            "plugins/NOTICE",
            *REQUIRED_BINARIES.values(),
        )
        for req in required:
            info = files_by_name.get(req)
            if info is None:
                result["errors"].append("missing required PCM file: %s" % req)
            elif info.file_size <= 0:
                result["errors"].append("required PCM file is empty: %s" % req)

        for plat, bin_rel in REQUIRED_BINARIES.items():
            info = files_by_name.get(bin_rel)
            if info is None:
                continue
            if plat in POSIX_PLATFORMS:
                mode = info.external_attr >> 16
                if not (mode & stat.S_IXUSR):
                    result["errors"].append("POSIX binary %s lacks execute bit (mode %#o)" % (bin_rel, mode))
            with zf.open(info, "r") as bf:
                head = bf.read(4096)
            result["errors"].extend(validate_binary_header(plat, head))

        if "metadata.json" in files_by_name:
            try:
                meta = json.loads(zf.read(files_by_name["metadata.json"]).decode("utf-8"))
            except (UnicodeDecodeError, ValueError) as exc:
                result["errors"].append("invalid metadata.json: %s" % exc)
                meta = None
            if meta is not None:
                result["errors"].extend(validate_metadata(meta))

        if "resources/icon.png" in files_by_name:
            result["errors"].extend(validate_png_64x64(zf.read(files_by_name["resources/icon.png"])))

        if result["errors"]:
            return result

        cur_host = host_platform() if host is None else host
        result["host"] = cur_host

        with tempfile.TemporaryDirectory(prefix="hyperdrc-pcm-check-") as tmp_dir:
            extract_dir = safe_extract(zf, files_by_name, os.path.join(tmp_dir, "pkg"))
            for norm_name in sorted(files_by_name):
                if norm_name.endswith(".py"):
                    py_path = os.path.join(extract_dir, *norm_name.split("/"))
                    try:
                        with open(py_path, encoding="utf-8") as f:
                            compile(f.read(), norm_name, "exec")
                    except (OSError, UnicodeDecodeError, SyntaxError) as exc:
                        result["errors"].append("invalid Python file %s: %s" % (norm_name, exc))
            if result["errors"]:
                return result

            if not inspect_only and cur_host in REQUIRED_BINARIES:
                result["errors"].extend(verify_plugin_lookup(extract_dir, cur_host))
                if result["errors"]:
                    return result
                bin_path = os.path.join(extract_dir, *REQUIRED_BINARIES[cur_host].split("/"))
                run_errors, data = run_host_binary(
                    bin_path, board, tmp_dir,
                    expect_exit=expect_exit, min_violations=min_violations,
                    timeout=timeout, run=run,
                )
                result["ran"] = True
                result["errors"].extend(run_errors)
                if not result["errors"]:
                    result["ok"] = True
                    result["summary"] = "%s (%s, ran on %s, %d violations, version %s)" % (
                        os.path.basename(zip_path), cur_host, os.path.basename(board),
                        len(data["violations"]), data["hyperdrc_version"],
                    )
            else:
                result["ok"] = True
                reason = "inspect-only" if inspect_only else "unsupported host %r" % (cur_host,)
                result["summary"] = "%s (inspected; skipped run: %s)" % (os.path.basename(zip_path), reason)

    return result


def normalize_pcm_version(tag_or_ver):
    """Convert a release tag like 'v0.2.0' or 'v0.2.0-rc1' into (pcm_version, status)."""
    raw = tag_or_ver.strip()
    if raw.startswith(("v", "V")):
        raw = raw[1:]
    base, sep, _ = raw.partition("-")
    if not RE_VERSION.match(base):
        raise ValueError("invalid PCM version: %r" % tag_or_ver)
    return base, ("testing" if sep else "stable")


def build_pcm_archive(out_zip, binaries, *, version, status=None, template=PCM_TEMPLATE,
                      icon=PCM_ICON, plugin_dir=PLUGIN_SRC, repo_root=ROOT, write_sha256=True):
    """Build a multi-platform KiCad PCM ZIP archive and optional .sha256 sidecar."""
    missing = sorted(set(REQUIRED_BINARIES) - set(binaries))
    if missing:
        raise ValueError("missing binaries for platforms: %s" % ", ".join(missing))
    extra = sorted(set(binaries) - set(REQUIRED_BINARIES))
    if extra:
        raise ValueError("unknown binary platforms: %s" % ", ".join(extra))

    pcm_ver, auto_status = normalize_pcm_version(version)
    with open(template, encoding="utf-8") as f:
        meta = json.load(f)
    meta["versions"][0]["version"] = pcm_ver
    meta["versions"][0]["status"] = auto_status if status is None else status
    meta_errors = validate_metadata(meta)
    if meta_errors:
        raise ValueError("invalid generated metadata.json: %s" % "; ".join(meta_errors))

    os.makedirs(os.path.dirname(os.path.abspath(out_zip)), exist_ok=True)

    def add_bytes(zf, arcname, payload, mode):
        info = zipfile.ZipInfo(arcname)
        info.compress_type = zipfile.ZIP_DEFLATED
        info.external_attr = (stat.S_IFREG | mode) << 16
        zf.writestr(info, payload)

    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        add_bytes(zf, "metadata.json", (json.dumps(meta, indent=4) + "\n").encode("utf-8"), 0o644)
        with open(icon, "rb") as f:
            add_bytes(zf, "resources/icon.png", f.read(), 0o644)
        for doc in ("LICENSE", "NOTICE"):
            with open(os.path.join(repo_root, doc), "rb") as f:
                add_bytes(zf, "plugins/" + doc, f.read(), 0o644)
        for py in sorted(n for n in os.listdir(plugin_dir) if n.endswith(".py")):
            with open(os.path.join(plugin_dir, py), "rb") as f:
                add_bytes(zf, "plugins/" + py, f.read(), 0o644)
        for plat in sorted(REQUIRED_BINARIES):
            src = binaries[plat]
            with open(src, "rb") as f:
                payload = f.read()
            mode = 0o755 if plat in POSIX_PLATFORMS else 0o644
            add_bytes(zf, REQUIRED_BINARIES[plat], payload, mode)

    digest = sha256_file(out_zip)
    sha_path = out_zip + ".sha256"
    if write_sha256:
        with open(sha_path, "w", encoding="utf-8") as f:
            f.write("%s  %s\n" % (digest, os.path.basename(out_zip)))
    return digest, (sha_path if write_sha256 else None)


def parse_bin_arg(text):
    """Parse PLATFORM=PATH for --bin."""
    plat, eq, path = text.partition("=")
    if not (plat and eq and path):
        raise argparse.ArgumentTypeError("%r is not PLATFORM=PATH" % text)
    return plat, path


def parse_args(argv):
    """Parse command-line arguments."""
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("archives", nargs="*", help="PCM ZIP archive(s) to check")
    ap.add_argument("--build", dest="build_out", default=None, help="build a PCM ZIP at this path")
    ap.add_argument("--version", default="0.1.0", help="package version or tag when using --build")
    ap.add_argument("--status", choices=sorted(VALID_STATUSES), default=None,
                    help="override PCM version status when using --build")
    ap.add_argument("--bin", dest="bins", action="append", default=[], type=parse_bin_arg,
                    metavar="PLATFORM=PATH", help="binary path for --build (repeatable)")
    ap.add_argument("--board", default=DEFAULT_BOARD, help="fixture .kicad_pcb board for running the host binary")
    ap.add_argument("--sha256", dest="sha256_path", default=None, help="optional .sha256 file to verify against")
    ap.add_argument("--expect-exit", type=int, default=None, help="required exit code from hyperdrc (default: 0 or 2)")
    ap.add_argument("--min-violations", type=int, default=0, help="minimum expected violation count (default: 0)")
    ap.add_argument("--inspect-only", action="store_true", help="validate archive without running the host binary")
    ap.add_argument("--timeout", type=float, default=60.0, help="timeout in seconds for each binary call (default: 60)")
    return ap.parse_args(argv)


def main(argv=None, run=subprocess.run, host=None):
    """CLI entry point."""
    args = parse_args(sys.argv[1:] if argv is None else argv)
    if args.build_out is not None:
        try:
            digest, sha_path = build_pcm_archive(
                args.build_out, dict(args.bins), version=args.version, status=args.status,
            )
        except (OSError, ValueError) as exc:
            print("check_pcm: build failed: %s" % exc, file=sys.stderr)
            return 1
        print("BUILT: %s (sha256: %s, checksum: %s)" % (args.build_out, digest, sha_path))
        return 0

    if not args.archives:
        print("check_pcm: at least one PCM archive path is required", file=sys.stderr)
        return 2
    if args.min_violations < 0:
        print("check_pcm: --min-violations must be >= 0", file=sys.stderr)
        return 2
    if args.timeout <= 0:
        print("check_pcm: --timeout must be > 0", file=sys.stderr)
        return 2

    failed = 0
    for archive in args.archives:
        res = check_pcm(
            archive,
            board=args.board,
            sha256_path=args.sha256_path,
            expect_exit=args.expect_exit,
            min_violations=args.min_violations,
            inspect_only=args.inspect_only,
            timeout=args.timeout,
            host=host,
            run=run,
        )
        if res["ok"]:
            print("OK: %s" % res["summary"])
        else:
            failed += 1
            print("FAIL: %s" % archive, file=sys.stderr)
            for err in res["errors"]:
                print("  - %s" % err, file=sys.stderr)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
