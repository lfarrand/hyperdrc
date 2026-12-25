# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""KiCad SWIG action plugin (KiCad 9 and 10): check the open board with hyperdrc --serve.

The board in the editor and the file on disk are left unchanged. The plugin saves a copy to a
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
    hash_snapshot,
    make_serve_runner,
    read_optional_bytes,
)
from .findings import (
    EXE,
    HERE,
    MAX_LISTED,
    canonical_board_key,
    find_checker,
    finding_label,
    make_findings_dialog,
    show_findings_wx,
    summary,
    sync_board_rules,
)
from .serve_client import ServePool

SERVE_POOL = ServePool()
atexit.register(SERVE_POOL.close_all)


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


def sync_board_copy(board, src, work_dir, save_board):
    """Save the open board and optional .kicad_dru into a stable path inside work_dir."""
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
    sync_board_rules(src, copy)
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
    """Hash the cached board copy and optional .kicad_dru for `board`, or None if absent."""
    active_pool = SERVE_POOL if pool is None else pool
    src = board.GetFileName()
    name = os.path.basename(src) if src else "board.kicad_pcb"
    key = canonical_board_key(src)
    copy = os.path.join(active_pool.work_dir_for(key), name)
    board_bytes = read_optional_bytes(copy)
    if board_bytes is None:
        return None
    dru_bytes = read_optional_bytes(os.path.splitext(copy)[0] + ".kicad_dru")
    return hash_snapshot(board_bytes, dru_bytes)


def make_board_snapshot_provider(board, save_board, work_dir,
                                 dispatch_ui=None, ui_thread_id=None,
                                 cancel_event=None, ui_timeout_s=5.0):
    """Return a callable returning (board_bytes, dru_bytes_or_none) from the open board.

    When `dispatch_ui` (for example `wx.CallAfter`) is given and the provider is called from
    a worker thread, `save_board` is marshaled onto the UI thread so SWIG/wx thread safety is
    preserved. `cancel_event` unblocks a waiting worker thread immediately on shutdown.
    """
    ui_tid = threading.get_ident() if ui_thread_id is None else ui_thread_id

    def capture():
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
        src_rules = os.path.splitext(src)[0] + ".kicad_dru" if src else None
        return board_bytes, read_optional_bytes(src_rules)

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
                              ui_thread_id=None, ui_timeout_s=5.0, **kwargs):
    """Build a BackgroundChecker wired to ServePool for one open board."""
    active_pool = SERVE_POOL if pool is None else pool
    src = board.GetFileName()
    name = os.path.basename(src) if src else "board.kicad_pcb"
    project = os.path.splitext(src)[0] + ".kicad_pro" if src else None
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
    runner = make_serve_runner(active_pool, key, binary, board_name=name, project=project)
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


def run_board_check(board, binary, save_board, pool=None):
    """Save a copy of the open board and check it through the persistent --serve pool."""
    active_pool = SERVE_POOL if pool is None else pool
    src = board.GetFileName()
    project = os.path.splitext(src)[0] + ".kicad_pro" if src else None
    key = canonical_board_key(src)
    work_dir = active_pool.work_dir_for(key)
    copy = sync_board_copy(board, src, work_dir, save_board)
    return active_pool.check(key, binary, copy, project)


try:
    import pcbnew  # noqa: E402
    import wx  # noqa: E402

    def _default_background_factory(board, binary, save_board=None, pool=None):
        if binary is None:
            return None
        save_fn = pcbnew.SaveBoard if save_board is None else save_board

        def factory(on_result, on_error, dispatch_ui):
            return create_background_checker(
                board,
                binary,
                save_fn,
                on_result,
                on_error=on_error,
                pool=pool,
                initial_hash=current_board_hash(board, pool=pool),
                dispatch_ui=dispatch_ui,
            )

        return factory

    def show_findings(board, report, binary=None, save_board=None, pool=None, background_factory=None):
        """Show findings in a selectable list that selects and zooms items, or a summary box."""
        bg_factory = background_factory
        if bg_factory is None:
            bg_factory = _default_background_factory(board, binary, save_board=save_board, pool=pool)
        return show_findings_wx(
            wx,
            report,
            lambda v: focus_violation(board, v, pcbnew),
            background_factory=bg_factory,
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
            lambda v: focus_violation(board, v, pcbnew),
            background_factory=bg_factory,
        )

    class HyperDrcAction(pcbnew.ActionPlugin):
        def defaults(self):
            self.name = "HyperDRC"
            self.category = "Design rules"
            self.description = "Fast incremental design rule check with persistent hyperdrc --serve"
            self.show_toolbar_button = True

        def Run(self):
            board = pcbnew.GetBoard()
            binary = find_checker()
            if not binary:
                wx.MessageBox("hyperdrc binary not found. Put it in the plugin's bin folder, on the PATH, "
                              "or set HYPERDRC.", "HyperDRC", wx.OK | wx.ICON_ERROR)
                return
            try:
                report = run_board_check(board, binary, pcbnew.SaveBoard)
            except Exception as e:  # show it, never crash the editor
                wx.MessageBox("HyperDRC failed: %s" % e, "HyperDRC", wx.OK | wx.ICON_ERROR)
                return
            show_findings(board, report, binary=binary, save_board=pcbnew.SaveBoard)

except ImportError:  # outside KiCad (tests): the helpers above still work
    pass
