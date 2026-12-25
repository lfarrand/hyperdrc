# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""The action plugin: save a copy of the open board, check it with hyperdrc against the
project's rules, and list what it found.

The board in the editor and the file on disk are left alone: the check runs on a temporary
copy, so unsaved edits are checked too. The logic that doesn't need KiCad lives in plain
functions so it can be tested without it.
"""
import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.realpath(__file__))  # realpath: works when the plugin folder is a symlink
EXE = "hyperdrc.exe" if os.name == "nt" else "hyperdrc"
MAX_LISTED = 40


def host_platform_dir(sys_platform=None, machine=None):
    """Return the PCM bin subdirectory for the host OS and CPU architecture, or None."""
    plat = (sys.platform if sys_platform is None else sys_platform).lower()
    arch = (platform.machine() if machine is None else machine).lower()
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


def find_checker(env=None, here=HERE, which=shutil.which, sys_platform=None, machine=None):
    """Find the hyperdrc binary: $HYPERDRC, then PCM bin/<platform-arch>/, then bin/,
    then a build/ folder in a source checkout, then PATH. None if not found."""
    env = os.environ if env is None else env
    plat = (sys.platform if sys_platform is None else sys_platform).lower()
    exe = "hyperdrc.exe" if plat in ("win32", "cygwin", "msys") else "hyperdrc"
    plat_dir = host_platform_dir(sys_platform=sys_platform, machine=machine)
    cands = [env.get("HYPERDRC", "")]
    if plat_dir:
        cands.append(os.path.join(here, "bin", plat_dir, exe))
    cands.extend([
        os.path.join(here, "bin", exe),
        os.path.join(here, "..", "..", "build", exe),
        os.path.join(here, "..", "..", "build", "Release", exe),
    ])
    for c in cands:
        if c and os.path.isfile(c) and (plat in ("win32", "cygwin", "msys") or os.access(c, os.X_OK)):
            return os.path.abspath(c)
    return which("hyperdrc")


def command(binary, board, project, report):
    """The hyperdrc command line for a board copy, its project (or None) and a report path."""
    cmd = [binary, "--input", board, "--report", report, "-q"]
    if project and os.path.exists(project):
        cmd += ["--project", project]
    return cmd


def run_check(binary, board, project, run=subprocess.run):
    """Run hyperdrc and return its parsed report. Raises RuntimeError on failure."""
    tmp = tempfile.mkdtemp(prefix="hyperdrc-")
    try:
        report = os.path.join(tmp, "report.json")
        p = run(command(binary, board, project, report), capture_output=True, text=True)
        if p.returncode not in (0, 2, 3) or not os.path.exists(report):
            raise RuntimeError((p.stderr or p.stdout or "hyperdrc failed (exit %d)" % p.returncode).strip())
        with open(report, encoding="utf-8") as f:
            return json.load(f)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def summary(report, limit=MAX_LISTED):
    """Human summary of a hyperdrc report."""
    v = report.get("violations", [])
    counts = report.get("counts", {})
    head = "%d violation%s" % (len(v), "" if len(v) == 1 else "s")
    if counts:
        head += " (" + ", ".join("%s: %d" % kv for kv in sorted(counts.items())) + ")"
    lines = [head + " in %.3f s." % report.get("seconds", 0.0)]
    for item in v[:limit]:
        lines.append("  " + item.get("description", item.get("type", "?")))
    if len(v) > limit:
        lines.append("  ... and %d more (see the JSON report)" % (len(v) - limit))
    stats = report.get("stats", {})
    unchecked = []
    if stats.get("footprints_not_checked"):  # reports from HyperDRC 0.1
        unchecked.append("%d footprints (pads)" % stats["footprints_not_checked"])
    if stats.get("pads_not_checked"):  # reports from before pads were checked
        unchecked.append("%d pads" % stats["pads_not_checked"])
    if stats.get("zones_not_checked"):
        unchecked.append("%d zones (not filled)" % stats["zones_not_checked"])
    if stats.get("track_joints_unchecked"):
        unchecked.append("%d track joint(s)" % stats["track_joints_unchecked"])
    if stats.get("track_lengths_unchecked"):
        unchecked.append("%d track length(s)" % stats["track_lengths_unchecked"])
    if unchecked:
        lines.append("")
        lines.append("Not checked yet: %s. Run KiCad's DRC for those." % ", ".join(unchecked))
    notes = [n for n in report.get("notes", []) if "custom rules" in n or "no project" in n]
    if notes:
        lines.append("")
        lines.extend(notes)
    return "\n".join(lines)


try:
    import pcbnew  # noqa: E402
    import wx  # noqa: E402

    class HyperDrcAction(pcbnew.ActionPlugin):
        def defaults(self):
            self.name = "HyperDRC"
            self.category = "Design rules"
            self.description = "Fast design rule check of tracks, vias and the board outline"
            self.show_toolbar_button = True

        def Run(self):
            board = pcbnew.GetBoard()
            binary = find_checker()
            if not binary:
                wx.MessageBox("hyperdrc binary not found. Put it in the plugin's bin folder, on the PATH, "
                              "or set HYPERDRC.", "HyperDRC", wx.OK | wx.ICON_ERROR)
                return
            src = board.GetFileName()
            project = os.path.splitext(src)[0] + ".kicad_pro" if src else None
            tmp = tempfile.mkdtemp(prefix="hyperdrc-board-")
            try:
                copy = os.path.join(tmp, os.path.basename(src) if src else "board.kicad_pcb")
                if pcbnew.SaveBoard(copy, board) is False:
                    raise RuntimeError("KiCad could not save the board copy")
                # The checker looks for the rules beside its input, even with --project.
                if src:
                    rules = os.path.splitext(src)[0] + ".kicad_dru"
                    try:
                        os.lstat(rules)
                    except FileNotFoundError:
                        pass  # A board can have no custom rules.
                    else:
                        shutil.copyfile(rules, os.path.splitext(copy)[0] + ".kicad_dru")
                report = run_check(binary, copy, project)
            except Exception as e:  # show it, never crash the editor
                wx.MessageBox("HyperDRC failed: %s" % e, "HyperDRC", wx.OK | wx.ICON_ERROR)
                return
            finally:
                shutil.rmtree(tmp, ignore_errors=True)
            wx.MessageBox(summary(report), "HyperDRC", wx.OK | wx.ICON_INFORMATION)

except ImportError:  # outside KiCad (tests): the helpers above still work
    pass
