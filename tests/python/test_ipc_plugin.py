#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for the KiCad 10 and 11 IPC plugin (plugin.json + kipy + InjectDrcError markers)."""
import importlib
import io
import json
import math
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
import types
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent.parent
PLUGIN = ROOT / "kicad_plugin"
sys.path.insert(0, str(PLUGIN))
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests" / "python"))

import check_schema  # noqa: E402
from test_plugin import BOARD, FakeServeProcess, make_fake_wx  # noqa: E402

try:
    import jsonschema  # noqa: F401
    HAS_JSONSCHEMA = True
except ImportError:
    HAS_JSONSCHEMA = False

# Exact identifier rules from KiCad 10.0.9 api.v1.schema.json and common/api/api_plugin.cpp.
KICAD_PLUGIN_ID_SCHEMA_RE = re.compile(r"^[a-zA-Z][-_a-zA-Z0-9.]{0,98}[a-zA-Z0-9]$")
KICAD_PLUGIN_ID_RDNS_RE = re.compile(r"^[a-zA-Z]{2,}(\.([a-zA-Z0-9][a-zA-Z0-9-]*[a-zA-Z0-9]|[a-zA-Z0-9])){2,}$")
KICAD_ACTION_ID_RE = re.compile(r"^[a-zA-Z][-_a-zA-Z0-9.]{0,48}[a-zA-Z0-9]$")
VALID_SCOPES = {"pcb", "schematic", "footprint", "symbol", "project_manager"}


class FakeDocument:
    def __init__(self, board_filename, project_path=""):
        self.board_filename = board_filename
        self.project = types.SimpleNamespace(path=project_path) if project_path else None


class FakeIpcBoard:
    def __init__(self, text=BOARD, filename="board.kicad_pcb", project_path="",
                 use_save_copy=False, by_id=None, inject_errors=None, with_inject=True):
        self.document = FakeDocument(filename, project_path) if filename else None
        self._text = text
        self._by_id = dict(by_id or {})
        self.cleared = 0
        self.selected = []
        self.injected = []
        self._inject_errors = list(inject_errors or [])
        if use_save_copy:
            self.get_as_string = None
            self.save_copy = self._save_copy
        else:
            self.get_as_string = lambda: self._text
        if with_inject:
            self.inject_drc_error = self._inject_drc_error

    def _save_copy(self, path, overwrite=True):
        assert overwrite
        Path(path).write_text(self._text, encoding="utf-8")

    def clear_selection(self):
        self.cleared += 1
        self.selected = []

    def get_items_by_id(self, ids):
        return [self._by_id[i] for i in ids if i in self._by_id]

    def add_to_selection(self, items):
        self.selected.extend(items)

    def _inject_drc_error(self, severity, message, position, items):
        if self._inject_errors:
            err = self._inject_errors.pop(0)
            if err is not None:
                raise err
        marker_id = "marker-%d" % (len(self.injected) + 1)
        self.injected.append({
            "id": marker_id,
            "severity": severity,
            "message": message,
            "position": position,
            "items": list(items),
        })
        return marker_id


class FakeKipyModule:
    def __init__(self, board=None, connect_error=None, ping_error=None, board_error=None):
        self.calls = []
        self._board = board
        self._connect_error = connect_error
        self._ping_error = ping_error
        self._board_error = board_error

    def KiCad(self, **kwargs):
        self.calls.append(kwargs)
        if self._connect_error is not None:
            raise self._connect_error
        parent = self

        class Client:
            def ping(self):
                if parent._ping_error is not None:
                    raise parent._ping_error

            def get_board(self):
                if parent._board_error is not None:
                    raise parent._board_error
                return parent._board

        return Client()


class ManifestTests(unittest.TestCase):
    def test_plugin_json_matches_kicad_api_v1_schema(self):
        manifest_path = PLUGIN / "plugin.json"
        self.assertTrue(manifest_path.is_file())
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        for key in ("identifier", "name", "description", "runtime", "actions"):
            self.assertIn(key, manifest)
        self.assertRegex(manifest["identifier"], KICAD_PLUGIN_ID_SCHEMA_RE)
        self.assertRegex(manifest["identifier"], KICAD_PLUGIN_ID_RDNS_RE)
        self.assertLessEqual(len(manifest["name"]), 200)
        self.assertLessEqual(len(manifest["description"]), 500)
        self.assertEqual(manifest["runtime"]["type"], "python")
        self.assertIsInstance(manifest["actions"], list)
        self.assertTrue(manifest["actions"])

        seen_ids = set()
        for action in manifest["actions"]:
            for key in ("identifier", "name", "description", "entrypoint"):
                self.assertIn(key, action)
            self.assertRegex(action["identifier"], KICAD_ACTION_ID_RE)
            self.assertNotIn(action["identifier"], seen_ids)
            seen_ids.add(action["identifier"])
            self.assertTrue(set(action.get("scopes", [])).issubset(VALID_SCOPES))
            self.assertIn("pcb", action.get("scopes", []))
            entry = PLUGIN / action["entrypoint"]
            self.assertTrue(entry.is_file(), f"missing entrypoint: {entry}")

        reqs = PLUGIN / "requirements.txt"
        self.assertTrue(reqs.is_file())
        self.assertIn("kicad-python", reqs.read_text(encoding="utf-8"))

        # Validate against KiCad 10.0.9's bundled api.v1.schema.json when present locally.
        for candidate in (
            Path("/tmp/hyperdrc-831aa137/kicad-10.0.9/api/schemas/api.v1.schema.json"),
            Path("/tmp/hyperdrc-831aa137/kicad-10.0.9/resources/schemas/api.v1.schema.json"),
        ):
            if HAS_JSONSCHEMA and candidate.is_file():
                schema = json.loads(candidate.read_text(encoding="utf-8"))
                jsonschema.Draft7Validator(schema).validate(manifest)
                break


class IpcPluginTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self._saved_modules = {k: sys.modules.get(k) for k in ("pcbnew", "wx", "kipy")}
        # KiCad 11 has no SWIG pcbnew module.
        sys.modules["pcbnew"] = None
        sys.modules["wx"] = None
        sys.modules["kipy"] = None
        for mod in ("hyperdrc", "hyperdrc.ipc_action", "hyperdrc.findings", "hyperdrc.serve_client"):
            sys.modules.pop(mod, None)
        self.ipc = importlib.import_module("hyperdrc.ipc_action")
        self.sc = importlib.import_module("hyperdrc.serve_client")

    def tearDown(self):
        self.ipc.IPC_POOL.close_all()
        for k, v in self._saved_modules.items():
            if v is None:
                sys.modules.pop(k, None)
            else:
                sys.modules[k] = v
        shutil.rmtree(self.tmp)

    def test_connect_errors_and_env_forwarding(self):
        with self.assertRaises(RuntimeError) as cm:
            self.ipc.connect_kicad(kipy_mod=None, env={})
        self.assertIn("kicad-python", str(cm.exception))

        bad_conn = FakeKipyModule(connect_error=ConnectionRefusedError("no socket"))
        with self.assertRaises(RuntimeError) as cm:
            self.ipc.connect_kicad(kipy_mod=bad_conn, env={"KICAD_API_SOCKET": "ipc:///tmp/k.sock", "KICAD_API_TOKEN": "tok"})
        self.assertIn("did not answer", str(cm.exception))
        self.assertEqual(bad_conn.calls, [{"socket_path": "ipc:///tmp/k.sock", "kicad_token": "tok"}])

        bad_ping = FakeKipyModule(ping_error=TimeoutError("timed out"))
        with self.assertRaises(RuntimeError) as cm:
            self.ipc.connect_kicad(kipy_mod=bad_ping, env={})
        self.assertIn("timed out", str(cm.exception))

        c_none = self.ipc.connect_kicad(kipy_mod=FakeKipyModule(board=None), env={})
        with self.assertRaises(RuntimeError) as cm:
            self.ipc.open_board(c_none)
        self.assertIn("no board is open", str(cm.exception))

        c_err = self.ipc.connect_kicad(kipy_mod=FakeKipyModule(board_error=RuntimeError("busy")), env={})
        with self.assertRaises(RuntimeError) as cm:
            self.ipc.open_board(c_err)
        self.assertIn("busy", str(cm.exception))

    def test_board_file_path_variants_and_write_copy(self):
        b_rel = FakeIpcBoard(filename="sub.kicad_pcb", project_path=self.tmp)
        self.assertEqual(self.ipc.board_file_path(b_rel), os.path.join(self.tmp, "sub.kicad_pcb"))

        abs_path = os.path.join(self.tmp, "abs.kicad_pcb")
        b_abs = FakeIpcBoard(filename=abs_path, project_path="/ignored")
        self.assertEqual(self.ipc.board_file_path(b_abs), abs_path)

        b_fn = types.SimpleNamespace(get_file_name=lambda: abs_path)
        self.assertEqual(self.ipc.board_file_path(b_fn), abs_path)
        b_name = types.SimpleNamespace(name="named.kicad_pcb")
        self.assertEqual(self.ipc.board_file_path(b_name), "named.kicad_pcb")

        work = os.path.join(self.tmp, "work")
        os.makedirs(work)
        b_save = FakeIpcBoard(use_save_copy=True, filename=abs_path)
        copied = self.ipc.write_ipc_board_copy(b_save, abs_path, work)
        self.assertEqual(Path(copied).read_text(encoding="utf-8"), BOARD)

        b_empty = FakeIpcBoard(text="", filename=abs_path)
        with self.assertRaises(RuntimeError):
            self.ipc.write_ipc_board_copy(b_empty, abs_path, work)

        with self.assertRaises(RuntimeError):
            self.ipc.write_ipc_board_copy(types.SimpleNamespace(), abs_path, work)

        def failing_save(path, overwrite=True):
            Path(path).write_text("partial", encoding="utf-8")
            raise IOError("disk full")

        b_fail = types.SimpleNamespace(save_copy=failing_save)
        with self.assertRaises(IOError):
            self.ipc.write_ipc_board_copy(b_fail, abs_path, work)
        self.assertFalse(os.path.exists(os.path.join(work, ".staging-abs.kicad_pcb")))

        # Explicit board_transport modes and HYPERDRC_IPC_TRANSPORT validation.
        self.assertEqual(self.ipc.resolve_board_transport(None, env={}), "auto")
        self.assertEqual(self.ipc.resolve_board_transport(None, env={"HYPERDRC_IPC_TRANSPORT": "save_copy"}), "save_copy")
        with self.assertRaises(ValueError):
            self.ipc.resolve_board_transport("bogus")

        b_both = FakeIpcBoard(text=BOARD, filename=abs_path)
        b_both.save_copy = b_both._save_copy
        self.ipc.write_ipc_board_copy(b_both, abs_path, work, board_transport="get_as_string")
        self.ipc.write_ipc_board_copy(b_both, abs_path, work, board_transport="save_copy")
        with self.assertRaises(RuntimeError):
            self.ipc.write_ipc_board_copy(b_save, abs_path, work, board_transport="get_as_string")
        with self.assertRaises(RuntimeError):
            self.ipc.write_ipc_board_copy(FakeIpcBoard(text=BOARD, filename=abs_path), abs_path, work, board_transport="save_copy")

    def test_select_violation_ipc_and_stale_uuid_resilience(self):
        b = FakeIpcBoard(by_id={"t1": "item1", "t2": "item2"})
        selected = self.ipc.select_violation_ipc(
            b,
            {"items": ["not-a-dict", {"uuid": "t1"}, {"uuid": "T1"}, {"uuid": ""}, {"uuid": "t2"}]},
        )
        self.assertEqual(b.cleared, 1)
        self.assertEqual(selected, ["item1", "item2"])
        self.assertEqual(b.selected, ["item1", "item2"])

        self.assertEqual(self.ipc.select_violation_ipc(b, {"items": []}), [])
        self.assertEqual(b.cleared, 2)

        direct_selected = []
        plain = types.SimpleNamespace(add_to_selection=lambda xs: direct_selected.extend(xs))
        self.assertEqual(self.ipc.select_violation_ipc(plain, {"items": [{"uuid": "u1"}]}), ["u1"])
        self.assertEqual(direct_selected, ["u1"])

        # RPC errors during clear_selection, get_items_by_id, or add_to_selection return [] safely.
        bad_clear = types.SimpleNamespace(clear_selection=mock.Mock(side_effect=RuntimeError("busy")))
        self.assertEqual(self.ipc.select_violation_ipc(bad_clear, {"items": [{"uuid": "u1"}]}), [])

        bad_lookup = types.SimpleNamespace(get_items_by_id=mock.Mock(side_effect=RuntimeError("stale")))
        self.assertEqual(self.ipc.select_violation_ipc(bad_lookup, {"items": [{"uuid": "u1"}]}), [])

        bad_add = types.SimpleNamespace(add_to_selection=mock.Mock(side_effect=RuntimeError("gone")))
        self.assertEqual(self.ipc.select_violation_ipc(bad_add, {"items": [{"uuid": "u1"}]}), [])

    def test_marker_formatting_severity_and_position_conversion(self):
        self.assertEqual(self.ipc.marker_message({"description": "clearance: 0.1 mm < 0.2 mm"}),
                         "HyperDRC: clearance: 0.1 mm < 0.2 mm")
        self.assertEqual(self.ipc.marker_message({"description": "HyperDRC: already prefixed"}),
                         "HyperDRC: already prefixed")
        self.assertEqual(self.ipc.marker_message({"type": "track_dangling"}), "HyperDRC: track_dangling")
        self.assertEqual(self.ipc.marker_message({}), "HyperDRC: DRC violation")

        # Severity mapping without and with kipy enum.
        self.assertEqual(self.ipc.marker_severity({"severity": "warning"}), self.ipc.DRS_WARNING)
        self.assertEqual(self.ipc.marker_severity({"severity": "error"}), self.ipc.DRS_ERROR)
        self.assertEqual(self.ipc.marker_severity({"severity": "exclusion"}), self.ipc.DRS_EXCLUSION)
        self.assertEqual(self.ipc.marker_severity({"severity": "other"}), self.ipc.DRS_ERROR)
        fake_enum = types.SimpleNamespace(
            DrcSeverity=types.SimpleNamespace(DRS_WARNING="W", DRS_ERROR="E", DRS_EXCLUSION="X")
        )
        self.assertEqual(self.ipc.marker_severity({"severity": "warning"}, fake_enum), "W")
        self.assertEqual(self.ipc.marker_severity({"severity": "exclusion"}, fake_enum), "X")

        # Position conversion (mm -> clamped int32 nm) and malformed positions.
        self.assertEqual(self.ipc.marker_position_nm({"pos": [12.345, -6.789]}), (12345000, -6789000))
        self.assertEqual(self.ipc.marker_position_nm({"pos": [5000.0, -5000.0]}), (2147483647, -2147483648))
        for bad in ({}, {"pos": None}, {"pos": [1]}, {"pos": [True, 0]}, {"pos": [math.nan, 0]}, {"pos": [math.inf, 0]}):
            self.assertEqual(self.ipc.marker_position_nm(bad), (0, 0), bad)

    def test_inject_markers_high_level_proto_fallback_and_errors(self):
        # 1. High-level board.inject_drc_error with 0, 1, and 2 items + kipy.geometry.Vector2.from_xy.
        class Vec2:
            def __init__(self, x_nm, y_nm):
                self.x_nm, self.y_nm = x_nm, y_nm

            @classmethod
            def from_xy(cls, x_nm, y_nm):
                return cls(x_nm, y_nm)

        kipy_vec = types.SimpleNamespace(geometry=types.SimpleNamespace(Vector2=Vec2))
        board = FakeIpcBoard(by_id={"u1": "ITEM1", "u2": "ITEM2"})
        report = {
            "violations": [
                {"type": "clearance", "severity": "error", "pos": [1.5, 2.25],
                 "description": "clearance: 0.1 mm < 0.2 mm",
                 "items": [{"uuid": "u1"}, {"uuid": "u2"}]},
                {"type": "track_dangling", "severity": "warning", "pos": [3.0, -4.0],
                 "description": "track_dangling: end unconnected",
                 "items": [{"uuid": "u1"}]},
                {"type": "unconnected_items", "severity": "error", "items": []},
            ]
        }
        res = self.ipc.inject_markers_for_report(board, report, kipy_mod=kipy_vec)
        self.assertEqual(len(res["created"]), 3)
        self.assertEqual(res["errors"], [])
        self.assertEqual(self.ipc.format_marker_status(res), "Added 3 HyperDRC markers to board.")
        for entry in board.injected:
            self.assertTrue(entry["message"].startswith("HyperDRC"), entry)
        self.assertEqual(board.injected[0]["severity"], self.ipc.DRS_ERROR)
        self.assertEqual((board.injected[0]["position"].x_nm, board.injected[0]["position"].y_nm), (1500000, 2250000))
        self.assertEqual(board.injected[0]["items"], ["ITEM1", "ITEM2"])
        self.assertEqual(board.injected[1]["severity"], self.ipc.DRS_WARNING)
        self.assertEqual(board.injected[1]["items"], ["ITEM1"])
        self.assertEqual((board.injected[2]["position"].x_nm, board.injected[2]["position"].y_nm), (0, 0))
        self.assertEqual(board.injected[2]["items"], [])

        # 2. Low-level protobuf send_command fallback + Vector2(x_nm=, y_nm=) + KIID(value=).
        sent = []

        class RawProtoBoard:
            document = "DOC"

            def send_command(self, req):
                sent.append(req)
                return "proto-marker-1"

        kipy_proto = types.SimpleNamespace(
            Vector2=lambda x_nm, y_nm: ("V", x_nm, y_nm),
            KIID=lambda value: ("K", value),
            InjectDrcError=lambda **kw: kw,
        )
        res_proto = self.ipc.inject_markers_for_report(
            RawProtoBoard(),
            {"violations": [{"type": "clearance", "pos": [1, 2], "items": [{"uuid": "abc"}]}]},
            kipy_mod=kipy_proto,
        )
        self.assertEqual(res_proto, {"created": ["proto-marker-1"], "errors": []})
        self.assertEqual(sent[0]["board"], "DOC")
        self.assertEqual(sent[0]["position"], ("V", 1000000, 2000000))
        self.assertEqual(sent[0]["items"], [("K", "abc")])
        self.assertEqual(self.ipc.format_marker_status(res_proto), "Added 1 HyperDRC marker to board.")

        # 3. Partial RPC failure + get_items_by_id failure fallback + plain board without get_items_by_id.
        board_partial = FakeIpcBoard(by_id={"u1": "ITEM1"}, inject_errors=[None, RuntimeError("AS_BUSY")])
        res_partial = self.ipc.inject_markers_for_report(board_partial, report)
        self.assertEqual(len(res_partial["created"]), 2)
        self.assertEqual(res_partial["errors"], ["AS_BUSY"])
        self.assertIn("Added 2 HyperDRC markers (1 failed: AS_BUSY).", self.ipc.format_marker_status(res_partial))

        board_lookup_err = FakeIpcBoard()
        board_lookup_err.get_items_by_id = mock.Mock(side_effect=RuntimeError("lookup error"))
        self.ipc.inject_violation_marker(board_lookup_err, {"type": "x", "items": [{"uuid": "stale"}]})
        self.assertEqual(board_lookup_err.injected[0]["items"], [])

        direct_calls = []
        board_no_lookup = types.SimpleNamespace(inject_drc_error=lambda **kw: direct_calls.append(kw) or "m1")
        self.ipc.inject_violation_marker(board_no_lookup, {"type": "x", "items": [{"uuid": "raw-id"}]})
        self.assertEqual(direct_calls[0]["items"], ["raw-id"])

        # 4. Unsupported KiCad/kipy stops immediately after 1 error instead of repeating N times.
        board_old = FakeIpcBoard(with_inject=False)
        res_old = self.ipc.inject_markers_for_report(board_old, report)
        self.assertEqual(res_old["created"], [])
        self.assertEqual(len(res_old["errors"]), 1)
        self.assertIn("Could not add HyperDRC markers:", self.ipc.format_marker_status(res_old))

    def test_run_ipc_action_opt_in_markers_and_dialog_toggle(self):
        procs = []
        report = {
            "seconds": 0.004,
            "counts": {"clearance": 1},
            "violations": [{
                "type": "clearance",
                "severity": "error",
                "layer": "F.Cu",
                "pos": [2.0, 3.0],
                "description": "clearance: 0.150 mm < 0.200 mm",
                "items": [{"uuid": "t1"}, {"uuid": "t2"}],
            }],
        }

        def popen(cmd, **kw):
            def handler(proc, req):
                if req["op"] == "check":
                    return {"ok": True, "op": "check", "exit_code": 2, "report": report}
                return proc._default_reply(req)

            p = FakeServeProcess(cmd, handler=handler)
            procs.append(p)
            return p

        pool = self.sc.ServePool(popen=popen)
        try:
            board = FakeIpcBoard(filename="demo.kicad_pcb", project_path=self.tmp, by_id={"t1": "I1", "t2": "I2"})
            kipy = FakeKipyModule(board=board)
            messages = []
            dialogs = []
            wx = make_fake_wx(messages, dialogs=dialogs, with_dialog=True)
            wx_apps = []
            wx.GetApp = lambda: None
            wx.App = lambda redirect=False: wx_apps.append(redirect) or object()

            # Default (inject_markers=False): zero InjectDrcError calls until toggled ON in dialog.
            rc = self.ipc.run_ipc_action(binary="hd", kipy_mod=kipy, wx_mod=wx, pool=pool, env={})
            self.assertEqual(rc, 2)
            self.assertEqual(len(procs), 1)
            self.assertEqual(len(board.injected), 0)
            self.assertEqual(len(dialogs), 1)
            dlg = dialogs[0]
            self.assertFalse(dlg.marker_checkbox.GetValue())

            # Selecting a finding selects its items in KiCad.
            dlg.listbox.select_and_fire(0)
            self.assertEqual(board.selected, ["I1", "I2"])

            # Toggling checkbox OFF does nothing; toggling ON injects 1 HyperDRC marker; toggling again does not duplicate.
            dlg.marker_checkbox.toggle_and_fire(False)
            self.assertEqual(len(board.injected), 0)
            dlg.marker_checkbox.toggle_and_fire(True)
            self.assertEqual(len(board.injected), 1)
            self.assertTrue(board.injected[0]["message"].startswith("HyperDRC"))
            self.assertIn("Added 1 HyperDRC marker", dlg.status_label.label)
            dlg.marker_checkbox.toggle_and_fire(True)
            self.assertEqual(len(board.injected), 1)

            # Second run with HYPERDRC_INJECT_MARKERS=1 injects immediately and reuses warm serve process.
            rc2 = self.ipc.run_ipc_action(
                binary="hd", kipy_mod=kipy, wx_mod=wx, pool=pool,
                env={"HYPERDRC_INJECT_MARKERS": "1"},
            )
            self.assertEqual(rc2, 2)
            self.assertEqual(len(procs), 1)
            self.assertEqual(len(board.injected), 2)
            self.assertTrue(dialogs[1].marker_checkbox.GetValue())
            self.assertIn("Added 1 HyperDRC marker", dialogs[1].status_label.label)
            self.assertEqual(len(wx_apps), 2)

            # Headless run with inject_markers=True prints summary AND marker status.
            out_buf = io.StringIO()
            rc3 = self.ipc.run_ipc_action(
                binary="hd", kipy_mod=kipy, pool=pool, show_ui=False,
                inject_markers=True, out=out_buf, env={},
            )
            self.assertEqual(rc3, 2)
            self.assertIn("Added 1 HyperDRC marker", out_buf.getvalue())

            # wx without Dialog falls back to MessageBox including status_text.
            msg_only = []
            wx_plain = make_fake_wx(msg_only, with_dialog=False)
            self.ipc.run_ipc_action(
                binary="hd", kipy_mod=kipy, wx_mod=wx_plain, pool=pool,
                inject_markers=True, env={},
            )
            self.assertIn("Added 1 HyperDRC marker", msg_only[-1][0])

            # Error path with wx shows MessageBox; without wx writes to stderr.
            rc_nobin = self.ipc.run_ipc_action(binary="", kipy_mod=kipy, wx_mod=wx, pool=pool, env={})
            self.assertEqual(rc_nobin, 1)
            self.assertIn("not found", messages[-1][0])

            err_buf = io.StringIO()
            rc_err = self.ipc.run_ipc_action(
                binary="hd",
                kipy_mod=FakeKipyModule(connect_error=ConnectionRefusedError("down")),
                pool=pool,
                show_ui=False,
                err=err_buf,
                env={},
            )
            self.assertEqual(rc_err, 1)
            self.assertIn("did not answer", err_buf.getvalue())

            # Shared findings dialog background toggle + IPC background snapshot provider.
            work = os.path.join(self.tmp, "bg-work")
            board_file = os.path.join(self.tmp, "ipc_bg.kicad_pcb")
            Path(board_file).write_text(BOARD, encoding="utf-8")
            Path(os.path.join(self.tmp, "ipc_bg.kicad_dru")).write_text("(version 1)\n", encoding="utf-8")
            b_bg = FakeIpcBoard(text=BOARD, filename=board_file)
            prov = self.ipc.make_ipc_snapshot_provider(b_bg, work)
            b_bytes, d_bytes = prov()
            self.assertIn(b"(kicad_pcb", b_bytes)
            self.assertEqual(d_bytes, b"(version 1)\n")
            self.assertFalse(os.path.exists(os.path.join(work, ".poll-ipc_bg.kicad_pcb")))

            bg_pool = self.sc.ServePool(popen=popen)
            try:
                self.assertIsNone(self.ipc.current_ipc_board_hash(b_bg, pool=bg_pool))
                self.ipc.check_ipc_board(b_bg, "hd", pool=bg_pool)
                self.assertIsNotNone(self.ipc.current_ipc_board_hash(b_bg, pool=bg_pool))
                got_bg = []
                submitted = []
                chk = self.ipc.create_ipc_background_checker(
                    b_bg, "hd", got_bg.append, pool=bg_pool, quiet_time_s=0.0, submit=submitted.append,
                )
                self.assertTrue(chk.tick())
                for fn in submitted:
                    fn()
                self.assertEqual(len(got_bg), 1)
            finally:
                bg_pool.close_all()

            dialogs_bg = []
            wx_bg = make_fake_wx([], dialogs=dialogs_bg, with_dialog=True)
            wx_bg.ListBox.Set = lambda self_lb, items: setattr(self_lb, "choices", list(items))
            board_ui = FakeIpcBoard(text=BOARD, filename=board_file)
            rc_ui = self.ipc.run_ipc_action(
                binary="hd", kipy_mod=FakeKipyModule(board=board_ui), wx_mod=wx_bg, pool=pool,
                inject_markers=False, env={},
            )
            self.assertEqual(rc_ui, 2)
            dlg_ui = dialogs_bg[0]
            self.assertIsNotNone(dlg_ui.bg_toggle)
            self.assertFalse(dlg_ui.bg_toggle.GetValue())
            dlg_ui.marker_checkbox.toggle_and_fire(True)
            self.assertEqual(len(board_ui.injected), 1)
            dlg_ui._destroyed = False
            dlg_ui.bg_toggle.toggle_and_fire(True)
            self.assertIsNotNone(dlg_ui._bg_checker)
            # Trigger the wrapped background callback so latest_report updates before re-injecting markers.
            dlg_ui._bg_checker._on_result({
                "seconds": 0.002,
                "counts": {"clearance": 2},
                "violations": [
                    {"severity": "error", "description": "updated 1"},
                    {"severity": "warning", "description": "updated 2"},
                ],
            })
            self.assertFalse(dlg_ui.marker_checkbox.GetValue())
            self.assertEqual(dlg_ui.listbox.choices, ["[error] updated 1", "[warning] updated 2"])
            dlg_ui.marker_checkbox.toggle_and_fire(True)
            self.assertEqual(len(board_ui.injected), 3)
            dlg_ui.Destroy()
            self.assertIsNone(dlg_ui._bg_checker)
        finally:
            pool.close_all()

    def test_headless_output_exit_codes_and_main_flags(self):
        def make_pool(rep):
            def popen(cmd, **kw):
                def handler(proc, req):
                    if req["op"] == "check":
                        return {"ok": True, "op": "check", "exit_code": 0, "report": rep}
                    return proc._default_reply(req)
                return FakeServeProcess(cmd, handler=handler)
            return self.sc.ServePool(popen=popen)

        board = FakeIpcBoard(filename="clean.kicad_pcb", project_path=self.tmp)
        kipy = FakeKipyModule(board=board)

        p0 = make_pool({"violations": [], "counts": {}, "seconds": 0.001, "complete": True})
        out0 = io.StringIO()
        try:
            self.assertEqual(self.ipc.run_ipc_action(binary="hd", kipy_mod=kipy, pool=p0, show_ui=False, out=out0, env={}), 0)
            self.assertIn("0 violations", out0.getvalue())
            self.assertEqual(board.injected, [])
        finally:
            p0.close_all()

        p3 = make_pool({"violations": [], "counts": {}, "seconds": 0.001, "complete": False})
        try:
            self.assertEqual(self.ipc.run_ipc_action(binary="hd", kipy_mod=kipy, pool=p3, show_ui=False, out=io.StringIO(), env={}), 3)
        finally:
            p3.close_all()

        with mock.patch.object(self.ipc, "run_ipc_action", return_value=0) as run_mock, \
                mock.patch.object(self.ipc.IPC_POOL, "close_all") as close_mock:
            self.assertEqual(self.ipc.main([]), 0)
            run_mock.assert_called_with(inject_markers=None, board_transport=None)
            self.assertEqual(self.ipc.main(["--inject-markers", "--board-transport", "save_copy"]), 0)
            run_mock.assert_called_with(inject_markers=True, board_transport="save_copy")
            self.assertEqual(close_mock.call_count, 2)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_real_hyperdrc_serve_with_fake_kipy_and_markers(self):
        self.assertIsNone(sys.modules.get("pcbnew"))
        board_file = os.path.join(self.tmp, "ipc_live.kicad_pcb")
        Path(board_file).write_text(BOARD, encoding="utf-8")
        board = FakeIpcBoard(text=BOARD, filename="ipc_live.kicad_pcb", project_path=self.tmp,
                             by_id={"t1": "T1", "t2": "T2"})
        kipy = FakeKipyModule(board=board)
        out = io.StringIO()
        pool = self.sc.ServePool()
        try:
            rc = self.ipc.run_ipc_action(
                binary=os.environ["HD_BIN"],
                kipy_mod=kipy,
                pool=pool,
                show_ui=False,
                inject_markers=True,
                out=out,
                env={},
            )
            self.assertEqual(rc, 2)
            self.assertIn("1 violation (clearance: 1)", out.getvalue())
            self.assertIn("Added 1 HyperDRC marker to board.", out.getvalue())
            self.assertEqual(len(board.injected), 1)
            for marker in board.injected:
                self.assertTrue(marker["message"].startswith("HyperDRC"), marker)
            key = self.ipc.canonical_board_key(board_file)
            pid1 = pool._entries[key].client._proc.pid
            # Second run with inject_markers=False reuses warm serve process and adds no markers.
            rc2 = self.ipc.run_ipc_action(
                binary=os.environ["HD_BIN"],
                kipy_mod=kipy,
                pool=pool,
                show_ui=False,
                inject_markers=False,
                out=io.StringIO(),
                env={},
            )
            self.assertEqual(rc2, 2)
            self.assertEqual(pool._entries[key].client._proc.pid, pid1)
            self.assertEqual(len(board.injected), 1)
        finally:
            pool.close_all()


if __name__ == "__main__":
    unittest.main()
