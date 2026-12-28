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
import runpy
import shutil
import subprocess
import sys
import tempfile
import types
import unittest
import zlib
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
        self.type = 1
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
        class Item(str):
            def __new__(cls, uid, label):
                item = super().__new__(cls, label)
                item.id = types.SimpleNamespace(value=uid)
                return item

        return [Item(i, self._by_id[i]) for i in ids if i in self._by_id]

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

            def get_open_documents(self, kind):
                return [self.get_board().document]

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
            # KiCad 10.0.9 skips a toolbar action without a readable PNG.
            # Dark mode also uses icons-light when icons-dark is absent.
            self.assertTrue(action["show-button"])
            self.assertTrue(action["icons-light"])
            for icon in action["icons-light"] + action.get("icons-dark", []):
                png = (PLUGIN / icon).read_bytes()
                self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
                self.assertEqual(png[12:16], b"IHDR")
                self.assertEqual(png[-8:-4], b"IEND")
                self.assertIn(b"IDAT", png)
                offset = 8
                while offset < len(png):
                    end = offset + 8 + int.from_bytes(png[offset:offset + 4], "big")
                    self.assertEqual(zlib.crc32(png[offset + 4:end]), int.from_bytes(png[end:end + 4], "big"))
                    offset = end + 4
                self.assertEqual(offset, len(png))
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


class KipyBindingTests(unittest.TestCase):
    def test_selection_and_marker_use_kicad_python_messages(self):
        # Exercise the installed Board and protobuf classes without a running editor.
        try:
            import kipy
        except ModuleNotFoundError as exc:
            if exc.name != "kipy":
                raise
            self.skipTest("kicad-python is not installed")
        from kipy.board import Board
        from kipy.board_types import Track
        from kipy.proto.board.board_commands_pb2 import DRS_WARNING, InjectDrcError, InjectDrcErrorResponse
        from kipy.proto.common.commands.editor_commands_pb2 import AddToSelection, ClearSelection, GetItemsById
        from kipy.proto.common.types import DocumentSpecifier, KIID
        from kipy.util import pack_any
        from hyperdrc import ipc_action

        track = Track()
        track.proto.id.value = "1d6285fd-2d49-4956-932f-458079ff628a"
        doc = DocumentSpecifier(board_filename="live.kicad_pcb")
        marker = KIID(value="4332a1fd-74ab-463b-8972-7a2d780ad976")
        calls = []
        packed = [pack_any(track.proto)]
        found = packed

        def send(request, response_type):
            calls.append(request)
            if isinstance(request, (GetItemsById, AddToSelection)):
                self.assertEqual(request.header.document, doc)
                return response_type(items=found)
            if isinstance(request, InjectDrcError):
                self.assertIs(response_type, InjectDrcErrorResponse)
                return response_type(marker=marker)
            self.assertIsInstance(request, ClearSelection)
            return response_type()

        board = Board(types.SimpleNamespace(send=send), doc)
        violation = {"description": "track (line 25)", "severity": "warning", "pos": [1.2, -3.4],
                     "items": [{"uuid": track.id.value, "line": 25}, {"uuid": track.id.value.upper()}]}
        guard = mock.Mock()
        selected = ipc_action.select_violation_ipc(board, violation, session=guard)
        self.assertEqual(guard.require_current.call_count, 2)
        self.assertEqual([item.id for item in selected], [track.id])
        self.assertEqual([type(req) for req in calls], [ClearSelection, GetItemsById, AddToSelection])
        self.assertEqual(list(calls[1].items), [track.id])
        self.assertEqual(list(calls[2].items), [track.id])
        result = ipc_action.inject_markers_for_report(board, {"source": "-", "violations": [violation]}, kipy, guard)
        self.assertEqual(guard.require_current.call_count, 3)
        self.assertEqual(result, {"created": [marker.value], "errors": []})
        self.assertEqual([type(req) for req in calls[3:]], [GetItemsById, InjectDrcError])
        self.assertEqual(list(calls[3].items), [track.id])
        req = calls[-1]
        self.assertEqual(req.board, doc)
        self.assertEqual(req.severity, DRS_WARNING)
        self.assertEqual(req.message, "HyperDRC: track (line 25) (board lines in the live board text)")
        self.assertEqual((req.position.x_nm, req.position.y_nm), (1200000, -3400000))
        self.assertEqual(list(req.items), [track.id])

        # KiCad accepts IDs without checking them. Reject a deleted item, a
        # partial result and an unrelated item before making a marker request.
        stale = {"uuid": marker.value}
        for items, found in (([stale], []), ([stale, {"uuid": track.id.value}], packed), ([stale], packed)):
            calls.clear()
            result = ipc_action.inject_markers_for_report(board, {"violations": [{"items": items}]}, kipy)
            self.assertEqual(result["created"], [])
            self.assertIn("items have changed", result["errors"][0])
            self.assertEqual([type(req) for req in calls], [GetItemsById])

        from kipy.errors import ApiError
        from kipy.proto.common import ApiStatusCode
        no_items = {"violations": [{"description": "board warning"}] * 4}
        for status in (ApiStatusCode.AS_UNHANDLED, ApiStatusCode.AS_UNIMPLEMENTED, ApiStatusCode.AS_BUSY):
            board.client.send = mock.Mock(side_effect=ApiError("RPC failed", code=status))
            result = ipc_action.inject_markers_for_report(board, no_items, kipy)
            count = 4 if status == ApiStatusCode.AS_BUSY else 1
            self.assertEqual(result, {"created": [], "errors": ["RPC failed"] * count})
            self.assertEqual(board.client.send.call_count, count)
            self.assertIsInstance(board.client.send.call_args.args[0], InjectDrcError)
        board.client.send = mock.Mock(return_value=InjectDrcErrorResponse(marker=marker))
        self.assertEqual(ipc_action.inject_violation_marker(board, {}), marker.value)
        self.assertEqual(list(board.client.send.call_args.args[0].items), [])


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
        self.assertEqual(bad_conn.calls, [{"timeout_ms": 120_000, "socket_path": "ipc:///tmp/k.sock", "kicad_token": "tok"}])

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

    def test_ipc_import_does_not_load_an_installed_swig_module(self):
        class WatchSwig:
            def find_spec(self, fullname, path, target=None):
                if fullname == "pcbnew":
                    attempted.append(fullname)
                    raise ModuleNotFoundError(fullname)
                return None

        attempted = []
        with mock.patch.dict(sys.modules), mock.patch.object(sys, "meta_path", [WatchSwig(), *sys.meta_path]):
            for name in ("pcbnew", "hyperdrc", "hyperdrc.action", "hyperdrc.ipc_action"):
                sys.modules.pop(name, None)
            importlib.import_module("hyperdrc.ipc_action")
            self.assertEqual(attempted, [])
            self.assertNotIn("hyperdrc.action", sys.modules)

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

        b_fail = types.SimpleNamespace(name=abs_path, save_copy=failing_save)
        with self.assertRaises(IOError):
            self.ipc.write_ipc_board_copy(b_fail, abs_path, work)
        self.assertFalse(os.path.exists(os.path.join(work, ".staging-abs.kicad_pcb")))

        # Explicit board_transport modes and HYPERDRC_IPC_TRANSPORT validation.
        self.assertEqual(self.ipc.resolve_board_transport(None, env={}), "auto")
        self.assertEqual(self.ipc.resolve_board_transport(None, env={"HYPERDRC_IPC_TRANSPORT": "save_copy"}), "save_copy")
        self.assertEqual(self.ipc.resolve_board_transport(None, env={"HYPERDRC_IPC_TRANSPORT": "direct"}), "direct")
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

    def test_get_as_string_preserves_mixed_line_endings(self):
        mixed = BOARD.replace("\n", "\r\n", 1)
        board = FakeIpcBoard(text=mixed)
        copied = self.ipc.write_ipc_board_copy(board, "", self.tmp, board_transport="get_as_string")
        self.assertEqual(Path(copied).read_bytes(), mixed.encode("utf-8"))

    def test_save_as_copies_only_the_board_and_rejects_a_missing_update(self):
        source = Path(self.tmp) / "open.kicad_pcb"
        files = {source: b"saved board", source.with_suffix(".kicad_pro"): b"{}",
                 source.with_suffix(".kicad_dru"): b"(version 1)"}
        for path, data in files.items():
            path.write_bytes(data)
        work = Path(self.tmp) / "copies"
        work.mkdir()
        board = FakeIpcBoard(filename=str(source))
        paths = []

        def save_as(filename, overwrite=False, include_project=True):
            path = Path(filename)
            self.assertFalse(overwrite)
            self.assertFalse(include_project)
            self.assertTrue(path.is_absolute())
            self.assertEqual(path.parent.parent, work)
            self.assertFalse(path.exists())
            self.assertNotIn(path, paths)
            paths.append(path)
            if len(paths) < 3:
                path.write_bytes(BOARD.encode("utf-8"))

        board.save_as = save_as
        board.get_as_string = None
        with self.assertRaisesRegex(RuntimeError, "active project"):
            self.ipc.write_ipc_board_copy(board, str(source), work)
        self.assertEqual(paths, [])
        with mock.patch.object(os, "access", return_value=False):
            copy = self.ipc.write_ipc_board_copy(board, str(source), work)
            self.assertEqual(Path(copy).read_bytes(), BOARD.encode("utf-8"))
            poll = self.ipc.make_ipc_snapshot_provider(board, work, board_transport="save_copy")
            self.assertEqual(poll(), (BOARD.encode("utf-8"), b"(version 1)", b"{}"))
            with self.assertRaisesRegex(RuntimeError, "nonempty board"):
                self.ipc.write_ipc_board_copy(board, str(source), work, board_transport="save_copy")
        self.assertEqual(self.ipc.board_file_path(board), str(source))
        self.assertEqual({p: p.read_bytes() for p in files}, files)
        self.assertCountEqual(work.iterdir(), [work / p.name for p in files])
        self.assertEqual(Path(copy).read_bytes(), BOARD.encode("utf-8"))

    def test_save_as_checks_the_active_project_even_if_its_name_differs(self):
        board = FakeIpcBoard(filename="open.kicad_pcb", project_path=self.tmp)
        board.document.project.name = "active"
        board.save_as = mock.Mock()
        Path(self.tmp, "active.kicad_pro").write_bytes(b"{}")
        provider = self.ipc.make_ipc_snapshot_provider(board, self.tmp, board_transport="save_copy")
        with self.assertRaisesRegex(RuntimeError, "active project"):
            provider()
        board.document.project.path = ""
        with self.assertRaisesRegex(RuntimeError, "Cannot verify"):
            provider()
        board.document.project = None
        with self.assertRaisesRegex(RuntimeError, "Cannot verify"):
            provider()
        board.save_as.assert_not_called()

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_open_board_uses_active_project_and_board_rules(self):
        root = Path(self.tmp)
        source = root / "open.kicad_pcb"
        source.write_bytes(BOARD.encode())
        active = root / "active.kicad_pro"
        strict = b'{"board":{"design_settings":{"rules":{"min_track_width":0.3}}}}'
        loose = strict.replace(b"0.3", b"0.1")
        source.with_suffix(".kicad_pro").write_bytes(loose)
        rules = b'(version 1)\n(rule relax (constraint clearance (min 0.1mm)))\n'
        source.with_suffix(".kicad_dru").write_bytes(rules)
        active.with_suffix(".kicad_dru").write_bytes(b"(version 1)")
        board = FakeIpcBoard(filename=source.name, project_path=self.tmp)
        board.document.project.name = "active"

        def save_as(path, overwrite, include_project):
            Path(path).write_bytes(BOARD.encode())

        board.save_as = save_as
        binary = os.environ["HD_BIN"]
        pool = self.ipc.IPC_POOL
        key = self.ipc.canonical_board_key(str(source))
        work = pool.work_dir_for(key)
        for mode in ("auto", "get_as_string", "save_copy", "direct"):
            with self.subTest(mode=mode), mock.patch.object(os, "access", return_value=False):
                active.write_bytes(strict)
                report = self.ipc.check_ipc_board(board, binary, board_transport=mode)
                self.assertEqual(report["counts"]["track_width"], 2)
                self.assertNotIn("clearance", report["counts"])
                poll = self.ipc.make_ipc_snapshot_provider(board, work, mode)
                self.assertEqual(poll(), (BOARD.encode(), rules, strict))
                digest = self.ipc.current_ipc_board_hash(board)
                self.assertEqual(digest, self.ipc.hash_snapshot(*poll()))
                tasks, reports = [], []
                checker = self.ipc.create_ipc_background_checker(
                    board, binary, reports.append, board_transport=mode, initial_hash=digest,
                    quiet_time_s=0, submit=tasks.append)
                self.assertFalse(checker.tick())
                # Switch projects without changing the board or either file.
                for name, width_count in (("open", 0), ("active", 2)):
                    board.document.project.name = name
                    self.assertTrue(checker.tick())
                    tasks.pop()()
                    self.assertEqual(reports[-1]["counts"].get("track_width", 0), width_count)
                    self.assertFalse(checker.tick())
                active.write_bytes(loose)
                self.assertTrue(checker.tick())
                tasks.pop()()
                self.assertNotIn("track_width", reports[-1]["counts"])
                active.write_bytes(strict)
                self.assertTrue(checker.tick())
                tasks.pop()()
                self.assertEqual(reports[-1]["counts"], report["counts"])
                active.unlink()
                self.assertIsNone(poll()[2])
                self.ipc.check_ipc_board(board, binary, board_transport=mode)
                self.assertFalse(Path(work, "open.kicad_pro").exists())
                self.assertEqual(source.read_bytes(), BOARD.encode())
                self.assertEqual(source.with_suffix(".kicad_pro").read_bytes(), loose)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_broken_settings_links_cancel_checks_until_the_target_returns(self):
        board = FakeIpcBoard(filename="open.kicad_pcb", project_path=self.tmp)
        board.document.project.name = "active"
        board.save_as = mock.Mock()
        binary = os.environ["HD_BIN"]
        project = Path(self.tmp, "active.kicad_pro")
        rules = Path(self.tmp, "open.kicad_dru")
        for path, data in ((project, b'{"board":{"design_settings":{"rules":{"min_track_width":0.3}}}}'),
                           (rules, b'(version 1)\n(rule relax (constraint clearance (min 0.1mm)))\n')):
            target = path.with_suffix(".target")
            target.write_bytes(data)
            try:
                path.symlink_to(target.name)
            except OSError as exc:
                if os.name == "nt" and exc.winerror == 1314:
                    self.skipTest("Windows requires permission to create a symbolic link")
                raise
        for mode in ("auto", "direct"):
            for path in (project, rules):
                with self.subTest(mode=mode, path=path):
                    target = path.resolve()
                    data = target.read_bytes()
                    jobs, results, errors = [], [], []
                    checker = self.ipc.create_ipc_background_checker(
                        board, binary, results.append, errors.append,
                        board_transport=mode, quiet_time_s=0, submit=jobs.append)
                    self.assertTrue(checker.tick())
                    target.unlink()
                    with self.assertRaises(FileNotFoundError):
                        self.ipc.check_ipc_board(board, binary, board_transport=mode)
                    if path == project:
                        with self.assertRaises(FileNotFoundError):
                            self.ipc.save_board_copy(board, self.tmp)
                        board.save_as.assert_not_called()
                    jobs.pop()()
                    self.assertEqual(results, [])
                    self.assertIsNone(checker.last_hash)
                    self.assertFalse(checker.tick())
                    self.assertEqual(len(errors), 2)
                    self.assertTrue(all(isinstance(e, FileNotFoundError) for e in errors))
                    target.write_bytes(data)
                    self.assertTrue(checker.tick())
                    jobs.pop()()
                    self.assertEqual(len(results), 1)
                    self.assertEqual(results[0]["counts"]["track_width"], 2)
                    self.assertNotIn("clearance", results[0]["counts"])
                    self.assertFalse(checker.tick())

    def test_text_snapshots_do_not_write_a_poll_file(self):
        board = FakeIpcBoard(project_path=self.tmp)
        work = Path(self.tmp, "missing")
        for mode in ("auto", "get_as_string", "direct"):
            poll = self.ipc.make_ipc_snapshot_provider(board, work, mode)
            for data in ("µ\r\n", "µ\n"):
                board._text = data
                self.assertEqual(poll(), (data.encode(), None, None))
                self.assertFalse(work.exists())
        board.get_as_string = None
        board._text = "saved copy"
        board.save_copy = board._save_copy
        with self.assertRaisesRegex(RuntimeError, "get_as_string"):
            self.ipc.make_ipc_snapshot_provider(board, work, "get_as_string")()
        self.assertEqual(self.ipc.make_ipc_snapshot_provider(board, work)(), (board._text.encode(), None, None))
        self.assertEqual(list(work.iterdir()), [])

    def test_direct_fallback_uses_the_same_snapshot_without_sending_a_body(self):
        data = BOARD.replace("GND", "µ").replace("\n", "\r\n")
        src = Path(self.tmp, "live.kicad_pcb")
        src.with_suffix(".kicad_pro").write_bytes(b"{}")
        src.with_suffix(".kicad_dru").write_bytes(b"(version 1)")
        for limit in (self.sc.MAX_BOARD_BYTES, 1):
            board = FakeIpcBoard(filename=str(src))
            board.get_as_string = mock.Mock(return_value=data)
            proc = FakeServeProcess([])
            pool = self.sc.ServePool(popen=lambda *a, **kw: proc)
            self.addCleanup(pool.close_all)
            with mock.patch.object(self.sc, "MAX_BOARD_BYTES", limit):
                for _ in range(2):
                    report = self.ipc.check_ipc_board(board, "hyperdrc", pool, "direct")
                    copy = Path(report["input"])
                    self.assertEqual(copy.read_bytes(), data.encode())
                    self.assertEqual(copy.with_suffix(".kicad_pro").read_bytes(), b"{}")
                    self.assertEqual(copy.with_suffix(".kicad_dru").read_bytes(), b"(version 1)")
                    self.assertEqual(self.ipc.current_ipc_board_hash(board, pool),
                                     self.ipc.hash_snapshot(data.encode(), b"(version 1)", b"{}"))
            pool.close_all()
            ops = ["hello"] + (["check_text"] if limit > 1 else []) + ["check", "check", "quit"]
            self.assertEqual([r["op"] for r in proc.requests], ops)
            self.assertEqual(board.get_as_string.call_count, 2)
        for board in (FakeIpcBoard(text=""), FakeIpcBoard(use_save_copy=True)):
            with self.assertRaises(RuntimeError):
                self.ipc.check_ipc_board(board, "hyperdrc", board_transport="direct")

    def test_direct_retry_discards_bad_frames_and_never_sends_quit_in_a_body(self):
        data = "µ\r\n".encode()
        processes = []

        def popen(cmd, **kw):
            def respond(proc, req):
                if req["op"] != "check_text":
                    return proc._default_reply(req)
                self.assertEqual(req["bytes"], len(data))
                return dict(ok=True, op="check_text", ready=True, bytes=len(data))

            proc = FakeServeProcess(cmd, handler=respond)
            processes.append(proc)
            proc.stdin.buffer = io.BytesIO()
            if len(processes) == 2:
                def reply():
                    proc.stdout.push(json.dumps(dict(ok=True, op="check_text", exit_code=0,
                                                     report={"source": "-", "violations": []})) + "\n")
                proc.stdin.buffer.flush = reply
            return proc

        pool = self.sc.ServePool(popen=popen)
        self.addCleanup(pool.close_all)
        self.assertEqual(pool.check_text("k", "bin", data, None, None, b"digest"), {"source": "-", "violations": []})
        self.assertEqual(pool.direct_hash("k"), b"digest")
        pool.close_all()
        self.assertEqual(len(processes), 2)
        for proc in processes:
            self.assertEqual(proc.stdin.buffer.getvalue(), data + b"\n")
        self.assertEqual([r["op"] for r in processes[0].requests], ["hello", "check_text"])
        self.assertEqual([r["op"] for r in processes[1].requests], ["hello", "check_text", "quit"])

    def test_direct_validates_ready_and_limits(self):
        for bad in (dict(bytes=True), dict(bytes=2), dict(ready=False), dict(op="check")):
            def reply(proc, req):
                if req["op"] == "check_text":
                    return dict({"ok": True, "ready": True, "op": "check_text", "bytes": 1}, **bad)
                return proc._default_reply(req)

            proc = FakeServeProcess([], handler=reply)
            client = self.sc.ServeClient("bin", popen=lambda *a, **kw: proc)
            self.addCleanup(client.close)
            with self.assertRaises(ValueError):
                client.check_text(b"", None, None)
            self.assertIsNone(client.check_text(b"x", "µ" * 65536, None))
            with self.assertRaises(self.sc.ProtocolError):
                client.check_text(b"x", None, None)
            self.assertTrue(proc.terminated)
            self.assertEqual([r["op"] for r in proc.requests], ["hello", "check_text"])

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN is not set")
    def test_direct_without_project_matches_file_width_findings(self):
        # A closed triangle has no dangling ends. Each track is narrower
        # than KiCad's default minimum, even with no saved project settings.
        text = """(kicad_pcb (version 20241229) (generator test)
(layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))
(net 1 "N")
(gr_rect (start 0 0) (end 40 20) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "edge"))
(segment (start 10 5) (end 15 5) (width 0.1) (layer "F.Cu") (net 1) (uuid "a"))
(segment (start 15 5) (end 12 9) (width 0.1) (layer "F.Cu") (net 1) (uuid "b"))
(segment (start 12 9) (end 10 5) (width 0.1) (layer "F.Cu") (net 1) (uuid "c")))"""
        board = FakeIpcBoard(text=text, project_path=self.tmp)
        pool = self.sc.ServePool()
        self.addCleanup(pool.close_all)
        file_report, direct = (self.ipc.check_ipc_board(board, os.environ["HD_BIN"], pool, mode)
                               for mode in ("get_as_string", "direct"))
        self.assertTrue(file_report["complete"] and direct["complete"])
        self.assertEqual(file_report["counts"], {"track_width": 3})
        self.assertCountEqual([v["items"][0]["uuid"] for v in file_report["violations"]], ["a", "b", "c"])
        self.assertEqual(direct["violations"], file_report["violations"])
        self.assertEqual(direct["counts"], file_report["counts"])

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN is not set")
    def test_direct_reuses_one_checker_and_matches_fresh_stdin_after_unsaved_edits(self):
        binary = os.environ["HD_BIN"]
        board = FakeIpcBoard(filename="open.kicad_pcb", project_path=self.tmp)
        Path(self.tmp, "open.kicad_pro").write_bytes(b"{}")
        children = []

        def popen(cmd, **kw):
            child = subprocess.Popen([*cmd, "--threads", "1", "-v"], **kw)
            children.append(child)
            return child

        pool = self.sc.ServePool(popen=popen)
        self.addCleanup(pool.close_all)
        key = self.ipc.canonical_board_key(self.ipc.board_file_path(board))
        copy = Path(pool.work_dir_for(key), "open.kicad_pcb")
        edited = BOARD.replace("0.25", "0.1", 1)
        with mock.patch.object(self.sc, "STDERR_MAX_LINES", 512):
            for text in (BOARD, BOARD, edited, edited, BOARD):
                board._text = text
                report = self.ipc.check_ipc_board(board, binary, pool, "direct")
                self.assertFalse(copy.exists())
                self.assertEqual(self.ipc.current_ipc_board_hash(board, pool),
                                 self.ipc.hash_snapshot(text.encode(), None, b"{}"))
                fresh = subprocess.run([binary, "--input", "-", "--project", str(copy.with_suffix(".kicad_pro")),
                                        "--report", "-", "--threads", "1"],
                                       input=text.encode(), capture_output=True, timeout=30)
                self.assertIn(fresh.returncode, (0, 2, 3))
                expected = json.loads(fresh.stdout)
                for obj in (report, expected):
                    obj.pop("seconds")
                self.assertEqual(report, expected)
        client = pool._entries[key].client
        board._text = "(kicad_pcb"
        with self.assertRaises(self.sc.CheckError):
            self.ipc.check_ipc_board(board, binary, pool, "direct")
        self.assertIsNone(self.ipc.current_ipc_board_hash(board, pool))
        self.assertFalse(copy.exists())
        self.assertEqual(len(children), 1)
        pool.close_all()
        self.assertEqual(re.findall(r"(\d+) elements parsed", client.stderr_text()), ["11", "0", "1", "0", "1"])

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN is not set")
    def test_graphic_and_label_locations_follow_each_ipc_snapshot(self):
        board = FakeIpcBoard(filename="probe.kicad_pcb", project_path=self.tmp,
                             by_id={"label": "Label", "line": "Line", "track": "Track"})
        Path(self.tmp, "probe.kicad_pro").write_text(json.dumps({"board": {"design_settings": {
            "rules": {"min_text_height": 0.75}, "rule_severities": {"track_dangling": "ignore", "invalid_outline": "ignore"}}}}))
        text = """(kicad_pcb (version 20241229)
(layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user)) (net 1 A) (net 2 B)
(gr_line (start -1 0) (end 1 0) (stroke (width 0.2) (type solid)) (layer F.Cu) (net 1) (uuid line))
(gr_text "Label" (at 12 20) (layer F.SilkS) (uuid label) (effects (font (size 0.55 0.55) (thickness 0.1))))
(segment (start -0.3 0.3) (end 0.3 0.3) (width 0.2) (layer F.Cu) (net 2) (uuid track)))"""
        pool = self.sc.ServePool()
        self.addCleanup(pool.close_all)
        for snapshot, shift in ((text, 0), (text.replace("(width 0.2) (type solid)", "\n(width 0.2)\n(type solid)\n"), 3),
                                (text, 0)):
            board._text = snapshot
            for mode in ("auto", "direct", "direct"):
                report = self.ipc.check_ipc_board(board, os.environ["HD_BIN"], pool, mode)
                self.assertEqual(report["counts"], {"clearance": 1, "text_height": 1})
                source = "live board text" if mode == "direct" else "temporary copy"
                self.assertIn(source, self.ipc.summary(report))
                refs = {i["uuid"]: i["line"] for v in report["violations"] for i in v["items"]}
                self.assertEqual(refs, {"line": 3, "label": 4 + shift, "track": 5 + shift})
                for finding in report["violations"]:
                    self.ipc.select_violation_ipc(board, finding)
                    expected = ["Label"] if finding["type"] == "text_height" else ["Track", "Line"]
                    self.assertCountEqual(board.selected, expected)
                    message = self.ipc.marker_message(finding, report["source"])
                    self.assertIn(source, message)
                    for item in finding["items"]:
                        self.assertIn("(line %d)" % refs[item["uuid"]], message)

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN is not set")
    def test_unsupported_zone_fill_keeps_its_source_and_clears_on_repair(self):
        pool = self.sc.ServePool()
        self.addCleanup(pool.close_all)
        for name in ("fill_points", "fill_layers"):
            fixture = ROOT / "tests" / "kicad" / (name + ".kicad_pcb")
            board = FakeIpcBoard(filename=fixture.name, project_path=str(fixture.parent))
            original = fixture.read_text(encoding="utf-8")
            prefix, fill = original.split("(filled_polygon", 1)
            bad = prefix + "(filled_polygon" + fill.replace("(xy 7 5)", "(arc (start 7 2) (mid 8 3) (end 7 5))", 1)
            reason = "zone fill with a vertex other than xy not checked"
            for mode, source in (("auto", "temporary copy"), ("direct", "live board text")):
                for text in (original, bad, '# (xy 7 5) "\n' + bad, original):
                    board._text = text
                    report = self.ipc.check_ipc_board(board, os.environ["HD_BIN"], pool, mode)
                    self.assertEqual(report["complete"], text == original)
                    header = self.ipc.summary(report, include_violations=False)
                    if text == original:
                        self.assertEqual(report["counts"]["clearance"], 5)
                        self.assertNotIn(reason, header)
                    else:
                        line = text[:text.index("(filled_polygon")].count("\n") + 1
                        self.assertIn("%s (at line %d)" % (reason, line), header)
                        self.assertIn("The check is incomplete.", header)
                        self.assertIn(source, self.ipc.summary(dict(report, violations=[])))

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

    def test_summary_and_markers_use_the_actual_board_source(self):
        board = FakeIpcBoard(by_id={"track": "Track"})
        finding = {"description": "track (line 25)", "items": [{"line": 25, "uuid": "track"}]}
        notes = ["diff_pair_gap not fully checked: coordinate outside the integer range",
                 "diff_pair_uncoupled not fully checked: unread copper",
                 "net-tie pad groups not fully checked: complex outline",
                 "creepage not fully checked: graphic on a copper layer"]
        for source, expected, absent in (("-", "live board text", "temporary copy"),
                                         ("copy.kicad_pcb", "temporary copy", "live board text")):
            report = {"source": source, "violations": [finding], "complete": False, "notes": notes,
                      "stats": {"net_lengths_unchecked": 3, "annular_widths_unchecked": 2,
                                "items_not_checked": 4, "text_thickness_unchecked": 5}}
            self.ipc.inject_markers_for_report(board, report)
            for text in (self.ipc.summary(report), self.ipc.summary(report, include_violations=False)):
                self.assertTrue(text.startswith("The check is incomplete.\n1 violation"))
                self.assertIn("annular width on 2 pad layer(s)", text)
                self.assertIn("3 net length(s)", text)
                self.assertIn("4 items of a kind HyperDRC does not check", text)
                self.assertIn("stroke thickness on 5 text item(s)", text)
                for note in notes:
                    self.assertIn(note, text)
                self.assertIn(expected, text)
                self.assertNotIn(absent, text)
            self.assertIn(expected, board.injected[-1]["message"])
            self.assertNotIn(absent, board.injected[-1]["message"])

    def test_marker_formatting_severity_and_position_conversion(self):
        self.assertEqual(self.ipc.marker_message({"description": "clearance: 0.1 mm < 0.2 mm"}),
                         "HyperDRC: clearance: 0.1 mm < 0.2 mm")
        self.assertEqual(self.ipc.marker_message({"description": "HyperDRC: already prefixed"}),
                         "HyperDRC: already prefixed")
        self.assertEqual(self.ipc.marker_message({"type": "track_dangling"}), "HyperDRC: track_dangling")
        self.assertEqual(self.ipc.marker_message({}), "HyperDRC: DRC violation")
        self.assertIn("temporary copy", self.ipc.marker_message(
            {"description": "track (line 25)", "items": [{"line": 25}]}))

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

    def test_client_requires_marker_support_and_a_returned_id(self):
        send = mock.Mock()
        board = types.SimpleNamespace(client=types.SimpleNamespace(send=send), document=object())
        board.get_items_by_id = mock.Mock(return_value=["track"])
        types_proto = types.SimpleNamespace(KIID=types.SimpleNamespace)
        with mock.patch.dict(sys.modules, {"kipy.proto.common.types": types_proto}):
            selected = self.ipc.select_violation_ipc(board, {"items": [{"uuid": "u1"}]})
        self.assertEqual(selected, ["track"])
        board.get_items_by_id.assert_called_once_with([types.SimpleNamespace(value="u1")])
        module = "kipy.proto.board.board_commands_pb2"
        with mock.patch.dict(sys.modules, {module: None}):
            with self.assertRaises(self.ipc.MarkerUnsupportedError):
                self.ipc.inject_violation_marker(board, {})
        send.assert_not_called()
        command = mock.Mock()
        proto = types.SimpleNamespace(InjectDrcError=command, InjectDrcErrorResponse=object())
        send.return_value.marker.value = ""
        board.get_items_by_id.return_value = [types.SimpleNamespace(id=types_proto.KIID(value="u1"))]
        with mock.patch.dict(sys.modules, {module: proto, "kipy.proto.common.types": types_proto}):
            with self.assertRaisesRegex(RuntimeError, "items have changed"):
                self.ipc.inject_violation_marker(board, {"items": [{"uuid": "deleted"}]})
            send.assert_not_called()
            with self.assertRaisesRegex(RuntimeError, "no marker ID"):
                self.ipc.inject_violation_marker(board, {"items": [{"uuid": "u1"}]})
        command.return_value.items.add.assert_called_once_with(value="u1")
        send.assert_called_once_with(command.return_value, proto.InjectDrcErrorResponse)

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

            def get_items_by_id(self, ids):
                return [types.SimpleNamespace(id="ABC")]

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

        # 3. Partial RPC failure, missing items, failed lookup and a client without lookup.
        board_partial = FakeIpcBoard(by_id={"u1": "ITEM1", "u2": "ITEM2"}, inject_errors=[None, RuntimeError("AS_BUSY")])
        res_partial = self.ipc.inject_markers_for_report(board_partial, report)
        self.assertEqual(len(res_partial["created"]), 2)
        self.assertEqual(res_partial["errors"], ["AS_BUSY"])
        self.assertIn("Added 2 HyperDRC markers (1 failed: AS_BUSY).", self.ipc.format_marker_status(res_partial))

        board_lookup_err = FakeIpcBoard()
        with self.assertRaisesRegex(RuntimeError, "missing"):
            self.ipc.inject_violation_marker(board_lookup_err, {"type": "x", "items": [{"uuid": "stale"}]})
        board_lookup_err.get_items_by_id = mock.Mock(side_effect=RuntimeError("lookup error"))
        with self.assertRaisesRegex(RuntimeError, "lookup error"):
            self.ipc.inject_violation_marker(board_lookup_err, {"type": "x", "items": [{"uuid": "stale"}]})
        self.assertEqual(board_lookup_err.injected, [])

        # 4. Unsupported KiCad/kipy stops immediately after 1 error instead of repeating N times.
        board_old = FakeIpcBoard(with_inject=False)
        res_old = self.ipc.inject_markers_for_report(board_old, report)
        self.assertEqual(res_old["created"], [])
        self.assertEqual(len(res_old["errors"]), 1)
        self.assertIn("Could not add HyperDRC markers:", self.ipc.format_marker_status(res_old))

    def test_marker_rejects_an_unidentified_item_even_with_another_valid_item(self):
        board = FakeIpcBoard(by_id={"u1": "track"})
        board.get_items_by_id = mock.Mock(wraps=board.get_items_by_id)
        ref = {"uuid": "u1"}
        for bad in (None, "item", {}, {"uuid": None}, {"uuid": 1}, {"uuid": ""},
                    {"uuid": "  "}, {"uuid": "u 1"}):
            for refs in ([bad], [ref, bad]):
                with self.assertRaisesRegex(RuntimeError, "no valid ID"):
                    self.ipc.inject_violation_marker(board, {"items": refs})
        for refs in (None, "", {}):
            with self.assertRaisesRegex(RuntimeError, "Cannot read"):
                self.ipc.inject_violation_marker(board, {"items": refs})
        board.get_items_by_id.assert_not_called()
        self.assertEqual(board.injected, [])
        self.ipc.inject_violation_marker(board, {"items": [ref, {"uuid": "U1"}]})
        self.ipc.inject_violation_marker(board, {"type": "missing_tuning_profile", "items": []})
        board.get_items_by_id.assert_called_once_with(["u1"])
        self.assertEqual([m["items"] for m in board.injected], [["track"], []])

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_real_check_with_one_track_missing_its_uuid(self):
        board = FakeIpcBoard(project_path=self.tmp, text=BOARD.replace(' (uuid "t2")', ''),
                             by_id={"t1": "track #1"})
        report = self.ipc.check_ipc_board(board, os.environ["HD_BIN"], board_transport="direct")
        self.assertEqual(report["counts"], {"clearance": 1, "track_dangling": 2})
        result = self.ipc.inject_markers_for_report(board, report)
        self.assertEqual(result["created"], ["marker-1"])
        self.assertEqual(len(result["errors"]), 2)
        self.assertTrue(all("no valid ID" in msg for msg in result["errors"]))
        self.assertEqual(board.injected[0]["items"], ["track #1"])
        self.assertIn("track_dangling", board.injected[0]["message"])

    def test_marker_adapters_require_current_items_and_a_nonempty_id(self):
        kipy = types.SimpleNamespace(InjectDrcError=types.SimpleNamespace)
        finding = {"items": [{"uuid": "u1"}, {"uuid": "u2"}]}
        for method in ("inject_drc_error", "send_command"):
            with self.subTest(method=method):
                send = mock.Mock(return_value="marker")
                board = types.SimpleNamespace(**{method: send})
                for items in (None, [], ["u1"], ["u1", "u1"], ["u1", "gone"], ["u1", object()]):
                    if items is not None:
                        board.get_items_by_id = mock.Mock(return_value=items)
                    result = self.ipc.inject_markers_for_report(
                        board, {"violations": [finding, {}]}, kipy_mod=kipy)
                    self.assertEqual(result["created"], ["marker"])
                    self.assertEqual(len(result["errors"]), 1)
                    send.assert_called_once()
                    sent = send.call_args
                    self.assertEqual(sent.kwargs["items"] if sent.kwargs else sent.args[0].items, [])
                    send.reset_mock()
                board.get_items_by_id = mock.Mock(return_value=["U2", "u1"])
                for empty in (None, "", " ", types.SimpleNamespace(value=""),
                              types.SimpleNamespace(marker=types.SimpleNamespace(value=""))):
                    send.return_value = empty
                    result = self.ipc.inject_markers_for_report(board, {"violations": [finding]}, kipy_mod=kipy)
                    self.assertEqual(result, {"created": [], "errors": ["KiCad returned no marker ID"]})
                send.return_value = types.SimpleNamespace(marker=types.SimpleNamespace(value="retry"))
                self.assertEqual(self.ipc.inject_violation_marker(board, finding, kipy_mod=kipy), "retry")
                board.get_items_by_id.assert_called_with(["u1", "u2"])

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
            Path(os.path.join(self.tmp, "ipc_bg.kicad_dru")).write_bytes(b"(version 1)\n")
            b_bg = FakeIpcBoard(text=BOARD, filename=board_file)
            prov = self.ipc.make_ipc_snapshot_provider(b_bg, work)
            b_bytes, d_bytes, project = prov()
            self.assertIsNone(project)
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
                submitted.pop()()
                self.assertEqual(len(got_bg), 1)
                self.assertFalse(chk.tick())
                project = Path(board_file).with_suffix(".kicad_pro")
                for data in (b"{}", b'{"board":{}}', None):
                    if data is None:
                        project.unlink()
                    else:
                        project.write_bytes(data)
                    self.assertTrue(chk.tick())
                    submitted.pop()()
                    self.assertEqual(self.ipc.current_ipc_board_hash(b_bg, bg_pool), chk.last_hash)
                    self.assertFalse(chk.tick())
                self.assertEqual(len(got_bg), 4)
            finally:
                bg_pool.close_all()

            dialogs_bg = []
            wx_bg = make_fake_wx([], dialogs=dialogs_bg, with_dialog=True)
            wx_bg.ListBox.Set = lambda self_lb, items: setattr(self_lb, "choices", list(items))
            board_ui = FakeIpcBoard(text=BOARD, filename=board_file, by_id={"t1": "I1", "t2": "I2"})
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
            dlg_ui._bg_checker._on_result(({
                "seconds": 0.002,
                "counts": {"clearance": 2},
                "violations": [
                    {"severity": "error", "description": "updated 1"},
                    {"severity": "warning", "description": "updated 2"},
                ],
            }, dlg_ui._bg_checker.last_hash))
            self.assertFalse(dlg_ui.marker_checkbox.GetValue())
            self.assertEqual(dlg_ui.listbox.choices, ["[error] updated 1", "[warning] updated 2"])
            dlg_ui.marker_checkbox.toggle_and_fire(True)
            self.assertEqual(len(board_ui.injected), 3)

            # An incomplete result can have no findings. Clear the old list and marker state.
            note = "fromTo() selected different items in another search order. KiCad can select a different path."
            for complete in (False, True):
                updated = {"complete": complete, "notes": [] if complete else [note], "violations": []}
                dlg_ui._bg_checker._on_result((updated, dlg_ui._bg_checker.last_hash))
                self.assertEqual("The check is incomplete." in dlg_ui.header.label, not complete)
                self.assertEqual(note in dlg_ui.header.label, not complete)
                self.assertEqual(dlg_ui.listbox.choices, [])
                self.assertEqual(dlg_ui.status_label.label, "")
                self.assertFalse(dlg_ui.marker_checkbox.GetValue())
                dlg_ui.marker_checkbox.toggle_and_fire(True)
                self.assertFalse(dlg_ui.marker_checkbox.GetValue())
                self.assertEqual(len(board_ui.injected), 3)
            dlg_ui.bg_toggle.toggle_and_fire(False)
            with mock.patch.object(self.ipc.BackgroundChecker, "start"):
                dlg_ui.bg_toggle.toggle_and_fire(True)
                self.assertIsNone(dlg_ui._bg_checker.last_hash)
            dlg_ui.Destroy()
            self.assertIsNone(dlg_ui._bg_checker)
        finally:
            pool.close_all()

    def test_same_filename_in_another_project_cannot_receive_selection_or_markers(self):
        board = FakeIpcBoard(project_path=self.tmp, by_id={"t1": "I1"})
        other = FakeIpcBoard(project_path=os.path.join(self.tmp, "other"), by_id=board._by_id)
        kipy = FakeKipyModule(board)
        report = {"violations": [{"items": [{"uuid": "t1"}]}] * 3}
        dialogs = []
        wx = make_fake_wx([], dialogs)
        wx.ListBox.Set = lambda box, items: setattr(box, "choices", items)
        with mock.patch.object(self.ipc, "check_ipc_board", return_value=report), \
                mock.patch.object(self.ipc, "current_ipc_board_hash", return_value=self.ipc.hash_snapshot(BOARD.encode())):
            self.ipc.run_ipc_action(binary="hd", kipy_mod=kipy, wx_mod=wx, env={})
        dlg = dialogs[0]
        dlg._destroyed = False
        kipy._board = other
        dlg.listbox.select_and_fire(0)
        self.assertIn("board changed", dlg.header.label)
        self.assertEqual(board.cleared, 0)
        dlg.marker_checkbox.toggle_and_fire(True)
        self.assertIn("board changed", dlg.status_label.label)
        self.assertFalse(dlg.marker_checkbox.GetValue())
        self.assertEqual(board.injected, [])

        # KiCad can switch the document between two separate selection requests.
        kipy._board = board
        board.clear_selection = mock.Mock(side_effect=lambda: setattr(kipy, "_board", other))
        dlg.listbox.select_and_fire(0)
        board.clear_selection.assert_called_once()
        self.assertEqual(board.selected, [])

        # The board is still identical, including the IDs, at each marker request.
        def first_marker(**kwargs):
            kipy._board = other
            return board._inject_drc_error(**kwargs)

        kipy._board = board
        board.inject_drc_error = first_marker
        dlg.marker_checkbox.toggle_and_fire(True)
        self.assertEqual(len(board.injected), 1)
        self.assertIn("board changed", dlg.status_label.label)
        self.assertTrue(dlg.marker_checkbox.GetValue())

        with mock.patch.object(self.ipc.BackgroundChecker, "start"):
            dlg.bg_toggle.toggle_and_fire(True)
        self.assertFalse(dlg._bg_checker.tick())
        self.assertIn("board changed", dlg.header.label)
        self.assertEqual(dlg.listbox.choices, [])
        self.assertEqual(dlg.status_label.label, "")
        kipy._board = board
        dlg.marker_checkbox.toggle_and_fire(True)
        self.assertFalse(dlg.marker_checkbox.GetValue())
        self.assertEqual(len(board.injected), 1)
        dlg.Destroy()

    def test_document_guard_rejects_ambiguous_missing_or_changed_documents(self):
        client = mock.Mock()
        board = FakeIpcBoard(project_path=self.tmp)
        guard = self.ipc._BoardSession(client, board)
        doc = board.document
        with self.assertRaises(self.ipc.DocumentError):
            self.ipc._BoardSession(client, FakeIpcBoard(filename=""))
        other = FakeDocument(doc.board_filename, self.tmp)
        other.project.name = "different"
        for docs in ([], [doc, doc], [other], [FakeDocument("other.kicad_pcb", self.tmp)]):
            client.get_open_documents.return_value = docs
            with self.assertRaisesRegex(self.ipc.DocumentError, "board changed"):
                guard.require_current()
        client.get_open_documents.side_effect = TimeoutError("disconnected")
        with self.assertRaisesRegex(self.ipc.DocumentError, "disconnected"):
            guard.require_current()

    def test_switch_during_capture_does_not_check_or_auto_inject_with_old_project(self):
        for mode in ("auto", "direct"):
            with self.subTest(mode=mode):
                board = FakeIpcBoard(project_path=self.tmp)
                kipy = FakeKipyModule(board)

                def switch():
                    kipy._board = FakeIpcBoard(project_path=os.path.join(self.tmp, "other"))
                    return BOARD

                board.get_as_string = switch
                err = io.StringIO()
                with mock.patch.object(self.ipc, "sync_rule_files") as sync, \
                        mock.patch.object(self.ipc, "ipc_snapshot") as read, \
                        mock.patch.object(self.ipc, "inject_markers_for_report") as inject:
                    rc = self.ipc.run_ipc_action(binary="hd", kipy_mod=kipy, board_transport=mode,
                                                 inject_markers=True, show_ui=False, err=err, env={})
                self.assertEqual(rc, 1)
                self.assertIn("board changed", err.getvalue())
                sync.assert_not_called()
                read.assert_not_called()
                inject.assert_not_called()

    def test_auto_injection_revalidates_after_item_lookup(self):
        board = FakeIpcBoard(project_path=self.tmp)
        kipy = FakeKipyModule(board)
        report = {"violations": [{"items": [{"uuid": "t1"}]}]}

        def lookup(ids):
            kipy._board_error = ConnectionError("disconnected")
            return [types.SimpleNamespace(id=ids[0])]

        board.get_items_by_id = lookup
        out = io.StringIO()
        with mock.patch.object(self.ipc, "check_ipc_board", return_value=report), \
                mock.patch.object(self.ipc, "current_ipc_board_hash", return_value=self.ipc.hash_snapshot(BOARD.encode())):
            rc = self.ipc.run_ipc_action(binary="hd", kipy_mod=kipy, show_ui=False, out=out,
                                         env={"HYPERDRC_INJECT_MARKERS": "1"})
        self.assertEqual(rc, 2)
        self.assertIn("disconnected", out.getvalue())
        self.assertEqual(board.injected, [])

    def test_document_switch_while_background_result_waits_for_ui(self):
        board = FakeIpcBoard(project_path=self.tmp)
        kipy = FakeKipyModule(board)
        ui, errors, results = [], [], []
        with mock.patch.object(self.ipc, "check_ipc_board", return_value={"violations": []}), \
                mock.patch.object(self.ipc, "show_findings_wx") as show:
            self.ipc.run_ipc_action(binary="hd", kipy_mod=kipy, wx_mod=make_fake_wx([]), env={})
        factory = show.call_args.kwargs["background_factory"]
        bg = factory(results.append, errors.append, lambda fn, arg: ui.append(lambda: fn(arg)))
        bg._quiet_time_s = 0
        bg._submit = lambda job: job()
        bg._runner = lambda *args: {"violations": []}
        self.assertTrue(bg.tick())
        kipy._board = FakeIpcBoard(project_path=os.path.join(self.tmp, "other"))
        ui.pop()()
        ui.pop()()
        self.assertEqual(results, [])
        self.assertIn("board changed", str(errors.pop()))
        kipy._board = board
        self.assertTrue(bg.tick())
        ui.pop()()
        self.assertEqual(results, [{"violations": []}])

    def test_marker_retry_rechecks_the_displayed_snapshot(self):
        board = FakeIpcBoard(filename=str(Path(self.tmp, "marker.kicad_pcb")),
                             inject_errors=[RuntimeError("busy"), RuntimeError("busy")])
        project = Path(self.tmp, "marker.kicad_pro")
        report = {"violations": [{"type": "board_warning"}]}

        def handler(proc, request):
            if request["op"] == "check":
                return {"ok": True, "op": "check", "exit_code": 2, "report": report}
            return proc._default_reply(request)

        pool = self.sc.ServePool(popen=lambda cmd, **kw: FakeServeProcess(cmd, handler=handler))
        self.addCleanup(pool.close_all)
        dialogs = []
        self.ipc.run_ipc_action(binary="hd", kipy_mod=FakeKipyModule(board=board), pool=pool, env={},
                                wx_mod=make_fake_wx([], dialogs), inject_markers=True)
        dlg = dialogs[0]
        self.assertIn("modifies the open board", dlg.marker_checkbox.label)
        self.assertFalse(dlg.marker_checkbox.GetValue())
        self.assertIn("busy", dlg.status_label.label)
        for text, settings, reason in ((BOARD + " ", None, "changed"), (BOARD, "{}", "changed"),
                                       ("", None, "empty board"), (BOARD, None, "busy")):
            board._text = text
            if settings is None:
                project.unlink(missing_ok=True)
            else:
                project.write_text(settings)
            dlg.marker_checkbox.toggle_and_fire(True)
            self.assertFalse(dlg.marker_checkbox.GetValue())
            self.assertIn(reason, dlg.status_label.label)
            self.assertEqual(board.injected, [])
        with mock.patch.object(board, "inject_drc_error", return_value=""):
            dlg.marker_checkbox.toggle_and_fire(True)
        self.assertFalse(dlg.marker_checkbox.GetValue())
        self.assertIn("no marker ID", dlg.status_label.label)
        dlg.marker_checkbox.toggle_and_fire(True)
        self.assertTrue(dlg.marker_checkbox.GetValue())
        self.assertEqual(len(board.injected), 1)

    def test_headless_legacy_incomplete_reply(self):
        for op in ("check", "check_text"):
            for complete in ({}, {"complete": False}):
                reply = {"ok": True, "op": op, "exit_code": 3, "report": {"violations": [], **complete}}
                report = self.sc.ServeClient._report(reply, op)
                out = io.StringIO()
                with mock.patch.object(self.ipc, "check_ipc_board", return_value=report):
                    rc = self.ipc.run_ipc_action(binary="hd", kipy_mod=FakeKipyModule(board=FakeIpcBoard(project_path=self.tmp)),
                                                 env={}, out=out)
                self.assertEqual(rc, 3)
                self.assertIn("The check is incomplete.", out.getvalue())
            for contradictory in ({"complete": True}, {"violations": [{"type": "clearance"}]}):
                with self.assertRaises(self.sc.ProtocolError):
                    self.sc.ServeClient._report(dict(reply, report=contradictory), op)

    def test_toolbar_without_wx_reports_even_clean_checks_in_kicad_messages(self):
        manifest = json.loads((PLUGIN / "plugin.json").read_text(encoding="utf-8"))
        entry = PLUGIN / manifest["actions"][0]["entrypoint"]
        with mock.patch.object(self.ipc, "run_ipc_action") as action:
            runpy.run_path(str(entry))
            action.assert_not_called()
        board = FakeIpcBoard(project_path=self.tmp)
        env = {"KICAD_API_SOCKET": "ipc:///tmp/k.sock", "KICAD_API_TOKEN": "tok"}
        for count, complete, code in ((0, True, 0), (0, False, 3), (1, False, 2), (500, True, 2)):
            source = "-" if count == 1 else "copy.kicad_pcb"
            finding = {"description": "long board text " * 1000, "items": [{"line": 44}]}
            notes = [] if complete else ["fromTo() selected different items in another search order. <details>"]
            report = {"source": source, "complete": complete, "violations": [finding] * count, "notes": notes}
            out, err = io.StringIO(), io.StringIO()
            with mock.patch.dict(os.environ, env, clear=True), \
                    mock.patch.dict(sys.modules, {"kipy": FakeKipyModule(board=board)}), \
                    mock.patch.object(self.ipc, "find_checker", return_value="hd"), \
                    mock.patch.object(self.ipc, "check_ipc_board", return_value=report), \
                    mock.patch("sys.stdout", out), mock.patch("sys.stderr", err), \
                    self.assertRaises(SystemExit) as exited:
                runpy.run_path(str(entry), run_name="__main__")
            self.assertEqual(exited.exception.code, code)
            self.assertEqual(out.getvalue(), "")
            message = err.getvalue()
            self.assertIn("wxPython is unavailable.", message)
            self.assertIn("%d violation%s." % (count, "" if count == 1 else "s"), message)
            self.assertEqual("The check is incomplete." in message, not complete)
            self.assertIn("live board text" if source == "-" else "temporary copy", message)
            self.assertIn("python3 hyperdrc/ipc_action.py", message)
            self.assertEqual("KiCad can select a different path for fromTo()." in message, not complete)
            self.assertNotIn("<details>", message)
            self.assertNotIn("long board text", message)
            self.assertLess(len(message), 512)
            self.assertEqual(board.injected, [])

        # An IPC environment is also valid for the terminal entry point.
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(self.ipc, "check_ipc_board", return_value=report):
            code = self.ipc.run_ipc_action(binary="hd", kipy_mod=FakeKipyModule(board=board),
                                           env=env, out=out, err=err)
        self.assertEqual(code, 2)
        self.assertIn("long board text", out.getvalue())
        self.assertEqual(err.getvalue(), "")

    def test_toolbar_bounds_and_escapes_errors_and_marker_status(self):
        failure = RuntimeError("<failed> &\n" + "x" * 10000)
        kipy = FakeKipyModule(connect_error=failure)
        err = io.StringIO()
        rc = self.ipc.run_ipc_action(binary="hd", kipy_mod=kipy, env={}, toolbar=True, err=err)
        self.assertEqual(rc, 1)
        self.assertIn("&lt;failed&gt; &amp; x", err.getvalue())
        self.assertTrue(err.getvalue().endswith("...\n"))
        self.assertLess(len(err.getvalue()), 200)
        self.assertIn("Added 1 HyperDRC marker", self.ipc._toolbar_message({}, "Added 1 HyperDRC marker."))
        self.assertNotIn("<failed>", self.ipc._toolbar_message({}, str(failure)))
        other = {"complete": False, "notes": ["custom rules in board.kicad_dru: 1 applied"]}
        self.assertNotIn("fromTo()", self.ipc._toolbar_message(other, ""))

    def test_headless_output_exit_codes_and_main_flags(self):
        def make_pool(rep):
            code = 2 if self.ipc.active_violations(rep) else (3 if rep.get("complete") is False else 0)

            def popen(cmd, **kw):
                def handler(proc, req):
                    if req["op"] == "check":
                        return {"ok": True, "op": "check", "exit_code": code, "report": rep}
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
            dialogs = []
            self.assertEqual(self.ipc.run_ipc_action(
                binary="hd", kipy_mod=kipy, pool=p0, wx_mod=make_fake_wx([], dialogs), env={},
            ), 0)
            self.assertIsNotNone(dialogs[0].bg_toggle)
            self.assertTrue(dialogs[0].modal and dialogs[0].destroyed)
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
            self.assertEqual(self.ipc.main(["--board-transport", "direct"]), 0)
            run_mock.assert_called_with(inject_markers=None, board_transport="direct")
            self.assertEqual(close_mock.call_count, 3)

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
            self.assertIn("3 violations (clearance: 1, track_dangling: 2)", out.getvalue())
            self.assertIn("Added 3 HyperDRC markers to board.", out.getvalue())
            self.assertEqual(len(board.injected), 3)
            for marker in board.injected:
                self.assertTrue(marker["message"].startswith("HyperDRC: "), marker)
            self.assertCountEqual(
                [sorted(marker["items"]) for marker in board.injected],
                [["T1", "T2"], ["T1"], ["T2"]],
            )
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
            self.assertEqual(len(board.injected), 3)
        finally:
            pool.close_all()

    def test_exclusions_exit_codes_toolbar_and_markers_in_ipc(self):
        board_file = os.path.join(self.tmp, "excl_ipc.kicad_pcb")
        Path(board_file).write_text(BOARD, encoding="utf-8")
        board = FakeIpcBoard(text=BOARD, filename="excl_ipc.kicad_pcb", project_path=self.tmp,
                             by_id={"t1": "T1", "t2": "T2", "u3": "U3", "u4": "U4"})
        kipy = FakeKipyModule(board=board)

        excluded_b3 = {
            "type": "clearance", "severity": "exclusion", "excluded": True, "comment": "waived",
            "description": "clearance: waived", "pos": [1.0, 2.0], "items": [{"uuid": "t1"}],
        }
        excluded_proj = {
            "type": "clearance", "severity": "error", "excluded": True, "comment": "project waiver",
            "description": "clearance: project waived", "pos": [1.0, 2.0], "items": [{"uuid": "t1"}],
        }
        excluded_b6 = {
            "type": "clearance", "severity": "exclusion",
            "description": "clearance: standalone excl", "pos": [1.0, 2.0], "items": [{"uuid": "t1"}],
        }
        active_err = {
            "type": "clearance", "severity": "error",
            "description": "clearance: real", "pos": [2.0, 3.0], "items": [{"uuid": "t2"}],
        }
        unconfirmed = {
            "type": "items_not_allowed", "severity": "error",
            "exclusion_unconfirmed": True, "exclusion_rule_index": 0,
            "description": "items_not_allowed: unconfirmed", "pos": [3.0, 4.0], "items": [{"uuid": "u4"}],
        }

        def run_case(report, exit_code, *, inject_markers=True, toolbar=False):
            board.injected.clear()

            def handler(proc, req):
                if req.get("op") == "check":
                    return {"ok": True, "op": "check", "exit_code": exit_code, "report": report}
                return proc._default_reply(req)

            pool = self.sc.ServePool(popen=lambda cmd, **kw: FakeServeProcess(cmd, handler=handler))
            out, err = io.StringIO(), io.StringIO()
            try:
                rc = self.ipc.run_ipc_action(
                    binary="hd", kipy_mod=kipy, pool=pool, show_ui=False,
                    inject_markers=inject_markers, out=out, err=err, toolbar=toolbar, env={},
                )
                return rc, out.getvalue(), err.getvalue(), list(board.injected)
            finally:
                pool.close_all()

        # 1. Excluded-only clean (Batch 3 + Batch 6 forms): exit 0, 0 violations + 1 excluded, 0 markers.
        for excl in (excluded_b3, excluded_proj, excluded_b6):
            rep = {
                "complete": True, "seconds": 0.001, "counts": {}, "violations": [excl],
                "checks": {"checked": ["clearance"], "not_checked": []},
                "exclusions": {"in_project": 1, "excluded": 1, "unconfirmed": 0},
            }
            rc, out, _, marks = run_case(rep, 0, inject_markers=True, toolbar=False)
            self.assertEqual(rc, 0)
            self.assertIn("0 violations, 1 excluded", out)
            self.assertEqual(marks, [])
            rc_tb, _, err_tb, marks_tb = run_case(rep, 0, inject_markers=True, toolbar=True)
            self.assertEqual(rc_tb, 0)
            self.assertIn("wxPython is unavailable. 0 violations, 1 excluded.", err_tb)
            self.assertEqual(marks_tb, [])

        # 2. Excluded-only incomplete: exit 3, 0 violations + 1 excluded, incomplete warning, 0 markers.
        rep_inc = {
            "complete": False, "seconds": 0.001, "counts": {}, "violations": [excluded_b3],
            "exclusions": {"in_project": 1, "excluded": 1, "unconfirmed": 0},
        }
        rc, _, err_tb, marks = run_case(rep_inc, 3, inject_markers=True, toolbar=True)
        self.assertEqual(rc, 3)
        self.assertIn("wxPython is unavailable. 0 violations, 1 excluded.", err_tb)
        self.assertIn("The check is incomplete.", err_tb)
        self.assertEqual(marks, [])

        # 3. Mixed active + excluded: exit 2, 1 violation + 1 excluded, injects marker ONLY for active.
        rep_mixed = {
            "complete": True, "seconds": 0.001, "counts": {"clearance": 1},
            "violations": [excluded_b3, active_err],
            "exclusions": {"in_project": 1, "excluded": 1, "unconfirmed": 0},
        }
        rc, out, _, marks = run_case(rep_mixed, 2, inject_markers=True, toolbar=False)
        self.assertEqual(rc, 2)
        self.assertIn("1 violation (clearance: 1), 1 excluded", out)
        self.assertEqual(len(marks), 1)
        self.assertEqual(marks[0]["items"], ["T2"])
        rc_tb, _, err_tb, marks_tb = run_case(rep_mixed, 2, inject_markers=True, toolbar=True)
        self.assertEqual(rc_tb, 2)
        self.assertIn("wxPython is unavailable. 1 violation, 1 excluded.", err_tb)
        self.assertEqual(len(marks_tb), 1)

        # 4. Unconfirmed exclusion stays active: exit 2, 1 violation, injects marker.
        rep_unconf = {
            "complete": True, "seconds": 0.001, "counts": {"items_not_allowed": 1},
            "violations": [unconfirmed],
            "exclusions": {"in_project": 1, "excluded": 0, "unconfirmed": 1},
        }
        rc, out, _, marks = run_case(rep_unconf, 2, inject_markers=True, toolbar=False)
        self.assertEqual(rc, 2)
        self.assertIn("1 violation (items_not_allowed: 1)", out)
        self.assertEqual(len(marks), 1)
        self.assertEqual(marks[0]["items"], ["U4"])

    @unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
    def test_real_hyperdrc_serve_severity_exclusion_exits_clean_with_no_markers(self):
        board_text = """(kicad_pcb (version 20241229) (layers (0 "F.Cu" signal))
(net 1 "A") (net 2 "B")
(segment (start 0 0) (end 10 0) (width 0.25) (layer "F.Cu") (net 1) (uuid "a1"))
(segment (start 0 0.4) (end 10 0.4) (width 0.25) (layer "F.Cu") (net 2) (uuid "b1"))
)
"""
        board_file = os.path.join(self.tmp, "ipc_excl.kicad_pcb")
        Path(board_file).write_text(board_text, encoding="utf-8")
        Path(board_file).with_suffix(".kicad_pro").write_text(
            '{"board":{"design_settings":{"rule_severities":{"track_dangling":"ignore","invalid_outline":"ignore"}}},'
            '"net_settings":{"classes":[{"name":"Default","clearance":0.2}]}}',
            encoding="utf-8",
        )
        Path(board_file).with_suffix(".kicad_dru").write_text(
            '(version 1)\n(rule accept (severity exclusion) (constraint clearance (min 0.2mm)))\n',
            encoding="utf-8",
        )
        board = FakeIpcBoard(text=board_text, filename="ipc_excl.kicad_pcb", project_path=self.tmp,
                             by_id={"a1": "A1", "b1": "B1"})
        kipy = FakeKipyModule(board=board)
        out = io.StringIO()
        pool = self.sc.ServePool()
        try:
            rc = self.ipc.run_ipc_action(
                binary=os.environ["HD_BIN"], kipy_mod=kipy, pool=pool,
                show_ui=False, inject_markers=True, out=out, env={},
            )
            self.assertEqual(rc, 0)
            self.assertIn("0 violations, 1 excluded", out.getvalue())
            self.assertEqual(board.injected, [])
        finally:
            pool.close_all()

    def test_malformed_exit2_and_contradictory_serve_replies_fail_closed(self):
        board_file = os.path.join(self.tmp, "malformed.kicad_pcb")
        Path(board_file).write_text(BOARD, encoding="utf-8")
        board = FakeIpcBoard(text=BOARD, filename="malformed.kicad_pcb", project_path=self.tmp,
                             by_id={"t1": "T1", "t2": "T2"})
        kipy = FakeKipyModule(board=board)

        bad_cases = [
            (2, {"complete": True, "counts": {"clearance": 1}, "violations": None}),
            (2, {"complete": True, "counts": {"clearance": 1}, "violations": "bad"}),
            (2, {"complete": True, "counts": {"clearance": 1}, "violations": {}}),
            (2, {"complete": True, "counts": {"clearance": 1}, "violations": []}),
            (2, {"complete": True, "counts": {"clearance": 1}, "violations": [{"type": "clearance", "severity": "exclusion"}]}),
            (0, {"complete": True, "counts": {"clearance": 1}, "included_severities": ["error", "exclusion"],
                 "violations": [{"type": "via_dangling", "excluded": True}]}),
            (0, {"complete": True, "counts": None, "violations": []}),
            (0, {"complete": "false", "counts": {}, "violations": []}),
            (0, {"complete": True, "counts": {}}),
        ]
        for exit_code, bad_report in bad_cases:
            board.injected.clear()

            def handler(proc, req, code=exit_code, rep=bad_report):
                if req.get("op") == "check":
                    return {"ok": True, "op": "check", "exit_code": code, "report": rep}
                return proc._default_reply(req)

            pool = self.sc.ServePool(popen=lambda cmd, **kw: FakeServeProcess(cmd, handler=handler))
            out, err = io.StringIO(), io.StringIO()
            try:
                rc = self.ipc.run_ipc_action(
                    binary="hd", kipy_mod=kipy, pool=pool, show_ui=False,
                    inject_markers=True, out=out, err=err, env={},
                )
            finally:
                pool.close_all()
            self.assertEqual(rc, 1, (exit_code, bad_report))
            self.assertEqual(out.getvalue(), "")
            self.assertIn("HyperDRC failed:", err.getvalue())
            self.assertEqual(board.injected, [])


if __name__ == "__main__":
    unittest.main()
