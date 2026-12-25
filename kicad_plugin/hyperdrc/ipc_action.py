#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""KiCad 10 and 11 IPC plugin entry point using kicad-python (kipy).

This module requires no SWIG pcbnew module. It connects to a running KiCad editor over the
IPC API, reads the open board, checks it through the shared Protocol v1 --serve pool
(serve_client.py), displays findings with the shared UI helpers (findings.py), selects
items in the editor on click, and optionally injects one HyperDRC DRC marker per finding
through KiCad's InjectDrcError IPC call.
"""
import argparse
import atexit
import importlib
import math
import os
import sys

# Allow direct execution as a script by KiCad's API plugin manager (`entrypoint` in plugin.json).
_PACKAGE_ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
if _PACKAGE_ROOT not in sys.path:  # pragma: no cover - script entrypoint path setup
    sys.path.insert(0, _PACKAGE_ROOT)

from hyperdrc.background import (  # noqa: E402
    BackgroundChecker,
    hash_snapshot,
    make_serve_runner,
    read_optional_bytes,
)
from hyperdrc.findings import (  # noqa: E402
    canonical_board_key,
    find_checker,
    show_findings_wx,
    summary,
    sync_board_rules,
)
from hyperdrc.serve_client import ServePool  # noqa: E402

# KiCad 10.0.9 api/proto/board/board_commands.proto: enum DrcSeverity.
DRS_WARNING = 1
DRS_ERROR = 2
DRS_EXCLUSION = 3

_INT32_MIN = -(1 << 31)
_INT32_MAX = (1 << 31) - 1
_TRUTHY_ENV = {"1", "true", "yes", "on"}
VALID_BOARD_TRANSPORTS = ("auto", "get_as_string", "save_copy")

IPC_POOL = ServePool()
atexit.register(IPC_POOL.close_all)


class MarkerUnsupportedError(RuntimeError):
    """Raised when the connected KiCad IPC client cannot invoke InjectDrcError."""


def _resolve_kipy(kipy_mod):
    if kipy_mod is not None:
        return kipy_mod
    try:
        return importlib.import_module("kipy")
    except ImportError as exc:
        raise RuntimeError(
            "kicad-python (kipy) is not installed; install requirements.txt to run the IPC plugin"
        ) from exc


def connect_kicad(kipy_mod=None, env=None):
    """Connect to a running KiCad instance through kipy and return the KiCad client."""
    env = os.environ if env is None else env
    kipy_mod = _resolve_kipy(kipy_mod)
    kwargs = {}
    if env.get("KICAD_API_SOCKET"):
        kwargs["socket_path"] = env["KICAD_API_SOCKET"]
    if env.get("KICAD_API_TOKEN"):
        kwargs["kicad_token"] = env["KICAD_API_TOKEN"]
    try:
        client = kipy_mod.KiCad(**kwargs)
        ping = getattr(client, "ping", None)
        if callable(ping):
            ping()
    except Exception as exc:
        raise RuntimeError("KiCad IPC server did not answer: %s" % exc) from exc
    return client


def open_board(kicad_client):
    """Return the active PCB board from the KiCad IPC client, or raise RuntimeError."""
    try:
        board = kicad_client.get_board()
    except Exception as exc:
        raise RuntimeError("could not get open board from KiCad: %s" % exc) from exc
    if board is None:
        raise RuntimeError("no board is open in KiCad")
    return board


def board_file_path(board):
    """Resolve the on-disk path of an IPC Board object, or empty string if unsaved."""
    doc = getattr(board, "document", None)
    if doc is not None:
        filename = getattr(doc, "board_filename", "") or ""
        project = getattr(doc, "project", None)
        proj_path = getattr(project, "path", "") if project is not None else ""
        if filename:
            if proj_path and not os.path.isabs(filename):
                return os.path.join(proj_path, filename)
            return filename
    get_file = getattr(board, "get_file_name", None)
    if callable(get_file):
        return get_file() or ""
    return getattr(board, "name", "") or ""


def resolve_board_transport(board_transport=None, env=None):
    """Resolve the IPC live-board transfer mode: auto, get_as_string, or save_copy."""
    env = os.environ if env is None else env
    raw = board_transport if board_transport is not None else env.get("HYPERDRC_IPC_TRANSPORT", "auto")
    mode = str(raw).strip().lower() or "auto"
    if mode not in VALID_BOARD_TRANSPORTS:
        raise ValueError("unknown board transport %r (expected one of %s)" % (mode, ", ".join(VALID_BOARD_TRANSPORTS)))
    return mode


def _write_board_string(board, staging):
    get_as_string = getattr(board, "get_as_string", None)
    if not callable(get_as_string):
        return False
    text = get_as_string()
    if not isinstance(text, str) or not text:
        raise RuntimeError("KiCad IPC returned empty board text")
    with open(staging, "w", encoding="utf-8", newline="") as f:
        f.write(text)
    return True


def _write_board_save_copy(board, staging):
    save_copy = getattr(board, "save_copy", None)
    if not callable(save_copy):
        return False
    save_copy(staging, overwrite=True)
    return True


def _write_board_staging(board, staging, mode):
    if mode == "get_as_string":
        if not _write_board_string(board, staging):
            raise RuntimeError("KiCad IPC board does not expose get_as_string")
    elif mode == "save_copy":
        if not _write_board_save_copy(board, staging):
            raise RuntimeError("KiCad IPC board does not expose save_copy")
    else:
        if not _write_board_string(board, staging) and not _write_board_save_copy(board, staging):
            raise RuntimeError("KiCad IPC board exposes neither get_as_string nor save_copy")


def write_ipc_board_copy(board, src, work_dir, board_transport="auto"):
    """Write the live IPC board to a stable path in work_dir and sync optional .kicad_dru."""
    mode = resolve_board_transport(board_transport)
    name = os.path.basename(src) if src else "board.kicad_pcb"
    copy = os.path.join(work_dir, name)
    staging = os.path.join(work_dir, ".staging-" + name)
    try:
        _write_board_staging(board, staging, mode)
        os.replace(staging, copy)
    except Exception:
        if os.path.exists(staging):
            os.remove(staging)
        raise
    sync_board_rules(src, copy)
    return copy


def violation_uuids(violation):
    """Return deduplicated nonempty item UUID strings for one violation."""
    uuids = []
    seen = set()
    for ref in violation.get("items", []):
        if not isinstance(ref, dict):
            continue
        uid = ref.get("uuid", "")
        if isinstance(uid, str) and uid and uid.lower() not in seen:
            seen.add(uid.lower())
            uuids.append(uid)
    return uuids


def select_violation_ipc(board, violation):
    """Select the items of one violation in KiCad over the IPC API without raising on stale IDs."""
    uuids = violation_uuids(violation)
    clear = getattr(board, "clear_selection", None)
    if callable(clear):
        try:
            clear()
        except Exception:
            return []
    if not uuids:
        return []
    get_by_id = getattr(board, "get_items_by_id", None)
    if callable(get_by_id):
        try:
            items = list(get_by_id(uuids))
        except Exception:
            return []
    else:
        items = list(uuids)
    add_sel = getattr(board, "add_to_selection", None)
    if items and callable(add_sel):
        try:
            add_sel(items)
        except Exception:
            return []
    return items


def marker_message(violation):
    """Build a DRC marker message that always starts with 'HyperDRC'."""
    desc = violation.get("description") or violation.get("type") or "DRC violation"
    if isinstance(desc, str) and desc.startswith("HyperDRC"):
        return desc
    return "HyperDRC: %s" % desc


def marker_severity(violation, kipy_mod=None):
    """Map a HyperDRC violation severity string to KiCad's DrcSeverity enum value."""
    sev = str(violation.get("severity", "error")).lower()
    if sev == "warning":
        code = DRS_WARNING
        name = "DRS_WARNING"
    elif sev == "exclusion":
        code = DRS_EXCLUSION
        name = "DRS_EXCLUSION"
    else:
        code = DRS_ERROR
        name = "DRS_ERROR"
    enum_cls = getattr(kipy_mod, "DrcSeverity", None) if kipy_mod is not None else None
    if enum_cls is not None and hasattr(enum_cls, name):
        return getattr(enum_cls, name)
    return code


def marker_position_nm(violation):
    """Convert violation['pos'] (mm) to clamped signed 32-bit nanometres, or (0, 0) if absent."""
    pos = violation.get("pos")
    if not isinstance(pos, (list, tuple)) or len(pos) != 2:
        return (0, 0)
    out = []
    for coord in pos:
        if isinstance(coord, bool) or not isinstance(coord, (int, float)) or not math.isfinite(coord):
            return (0, 0)
        nm = int(round(coord * 1_000_000))
        nm = max(_INT32_MIN, min(_INT32_MAX, nm))
        out.append(nm)
    return (out[0], out[1])


def _make_vector2(x_nm, y_nm, kipy_mod=None):
    geometry = getattr(kipy_mod, "geometry", None) if kipy_mod is not None else None
    vec_cls = getattr(geometry, "Vector2", None) if geometry is not None else None
    if vec_cls is None and kipy_mod is not None:
        vec_cls = getattr(kipy_mod, "Vector2", None)
    if vec_cls is not None:
        from_xy = getattr(vec_cls, "from_xy", None)
        if callable(from_xy):
            return from_xy(x_nm, y_nm)
        return vec_cls(x_nm=x_nm, y_nm=y_nm)
    return (x_nm, y_nm)


def _resolve_marker_items(board, uuids):
    if not uuids:
        return []
    get_by_id = getattr(board, "get_items_by_id", None)
    if callable(get_by_id):
        try:
            return list(get_by_id(uuids))
        except Exception:
            return []
    return list(uuids)


def inject_violation_marker(board, violation, kipy_mod=None):
    """Create one KiCad DRC marker for `violation` via InjectDrcError and return its marker ID."""
    msg = marker_message(violation)
    sev = marker_severity(violation, kipy_mod=kipy_mod)
    x_nm, y_nm = marker_position_nm(violation)
    uuids = violation_uuids(violation)

    inject_fn = getattr(board, "inject_drc_error", None)
    if callable(inject_fn):
        pos_arg = _make_vector2(x_nm, y_nm, kipy_mod=kipy_mod)
        items_arg = _resolve_marker_items(board, uuids)
        return inject_fn(severity=sev, message=msg, position=pos_arg, items=items_arg)

    send_fn = getattr(board, "send_command", None)
    proto_cls = getattr(kipy_mod, "InjectDrcError", None) if kipy_mod is not None else None
    if callable(send_fn) and callable(proto_cls):
        kiid_cls = getattr(kipy_mod, "KIID", None)
        proto_items = [kiid_cls(value=u) for u in uuids] if callable(kiid_cls) else list(uuids)
        req = proto_cls(
            board=getattr(board, "document", None),
            severity=sev,
            message=msg,
            position=_make_vector2(x_nm, y_nm, kipy_mod=kipy_mod),
            items=proto_items,
        )
        return send_fn(req)

    raise MarkerUnsupportedError(
        "KiCad IPC client does not support InjectDrcError (requires KiCad 10+ and updated kicad-python)"
    )


def inject_markers_for_report(board, report, kipy_mod=None):
    """Inject one HyperDRC marker per violation; return {'created': [...], 'errors': [...]}."""
    created = []
    errors = []
    for violation in report.get("violations", []):
        try:
            marker_id = inject_violation_marker(board, violation, kipy_mod=kipy_mod)
            created.append(marker_id)
        except MarkerUnsupportedError as exc:
            errors.append(str(exc))
            break
        except Exception as exc:
            errors.append(str(exc))
    return {"created": created, "errors": errors}


def format_marker_status(result):
    """Format a concise status line after injecting markers."""
    created = len(result.get("created", []))
    errors = result.get("errors", [])
    if not errors:
        return "Added %d HyperDRC marker%s to board." % (created, "" if created == 1 else "s")
    if created:
        return "Added %d HyperDRC marker%s (%d failed: %s)." % (
            created, "" if created == 1 else "s", len(errors), errors[0],
        )
    return "Could not add HyperDRC markers: %s" % errors[0]


def current_ipc_board_hash(board, pool=None):
    """Hash the cached IPC board copy and optional .kicad_dru, or None if absent."""
    active_pool = IPC_POOL if pool is None else pool
    src = board_file_path(board)
    name = os.path.basename(src) if src else "board.kicad_pcb"
    key = canonical_board_key(src)
    copy = os.path.join(active_pool.work_dir_for(key), name)
    board_bytes = read_optional_bytes(copy)
    if board_bytes is None:
        return None
    dru_bytes = read_optional_bytes(os.path.splitext(copy)[0] + ".kicad_dru")
    return hash_snapshot(board_bytes, dru_bytes)


def make_ipc_snapshot_provider(board, work_dir, board_transport="auto"):
    """Return a callable returning (board_bytes, dru_bytes_or_none) from an IPC board."""
    mode = resolve_board_transport(board_transport)

    def provide():
        src = board_file_path(board)
        name = os.path.basename(src) if src else "board.kicad_pcb"
        os.makedirs(work_dir, exist_ok=True)
        staging = os.path.join(work_dir, ".poll-" + name)
        try:
            _write_board_staging(board, staging, mode)
            with open(staging, "rb") as f:
                board_bytes = f.read()
        finally:
            if os.path.exists(staging):
                os.remove(staging)
        src_rules = os.path.splitext(src)[0] + ".kicad_dru" if src else None
        return board_bytes, read_optional_bytes(src_rules)

    return provide


def create_ipc_background_checker(board, binary, on_result, on_error=None,
                                  pool=None, board_transport="auto",
                                  initial_hash=None, dispatch_ui=None, **kwargs):
    """Build a BackgroundChecker wired to ServePool for one IPC board."""
    active_pool = IPC_POOL if pool is None else pool
    src = board_file_path(board)
    name = os.path.basename(src) if src else "board.kicad_pcb"
    project = os.path.splitext(src)[0] + ".kicad_pro" if src else None
    key = canonical_board_key(src)
    work_dir = active_pool.work_dir_for(key)
    provider = make_ipc_snapshot_provider(board, work_dir, board_transport=board_transport)
    runner = make_serve_runner(active_pool, key, binary, board_name=name, project=project)
    return BackgroundChecker(
        provider,
        runner,
        on_result,
        on_error=on_error,
        initial_hash=initial_hash,
        dispatch_ui=dispatch_ui,
        **kwargs,
    )


def check_ipc_board(board, binary, pool=None, board_transport="auto"):
    """Check one IPC board through the shared persistent --serve pool."""
    active_pool = IPC_POOL if pool is None else pool
    src = board_file_path(board)
    project = os.path.splitext(src)[0] + ".kicad_pro" if src else None
    key = canonical_board_key(src)
    work_dir = active_pool.work_dir_for(key)
    copy = write_ipc_board_copy(board, src, work_dir, board_transport=board_transport)
    return active_pool.check(key, binary, copy, project)


def _want_inject_markers(inject_markers, env):
    if inject_markers is not None:
        return bool(inject_markers)
    return str(env.get("HYPERDRC_INJECT_MARKERS", "")).strip().lower() in _TRUTHY_ENV


def _optional_wx(wx_mod):
    if wx_mod is not None:
        return wx_mod
    try:
        return importlib.import_module("wx")
    except ImportError:
        return None


def _ensure_wx_app(wx_mod):
    """Create a wx.App when running as a standalone IPC subprocess with wxPython."""
    get_app = getattr(wx_mod, "GetApp", None)
    app_cls = getattr(wx_mod, "App", None)
    if callable(get_app) and get_app() is None and callable(app_cls):
        return app_cls(False)
    return None


def _report_error(message, wx_mod, err):
    if wx_mod is not None and hasattr(wx_mod, "MessageBox"):
        _app = _ensure_wx_app(wx_mod)
        try:
            wx_mod.MessageBox(message, "HyperDRC", wx_mod.OK | wx_mod.ICON_ERROR)
        finally:
            del _app
    else:
        print(message, file=err)


def run_ipc_action(binary=None, kipy_mod=None, wx_mod=None, pool=None, env=None,
                   show_ui=True, inject_markers=None, board_transport=None, out=None, err=None):
    """Connect to KiCad via IPC, check the open board, optionally add markers, and show findings.

    Returns 0 when clean, 2 when violations exist, 3 when incomplete, or 1 on error.
    """
    env = os.environ if env is None else env
    out = sys.stdout if out is None else out
    err = sys.stderr if err is None else err
    active_wx = _optional_wx(wx_mod) if show_ui else None
    checker = binary if binary is not None else find_checker(env=env)
    if not checker:
        _report_error(
            "hyperdrc binary not found. Put it in the plugin's bin folder, on the PATH, or set HYPERDRC.",
            active_wx,
            err,
        )
        return 1
    try:
        mode = resolve_board_transport(board_transport, env=env)
        active_kipy = _resolve_kipy(kipy_mod)
        client = connect_kicad(kipy_mod=active_kipy, env=env)
        board = open_board(client)
        report = check_ipc_board(board, checker, pool=pool, board_transport=mode)
    except Exception as exc:
        _report_error("HyperDRC failed: %s" % exc, active_wx, err)
        return 1

    want_markers = _want_inject_markers(inject_markers, env)
    status_text = ""
    markers_done = False
    if want_markers and report.get("violations"):
        status_text = format_marker_status(inject_markers_for_report(board, report, kipy_mod=active_kipy))
        markers_done = True

    latest_report = [report]

    def on_inject():
        return format_marker_status(inject_markers_for_report(board, latest_report[0], kipy_mod=active_kipy))

    def bg_factory(on_result, on_error, dispatch_ui):
        def on_bg_result(new_report):
            latest_report[0] = new_report
            on_result(new_report)

        return create_ipc_background_checker(
            board,
            checker,
            on_bg_result,
            on_error=on_error,
            pool=pool,
            board_transport=mode,
            initial_hash=current_ipc_board_hash(board, pool=pool),
            dispatch_ui=dispatch_ui,
        )

    if active_wx is not None:
        _app = _ensure_wx_app(active_wx)
        try:
            show_findings_wx(
                active_wx,
                report,
                lambda v: select_violation_ipc(board, v),
                on_inject_markers=on_inject,
                markers_injected=markers_done,
                status_text=status_text,
                background_factory=bg_factory,
            )
        finally:
            del _app
    else:
        print(summary(report), file=out)
        if status_text:
            print(status_text, file=out)
    if report.get("violations"):
        return 2
    return 3 if report.get("complete") is False else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="Check the open KiCad board with HyperDRC via IPC.")
    ap.add_argument(
        "--inject-markers",
        action="store_true",
        default=None,
        help="Add one HyperDRC DRC marker per finding to the open board via InjectDrcError.",
    )
    ap.add_argument(
        "--board-transport",
        choices=VALID_BOARD_TRANSPORTS,
        default=None,
        help="Live board transfer mode: auto (default), get_as_string, or save_copy.",
    )
    args = ap.parse_args(argv)
    try:
        return run_ipc_action(
            inject_markers=True if args.inject_markers else None,
            board_transport=args.board_transport,
        )
    finally:
        IPC_POOL.close_all()


if __name__ == "__main__":  # pragma: no cover
    sys.exit(main())
