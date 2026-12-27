#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""KiCad 10.0.9 IPC plugin entry point using kicad-python (kipy).

This module requires no SWIG pcbnew module. It connects to a running KiCad editor over the
IPC API, reads the open board, checks it through the shared Protocol v1 --serve pool
(serve_client.py), displays findings with the shared UI helpers (findings.py), selects
items in the editor on click, and optionally injects one HyperDRC DRC marker per finding
through KiCad's InjectDrcError IPC call.
"""
import argparse
import atexit
import html
import importlib
import math
import os
import sys
import tempfile
import threading
import time

if __package__:
    from .background import (
        BackgroundChecker,
        board_snapshot,
        hash_snapshot,
        make_serve_runner,
        read_optional_bytes,
    )
    from .findings import (
        FROM_TO_ORDER,
        active_violations,
        board_line_source,
        canonical_board_key,
        excluded_violation_count,
        find_checker,
        show_findings_wx,
        summary,
        sync_rule_files,
        violation_count,
    )
    from .serve_client import ServePool
else:  # pragma: no cover - direct execution as a script from a terminal
    _PACKAGE_ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
    if _PACKAGE_ROOT not in sys.path:
        sys.path.insert(0, _PACKAGE_ROOT)
    from hyperdrc.background import (  # noqa: E402
        BackgroundChecker,
        board_snapshot,
        hash_snapshot,
        make_serve_runner,
        read_optional_bytes,
    )
    from hyperdrc.findings import (  # noqa: E402
        FROM_TO_ORDER,
        active_violations,
        board_line_source,
        canonical_board_key,
        excluded_violation_count,
        find_checker,
        show_findings_wx,
        summary,
        sync_rule_files,
        violation_count,
    )
    from hyperdrc.serve_client import ServePool  # noqa: E402

# KiCad 10.0.9 api/proto/board/board_commands.proto: enum DrcSeverity.
DRS_WARNING = 1
DRS_ERROR = 2
DRS_EXCLUSION = 3

_INT32_MIN = -(1 << 31)
_INT32_MAX = (1 << 31) - 1
_TRUTHY_ENV = {"1", "true", "yes", "on"}
VALID_BOARD_TRANSPORTS = ("auto", "get_as_string", "save_copy", "direct")

# KiCad formats the whole board on its UI thread. Large boards can take
# longer than kicad-python's default two seconds.
IPC_TIMEOUT_MS = 120_000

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
    kwargs = {"timeout_ms": IPC_TIMEOUT_MS}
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


class DocumentError(RuntimeError):
    """The IPC server cannot confirm that the original document is open."""


class _BoardSession:
    """Bind an action to one editor document, including its project directory."""

    def __init__(self, client, board):
        self.client = client
        self.identity = self._identity(board.document)
        # kicad-python 0.9.3 shares a single request/reply socket.
        self.lock = threading.Lock()
        # A slow check can outlive stop() and share its server with a restart.
        self.runner_lock = threading.Lock()

    @staticmethod
    def _identity(doc):
        project = getattr(doc, "project", None)
        folder = getattr(project, "path", "")
        name = getattr(doc, "board_filename", "")
        if not name or not (os.path.isabs(name) or os.path.isabs(folder)):
            raise DocumentError("Cannot identify the open board. Save the board and run HyperDRC again.")
        return doc.type, name, folder, getattr(project, "name", "")

    def validate_result(self):
        with self.lock:
            self.require_current()

    def require_current(self):
        # KiCad 10.0.9 validateDocumentInternal checks only the board filename.
        # get_board() also returns just the first document if several are open.
        try:
            docs = self.client.get_open_documents(self.identity[0])
            if len(docs) == 1 and self._identity(docs[0]) == self.identity:
                return
        except Exception as exc:
            raise DocumentError("Cannot verify the open board: %s" % exc) from exc
        raise DocumentError("The open board changed. Run HyperDRC again.")


def resolve_board_transport(board_transport=None, env=None):
    """Resolve the IPC live-board transfer mode."""
    env = os.environ if env is None else env
    raw = board_transport if board_transport is not None else env.get("HYPERDRC_IPC_TRANSPORT", "auto")
    mode = str(raw).strip().lower() or "auto"
    if mode not in VALID_BOARD_TRANSPORTS:
        raise ValueError("unknown board transport %r (expected one of %s)" % (mode, ", ".join(VALID_BOARD_TRANSPORTS)))
    return mode


def _board_bytes(board, mode):
    if mode == "save_copy":
        return None
    get_as_string = getattr(board, "get_as_string", None)
    if not callable(get_as_string):
        if mode in ("get_as_string", "direct"):
            raise RuntimeError("KiCad IPC board does not expose get_as_string")
        return None
    text = get_as_string()
    if not isinstance(text, str) or not text:
        raise RuntimeError("KiCad IPC returned empty board text")
    return text.encode("utf-8")


def ipc_rule_paths(board, source):
    """KiCad 10.0.9 uses the board name for rules and the project name for settings."""
    project = getattr(getattr(board, "document", None), "project", None)
    base = os.path.splitext(source)[0] if source else None
    if getattr(project, "name", ""):
        folder = getattr(project, "path", "")
        if not folder or not os.path.isabs(folder) or not os.path.isdir(folder):
            raise RuntimeError("Cannot verify the active KiCad project directory")
        rules = os.path.join(folder, os.path.basename(base) + ".kicad_dru") if base else None
        return rules, os.path.join(folder, project.name + ".kicad_pro")
    return base and base + ".kicad_dru", base and base + ".kicad_pro"


def ipc_snapshot(board, data, source):
    rules, project = ipc_rule_paths(board, source)
    return data, read_optional_bytes(rules), read_optional_bytes(project)


def _check_copy_project(board):
    # SavePcbCopy calls SaveProjectLocalSettings even with include_project=False.
    # In 10.0.9 this saves the active project if it exists in a writable folder.
    _, path = ipc_rule_paths(board, board_file_path(board))
    if not path or not os.path.isabs(path):
        raise RuntimeError("Cannot verify the active KiCad project directory")
    try:
        os.lstat(path)
    except FileNotFoundError:
        return
    os.stat(path)  # Reject a broken project link before requesting a save.
    if os.access(os.path.dirname(path), os.W_OK):
        raise RuntimeError("KiCad can save the active project during save_as(). "
                           "Use get_as_string or a disposable board in a read-only directory.")


def save_board_copy(board, destination, clock=time.perf_counter):
    """Stage a board-only copy and return the time spent in the IPC call."""
    save_as = getattr(board, "save_as", None)
    save_copy = getattr(board, "save_copy", None)
    if not callable(save_as) and not callable(save_copy):
        raise RuntimeError("KiCad IPC board does not expose save_as or save_copy")
    _check_copy_project(board)
    # KiCad 10.0.9 can return success after a failed SavePcbCopy. Give each
    # request a new absolute path so an old copy cannot pass as a new one.
    with tempfile.TemporaryDirectory(dir=os.path.dirname(os.path.abspath(destination))) as tmp:
        path = os.path.join(tmp, "board.kicad_pcb")
        start = clock()
        if callable(save_as):
            # kicad-python calls SaveCopyOfDocument. We copy saved rules separately.
            save_as(path, overwrite=False, include_project=False)
        else:
            save_copy(path)
        elapsed = clock() - start
        if not os.path.isfile(path) or not os.path.getsize(path):
            raise RuntimeError("KiCad IPC did not write a nonempty board copy")
        os.replace(path, destination)
        return elapsed


def _write_board_staging(board, staging, mode):
    data = _board_bytes(board, mode)
    if data is None:
        save_board_copy(board, staging)
    else:
        with open(staging, "wb") as f:
            f.write(data)


def write_ipc_board_copy(board, src, work_dir, board_transport="auto", session=None):
    """Write the live IPC board to a stable path in work_dir and sync saved rules and project settings."""
    mode = resolve_board_transport(board_transport)
    name = os.path.basename(src) if src else "board.kicad_pcb"
    copy = os.path.join(work_dir, name)
    staging = os.path.join(work_dir, ".staging-" + name)
    try:
        if session is not None:
            session.require_current()
        _write_board_staging(board, staging, mode)
        if session is not None:
            session.require_current()
        os.replace(staging, copy)
    except Exception:
        if os.path.exists(staging):
            os.remove(staging)
        raise
    sync_rule_files(copy, *ipc_rule_paths(board, src))
    return copy


def violation_uuids(violation, *, require_all=False):
    """Return deduplicated nonempty item UUID strings for one violation."""
    uuids = []
    seen = set()
    refs = violation.get("items", [])
    if require_all and not isinstance(refs, list):
        raise RuntimeError("Cannot read the finding items.")
    for ref in refs:
        uid = ref.get("uuid") if isinstance(ref, dict) else None
        if not isinstance(uid, str) or not uid or any(c.isspace() for c in uid):
            # Selection can use a subset. A marker must name every item.
            if require_all:
                raise RuntimeError("A finding item has no valid ID. Check the board again.")
            continue
        if uid.lower() not in seen:
            seen.add(uid.lower())
            uuids.append(uid)
    return uuids


def _resolve_items(board, uuids):
    if not uuids:
        return []
    get_by_id = getattr(board, "get_items_by_id", None)
    if not callable(get_by_id):
        raise RuntimeError("Cannot look up finding items in KiCad.")
    if getattr(board, "client", None) is not None:
        # kicad-python copies these messages into GetItemsById.items.
        from kipy.proto.common.types import KIID
        uuids = [KIID(value=uid) for uid in uuids]
    return list(get_by_id(uuids))


def select_violation_ipc(board, violation, session=None):
    """Select the items of one violation in KiCad over the IPC API without raising on stale IDs."""
    uuids = violation_uuids(violation)
    clear = getattr(board, "clear_selection", None)
    if callable(clear):
        if session is not None:
            session.require_current()
        try:
            clear()
        except Exception:
            return []
    try:
        # Selection can accept IDs directly. Marker creation needs a lookup.
        items = _resolve_items(board, uuids) if callable(getattr(board, "get_items_by_id", None)) else uuids
    except Exception:
        return []  # Items can disappear after a background check.
    add_sel = getattr(board, "add_to_selection", None)
    if items and callable(add_sel):
        if session is not None:
            session.require_current()
        try:
            add_sel(items)
        except Exception:
            return []
    return items


def marker_message(violation, source=None):
    """Build a DRC marker message that always starts with 'HyperDRC'."""
    desc = violation.get("description") or violation.get("type") or "DRC violation"
    if any(item.get("line") for item in violation.get("items", []) if isinstance(item, dict)):
        desc = "%s (board lines in %s)" % (desc, board_line_source(source))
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


def _marker_items(board, uuids):
    # KiCad 10.0.9 copies IDs into markers without checking them.
    # GetItemsById can return only the subset that still exists.
    items = _resolve_items(board, uuids)
    if len(items) != len(uuids):
        raise RuntimeError("The finding items have changed. An item is missing. Check the board again.")
    found = set()
    for item in items:
        item_id = getattr(item, "id", item)
        uid = getattr(item_id, "value", item_id)
        if isinstance(uid, str):
            found.add(uid.lower())
    if found != {uid.lower() for uid in uuids}:
        raise RuntimeError("The finding items have changed. Check the board again.")
    return items


def _marker_id(reply):
    marker = getattr(reply, "marker", reply)
    value = getattr(marker, "value", marker)
    if not isinstance(value, str) or not value.strip():
        raise RuntimeError("KiCad returned no marker ID")
    return value


def inject_violation_marker(board, violation, kipy_mod=None, source=None, session=None):
    """Create one KiCad DRC marker for `violation` via InjectDrcError and return its marker ID."""
    uuids = violation_uuids(violation, require_all=True)
    msg = marker_message(violation, source)
    sev = marker_severity(violation, kipy_mod=kipy_mod)
    x_nm, y_nm = marker_position_nm(violation)

    inject_fn = getattr(board, "inject_drc_error", None)
    if callable(inject_fn):
        items = _marker_items(board, uuids)
        pos_arg = _make_vector2(x_nm, y_nm, kipy_mod=kipy_mod)
        if session is not None:
            session.require_current()
        return _marker_id(inject_fn(severity=sev, message=msg, position=pos_arg, items=items))

    # kicad-python 0.9.3 exposes the command through the board's public client.
    send = getattr(getattr(board, "client", None), "send", None)
    if callable(send):
        try:
            from kipy.proto.board.board_commands_pb2 import InjectDrcError, InjectDrcErrorResponse
        except ImportError as exc:
            raise MarkerUnsupportedError("Update kicad-python to use InjectDrcError") from exc
        _marker_items(board, uuids)
        req = InjectDrcError(board=board.document, severity=sev, message=msg)
        req.position.x_nm, req.position.y_nm = x_nm, y_nm
        for uid in uuids:
            req.items.add(value=uid)
        if session is not None:
            session.require_current()
        return _marker_id(send(req, InjectDrcErrorResponse))

    send_fn = getattr(board, "send_command", None)
    proto_cls = getattr(kipy_mod, "InjectDrcError", None) if kipy_mod is not None else None
    if callable(send_fn) and callable(proto_cls):
        _marker_items(board, uuids)
        kiid_cls = getattr(kipy_mod, "KIID", None)
        proto_items = [kiid_cls(value=u) for u in uuids] if callable(kiid_cls) else list(uuids)
        req = proto_cls(
            board=getattr(board, "document", None),
            severity=sev,
            message=msg,
            position=_make_vector2(x_nm, y_nm, kipy_mod=kipy_mod),
            items=proto_items,
        )
        if session is not None:
            session.require_current()
        return _marker_id(send_fn(req))

    raise MarkerUnsupportedError(
        "KiCad IPC client does not support InjectDrcError. Use KiCad 10.0.9 and kicad-python 0.9.3."
    )


def inject_markers_for_report(board, report, kipy_mod=None, session=None):
    """Inject one HyperDRC marker per active violation; return {'created': [...], 'errors': [...]}."""
    created = []
    errors = []
    for violation in active_violations(report):
        try:
            marker_id = inject_violation_marker(board, violation, kipy_mod=kipy_mod,
                                                source=report.get("source"), session=session)
            created.append(marker_id)
        except (MarkerUnsupportedError, DocumentError) as exc:
            errors.append(str(exc))
            break
        except Exception as exc:
            errors.append(str(exc))
            if hasattr(exc, "code"):
                try:
                    from kipy.errors import ApiError
                    from kipy.proto.common import ApiStatusCode
                except ImportError:
                    continue
                if isinstance(exc, ApiError) and exc.code in (ApiStatusCode.AS_UNHANDLED, ApiStatusCode.AS_UNIMPLEMENTED):
                    break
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
    """Return the digest of the last checked snapshot, or None if absent."""
    active_pool = IPC_POOL if pool is None else pool
    src = board_file_path(board)
    name = os.path.basename(src) if src else "board.kicad_pcb"
    key = canonical_board_key(src)
    copy = os.path.join(active_pool.work_dir_for(key), name)
    board_bytes = read_optional_bytes(copy)
    if board_bytes is None:
        return active_pool.direct_hash(key)
    return hash_snapshot(*board_snapshot(board_bytes, copy))


def make_ipc_snapshot_provider(board, work_dir, board_transport="auto", session=None):
    """Return a callable returning (board, custom rules, project) from an IPC board."""
    mode = resolve_board_transport(board_transport)

    def capture():
        src = board_file_path(board)
        data = _board_bytes(board, mode)
        if data is None:
            name = os.path.basename(src) if src else "board.kicad_pcb"
            os.makedirs(work_dir, exist_ok=True)
            staging = os.path.join(work_dir, ".poll-" + name)
            try:
                save_board_copy(board, staging)
                with open(staging, "rb") as f:
                    data = f.read()
            finally:
                if os.path.exists(staging):
                    os.remove(staging)
        if session is not None:
            session.require_current()
        return ipc_snapshot(board, data, src)

    def provide():
        if session is None:
            return capture()
        with session.lock:
            session.require_current()
            return capture()

    return provide


def create_ipc_background_checker(board, binary, on_result, on_error=None,
                                  pool=None, board_transport="auto",
                                  initial_hash=None, dispatch_ui=None, session=None, **kwargs):
    """Build a BackgroundChecker wired to ServePool for one IPC board."""
    active_pool = IPC_POOL if pool is None else pool
    src = board_file_path(board)
    name = os.path.basename(src) if src else "board.kicad_pcb"
    key = canonical_board_key(src)
    work_dir = active_pool.work_dir_for(key)
    mode = resolve_board_transport(board_transport)
    provider = make_ipc_snapshot_provider(board, work_dir, board_transport=mode, session=session)
    runner = make_serve_runner(active_pool, key, binary, board_name=name, direct=mode == "direct",
                               lock=session.runner_lock if session else None)
    return BackgroundChecker(
        provider,
        runner,
        on_result,
        on_error=on_error,
        initial_hash=initial_hash,
        validate_result=session.validate_result if session else None,
        dispatch_ui=dispatch_ui,
        **kwargs,
    )


def check_ipc_board(board, binary, pool=None, board_transport="auto", session=None):
    """Check one IPC board through the shared persistent --serve pool."""
    active_pool = IPC_POOL if pool is None else pool
    src = board_file_path(board)
    key = canonical_board_key(src)
    work_dir = active_pool.work_dir_for(key)
    mode = resolve_board_transport(board_transport)
    if mode == "direct":
        name = os.path.basename(src) if src else "board.kicad_pcb"
        snapshot = make_ipc_snapshot_provider(board, work_dir, mode, session)()
        return make_serve_runner(active_pool, key, binary, board_name=name, direct=True)(*snapshot)
    copy = write_ipc_board_copy(board, src, work_dir, board_transport=mode, session=session)
    return active_pool.check(key, binary, copy)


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


def _toolbar_detail(message):
    # KiCad reads stderr only after exit and displays it as HTML in Messages.
    # Keep a long diagnostic from filling the pipe or hiding the result.
    line = " ".join(message.split())
    return html.escape(line if len(line) <= 160 else line[:157] + "...", quote=False)


def _report_error(message, wx_mod, err, toolbar):
    if wx_mod is not None and hasattr(wx_mod, "MessageBox"):
        _app = _ensure_wx_app(wx_mod)
        try:
            wx_mod.MessageBox(message, "HyperDRC", wx_mod.OK | wx_mod.ICON_ERROR)
        finally:
            del _app
    else:
        print(_toolbar_detail(message) if toolbar else message, file=err)


def _toolbar_message(report, status_text):
    # KiCad 10.0.9 discards stdout. Its Messages window does not wrap lines.
    count = violation_count(report)
    excluded = excluded_violation_count(report)
    head = "wxPython is unavailable. %d violation%s" % (count, "" if count == 1 else "s")
    if excluded:
        head += ", %d excluded" % excluded
    lines = [head + "."]
    if report.get("complete") is False:
        lines.append("The check is incomplete. Run KiCad's DRC.")
        if any(note.startswith(FROM_TO_ORDER) for note in report.get("notes", [])):
            lines.append("KiCad can select a different path for fromTo().")
    lines.append("HyperDRC checked %s." % board_line_source(report.get("source")))
    if status_text:
        lines.append(_toolbar_detail(status_text))
    lines.append("For details, run python3 hyperdrc/ipc_action.py in the plugin folder.")
    return "\n".join(lines)


def run_ipc_action(binary=None, kipy_mod=None, wx_mod=None, pool=None, env=None,
                   show_ui=True, inject_markers=None, board_transport=None, out=None, err=None,
                   toolbar=False):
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
            toolbar,
        )
        return 1
    want_markers = _want_inject_markers(inject_markers, env)
    try:
        mode = resolve_board_transport(board_transport, env=env)
        active_kipy = _resolve_kipy(kipy_mod)
        client = connect_kicad(kipy_mod=active_kipy, env=env)
        board = open_board(client)
        session = _BoardSession(client, board)
        report = check_ipc_board(board, checker, pool=pool, board_transport=mode, session=session)
        session.require_current()
        checked_hash = current_ipc_board_hash(board, pool=pool) if active_wx or want_markers else None
    except Exception as exc:
        _report_error("HyperDRC failed: %s" % exc, active_wx, err, toolbar)
        return 1

    latest_report = report

    def on_select(violation):
        with session.lock:
            return select_violation_ipc(board, violation, session)

    def on_inject():
        # A dialog can stay open across edits even with polling turned off.
        # Compare all three inputs before the first marker modifies the board.
        try:
            with tempfile.TemporaryDirectory() as work:
                snapshot = make_ipc_snapshot_provider(board, work, mode, session)()
            if hash_snapshot(*snapshot) != checked_hash:
                return "The board or rules changed. Check the board again.", False
            with session.lock:
                result = inject_markers_for_report(board, latest_report, kipy_mod=active_kipy, session=session)
        except Exception as exc:
            return "Could not add HyperDRC markers: %s" % exc, False
        return format_marker_status(result), bool(result["created"])

    status_text = ""
    markers_done = False
    if want_markers and active_violations(report):
        status_text, markers_done = on_inject()

    first_enable = True

    def bg_factory(on_result, on_error, dispatch_ui):
        nonlocal first_enable
        initial = checked_hash if first_enable else None
        first_enable = False

        def on_bg_result(result):
            nonlocal latest_report, checked_hash
            new_report, checked_hash = result
            latest_report = new_report
            on_result(new_report)

        return create_ipc_background_checker(
            board,
            checker,
            on_bg_result,
            on_error=on_error,
            pool=pool,
            board_transport=mode,
            initial_hash=initial,
            include_hash=True,
            dispatch_ui=dispatch_ui,
            session=session,
        )

    if active_wx is not None:
        _app = _ensure_wx_app(active_wx)
        try:
            show_findings_wx(
                active_wx,
                report,
                on_select,
                on_inject_markers=on_inject,
                markers_injected=markers_done,
                status_text=status_text,
                background_factory=bg_factory,
            )
        finally:
            del _app
    elif toolbar:
        print(_toolbar_message(report, status_text), file=err)
    else:
        print(summary(report), file=out)
        if status_text:
            print(status_text, file=out)
    if violation_count(report):
        return 2
    return 3 if report.get("complete") is False else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="Check the open KiCad board with HyperDRC via IPC.")
    ap.add_argument(
        "--inject-markers",
        action="store_true",
        default=None,
        help="Add one HyperDRC DRC marker per finding via InjectDrcError. This modifies the open board.",
    )
    ap.add_argument(
        "--board-transport",
        choices=VALID_BOARD_TRANSPORTS,
        default=None,
        help="Use get_as_string by default. direct sends the text to the checker over the pipe. "
             "save_copy uses save_as and requires a safe project directory.",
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
