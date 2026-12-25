#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Verify HyperDRC release ZIP archives.

  python3 tools/check_release_zip.py [--board BOARD] [--inspect-only | --run] ZIP [ZIP ...]

Checks each release ZIP archive for structure, safety (no Zip Slip, no symlinks, no junk
files), required files, and POSIX executable permissions. Extracts each archive to a
temporary directory, syntax-checks plugin Python files, and runs the extracted `hyperdrc`
binary on a fixture board when the archive matches the host platform (or when `--run` is
given). Exit codes: 0 when all archives pass, 1 when a check fails, 2 on bad arguments.
"""
import argparse
import json
import os
import stat
import subprocess
import sys
import tempfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BOARD = os.path.join(ROOT, "tests", "kicad", "pad_rules.kicad_pcb")

JUNK_NAMES = frozenset({"__MACOSX", "__pycache__", ".DS_Store", "Thumbs.db"})
JUNK_SUFFIXES = (".pyc", ".pyo", ".tmp", ".bak", ".orig")
DOC_FILES = frozenset({"LICENSE", "NOTICE"})
DOC_SUFFIXES = (".md", ".txt")


def host_platform(sys_platform=None):
    """Return the normalized host platform name."""
    p = (sys.platform if sys_platform is None else sys_platform).lower()
    if p.startswith("linux"):
        return "linux"
    if p == "darwin":
        return "macos"
    if p in ("win32", "cygwin", "msys"):
        return "windows"
    return "unknown"


def detect_kind(zip_path, names, kind="auto"):
    """Return 'cli' or 'plugin' from the option, file name, or archive entries."""
    if kind != "auto":
        return kind
    base = os.path.basename(zip_path).lower()
    if "kicad-plugin" in base or "hyperdrc/action.py" in names:
        return "plugin"
    return "cli"


def detect_platform(zip_path, names, platform="auto"):
    """Return the target platform ('linux', 'windows', 'macos', or 'posix')."""
    if platform != "auto":
        return platform
    base = os.path.basename(zip_path).lower()
    if "windows" in base or "-win" in base:
        return "windows"
    if "linux" in base:
        return "linux"
    if "macos" in base or "darwin" in base or "osx" in base:
        return "macos"
    if any(name.endswith("hyperdrc.exe") for name in names):
        return "windows"
    return "posix"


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


def validate_archive_layout(kind, platform, files_by_name):
    """Validate required files, allowed layout, and POSIX execute bits."""
    exe = "hyperdrc.exe" if platform == "windows" else "hyperdrc"
    binary_path = exe if kind == "cli" else "hyperdrc/bin/" + exe
    if kind == "cli":
        required = (binary_path, "LICENSE", "NOTICE", "README.md")
    else:
        required = (binary_path, "LICENSE", "NOTICE", "hyperdrc/__init__.py", "hyperdrc/action.py")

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
            if len(parts) == 2 and parts[0] == "hyperdrc" and parts[1].endswith(".py"):
                continue
        errors.append("unexpected file in %s archive: %s" % (kind, name))

    bin_info = files_by_name.get(binary_path)
    if bin_info is not None and platform != "windows":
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


def check_plugin_sources(extract_dir, files_by_name):
    """Compile each extracted Python source file to verify syntax."""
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
    return errors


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
        isinstance(v, int) and not isinstance(v, bool) and v >= 0 for v in counts.values()
    )
    if not counts_ok:
        errors.append("missing or invalid counts")
    if not isinstance(violations, list):
        errors.append("missing or invalid violations")
    else:
        if counts_ok and sum(counts.values()) != len(violations):
            errors.append("counts sum (%d) does not match violations (%d)" % (
                sum(counts.values()), len(violations)))
        if rc == 0 and violations:
            errors.append("exit code 0 but report has %d violations" % len(violations))
        if rc == 2 and not violations:
            errors.append("exit code 2 but report has 0 violations")
        if len(violations) < min_violations:
            errors.append("expected at least %d violations, got %d" % (min_violations, len(violations)))

    return errors, data


def run_extracted_binary(bin_path, board_path, tmp_dir, expect_exit=None, min_violations=0,
                         timeout=60.0, run=subprocess.run):
    """Run the extracted hyperdrc binary on a fixture board and check the JSON report."""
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
    cmd = [bin_path, "--input", board_path, "--report", report_path, "-q"]
    try:
        proc = run(cmd, capture_output=True, text=True, timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return ["failed to run board check: %s" % exc], None

    errors, data = validate_report(report_path, proc.returncode, expect_exit=expect_exit,
                                   min_violations=min_violations)
    if errors and proc.stderr.strip():
        errors.append("binary stderr: %s" % proc.stderr.strip())
    return errors, data


def should_execute(archive_platform, cur_host, inspect_only=False, force_run=False):
    """Decide whether to execute the extracted binary on the current host."""
    if inspect_only:
        return False
    if force_run:
        return True
    if archive_platform == cur_host:
        return True
    return archive_platform == "posix" and cur_host in ("linux", "macos")


def check_zip(zip_path, *, kind="auto", platform="auto", board=DEFAULT_BOARD,
              expect_exit=None, min_violations=0, inspect_only=False, force_run=False,
              timeout=60.0, host=None, run=subprocess.run):
    """Inspect one release ZIP archive and optionally run its binary."""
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

        binary_path, layout_errors = validate_archive_layout(det_kind, det_platform, files_by_name)
        result["binary"] = binary_path
        result["errors"].extend(layout_errors)
        if result["errors"]:
            return result

        cur_host = host_platform() if host is None else host
        will_run = should_execute(det_platform, cur_host, inspect_only=inspect_only, force_run=force_run)

        with tempfile.TemporaryDirectory(prefix="hyperdrc-zip-check-") as tmp_dir:
            extract_dir = safe_extract(zf, files_by_name, os.path.join(tmp_dir, "pkg"))
            if det_kind == "plugin":
                result["errors"].extend(check_plugin_sources(extract_dir, files_by_name))
            if result["errors"]:
                return result

            if will_run:
                extracted_bin = os.path.join(extract_dir, *binary_path.split("/"))
                run_errors, data = run_extracted_binary(
                    extracted_bin, board, tmp_dir,
                    expect_exit=expect_exit, min_violations=min_violations,
                    timeout=timeout, run=run,
                )
                result["ran"] = True
                result["errors"].extend(run_errors)
                if not result["errors"]:
                    result["ok"] = True
                    result["summary"] = "%s (%s/%s, ran on %s, %d violations, version %s)" % (
                        os.path.basename(zip_path), det_kind, det_platform,
                        os.path.basename(board), len(data["violations"]), data["hyperdrc_version"],
                    )
            else:
                result["ok"] = True
                reason = "inspect-only" if inspect_only else "archive %s, host %s" % (det_platform, cur_host)
                result["summary"] = "%s (%s/%s, inspected; skipped run: %s)" % (
                    os.path.basename(zip_path), det_kind, det_platform, reason,
                )

    return result


def parse_args(argv):
    """Parse command-line arguments."""
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("zips", nargs="*", help="release ZIP archive path(s)")
    ap.add_argument("--zip", dest="extra_zips", action="append", default=[],
                    help="release ZIP archive path (repeatable)")
    ap.add_argument("--kind", choices=("auto", "cli", "plugin"), default="auto",
                    help="archive kind (default: auto)")
    ap.add_argument("--platform", choices=("auto", "linux", "windows", "macos"), default="auto",
                    help="archive target platform (default: auto)")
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
                      help="always run the extracted binary, even on another platform")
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
