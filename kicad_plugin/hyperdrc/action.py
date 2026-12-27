# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""KiCad SWIG action plugin (KiCad 9 and 10): check the open board with hyperdrc --serve.

KiCad can mark the board as modified. The plugin saves a board-only copy to a
stable temporary folder per open board so unsaved edits are checked and hyperdrc --serve reuses
its incremental cache between runs. Shared protocol and findings logic lives in serve_client.py
and findings.py so the SWIG and IPC plugins behave identically.
"""
import atexit
import json
import os
import shutil
import subprocess
import tempfile
import threading
import time

from .background import (
    BackgroundChecker,
    board_snapshot,
    hash_snapshot,
    make_serve_runner,
    read_optional_bytes,
)
from .findings import (
    EXE,
    HERE,
    MAX_LISTED,
    binary_matches_host,
    canonical_board_key,
    find_checker,
    finding_label,
    host_platform_dir,
    make_findings_dialog,
    show_findings_wx,
    summary,
    sync_rule_files,
)
from .serve_client import ServePool

SERVE_POOL = ServePool()
atexit.register(SERVE_POOL.close_all)

# A single SaveBoard on Jetson can take more than ten seconds.
SNAPSHOT_TIMEOUT_S = 120.0


def command(binary, board, project, report):
    """The one-shot hyperdrc command line for a board copy, its project (or None) and a report path."""
    cmd = [binary, "--input", board, "--report", report, "-q"]
    if project and os.path.exists(project):
        cmd += ["--project", project]
    return cmd


def run_check(binary, board, project, run=subprocess.run):
    """Run one-shot hyperdrc and return its parsed report. Raises RuntimeError on failure."""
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


def _swig_rule_paths(board, src):
    """Use the active project and the board's rules in that project directory."""
    base = os.path.splitext(src)[0] if src else None
    project = base and base + ".kicad_pro"
    get_project = getattr(board, "GetProject", None)
    get_manager = getattr(pcbnew, "GetSettingsManager", None)
    if not callable(get_project) or not callable(get_manager):
        # Older bindings only expose the board path.
        return base and base + ".kicad_dru", project
    active = get_project()
    manager = get_manager()
    if active is None or manager.GetProject("") == active:
        if src:
            raise RuntimeError("Cannot verify the active KiCad project.")
        return None, None
    # KiCad 10.0.9 exposes PROJECT as an opaque SWIG pointer. Check
    # the path against that pointer before using either settings file.
    if not project or not os.path.isabs(project) or manager.GetProject(project) != active:
        resolve = getattr(pcbnew, "ResolveProjectPath", None)
        project = resolve("${PROJECTNAME}.kicad_pro", active) if callable(resolve) else None
        if not project or not os.path.isabs(project) or manager.GetProject(project) != active:
            raise RuntimeError("Cannot verify the active KiCad project.")
    folder = os.path.dirname(project)
    if not os.path.isdir(folder):
        raise RuntimeError("Cannot verify the active KiCad project directory.")
    # PCB_BASE_EDIT_FRAME::GetDesignRulesPath uses only the board's basename.
    rules = os.path.join(folder, os.path.basename(base) + ".kicad_dru") if base else None
    return rules, project


def sync_board_copy(board, src, work_dir, save_board):
    """Save the open board and saved rules and project settings into a stable path inside work_dir."""
    name = os.path.basename(src) if src else "board.kicad_pcb"
    copy = os.path.join(work_dir, name)
    staging = os.path.join(work_dir, ".staging-" + name)
    try:
        if save_board(staging, board) is False:
            raise RuntimeError("KiCad could not save the board copy")
        os.replace(staging, copy)
    except Exception:
        if os.path.exists(staging):
            os.remove(staging)
        raise
    sync_rule_files(copy, *_swig_rule_paths(board, src))
    return copy


def _item_uuid_string(item):
    raw = getattr(item, "m_Uuid", None)
    if raw is None:
        return ""
    as_string = getattr(raw, "AsString", None)
    return str(as_string() if callable(as_string) else raw).lower()


def resolve_item_by_uuid(board, uuid_str, pcbnew_mod):
    """Find a board item by UUID string, or None when not found."""
    if not uuid_str:
        return None
    resolve = getattr(board, "ResolveItem", None)
    kiid = getattr(pcbnew_mod, "KIID", None)
    if callable(resolve) and callable(kiid):
        try:
            found = resolve(kiid(uuid_str))
            if found is not None:
                return found
        except Exception:
            pass
    target = uuid_str.lower()
    for getter in ("GetTracks", "GetPads", "GetFootprints", "GetDrawings", "Zones"):
        fn = getattr(board, getter, None)
        if not callable(fn):
            continue
        for item in fn():
            if _item_uuid_string(item) == target:
                return item
    return None


def clear_board_selection(pcbnew_mod):
    """Clear the current editor selection if pcbnew exposes GetCurrentSelection."""
    get_sel = getattr(pcbnew_mod, "GetCurrentSelection", None)
    if not callable(get_sel):
        return
    for item in list(get_sel()):
        clear = getattr(item, "ClearSelected", None)
        if callable(clear):
            clear()


def focus_violation(board, violation, pcbnew_mod):
    """Select the items of one violation and zoom the KiCad canvas to the first item."""
    clear_board_selection(pcbnew_mod)
    found = []
    seen = set()
    for ref in violation.get("items", []):
        uid = ref.get("uuid", "")
        if not uid or uid.lower() in seen:
            continue
        seen.add(uid.lower())
        item = resolve_item_by_uuid(board, uid, pcbnew_mod)
        if item is None:
            continue
        set_sel = getattr(item, "SetSelected", None)
        if callable(set_sel):
            set_sel()
        found.append(item)
    if found:
        focus = getattr(pcbnew_mod, "FocusOnItem", None)
        if callable(focus):
            layer_id = getattr(pcbnew_mod, "UNDEFINED_LAYER", -1)
            layer_name = violation.get("layer", "")
            get_layer_id = getattr(board, "GetLayerID", None)
            if layer_name and callable(get_layer_id):
                resolved_layer = get_layer_id(layer_name)
                if resolved_layer is not None and resolved_layer >= 0:
                    layer_id = resolved_layer
            focus(found[0], layer_id)
    refresh = getattr(pcbnew_mod, "Refresh", None)
    if callable(refresh):
        refresh()
    return found


def current_board_hash(board, pool=None):
    """Hash the cached board copy and saved rules and project settings for `board`, or None if absent."""
    active_pool = SERVE_POOL if pool is None else pool
    src = board.GetFileName()
    name = os.path.basename(src) if src else "board.kicad_pcb"
    key = canonical_board_key(src)
    copy = os.path.join(active_pool.work_dir_for(key), name)
    return _copy_hash(copy)


def _copy_hash(copy):
    board_bytes = read_optional_bytes(copy)
    if board_bytes is None:
        return None
    return hash_snapshot(*board_snapshot(board_bytes, copy))


def make_board_snapshot_provider(board, save_board, work_dir,
                                 dispatch_ui=None, ui_thread_id=None,
                                 cancel_event=None, ui_timeout_s=SNAPSHOT_TIMEOUT_S):
    """Return a callable returning (board, custom rules, project) from the open board.

    When `dispatch_ui` (for example `wx.CallAfter`) is given and the provider is called from
    a worker thread, `save_board` is marshaled onto the UI thread so SWIG/wx thread safety is
    preserved. `cancel_event` unblocks a waiting worker thread immediately on shutdown.
    """
    ui_tid = threading.get_ident() if ui_thread_id is None else ui_thread_id

    def capture():
        if pcbnew is not None:
            _current_board(board)
        src = board.GetFileName()
        name = os.path.basename(src) if src else "board.kicad_pcb"
        os.makedirs(work_dir, exist_ok=True)
        staging = os.path.join(work_dir, ".poll-" + name)
        try:
            if save_board(staging, board) is False:
                raise RuntimeError("KiCad could not save the board copy")
            with open(staging, "rb") as f:
                board_bytes = f.read()
        finally:
            if os.path.exists(staging):
                os.remove(staging)
        rules, project = _swig_rule_paths(board, src)
        return board_bytes, read_optional_bytes(rules), read_optional_bytes(project)

    def provide():
        if cancel_event is not None and cancel_event.is_set():
            return None
        if dispatch_ui is None or threading.get_ident() == ui_tid:
            return capture()
        done = threading.Event()
        box = {}

        def run_on_ui():
            if cancel_event is not None and cancel_event.is_set():
                done.set()
                return
            try:
                box["value"] = capture()
            except Exception as exc:
                box["error"] = exc
            finally:
                done.set()

        dispatch_ui(run_on_ui)
        deadline = time.monotonic() + float(ui_timeout_s)
        while not done.is_set():
            if cancel_event is not None and cancel_event.is_set():
                return None
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("timed out waiting for KiCad UI thread to save board snapshot")
            done.wait(min(0.02, remaining))
        if "error" in box:
            raise box["error"]
        return box.get("value")

    return provide


def create_background_checker(board, binary, save_board, on_result, on_error=None,
                              pool=None, initial_hash=None, dispatch_ui=None,
                              ui_thread_id=None, ui_timeout_s=SNAPSHOT_TIMEOUT_S, **kwargs):
    """Build a BackgroundChecker wired to ServePool for one open board."""
    active_pool = SERVE_POOL if pool is None else pool
    src = board.GetFileName()
    name = os.path.basename(src) if src else "board.kicad_pcb"
    key = canonical_board_key(src)
    work_dir = active_pool.work_dir_for(key)
    stop_event = kwargs.pop("stop_event", None) or threading.Event()
    provider = make_board_snapshot_provider(
        board,
        save_board,
        work_dir,
        dispatch_ui=dispatch_ui,
        ui_thread_id=ui_thread_id,
        cancel_event=stop_event,
        ui_timeout_s=ui_timeout_s,
    )
    runner = make_serve_runner(active_pool, key, binary, board_name=name,
                               lock=active_pool.snapshot_lock, cancel_event=stop_event)
    return BackgroundChecker(
        provider,
        runner,
        on_result,
        on_error=on_error,
        initial_hash=initial_hash,
        dispatch_ui=dispatch_ui,
        stop_event=stop_event,
        **kwargs,
    )


def run_board_check(board, binary, save_board, pool=None, *, include_hash=False):
    """Save a copy of the open board and check it through the persistent --serve pool."""
    active_pool = SERVE_POOL if pool is None else pool
    src = board.GetFileName()
    key = canonical_board_key(src)
    # Do not wait on the editor thread for a previous worker. It may
    # still need the editor to finish taking a snapshot.
    if not active_pool.snapshot_lock.acquire(blocking=False):
        raise RuntimeError("A previous check is still running. Run HyperDRC again when it finishes.")
    try:
        work_dir = active_pool.work_dir_for(key)
        copy = sync_board_copy(board, src, work_dir, save_board)
        report = active_pool.check(key, binary, copy)
        if include_hash:
            return report, _copy_hash(copy)
        return report
    finally:
        active_pool.snapshot_lock.release()


try:
    import pcbnew  # noqa: E402
    import wx  # noqa: E402

    def _save_board_only(path, board):
        # Without aSkipSettings, KiCad 10.0.9 calls SaveProjectAs and
        # redirects the active project to our temporary directory.
        return pcbnew.SaveBoard(path, board, True)

    def _current_board(board):
        # A modeless window can outlive the board. Never dereference its old SWIG pointer.
        current = pcbnew.GetBoard()
        if current is None or getattr(current, "this", current) != getattr(board, "this", board):
            raise RuntimeError("The open board changed. Run HyperDRC again.")
        return current

    def _default_background_factory(board, binary, save_board=None, pool=None, initial_hash=None):
        if binary is None:
            return None
        save_fn = _save_board_only if save_board is None else save_board

        def factory(on_result, on_error, dispatch_ui):
            nonlocal initial_hash
            _current_board(board)
            # Only the first poll can use the original report's digest.
            initial, initial_hash = initial_hash, None
            return create_background_checker(
                board,
                binary,
                save_fn,
                on_result,
                on_error=on_error,
                pool=pool,
                initial_hash=initial,
                validate_result=lambda: _current_board(board),
                dispatch_ui=dispatch_ui,
            )

        return factory

    def show_findings(board, report, binary=None, save_board=None, pool=None, background_factory=None,
                      initial_hash=None):
        """Show findings in a selectable list that selects and zooms items, or a summary box."""
        bg_factory = background_factory
        if bg_factory is None:
            bg_factory = _default_background_factory(board, binary, save_board, pool, initial_hash)
        return show_findings_wx(
            wx,
            report,
            lambda v: focus_violation(_current_board(board), v, pcbnew),
            background_factory=bg_factory,
            modeless=True,
        )

    def make_swig_findings_dialog(parent, board, report, binary=None, save_board=None,
                                  pool=None, background_factory=None):
        """Create the shared FindingsDialog wired to SWIG item focus and background checking."""
        bg_factory = background_factory
        if bg_factory is None:
            bg_factory = _default_background_factory(board, binary, save_board=save_board, pool=pool)
        return make_findings_dialog(
            wx,
            parent,
            report,
            lambda v: focus_violation(_current_board(board), v, pcbnew),
            background_factory=bg_factory,
        )

    class HyperDrcAction(pcbnew.ActionPlugin):
        def defaults(self):
            self.name = "HyperDRC"
            self.category = "Design rules"
            self.description = "Fast incremental design rule check with persistent hyperdrc --serve"
            self.show_toolbar_button = True

        def Run(self):
            # Close the previous window before writing to its shared work folder.
            if getattr(self, "_dialog", None) is not None:
                self._dialog.Destroy()
                self._dialog = None
            board = pcbnew.GetBoard()
            binary = find_checker()
            if not binary:
                wx.MessageBox("hyperdrc binary not found. Put it in the plugin's bin folder, on the PATH, "
                              "or set HYPERDRC.", "HyperDRC", wx.OK | wx.ICON_ERROR)
                return
            try:
                report, digest = run_board_check(board, binary, _save_board_only, include_hash=True)
            except Exception as e:  # show it, never crash the editor
                wx.MessageBox("HyperDRC failed: %s" % e, "HyperDRC", wx.OK | wx.ICON_ERROR)
                return
            self._dialog = show_findings(board, report, binary=binary, initial_hash=digest)

except ImportError:  # outside KiCad (tests): the helpers above still work
    pcbnew = None
