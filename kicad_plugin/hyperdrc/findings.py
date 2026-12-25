# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Shared helpers for the KiCad SWIG and IPC plugins.

This module has no dependency on pcbnew, kipy or wx at import time so both plugins and all
unit tests can use it in any Python environment.
"""
import os
import shutil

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


def canonical_board_key(board_file):
    """Canonical key for one open board (empty string for an unsaved board)."""
    return os.path.realpath(board_file) if board_file else ""


def sync_board_rules(src, copy):
    """Copy a board's .kicad_dru next to `copy`, or remove a stale copy when absent."""
    dst_rules = os.path.splitext(copy)[0] + ".kicad_dru"
    if not src:
        return
    src_rules = os.path.splitext(src)[0] + ".kicad_dru"
    try:
        os.lstat(src_rules)
    except FileNotFoundError:
        if os.path.exists(dst_rules):
            os.remove(dst_rules)
    else:
        shutil.copyfile(src_rules, dst_rules)


def finding_label(violation):
    """One-line label for a violation in the plugin's findings list."""
    severity = violation.get("severity", "")
    desc = violation.get("description") or violation.get("type") or "?"
    if severity:
        return "[%s] %s" % (severity, desc)
    return desc


def summary(report, limit=MAX_LISTED, include_violations=True):
    """Human summary of a hyperdrc report."""
    v = report.get("violations", [])
    counts = report.get("counts", {})
    head = "%d violation%s" % (len(v), "" if len(v) == 1 else "s")
    if counts:
        head += " (" + ", ".join("%s: %d" % kv for kv in sorted(counts.items())) + ")"
    lines = [head + " in %.3f s." % report.get("seconds", 0.0)]
    if include_violations:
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


def make_findings_dialog(wx_mod, parent, report, on_select,
                         on_inject_markers=None, markers_injected=False, status_text="",
                         background_factory=None):
    """Create a wx.Dialog listing every finding and invoking on_select(violation) on click.

    When `on_inject_markers` is provided (IPC plugin), an opt-in checkbox lets the user inject
    one HyperDRC marker per finding into the editor and shows status feedback without losing
    the findings list. When `background_factory` is provided, an opt-in checkbox starts and
    stops debounced background checking cleanly.
    """

    class FindingsDialog(wx_mod.Dialog):
        def __init__(self):
            super().__init__(
                parent,
                title="HyperDRC",
                style=getattr(wx_mod, "DEFAULT_DIALOG_STYLE", 0) | getattr(wx_mod, "RESIZE_BORDER", 0),
            )
            self.report = report
            self.violations = list(report.get("violations", []))
            self._markers_injected = bool(markers_injected)
            self._background_factory = background_factory
            self._bg_checker = None
            self._destroyed = False
            self.marker_checkbox = None
            self.bg_toggle = None
            self.status_label = None
            sizer = wx_mod.BoxSizer(wx_mod.VERTICAL)
            self.header = wx_mod.StaticText(self, label=summary(report, include_violations=False))
            sizer.Add(self.header, 0, wx_mod.ALL | wx_mod.EXPAND, 8)
            choices = [finding_label(v) for v in self.violations]
            self.listbox = wx_mod.ListBox(self, choices=choices)
            sizer.Add(self.listbox, 1, wx_mod.LEFT | wx_mod.RIGHT | wx_mod.EXPAND, 8)
            self.listbox.Bind(wx_mod.EVT_LISTBOX, self._on_select)
            self.listbox.Bind(wx_mod.EVT_LISTBOX_DCLICK, self._on_select)
            has_checkbox = hasattr(wx_mod, "CheckBox") and hasattr(wx_mod, "EVT_CHECKBOX")
            if on_inject_markers is not None and has_checkbox:
                self.marker_checkbox = wx_mod.CheckBox(self, label="Add HyperDRC markers to board")
                self.marker_checkbox.SetValue(self._markers_injected)
                self.marker_checkbox.Bind(wx_mod.EVT_CHECKBOX, self._on_toggle_markers)
                sizer.Add(self.marker_checkbox, 0, wx_mod.ALL, 8)
            if background_factory is not None and has_checkbox:
                self.bg_toggle = wx_mod.CheckBox(self, label="Check in background")
                self.bg_toggle.Bind(wx_mod.EVT_CHECKBOX, self._on_toggle_background)
                sizer.Add(self.bg_toggle, 0, wx_mod.LEFT | wx_mod.RIGHT, 8)
            if status_text or self.marker_checkbox is not None:
                self.status_label = wx_mod.StaticText(self, label=status_text)
                sizer.Add(self.status_label, 0, wx_mod.LEFT | wx_mod.RIGHT | wx_mod.EXPAND, 8)
            close_btn = wx_mod.Button(self, wx_mod.ID_OK, "Close")
            sizer.Add(close_btn, 0, wx_mod.ALL | wx_mod.ALIGN_RIGHT, 8)
            self.SetSizer(sizer)
            self.SetSize((720, 440))

        def _on_select(self, _event):
            idx = self.listbox.GetSelection()
            if 0 <= idx < len(self.violations):
                on_select(self.violations[idx])

        def _on_toggle_markers(self, _event):
            if not self.marker_checkbox.GetValue() or self._markers_injected:
                return
            status = on_inject_markers()
            self._markers_injected = True
            if self.status_label is not None and hasattr(self.status_label, "SetLabel"):
                self.status_label.SetLabel(status)

        def _on_toggle_background(self, _event):
            if self.bg_toggle is not None and self.bg_toggle.GetValue():
                self._start_background()
            else:
                self._stop_background()

        def _start_background(self):
            if self._bg_checker is not None or self._background_factory is None:
                return
            dispatch_ui = getattr(wx_mod, "CallAfter", None)
            checker = self._background_factory(self.update_report, self.on_background_error, dispatch_ui)
            self._bg_checker = checker
            checker.start()

        def _stop_background(self):
            checker = self._bg_checker
            self._bg_checker = None
            if checker is not None:
                checker.stop()

        def update_report(self, new_report):
            """Refresh the header and findings list with a new background report."""
            if self._destroyed:
                return
            self.report = new_report
            self.violations = list(new_report.get("violations", []))
            if hasattr(self.header, "SetLabel"):
                self.header.SetLabel(summary(new_report, include_violations=False))
            set_items = getattr(self.listbox, "Set", None)
            if callable(set_items):
                set_items([finding_label(v) for v in self.violations])
            self._markers_injected = False
            if self.marker_checkbox is not None and hasattr(self.marker_checkbox, "SetValue"):
                self.marker_checkbox.SetValue(False)

        def on_background_error(self, exc):
            """Display a background check error in the dialog header."""
            if self._destroyed:
                return
            if hasattr(self.header, "SetLabel"):
                self.header.SetLabel("HyperDRC background check failed: %s" % exc)

        def Destroy(self):
            self._destroyed = True
            self._stop_background()
            return super().Destroy()

    return FindingsDialog()


def show_findings_wx(wx_mod, report, on_select,
                     on_inject_markers=None, markers_injected=False, status_text="",
                     background_factory=None):
    """Show findings in a selectable wx dialog, or a summary MessageBox when clean."""
    violations = report.get("violations", [])
    if not violations or not hasattr(wx_mod, "Dialog"):
        text = summary(report)
        if status_text:
            text += "\n\n" + status_text
        wx_mod.MessageBox(text, "HyperDRC", wx_mod.OK | wx_mod.ICON_INFORMATION)
        return None
    dlg = make_findings_dialog(
        wx_mod,
        None,
        report,
        on_select,
        on_inject_markers=on_inject_markers,
        markers_injected=markers_injected,
        status_text=status_text,
        background_factory=background_factory,
    )
    try:
        dlg.ShowModal()
    finally:
        dlg.Destroy()
    return dlg
