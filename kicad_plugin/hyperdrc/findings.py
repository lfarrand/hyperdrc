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
FROM_TO_ORDER = "fromTo() selected different items"
UNSUPPORTED_FILL = "zone fill with a vertex other than xy not checked"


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


def sync_rule_files(copy, rules, project):
    """Stage the selected rules and project under the temporary board's name."""
    for extension, source in ((".kicad_dru", rules), (".kicad_pro", project)):
        dst = os.path.splitext(copy)[0] + extension
        if source:
            try:
                os.lstat(source)
            except FileNotFoundError:
                pass
            else:
                shutil.copyfile(source, dst)
                continue
        if os.path.exists(dst):
            os.remove(dst)


def is_excluded_violation(violation):
    """Return True when a finding is excluded by project exclusions or (severity exclusion)."""
    if not isinstance(violation, dict):
        return False
    return violation.get("excluded") is True or str(violation.get("severity", "")).lower() == "exclusion"


def active_violations(report):
    """Return only active (non-excluded) findings from a report."""
    items = report.get("violations")
    if not isinstance(items, list):
        return []
    return [v for v in items if not is_excluded_violation(v)]


def excluded_violation_count(report):
    """Return the count of excluded findings in a report."""
    items = report.get("violations")
    listed = sum(1 for v in items if is_excluded_violation(v)) if isinstance(items, list) else 0
    ex = report.get("exclusions")
    if isinstance(ex, dict) and type(ex.get("excluded")) is int and ex["excluded"] >= 0:
        return max(listed, ex["excluded"])
    return listed


def finding_label(violation):
    """One-line label for a violation in the plugin's findings list."""
    severity = violation.get("severity", "")
    desc = violation.get("description") or violation.get("type") or "?"
    if severity:
        return "[%s] %s" % (severity, desc)
    return desc


def board_line_source(source):
    """Use the actual input, including file fallback on an older checker."""
    return "the live board text" if source == "-" else "the temporary copy"


def counts_include_excluded(report):
    """Return True when --severity-exclusions or --severity-all counts excluded findings."""
    included = report.get("included_severities")
    return isinstance(included, list) and "exclusion" in included


def counted_violations(report):
    """Return listed findings that count toward exit status and report counts."""
    items = report.get("violations")
    if not isinstance(items, list):
        return []
    if counts_include_excluded(report):
        return [v for v in items if isinstance(v, dict)]
    return [v for v in items if isinstance(v, dict) and not is_excluded_violation(v)]


def removed_violation_count(report):
    """Return the count of findings omitted by --max-per-type."""
    removed = report.get("removed")
    if not isinstance(removed, dict):
        return 0
    return sum(n for n in removed.values() if type(n) is int and n > 0)


def violation_count(report):
    """Return the effective violation count matching HyperDRC's exit status."""
    baseline = report.get("baseline")
    if isinstance(baseline, dict) and type(baseline.get("new")) is int and baseline["new"] >= 0:
        return baseline["new"]
    raw_counts = report.get("counts")
    if isinstance(raw_counts, dict):
        return sum(n for n in raw_counts.values() if type(n) is int and n > 0)
    return len(counted_violations(report)) + removed_violation_count(report)


def summary(report, limit=MAX_LISTED, include_violations=True):
    """Human summary of a hyperdrc report."""
    v = counted_violations(report)
    excluded = excluded_violation_count(report)
    removed = removed_violation_count(report)
    baseline = report.get("baseline")
    has_baseline = isinstance(baseline, dict) and type(baseline.get("new")) is int and baseline["new"] >= 0
    total = violation_count(report)
    raw_counts = report.get("counts", {})
    counts = (
        {k: n for k, n in raw_counts.items() if type(n) is int and n > 0}
        if isinstance(raw_counts, dict) and total > 0
        else {}
    )
    if has_baseline:
        head = "%d new violation%s" % (total, "" if total == 1 else "s")
        known = baseline.get("known")
        if counts and not known:
            head += " (" + ", ".join("%s: %d" % kv for kv in sorted(counts.items())) + ")"
        if type(known) is int and known > 0:
            head += ", %d known" % known
    else:
        head = "%d violation%s" % (total, "" if total == 1 else "s")
        if counts:
            head += " (" + ", ".join("%s: %d" % kv for kv in sorted(counts.items())) + ")"
    if excluded:
        head += ", %d excluded" % excluded
    lines = []
    if report.get("complete") is False:
        lines.append("The check is incomplete.")
    lines.append(head + " in %.3f s." % report.get("seconds", 0.0))
    if removed > 0:
        max_per_type = report.get("max_per_type")
        if type(max_per_type) is int and max_per_type >= 0:
            lines.append("%d finding%s omitted by --max-per-type %d." % (
                removed, "" if removed == 1 else "s", max_per_type))
        else:
            lines.append("%d finding%s omitted by --max-per-type." % (
                removed, "" if removed == 1 else "s"))
    notes = [n for n in report.get("notes", []) if "custom rules" in n or "no project" in n
             or "DRC exclusion" in n
             or n.startswith(("diff_pair_gap not fully checked", "diff_pair_uncoupled not fully checked",
                              "net-tie pad groups not fully checked", "creepage not fully checked",
                              "net class assignments not fully checked",
                              FROM_TO_ORDER, UNSUPPORTED_FILL))]
    if (any(item.get("line") for finding in v for item in finding.get("items", []))
            or any(n.startswith(UNSUPPORTED_FILL) for n in notes)):
        lines.append("Board line numbers refer to %s checked by HyperDRC." % board_line_source(report.get("source")))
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
    if stats.get("net_lengths_unchecked"):
        unchecked.append("%d net length(s)" % stats["net_lengths_unchecked"])
    if stats.get("zone_pairs_unchecked"):
        unchecked.append("%d zone pair(s)" % stats["zone_pairs_unchecked"])
    if stats.get("connection_width_unchecked"):
        unchecked.append("connection width")
    if stats.get("sliver_layers_unchecked"):
        unchecked.append("copper slivers on %d layer(s)" % stats["sliver_layers_unchecked"])
    if stats.get("annular_widths_unchecked"):
        unchecked.append("annular width on %d pad layer(s)" % stats["annular_widths_unchecked"])
    if stats.get("items_not_checked"):
        unchecked.append("%d items of a kind HyperDRC does not check" % stats["items_not_checked"])
    if stats.get("mask_faces_unchecked"):
        unchecked.append("%d mask face(s)" % stats["mask_faces_unchecked"])
    if stats.get("text_thickness_unchecked"):
        unchecked.append("stroke thickness on %d text item(s)" % stats["text_thickness_unchecked"])
    if unchecked:
        lines.append("")
        lines.append("Not checked yet: %s. Run KiCad's DRC for those." % ", ".join(unchecked))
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
            self.violations = active_violations(report)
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
                self.marker_checkbox = wx_mod.CheckBox(self, label="Add HyperDRC markers (modifies the open board)")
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
            self._layout_header()

        def _layout_header(self):
            # Several checks can be incomplete at once. Allow the extra
            # lines to move the findings list down after a background check.
            self.header.Wrap(max(1, self.GetClientSize()[0] - 16))
            self.Layout()

        def _on_select(self, _event):
            idx = self.listbox.GetSelection()
            if 0 <= idx < len(self.violations):
                try:
                    on_select(self.violations[idx])
                except RuntimeError as exc:
                    self.header.SetLabel(str(exc))

        def _on_toggle_markers(self, _event):
            if self.report is None:
                self.marker_checkbox.SetValue(False)
                return
            if not self.marker_checkbox.GetValue() or self._markers_injected:
                return
            status, self._markers_injected = on_inject_markers()
            self.marker_checkbox.SetValue(self._markers_injected)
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
            try:
                checker = self._background_factory(self.update_report, self.on_background_error, dispatch_ui)
            except (OSError, RuntimeError) as exc:
                self.bg_toggle.SetValue(False)
                self.on_background_error(exc)
                return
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
            self.violations = active_violations(new_report)
            if hasattr(self.header, "SetLabel"):
                self.header.SetLabel(summary(new_report, include_violations=False))
                self._layout_header()
            set_items = getattr(self.listbox, "Set", None)
            if callable(set_items):
                set_items([finding_label(v) for v in self.violations])
            self._markers_injected = False
            if self.status_label is not None:
                self.status_label.SetLabel("")
            if self.marker_checkbox is not None and hasattr(self.marker_checkbox, "SetValue"):
                self.marker_checkbox.SetValue(False)

        def on_background_error(self, exc):
            """Display a background check error in the dialog header."""
            if self._destroyed:
                return
            self.update_report({})
            self.report = None
            self.header.SetLabel("HyperDRC background check failed: %s" % exc)
            self._layout_header()

        def Destroy(self):
            if self._destroyed:
                return
            self._destroyed = True
            self._stop_background()
            return super().Destroy()

    return FindingsDialog()


def show_findings_wx(wx_mod, report, on_select,
                     on_inject_markers=None, markers_injected=False, status_text="",
                     background_factory=None, modeless=False):
    """Keep the in-process editor usable. The IPC subprocess needs its own modal loop."""
    violations = active_violations(report)
    if not hasattr(wx_mod, "Dialog") or (not violations and background_factory is None):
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
    if modeless:
        def close(_event):
            dlg.Destroy()

        dlg.Bind(wx_mod.EVT_CLOSE, close)
        dlg.Bind(wx_mod.EVT_BUTTON, close, id=wx_mod.ID_OK)
        dlg.Bind(wx_mod.EVT_BUTTON, close, id=wx_mod.ID_CANCEL)
        dlg.Show()
        return dlg
    try:
        dlg.ShowModal()
    finally:
        dlg.Destroy()
    return dlg
