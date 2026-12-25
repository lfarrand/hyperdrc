# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Persistent client for the HyperDRC --serve JSON Lines protocol (version 1).

This module uses only the messages defined in docs/PROTOCOL.md:
  {"op": "hello", "version": 1}
  {"op": "check", "input": "<path>"}
  {"op": "quit"}
"""
import collections
import json
import os
import shutil
import subprocess
import tempfile
import threading

PROTOCOL_VERSION = 1
QUIT_TIMEOUT_SECONDS = 2.0
STDERR_MAX_LINES = 64
STDERR_JOIN_TIMEOUT_SECONDS = 0.2


class ServeError(RuntimeError):
    """Base error for hyperdrc --serve client failures."""


class ProtocolError(ServeError):
    """Protocol violation or unsupported version reported by hyperdrc --serve."""


class UnsupportedVersionError(ProtocolError):
    """Raised when the server refuses protocol version 1 during hello."""


class CheckError(ServeError):
    """Raised when the server returns check_failed for a board or rule error."""


class ServeCrashedError(ServeError):
    """Raised when the server process closes or breaks the pipe unexpectedly."""


def serve_command(binary, project=None, extra_args=()):
    """Build the hyperdrc --serve command line for one board."""
    cmd = [binary, "--serve"]
    if project and os.path.exists(project):
        cmd += ["--project", project]
    cmd.extend(extra_args)
    return cmd


class ServeClient:
    """One persistent hyperdrc --serve subprocess speaking protocol version 1."""

    def __init__(self, binary, project=None, extra_args=(), popen=subprocess.Popen):
        self.binary = binary
        self.project = project
        self.extra_args = tuple(extra_args)
        self.hyperdrc_version = None
        self._proc = None
        self._stderr_lock = threading.Lock()
        self._stderr_lines = collections.deque(maxlen=STDERR_MAX_LINES)
        self._stderr_thread = None
        self._start(popen)

    def _drain_stderr(self, stream):
        try:
            readline = getattr(stream, "readline", None)
            if callable(readline):
                while True:
                    line = readline()
                    if not line:
                        break
                    with self._stderr_lock:
                        self._stderr_lines.append(line)
            else:
                text = stream.read()
                if text:
                    with self._stderr_lock:
                        self._stderr_lines.extend(text.splitlines(keepends=True))
        except (OSError, ValueError):
            pass

    def _start(self, popen):
        cmd = serve_command(self.binary, self.project, self.extra_args)
        try:
            self._proc = popen(
                cmd,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
            )
        except OSError as exc:
            raise ServeCrashedError("could not start hyperdrc --serve: %s" % exc) from exc
        if self._proc.stderr is not None:
            t = threading.Thread(
                target=self._drain_stderr,
                args=(self._proc.stderr,),
                name="hyperdrc-serve-stderr",
                daemon=True,
            )
            self._stderr_thread = t
            t.start()
        try:
            reply = self._exchange({"op": "hello", "version": PROTOCOL_VERSION})
        except Exception:
            self.close(send_quit=False)
            raise
        if not reply.get("ok"):
            code = reply.get("code", "")
            msg = reply.get("error") or "handshake failed"
            self.close(send_quit=False)
            if code == "unsupported_version":
                raise UnsupportedVersionError(msg)
            raise ProtocolError(msg)
        ver = reply.get("version")
        if reply.get("op") != "hello" or isinstance(ver, bool) or ver != PROTOCOL_VERSION:
            self.close(send_quit=False)
            raise ProtocolError("unexpected hello reply from hyperdrc --serve")
        self.hyperdrc_version = reply.get("hyperdrc_version", "")

    def _exchange(self, request):
        if self._proc is None or self._proc.stdin is None or self._proc.stdout is None:
            raise ServeCrashedError("hyperdrc --serve process is not running")
        payload = json.dumps(request, separators=(",", ":")) + "\n"
        try:
            self._proc.stdin.write(payload)
            self._proc.stdin.flush()
            line = self._proc.stdout.readline()
        except (BrokenPipeError, OSError, ValueError) as exc:
            raise ServeCrashedError("hyperdrc --serve pipe failed: %s" % exc) from exc
        if not line:
            stderr = self._read_stderr()
            detail = stderr or "hyperdrc --serve closed stdout unexpectedly"
            raise ServeCrashedError(detail)
        try:
            reply = json.loads(line)
        except json.JSONDecodeError as exc:
            raise ServeCrashedError("invalid JSON reply from hyperdrc --serve: %s" % exc) from exc
        if not isinstance(reply, dict) or not isinstance(reply.get("ok"), bool):
            raise ServeCrashedError("malformed reply object from hyperdrc --serve")
        return reply

    def stderr_text(self, wait=False):
        """Return bounded recent stderr lines collected from the serve subprocess."""
        t = self._stderr_thread
        if t is not None and (wait or not self.is_alive()):
            t.join(timeout=STDERR_JOIN_TIMEOUT_SECONDS)
        with self._stderr_lock:
            return "".join(self._stderr_lines).strip()

    def _read_stderr(self):
        return self.stderr_text(wait=True)

    def is_alive(self):
        return self._proc is not None and self._proc.poll() is None

    def check(self, board_path):
        """Send one check request and return the parsed HyperDRC report dict."""
        reply = self._exchange({"op": "check", "input": board_path})
        if reply.get("ok"):
            report = reply.get("report")
            if reply.get("op") != "check" or not isinstance(report, dict):
                raise ServeCrashedError("malformed check reply from hyperdrc --serve")
            return report
        code = reply.get("code", "")
        msg = reply.get("error") or ("hyperdrc --serve error (%s)" % (code or "unknown"))
        if code == "check_failed":
            raise CheckError(msg)
        raise ProtocolError(msg)

    def close(self, send_quit=True):
        """Shut down the serve process cleanly with quit, then close pipes."""
        proc = self._proc
        self._proc = None
        if proc is None:
            return
        if send_quit and proc.poll() is None:
            try:
                if proc.stdin is not None:
                    proc.stdin.write('{"op":"quit"}\n')
                    proc.stdin.flush()
                if proc.stdout is not None:
                    proc.stdout.readline()
                proc.wait(timeout=QUIT_TIMEOUT_SECONDS)
            except Exception:
                pass
        if proc.poll() is None:
            try:
                proc.terminate()
                proc.wait(timeout=QUIT_TIMEOUT_SECONDS)
            except Exception:
                try:
                    proc.kill()
                    proc.wait(timeout=QUIT_TIMEOUT_SECONDS)
                except Exception:
                    pass
        for stream in (proc.stdin, proc.stdout, proc.stderr):
            if stream is not None:
                try:
                    stream.close()
                except OSError:
                    pass
        t = self._stderr_thread
        self._stderr_thread = None
        if t is not None and t is not threading.current_thread():
            t.join(timeout=STDERR_JOIN_TIMEOUT_SECONDS)


class _BoardEntry:
    def __init__(self, work_dir, binary, project, client):
        self.work_dir = work_dir
        self.binary = binary
        self.project = project
        self.client = client


class ServePool:
    """Keep one persistent ServeClient and one stable work folder per open board."""

    def __init__(self, popen=subprocess.Popen, max_boards=4, max_restarts=1,
                 mkdtemp=tempfile.mkdtemp, rmtree=shutil.rmtree):
        self._popen = popen
        self._max_boards = max_boards
        self._max_restarts = max_restarts
        self._mkdtemp = mkdtemp
        self._rmtree = rmtree
        self._entries = collections.OrderedDict()

    def work_dir_for(self, board_key):
        """Return the stable temporary folder for board_key, creating one if absent."""
        entry = self._entries.get(board_key)
        if entry is not None:
            self._entries.move_to_end(board_key)
            if not os.path.isdir(entry.work_dir):
                os.makedirs(entry.work_dir, exist_ok=True)
            return entry.work_dir
        while len(self._entries) >= self._max_boards:
            old_key, _ = next(iter(self._entries.items()))
            self.close_board(old_key)
        work_dir = self._mkdtemp(prefix="hyperdrc-board-")
        self._entries[board_key] = _BoardEntry(work_dir, None, None, None)
        return work_dir

    def _project_key(self, project):
        if not project or not os.path.exists(project):
            return None
        return os.path.realpath(project)

    def _ensure_client(self, entry, binary, project):
        proj_key = self._project_key(project)
        need_new = (
            entry.client is None
            or not entry.client.is_alive()
            or entry.binary != binary
            or entry.project != proj_key
        )
        if need_new:
            if entry.client is not None:
                entry.client.close()
                entry.client = None
            entry.binary = binary
            entry.project = proj_key
            entry.client = ServeClient(binary, proj_key, popen=self._popen)
        return entry.client

    def check(self, board_key, binary, input_path, project=None):
        """Run a check for board_key, reusing its warm serve process and retrying once on crash."""
        self.work_dir_for(board_key)
        entry = self._entries[board_key]
        restarts = 0
        while True:
            client = self._ensure_client(entry, binary, project)
            try:
                return client.check(input_path)
            except (CheckError, UnsupportedVersionError):
                raise
            except ServeError:
                client.close(send_quit=False)
                entry.client = None
                if restarts >= self._max_restarts:
                    raise
                restarts += 1

    def close_board(self, board_key):
        """Close one board's serve process and remove its temporary folder."""
        entry = self._entries.pop(board_key, None)
        if entry is None:
            return
        if entry.client is not None:
            entry.client.close()
        self._rmtree(entry.work_dir, ignore_errors=True)

    def close_all(self):
        """Close every serve process and remove every temporary folder."""
        for key in list(self._entries.keys()):
            self.close_board(key)
