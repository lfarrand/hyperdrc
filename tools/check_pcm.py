#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Verify (and build) KiCad PCM packages for HyperDRC (docs/PLAN.md, item 50).

  python3 tools/check_pcm.py [--board BOARD] [--sha256 FILE] [--inspect-only] ARCHIVE.zip
  python3 tools/check_pcm.py --build OUT.zip --version VER --bin windows-x86_64=PATH \\
      --bin linux-x86_64=PATH --bin macos-arm64=PATH --bin macos-x86_64=PATH

Checks a KiCad Plugin and Content Manager (PCM) ZIP archive against KiCad 10.0.9's
`pcm.v2.schema.json` rules, enforces strict SWIG vs IPC runtime-to-layout consistency,
verifies required paths (`metadata.json`, `resources/icon.png` as a 64x64 PNG, all
`kicad_plugin/hyperdrc` modules, AGPL `LICENSE`/`NOTICE`, and platform binaries with
executable bits on POSIX and strict OS/architecture executable headers), rejects Zip Slip,
symlinks, duplicates, unexpected files, and junk, imports the extracted plugin as a Python
package to verify host binary resolution, fails closed on unsupported hosts unless
`--inspect-only` is given, and runs the host binary on a fixture board.
"""
import argparse
import hashlib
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
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "kicad_plugin"))
from hyperdrc.findings import macho_platforms  # noqa: E402

DEFAULT_BOARD = os.path.join(ROOT, "tests", "kicad", "pad_rules.kicad_pcb")
PCM_TEMPLATE = os.path.join(ROOT, "kicad_plugin", "pcm", "metadata.json")
PCM_ICON = os.path.join(ROOT, "kicad_plugin", "pcm", "resources", "icon.png")
PLUGIN_SRC = os.path.join(ROOT, "kicad_plugin", "hyperdrc")

PCM_SCHEMA_V2 = "https://go.kicad.org/pcm/schemas/v2"

PLUGIN_MODULES = (
    "__init__.py",
    "action.py",
    "background.py",
    "findings.py",
    "ipc_action.py",
    "serve_client.py",
)

PLATFORM_BINARIES = {
    "windows-x86_64": "bin/windows-x86_64/hyperdrc.exe",
    "linux-x86_64": "bin/linux-x86_64/hyperdrc",
    "macos-arm64": "bin/macos-arm64/hyperdrc",
    "macos-x86_64": "bin/macos-x86_64/hyperdrc",
}
REQUIRED_BINARIES = {k: "plugins/" + v for k, v in PLATFORM_BINARIES.items()}
IPC_REQUIRED_BINARIES = {k: "plugins/hyperdrc/" + v for k, v in PLATFORM_BINARIES.items()}

PLATFORM_OS_GROUP = {
    "windows": ("windows-x86_64",),
    "linux": ("linux-x86_64",),
    "macos": ("macos-arm64", "macos-x86_64"),
}
PLATFORM_SIMULATED_HOSTS = {
    "windows-x86_64": ("win32", "AMD64"),
    "linux-x86_64": ("linux", "x86_64"),
    "macos-arm64": ("darwin", "arm64"),
    "macos-x86_64": ("darwin", "x86_64"),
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
RE_LICENSE = re.compile(r"^[A-Za-z0-9.+_-]+$")
RE_SHA256 = re.compile(r"^[a-f0-9]{64}$")
RE_URL = re.compile(r"^(https?://[^\s/$.?#].\S*)|(file://([a-zA-Z]:|/)[^\x00]+)$")
VALID_STATUSES = frozenset({"stable", "testing", "development", "deprecated"})
VALID_RUNTIMES = frozenset({"swig", "ipc"})
VALID_PLATFORMS = frozenset({"windows", "macos", "linux"})

ALLOWED_ROOT_KEYS = frozenset({
    "$schema", "name", "description", "description_full", "identifier",
    "type", "author", "maintainer", "category", "license", "resources",
    "tags", "keep_on_update", "versions",
})
ALLOWED_CONTACT_KEYS = frozenset({"name", "contact"})
ALLOWED_VERSION_KEYS = frozenset({
    "version", "version_epoch", "download_url", "download_sha256",
    "download_size", "install_size", "status", "platforms", "runtime",
    "kicad_version", "kicad_version_max", "keep_on_update",
})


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


def parse_version_tuple(text):
    """Parse a dot-separated numeric version like '9.0' or '10.0.9' into a 3-tuple."""
    parts = [int(p) for p in text.split(".")]
    while len(parts) < 3:
        parts.append(0)
    return tuple(parts[:3])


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
    """Check the icon's PNG framing, chunk order, dimensions and CRCs."""
    if len(data) < 33 or data[:8] != b"\x89PNG\r\n\x1a\n":
        return ["resources/icon.png is not a valid PNG file"]
    pos = 8
    image_bytes = 0
    seen_palette = seen_idat = ended_idat = False
    while pos + 12 <= len(data):
        length, tag = struct.unpack_from(">I4s", data, pos)
        end = pos + 8 + length
        if length > 0x7FFFFFFF or end + 4 > len(data):
            return ["resources/icon.png has invalid chunk length"]
        if not tag.isalpha() or not tag[2:3].isupper():
            return ["resources/icon.png has invalid chunk type"]
        if zlib.crc32(data[pos + 4:end]) != struct.unpack_from(">I", data, end)[0]:
            return ["resources/icon.png has bad %s CRC" % tag.decode("ascii")]
        if pos == 8:
            if tag != b"IHDR" or length != 13:
                return ["resources/icon.png has invalid IHDR chunk"]
            width, height = struct.unpack_from(">II", data, pos + 8)
            if (width, height) != (64, 64):
                return ["resources/icon.png must be 64x64 (got %dx%d)" % (width, height)]
        elif tag == b"IDAT":
            if ended_idat:
                return ["resources/icon.png has nonconsecutive IDAT chunks"]
            seen_idat = True
            image_bytes += length
        elif tag == b"IEND":
            if not image_bytes or length or end + 4 != len(data):
                return ["resources/icon.png lacks image data or has invalid IEND"]
            return []
        elif tag == b"PLTE":
            if seen_palette or seen_idat or not 0 < length <= 768 or length % 3:
                return ["resources/icon.png has invalid PLTE chunk"]
            seen_palette = True
        elif tag[:1].isupper():
            return ["resources/icon.png has unexpected %s chunk" % tag.decode("ascii")]
        else:
            ended_idat = seen_idat
        pos = end + 4
    return ["resources/icon.png has missing or truncated IEND"]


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


def validate_binary_header(plat, head, reader=None, file_size=None):
    """Verify the executable header strictly matches the declared OS and 64-bit architecture."""
    if plat == "windows-x86_64":
        if len(head) >= 64 and head[:2] == b"MZ":
            pe_off = struct.unpack_from("<I", head, 0x3C)[0]
            if pe_off + 26 <= len(head) and head[pe_off:pe_off + 4] == b"PE\0\0":
                mach = struct.unpack_from("<H", head, pe_off + 4)[0]
                chars = struct.unpack_from("<H", head, pe_off + 22)[0]
                opt_magic = struct.unpack_from("<H", head, pe_off + 24)[0]
                if mach == 0x8664 and (chars & 0x0002) and not (chars & 0x2000) and opt_magic == 0x020B:
                    return []
        return ["windows-x86_64 binary is not a valid PE32+ x86-64 executable"]
    if plat == "linux-x86_64":
        if _is_elf64_x86_64_executable(head, reader=reader, file_size=file_size):
            return []
        return ["linux-x86_64 binary is not a valid 64-bit ELF x86-64 executable"]
    if plat in ("macos-arm64", "macos-x86_64"):
        if plat in macho_platforms(head, reader, file_size):
            return []
        return ["%s binary is not a valid 64-bit Mach-O executable for %s" % (plat, plat)]
    return ["unknown platform: %s" % plat]


def _check_contact(obj, field):
    errors = []
    if not isinstance(obj, dict):
        return ["metadata.%s must be an object" % field]
    extra = sorted(set(obj) - ALLOWED_CONTACT_KEYS)
    if extra:
        errors.append("metadata.%s has unknown field(s): %s" % (field, ", ".join(extra)))
    name = obj.get("name")
    if not isinstance(name, str) or not name.strip() or len(name) > 500:
        errors.append("metadata.%s.name must be a non-empty string (<= 500 chars)" % field)
    contact = obj.get("contact")
    if not isinstance(contact, dict) or not contact:
        errors.append("metadata.%s.contact must be a non-empty object" % field)
    else:
        for k, v in contact.items():
            if not isinstance(k, str) or not RE_CONTACT_KEY.match(k):
                errors.append("metadata.%s.contact has invalid key: %r" % (field, k))
            if not isinstance(v, str) or not v.strip() or len(v) > 500:
                errors.append("metadata.%s.contact[%r] must be a non-empty string (<= 500 chars)" % (field, k))
    return errors


def _check_keep_on_update(val, field):
    if not isinstance(val, list) or not val:
        return ["%s must be a non-empty list of unique regex strings" % field]
    errors = []
    seen = set()
    for item in val:
        if not isinstance(item, str) or not item:
            errors.append("%s contains an invalid entry: %r" % (field, item))
            continue
        if item in seen:
            errors.append("%s contains duplicate entry: %r" % (field, item))
            continue
        seen.add(item)
        try:
            re.compile(item)
        except (re.error, OverflowError) as exc:
            errors.append("%s contains invalid regex %r: %s" % (field, item, exc))
    return errors


def _check_nonneg_int(val):
    return isinstance(val, int) and not isinstance(val, bool) and val >= 0


def _check_pos_int(val):
    return isinstance(val, int) and not isinstance(val, bool) and val > 0


def validate_metadata(meta, *, archive_path=None, install_size=None):
    """Validate metadata.json against KiCad 10.0.9 pcm.v2.schema.json and strict install rules."""
    if not isinstance(meta, dict):
        return ["metadata.json root must be a JSON object"]
    errors = []
    extra_root = sorted(set(meta) - ALLOWED_ROOT_KEYS)
    if extra_root:
        errors.append("metadata.json has unknown field(s): %s" % ", ".join(extra_root))

    required = (
        "$schema", "name", "description", "description_full", "identifier",
        "type", "author", "license", "resources", "versions",
    )
    for key in required:
        if key not in meta:
            errors.append("metadata.json missing required field: %s" % key)
    if any(k not in meta for k in required):
        return errors

    if meta["$schema"] != PCM_SCHEMA_V2:
        errors.append("metadata.$schema must be %r (got %r)" % (PCM_SCHEMA_V2, meta["$schema"]))

    for key, limit in (("name", 200), ("description", 500), ("description_full", 5000)):
        val = meta[key]
        if not isinstance(val, str) or not val.strip() or len(val) > limit:
            errors.append("metadata.%s must be a non-empty string (<= %d chars)" % (key, limit))

    if not isinstance(meta["identifier"], str) or not RE_IDENTIFIER.match(meta["identifier"]):
        errors.append("metadata.identifier does not match PCM identifier pattern")
    if meta["type"] != "plugin":
        errors.append("metadata.type must be 'plugin' (got %r)" % (meta["type"],))
    if not isinstance(meta["license"], str) or not RE_LICENSE.match(meta["license"]):
        errors.append("metadata.license must be a valid SPDX license identifier")

    errors.extend(_check_contact(meta["author"], "author"))
    if "maintainer" in meta:
        errors.extend(_check_contact(meta["maintainer"], "maintainer"))
    if "category" in meta and (not isinstance(meta["category"], str) or not RE_LOWER_TOKEN.match(meta["category"])):
        errors.append("metadata.category does not match PCM pattern")
    if "keep_on_update" in meta:
        errors.extend(_check_keep_on_update(meta["keep_on_update"], "metadata.keep_on_update"))

    resources = meta["resources"]
    if not isinstance(resources, dict) or not resources:
        errors.append("metadata.resources must be a non-empty object")
    else:
        for k, v in resources.items():
            if not isinstance(k, str) or not RE_RESOURCE_KEY.match(k):
                errors.append("metadata.resources has invalid key: %r" % (k,))
            if not isinstance(v, str) or len(v) > 500 or not RE_URL.match(v):
                errors.append("metadata.resources[%r] must be a valid URL (<= 500 chars)" % (k,))

    if "tags" in meta:
        tags = meta["tags"]
        if not isinstance(tags, list) or not tags:
            errors.append("metadata.tags must be a non-empty list of unique strings")
        elif any(not isinstance(t, str) or not RE_LOWER_TOKEN.match(t) for t in tags):
            errors.append("metadata.tags contains an invalid tag")
        elif len(set(tags)) != len(tags):
            errors.append("metadata.tags must be a non-empty list of unique strings")

    versions = meta["versions"]
    if not isinstance(versions, list) or len(versions) != 1:
        errors.append("metadata.versions must contain exactly 1 version entry")
        return errors

    ver = versions[0]
    if not isinstance(ver, dict):
        errors.append("metadata.versions[0] must be an object")
        return errors

    extra_ver = sorted(set(ver) - ALLOWED_VERSION_KEYS)
    if extra_ver:
        errors.append("metadata.versions[0] has unknown field(s): %s" % ", ".join(extra_ver))

    if not isinstance(ver.get("version"), str) or not RE_VERSION.match(ver["version"]):
        errors.append("metadata.versions[0].version is missing or invalid")
    status = ver.get("status")
    if not isinstance(status, str) or status not in VALID_STATUSES:
        errors.append("metadata.versions[0].status is missing or invalid")

    runtime = ver.get("runtime")
    runtime_ok = isinstance(runtime, str) and runtime in VALID_RUNTIMES
    if not runtime_ok:
        errors.append("metadata.versions[0].runtime is required and must be 'swig' or 'ipc'")

    kver = ver.get("kicad_version")
    kver_ok = isinstance(kver, str) and bool(RE_KICAD_VER.match(kver))
    if not kver_ok:
        errors.append("metadata.versions[0].kicad_version is missing or invalid")
    else:
        eff_runtime = runtime if runtime_ok else "swig"
        min_kver = (10, 0, 0) if eff_runtime == "ipc" else (9, 0, 0)
        if parse_version_tuple(kver) < min_kver:
            errors.append("metadata.versions[0].kicad_version %s is below minimum %d.%d for %s runtime" % (
                kver, min_kver[0], min_kver[1], eff_runtime))

    if "kicad_version_max" in ver:
        kmax = ver["kicad_version_max"]
        if not isinstance(kmax, str) or not RE_KICAD_VER.match(kmax):
            errors.append("metadata.versions[0].kicad_version_max is invalid")
        elif kver_ok and parse_version_tuple(kmax) < parse_version_tuple(kver):
            errors.append("metadata.versions[0].kicad_version_max (%s) is lower than kicad_version (%s)" % (
                kmax, kver))

    plats = ver.get("platforms")
    if (not isinstance(plats, list) or not plats
            or any(not isinstance(p, str) or p not in VALID_PLATFORMS for p in plats)
            or len(set(plats)) != len(plats)):
        errors.append("metadata.versions[0].platforms is required and must be a unique subset of windows/macos/linux")

    if "keep_on_update" in ver:
        errors.extend(_check_keep_on_update(ver["keep_on_update"], "metadata.versions[0].keep_on_update"))

    if "download_sha256" in ver:
        if not isinstance(ver["download_sha256"], str) or not RE_SHA256.match(ver["download_sha256"]):
            errors.append("metadata.versions[0].download_sha256 is invalid")
        elif archive_path is not None:
            actual_sha = sha256_file(archive_path)
            if ver["download_sha256"] != actual_sha:
                errors.append("metadata.versions[0].download_sha256 (%s) does not match archive (%s)" % (
                    ver["download_sha256"], actual_sha))

    if "download_url" in ver and (not isinstance(ver["download_url"], str) or not RE_URL.match(ver["download_url"])):
        errors.append("metadata.versions[0].download_url is invalid")

    if "version_epoch" in ver and not _check_nonneg_int(ver["version_epoch"]):
        errors.append("metadata.versions[0].version_epoch must be a non-negative integer")

    if "download_size" in ver:
        if not _check_pos_int(ver["download_size"]):
            errors.append("metadata.versions[0].download_size must be a positive integer")
        elif archive_path is not None:
            actual_dl = os.path.getsize(archive_path)
            if ver["download_size"] != actual_dl:
                errors.append("metadata.versions[0].download_size (%d) does not match archive size (%d)" % (
                    ver["download_size"], actual_dl))

    if "install_size" in ver:
        if not _check_pos_int(ver["install_size"]):
            errors.append("metadata.versions[0].install_size must be a positive integer")
        elif install_size is not None and ver["install_size"] != install_size:
            errors.append("metadata.versions[0].install_size (%d) does not match extracted size (%d)" % (
                ver["install_size"], install_size))

    return errors


def expected_binaries_for(runtime, platforms):
    """Return {platform_arch: archive_rel_path} required for the declared runtime and OS platforms."""
    table = IPC_REQUIRED_BINARIES if runtime == "ipc" else REQUIRED_BINARIES
    out = {}
    for os_name in platforms:
        for plat_arch in PLATFORM_OS_GROUP.get(os_name, ()):
            out[plat_arch] = table[plat_arch]
    return out


def validate_archive_layout(runtime, platforms, files_by_name, zf=None):
    """Enforce strict SWIG vs IPC layout consistency and reject unexpected files."""
    errors = []
    expected_bins = expected_binaries_for(runtime, platforms)
    if runtime == "swig":
        required = {
            "metadata.json",
            "resources/icon.png",
            "plugins/LICENSE",
            "plugins/NOTICE",
            *("plugins/" + m for m in PLUGIN_MODULES),
            *expected_bins.values(),
        }
        forbidden_hint = ("plugins/plugin.json", "plugins/toolbar.py", "plugins/requirements.txt")
        for bad in forbidden_hint:
            if bad in files_by_name:
                errors.append("SWIG PCM package must not contain IPC file: %s" % bad)
    else:
        required = {
            "metadata.json",
            "resources/icon.png",
            "plugins/plugin.json",
            "plugins/toolbar.py",
            "plugins/requirements.txt",
            "plugins/hyperdrc.png",
            "plugins/LICENSE",
            "plugins/NOTICE",
            *("plugins/hyperdrc/" + m for m in PLUGIN_MODULES),
            *expected_bins.values(),
        }
        for mod in PLUGIN_MODULES:
            flat = "plugins/" + mod
            if flat in files_by_name:
                errors.append("IPC PCM package must not place %s at plugins/ root (use plugins/hyperdrc/)" % mod)

    for req in sorted(required):
        info = files_by_name.get(req)
        if info is None:
            errors.append("missing required %s PCM file: %s" % (runtime, req))
        elif info.file_size <= 0:
            errors.append("required PCM file is empty: %s" % req)

    unexpected = sorted(set(files_by_name) - required)
    for extra in unexpected:
        if extra not in ("plugins/plugin.json", "plugins/toolbar.py", "plugins/requirements.txt"):
            errors.append("unexpected file in %s PCM archive: %s" % (runtime, extra))

    if runtime == "ipc" and zf is not None and "plugins/plugin.json" in files_by_name:
        try:
            manifest = json.loads(zf.read(files_by_name["plugins/plugin.json"]).decode("utf-8"))
        except (UnicodeDecodeError, ValueError) as exc:
            errors.append("invalid plugins/plugin.json: %s" % exc)
        else:
            if not isinstance(manifest, dict) or not isinstance(manifest.get("actions"), list) or not manifest["actions"]:
                errors.append("plugins/plugin.json must define a non-empty actions list")
            else:
                for act in manifest["actions"]:
                    entry = act.get("entrypoint") if isinstance(act, dict) else None
                    if not isinstance(entry, str) or ("plugins/" + entry) not in files_by_name:
                        errors.append("plugins/plugin.json action entrypoint missing from archive: %r" % (entry,))

    return expected_bins, errors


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
    """Verify archive_path matches the SHA-256 digest and optional filename in sha_path."""
    if not os.path.isfile(sha_path):
        return ["SHA-256 file not found: %s" % sha_path]
    try:
        with open(sha_path, encoding="utf-8") as f:
            text = f.read().strip()
    except (OSError, UnicodeDecodeError) as exc:
        return ["cannot read SHA-256 file %s: %s" % (sha_path, exc)]
    parts = text.split(None, 1)
    if not parts or not RE_SHA256.match(parts[0].lower()):
        return ["invalid SHA-256 file format: %s" % sha_path]
    if len(parts) == 2:
        listed = parts[1].strip().lstrip("*")
        if os.path.basename(listed) != os.path.basename(archive_path):
            return ["SHA-256 filename mismatch: expected %s, got %s" % (
                os.path.basename(archive_path), listed)]
    want = parts[0].lower()
    got = sha256_file(archive_path)
    if got != want:
        return ["SHA-256 mismatch: expected %s, got %s" % (want, got)]
    return []


def verify_plugin_package(extract_dir, runtime, expected_bins):
    """Import the extracted #45 plugin as a real Python package and verify host binary lookup.

    Mirrors KiCad PCM's package loader (importing `plugins/` as a package for SWIG, or
    `plugins/hyperdrc/` as `hyperdrc` for IPC), verifies every module imports cleanly without
    KiCad, checks `find_checker` resolves the right binary for every declared platform-arch,
    and confirms `find_checker` returns None on unsupported hosts.
    """
    pkg_dir = os.path.join(extract_dir, "plugins", "hyperdrc") if runtime == "ipc" else os.path.join(extract_dir, "plugins")
    pkg_name = "_hyperdrc_pcm_pkg"
    init_path = os.path.join(pkg_dir, "__init__.py")
    spec = importlib.util.spec_from_file_location(
        pkg_name, init_path, submodule_search_locations=[pkg_dir],
    )
    if spec is None or spec.loader is None:
        return ["cannot create package spec for %s" % init_path]

    saved_mods = {
        k: sys.modules.get(k)
        for k in ("pcbnew", "wx", pkg_name)
    }
    for k in list(sys.modules):
        if k.startswith(pkg_name + "."):
            saved_mods[k] = sys.modules[k]
            sys.modules.pop(k, None)

    sys.modules["pcbnew"] = None
    sys.modules["wx"] = None
    pkg_mod = importlib.util.module_from_spec(spec)
    sys.modules[pkg_name] = pkg_mod
    errors = []
    try:
        importlib.invalidate_caches()
        spec.loader.exec_module(pkg_mod)
        loaded = {}
        for mod_file in PLUGIN_MODULES:
            if mod_file == "__init__.py":
                continue
            mod_name = mod_file[:-3]
            loaded[mod_name] = importlib.import_module(pkg_name + "." + mod_name)

        action_mod = loaded["action"]
        findings_mod = loaded["findings"]
        for name, fn in (("action.find_checker", getattr(action_mod, "find_checker", None)),
                         ("findings.find_checker", getattr(findings_mod, "find_checker", None))):
            if not callable(fn):
                errors.append("extracted plugin missing %s" % name)
                continue
            for plat_arch, rel in sorted(expected_bins.items()):
                sim_plat, sim_mach = PLATFORM_SIMULATED_HOSTS[plat_arch]
                want = os.path.abspath(os.path.join(extract_dir, *rel.split("/")))
                got = fn(env={}, here=pkg_dir, which=lambda _: None,
                         sys_platform=sim_plat, machine=sim_mach)
                if got != want:
                    errors.append("%s selected %r instead of %r for %s" % (name, got, want, plat_arch))
            # Unsupported host must not resolve any bundled binary.
            for bad_plat, bad_mach in (("linux", "aarch64"), ("freebsd14", "amd64")):
                got_bad = fn(env={}, here=pkg_dir, which=lambda _: None,
                             sys_platform=bad_plat, machine=bad_mach)
                if got_bad is not None:
                    errors.append("%s selected %r on unsupported host (%s/%s)" % (
                        name, got_bad, bad_plat, bad_mach))
    except Exception as exc:
        errors.append("failed to import extracted plugin package: %s: %s" % (type(exc).__name__, exc))
    finally:
        for k in list(sys.modules):
            if k == pkg_name or k.startswith(pkg_name + "."):
                sys.modules.pop(k, None)
        for k, v in saved_mods.items():
            if v is None:
                sys.modules.pop(k, None)
            else:
                sys.modules[k] = v
    return errors


def _is_excluded_violation(v):
    """Return True if a report violation entry is excluded by rule severity or project exclusions."""
    if v.get("excluded") is True:
        return True
    sev = v.get("severity")
    return isinstance(sev, str) and sev.lower() == "exclusion"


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


def run_host_binary(bin_path, board_path, tmp_dir, expect_exit=None, min_violations=0,
                    timeout=60.0, run=subprocess.run):
    """Run the extracted host binary on a fixture board and validate the JSON report."""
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
    try:
        proc = run([bin_path, "--input", board_path, "--report", report_path, "-q"],
                   capture_output=True, text=True, timeout=timeout)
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


def check_pcm(zip_path, *, board=DEFAULT_BOARD, sha256_path=None, expect_exit=None,
              min_violations=0, inspect_only=False, timeout=60.0, host=None,
              run=subprocess.run):
    """Inspect a KiCad PCM ZIP archive and run its host binary (failing closed on unsupported hosts)."""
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

        meta = None
        actual_install_size = sum(info.file_size for info in files_by_name.values())
        if "metadata.json" not in files_by_name:
            result["errors"].append("missing required PCM file: metadata.json")
        else:
            try:
                meta = json.loads(zf.read(files_by_name["metadata.json"]).decode("utf-8"))
            except (UnicodeDecodeError, ValueError) as exc:
                result["errors"].append("invalid metadata.json: %s" % exc)
            else:
                result["errors"].extend(
                    validate_metadata(meta, archive_path=zip_path, install_size=actual_install_size)
                )

        if "resources/icon.png" not in files_by_name:
            result["errors"].append("missing required PCM file: resources/icon.png")
        else:
            result["errors"].extend(validate_png_64x64(zf.read(files_by_name["resources/icon.png"])))

        if result["errors"] or meta is None:
            return result

        ver_entry = meta["versions"][0]
        runtime = ver_entry["runtime"]
        platforms = ver_entry["platforms"]
        expected_bins, layout_errors = validate_archive_layout(runtime, platforms, files_by_name, zf=zf)
        result["errors"].extend(layout_errors)

        for plat, bin_rel in sorted(expected_bins.items()):
            info = files_by_name.get(bin_rel)
            if info is None:
                continue
            if plat in POSIX_PLATFORMS:
                mode = info.external_attr >> 16
                if not (mode & stat.S_IXUSR):
                    result["errors"].append("POSIX binary %s lacks execute bit (mode %#o)" % (bin_rel, mode))
            with zf.open(info, "r") as bf:
                head = bf.read(4096)

                def _reader(off, sz, stream=bf):
                    stream.seek(off)
                    return stream.read(sz)

                result["errors"].extend(validate_binary_header(plat, head, reader=_reader, file_size=info.file_size))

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

            # Always verify real Python package import and multi-platform binary lookup.
            result["errors"].extend(verify_plugin_package(extract_dir, runtime, expected_bins))
            if result["errors"]:
                return result

            if inspect_only:
                result["ok"] = True
                result["summary"] = "%s (%s, inspected; skipped run: inspect-only)" % (
                    os.path.basename(zip_path), runtime,
                )
                return result

            if cur_host not in expected_bins:
                result["errors"].append(
                    "unsupported host platform %r for archive platforms %s: cannot execute host binary "
                    "(use --inspect-only for static validation)" % (cur_host, ", ".join(sorted(expected_bins)))
                )
                return result

            bin_path = os.path.join(extract_dir, *expected_bins[cur_host].split("/"))
            run_errors, data = run_host_binary(
                bin_path, board, tmp_dir,
                expect_exit=expect_exit, min_violations=min_violations,
                timeout=timeout, run=run,
            )
            result["ran"] = True
            result["errors"].extend(run_errors)
            if not run_errors and data["hyperdrc_version"] != ver_entry["version"]:
                result["errors"].append(
                    "checker version (%s) does not match PCM metadata (%s)" % (
                        data["hyperdrc_version"], ver_entry["version"])
                )
            if not result["errors"]:
                result["ok"] = True
                active_n = sum(1 for v in data["violations"] if not _is_excluded_violation(v))
                excl_n = len(data["violations"]) - active_n
                vtext = "%d violations (%d excluded)" % (active_n, excl_n) if excl_n else "%d violations" % active_n
                result["summary"] = "%s (%s/%s, ran on %s, %s, version %s)" % (
                    os.path.basename(zip_path), runtime, cur_host, os.path.basename(board),
                    vtext, data["hyperdrc_version"],
                )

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
    """Build a multi-platform SWIG KiCad PCM ZIP archive and optional .sha256 sidecar."""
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
    if meta["versions"][0].get("runtime") != "swig":
        raise ValueError("build_pcm_archive only builds SWIG PCM packages (got runtime=%r)" % (
            meta["versions"][0].get("runtime"),))

    # Validate binary files and executable headers before packing.
    bin_payloads = {}
    for plat in sorted(REQUIRED_BINARIES):
        src = binaries[plat]
        with open(src, "rb") as f:
            payload = f.read()
        hdr_errors = validate_binary_header(plat, payload, file_size=len(payload))
        if hdr_errors:
            raise ValueError("invalid binary for %s (%s): %s" % (plat, src, "; ".join(hdr_errors)))
        bin_payloads[plat] = payload

    # Gather all static files and verify all #45 plugin modules are present.
    entries = []
    with open(icon, "rb") as f:
        entries.append(("resources/icon.png", f.read(), 0o644))
    for doc in ("LICENSE", "NOTICE"):
        with open(os.path.join(repo_root, doc), "rb") as f:
            entries.append(("plugins/" + doc, f.read(), 0o644))
    for mod in PLUGIN_MODULES:
        mod_path = os.path.join(plugin_dir, mod)
        if not os.path.isfile(mod_path):
            raise ValueError("missing required plugin module: %s" % mod_path)
        with open(mod_path, "rb") as f:
            entries.append(("plugins/" + mod, f.read(), 0o644))
    for plat in sorted(REQUIRED_BINARIES):
        mode = 0o755 if plat in POSIX_PLATFORMS else 0o644
        entries.append((REQUIRED_BINARIES[plat], bin_payloads[plat], mode))

    # Compute exact install_size (fixed point including metadata.json).
    other_bytes = sum(len(payload) for _, payload, _ in entries)
    meta_bytes = b""
    install_size = other_bytes
    for _ in range(4):
        meta["versions"][0]["install_size"] = install_size
        meta_bytes = (json.dumps(meta, indent=4) + "\n").encode("utf-8")
        new_size = other_bytes + len(meta_bytes)
        if new_size == install_size:
            break
        install_size = new_size

    meta_errors = validate_metadata(meta, install_size=install_size)
    if meta_errors:
        raise ValueError("invalid generated metadata.json: %s" % "; ".join(meta_errors))

    os.makedirs(os.path.dirname(os.path.abspath(out_zip)), exist_ok=True)

    def add_bytes(zf, arcname, payload, mode):
        info = zipfile.ZipInfo(arcname)
        info.compress_type = zipfile.ZIP_DEFLATED
        info.external_attr = (stat.S_IFREG | mode) << 16
        zf.writestr(info, payload)

    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        add_bytes(zf, "metadata.json", meta_bytes, 0o644)
        for arcname, payload, mode in entries:
            add_bytes(zf, arcname, payload, mode)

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
    ap.add_argument("--version", default="0.2.0", help="package version or tag when using --build")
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
