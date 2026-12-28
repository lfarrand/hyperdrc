# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Persistent client for the HyperDRC --serve JSON Lines protocol (version 1).

This module uses only the messages defined in docs/PROTOCOL.md:
  {"op": "hello", "version": 1}
  {"op": "check", "input": "<path>"}
  {"op": "check_text", "bytes": N, "project": "<path>", "rules": null}
  {"op": "quit"}
"""
import collections
import json
import os
import shutil
import subprocess
import tempfile
import threading
import time

from .findings import active_violations, is_excluded_violation

PROTOCOL_VERSION = 1
MAX_BOARD_BYTES = 256 * 1024 * 1024
MAX_REQUEST_BYTES = 65536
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
        self._text_supported = True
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
        finally:
            # Closing a buffered pipe from another thread can wait on its
            # read lock if a descendant of the server still holds stderr.
            try:
                stream.close()
            except OSError:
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
        try:
            if isinstance(request, bytes):
                # Bypass TextIOWrapper's CRLF translation on Windows. The
                # header was flushed before we waited for the ready reply.
                pipe = self._proc.stdin.buffer
                pipe.write(request)
                pipe.write(b"\n")
                pipe.flush()
            else:
                payload = json.dumps(request, separators=(",", ":")) + "\n"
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
        return self._report(reply, "check")

    def check_text(self, data, project, rules):
        """Return None only if a file check is needed before sending any body."""
        if not isinstance(data, bytes) or not data:
            raise ValueError("expected nonempty board bytes")
        if not self._text_supported or len(data) > MAX_BOARD_BYTES:
            return None
        header = {"op": "check_text", "bytes": len(data), "project": project, "rules": rules}
        # JSON escapes non-ASCII characters. Count the extra CR on Windows.
        if len(json.dumps(header, separators=(",", ":"))) + len(os.linesep) - 1 > MAX_REQUEST_BYTES:
            return None
        try:
            reply = self._exchange(header)
            if not reply["ok"] and reply.get("code") == "unknown_op":
                self._text_supported = False
                return None
            if (not reply["ok"] or reply.get("op") != "check_text" or reply.get("ready") is not True
                    or type(reply.get("bytes")) is not int or reply["bytes"] != len(data)):
                raise ProtocolError(reply.get("error") or "invalid check_text ready reply")
            return self._report(self._exchange(data), "check_text")
        except CheckError:
            raise  # The server consumed the complete frame and reset its cache.
        except BaseException:
            # The server could still be reading bytes. Never send quit in a body.
            self.close(send_quit=False)
            raise

    @staticmethod
    def _report(reply, op):
        if reply.get("ok"):
            report = reply.get("report")
            if reply.get("op") != op or not isinstance(report, dict):
                raise ServeCrashedError("malformed check reply from hyperdrc --serve")
            if "complete" in report and type(report["complete"]) is not bool:
                raise ProtocolError("malformed complete in HyperDRC report")
            violations = report.get("violations")
            if not isinstance(violations, list) or any(not isinstance(item, dict) for item in violations):
                raise ProtocolError("malformed violations in HyperDRC report")
            if "included_severities" in report:
                included = report["included_severities"]
                if not isinstance(included, list) or any(not isinstance(s, str) for s in included):
                    raise ProtocolError("malformed included_severities in HyperDRC report")
            else:
                included = None
            max_per_type = None
            if "max_per_type" in report:
                max_per_type = report["max_per_type"]
                if type(max_per_type) is not int or max_per_type < 0:
                    raise ProtocolError("malformed max_per_type in HyperDRC report")
            removed = None
            if "removed" in report:
                removed = report["removed"]
                if not isinstance(removed, dict) or any(
                    not isinstance(k, str) or type(v) is not int or v < 1 for k, v in removed.items()
                ):
                    raise ProtocolError("malformed removed in HyperDRC report")
            baseline = None
            if "baseline" in report:
                baseline = report["baseline"]
                if (
                    not isinstance(baseline, dict)
                    or not isinstance(baseline.get("file"), str)
                    or type(baseline.get("new")) is not int or baseline["new"] < 0
                    or type(baseline.get("known")) is not int or baseline["known"] < 0
                ):
                    raise ProtocolError("malformed baseline in HyperDRC report")
            exclusions = None
            if "exclusions" in report:
                exclusions = report["exclusions"]
                if (
                    not isinstance(exclusions, dict)
                    or type(exclusions.get("excluded")) is not int or exclusions["excluded"] < 0
                ):
                    raise ProtocolError("malformed exclusions in HyperDRC report")
            severity_counts = None
            if "severity_counts" in report:
                severity_counts = report["severity_counts"]
                if not isinstance(severity_counts, dict) or any(
                    not isinstance(k, str) or type(v) is not int or v < 0 for k, v in severity_counts.items()
                ):
                    raise ProtocolError("malformed severity_counts in HyperDRC report")
            active = active_violations(report)
            listed_excluded = len(violations) - len(active)
            if exclusions is not None and exclusions["excluded"] < listed_excluded:
                raise ProtocolError("exclusions contradict the HyperDRC report")
            if exclusions is not None and severity_counts is not None:
                if exclusions["excluded"] != severity_counts.get("exclusion", 0):
                    raise ProtocolError("exclusions contradict severity_counts in HyperDRC report")
            if severity_counts is not None or included is not None:
                listed_by_severity = {}
                for item in violations:
                    if is_excluded_violation(item):
                        bucket = "exclusion"
                    else:
                        sev = str(item.get("severity", "error")).lower()
                        bucket = sev if sev in ("warning", "exclusion") else "error"
                    listed_by_severity[bucket] = listed_by_severity.get(bucket, 0) + 1
                if included is not None:
                    allowed = set(included)
                    if any(s not in allowed for s in listed_by_severity):
                        raise ProtocolError("violations contradict included_severities in HyperDRC report")
                if severity_counts is not None:
                    for bucket, n in listed_by_severity.items():
                        if severity_counts.get(bucket, 0) < n:
                            raise ProtocolError("severity_counts contradict the HyperDRC report")
                    if included is not None and not removed:
                        for s in set(included):
                            if listed_by_severity.get(s, 0) != severity_counts.get(s, 0):
                                raise ProtocolError("severity_counts contradict the HyperDRC report")
            counts_include_excluded = isinstance(included, list) and "exclusion" in included
            counted = violations if counts_include_excluded else active
            if removed or max_per_type is not None:
                listed_all = {}
                for item in violations:
                    vtype = item.get("type")
                    if not isinstance(vtype, str) or not vtype:
                        raise ProtocolError("malformed violation type in HyperDRC report")
                    listed_all[vtype] = listed_all.get(vtype, 0) + 1
                if max_per_type is not None and any(n > max_per_type for n in listed_all.values()):
                    raise ProtocolError("violations exceed max_per_type in HyperDRC report")
                if removed:
                    if max_per_type == 0:
                        if violations:
                            raise ProtocolError("removed contradicts the HyperDRC report")
                    elif max_per_type is not None:
                        if any(listed_all.get(k, 0) != max_per_type for k in removed):
                            raise ProtocolError("removed contradicts the HyperDRC report")
                    elif any(listed_all.get(k, 0) == 0 for k in removed):
                        raise ProtocolError("removed contradicts the HyperDRC report")
            total_counted = len(counted)
            if "counts" in report:
                counts = report["counts"]
                if not isinstance(counts, dict) or any(
                    not isinstance(k, str) or type(v) is not int or v < 0 for k, v in counts.items()
                ):
                    raise ProtocolError("malformed counts in HyperDRC report")
                actual_counts = {}
                for item in counted:
                    vtype = item.get("type")
                    if not isinstance(vtype, str) or not vtype:
                        raise ProtocolError("malformed violation type in HyperDRC report")
                    actual_counts[vtype] = actual_counts.get(vtype, 0) + 1
                nonzero_counts = {k: v for k, v in counts.items() if v > 0}
                if removed:
                    expected_with_removed = dict(actual_counts)
                    for k, v in removed.items():
                        expected_with_removed[k] = expected_with_removed.get(k, 0) + v
                    if included is not None:
                        # Any --severity-* filter runs before --max-per-type, so every
                        # removed finding is counted and counts must match exactly.
                        if nonzero_counts != expected_with_removed:
                            raise ProtocolError("counts contradict the HyperDRC report")
                    else:
                        removed_excluded = (
                            exclusions["excluded"] - listed_excluded if exclusions is not None else 0
                        )
                        for k, v in nonzero_counts.items():
                            lo = actual_counts.get(k, 0)
                            hi = expected_with_removed.get(k, 0)
                            if v < lo or v > hi:
                                raise ProtocolError("counts contradict the HyperDRC report")
                        for k, lo in actual_counts.items():
                            if nonzero_counts.get(k, 0) < lo:
                                raise ProtocolError("counts contradict the HyperDRC report")
                        if sum(expected_with_removed.values()) - sum(nonzero_counts.values()) != removed_excluded:
                            raise ProtocolError("counts contradict the HyperDRC report")
                elif nonzero_counts != actual_counts:
                    raise ProtocolError("counts contradict the HyperDRC report")
                total_counted = sum(nonzero_counts.values())
            elif removed:
                raise ProtocolError("removed without counts in HyperDRC report")
            if included is not None and severity_counts is not None:
                expected_sev_total = sum(severity_counts.get(s, 0) for s in set(included))
                if expected_sev_total != total_counted:
                    raise ProtocolError("severity_counts contradict the HyperDRC report")
            if baseline is not None:
                if baseline["new"] + baseline["known"] != total_counted:
                    raise ProtocolError("baseline contradicts the HyperDRC report")
                listed_known = 0
                listed_new = 0
                for item in counted:
                    known = item.get("known")
                    if type(known) is not bool:
                        raise ProtocolError("malformed known flag in HyperDRC report")
                    if known:
                        listed_known += 1
                    else:
                        listed_new += 1
                if not removed and (listed_known != baseline["known"] or listed_new != baseline["new"]):
                    raise ProtocolError("baseline contradicts the HyperDRC report")
                if listed_known > baseline["known"] or listed_new > baseline["new"]:
                    raise ProtocolError("baseline contradicts the HyperDRC report")
                effective = baseline["new"]
            else:
                effective = total_counted
            code = reply.get("exit_code")
            if type(code) is not int or code not in (0, 2, 3, 5):
                raise ProtocolError("invalid exit_code in HyperDRC reply")
            if code in (2, 5) and effective == 0:
                raise ProtocolError("exit %d contradicts the HyperDRC report" % code)
            # Older reports may omit complete. Exit 3 still means incomplete.
            if code == 3:
                if report.get("complete", False) is not False or effective > 0:
                    raise ProtocolError("exit 3 contradicts the HyperDRC report")
                if "complete" not in report:
                    return dict(report, complete=False)
            if code == 0 and (effective > 0 or report.get("complete") is False):
                raise ProtocolError("exit 0 contradicts the HyperDRC report")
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
        # One deadline for all phases. Reserve time for terminate and kill
        # even if the server neither replies to quit nor closes stdout.
        start = time.monotonic()

        def remaining(fraction=1.0):
            return max(0.0, start + fraction * QUIT_TIMEOUT_SECONDS - time.monotonic())

        if send_quit and proc.poll() is None:
            try:
                if proc.stdin is not None:
                    proc.stdin.write('{"op":"quit"}\n')
                    proc.stdin.flush()
                # The single quit acknowledgement fits in the empty pipe.
                proc.wait(timeout=remaining(0.5))
            except Exception:
                pass
        if proc.poll() is None:
            try:
                proc.terminate()
                proc.wait(timeout=remaining(0.75))
            except Exception:
                try:
                    proc.kill()
                    proc.wait(timeout=remaining())
                except Exception:
                    pass
        for stream in (proc.stdin, proc.stdout):
            if stream is not None:
                try:
                    stream.close()
                except OSError:
                    pass
        t = self._stderr_thread
        self._stderr_thread = None
        if t is not None and t is not threading.current_thread():
            t.join(timeout=min(STDERR_JOIN_TIMEOUT_SECONDS, remaining()))


class _BoardEntry:
    def __init__(self, work_dir, binary, project, client):
        self.work_dir = work_dir
        self.binary = binary
        self.project = project
        self.client = client
        self.direct_hash = None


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
        # SWIG can start another action while a stopped worker still owns
        # the staged inputs and the request/reply stream.
        self.snapshot_lock = threading.Lock()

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
        return self._run(board_key, binary, project, lambda client: client.check(input_path))

    def direct_hash(self, board_key):
        """Digest of the last successful board sent without a board file."""
        return self._entries[board_key].direct_hash

    def check_text(self, board_key, binary, data, project, rules, digest):
        """Use per-request sidecars. Retry only with a fresh handshake after a broken pipe."""
        report = self._run(board_key, binary, None, lambda client: client.check_text(data, project, rules))
        if report is not None:
            self._entries[board_key].direct_hash = digest
        return report

    def _run(self, board_key, binary, project, operation):
        self.work_dir_for(board_key)
        entry = self._entries[board_key]
        entry.direct_hash = None
        restarts = 0
        while True:
            client = self._ensure_client(entry, binary, project)
            try:
                return operation(client)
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
