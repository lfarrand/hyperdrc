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
import shutil
import subprocess
import tempfile

HERE = os.path.dirname(os.path.realpath(__file__))  # realpath: works when the plugin folder is a symlink
EXE = "hyperdrc.exe" if os.name == "nt" else "hyperdrc"
MAX_LISTED = 40


def find_checker(env=None, here=HERE, which=shutil.which):
    """The hyperdrc binary: $HYPERDRC, then bin/ next to this plugin, then a build/ folder in a
    source checkout, then the PATH. None if it can't be found."""
    env = os.environ if env is None else env
    cands = [env.get("HYPERDRC", ""),
             os.path.join(here, "bin", EXE),
             os.path.join(here, "..", "..", "build", EXE),
             os.path.join(here, "..", "..", "build", "Release", EXE)]
    for c in cands:
        if c and os.path.isfile(c) and os.access(c, os.X_OK):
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
    found = report.get("violations", [])
    v = [item for item in found if not item.get("excluded")]  # excluded in KiCad: not a violation
    counts = report.get("counts", {})
    head = "%d violation%s" % (len(v), "" if len(v) == 1 else "s")
    if counts:
        head += " (" + ", ".join("%s: %d" % kv for kv in sorted(counts.items())) + ")"
    if len(found) > len(v):
        head += ", %d excluded" % (len(found) - len(v))
    lines = [head + " in %.3f s." % report.get("seconds", 0.0)]
    if report.get("complete") is False:
        lines.insert(0, "The check is incomplete.")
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
    if stats.get("net_lengths_unchecked"):
        unchecked.append("%d net length(s)" % stats["net_lengths_unchecked"])
    if stats.get("items_not_checked"):
        unchecked.append("%d items of a kind HyperDRC does not check" % stats["items_not_checked"])
    if stats.get("annular_widths_unchecked"):
        unchecked.append("annular width on %d pad layer(s)" % stats["annular_widths_unchecked"])
    if unchecked:
        lines.append("")
        lines.append("Not checked yet: %s. Run KiCad's DRC for those." % ", ".join(unchecked))
    notes = [n for n in report.get("notes", []) if "custom rules" in n or "no project" in n
             or "not fully checked" in n or n.startswith("fromTo() selected different items")]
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
