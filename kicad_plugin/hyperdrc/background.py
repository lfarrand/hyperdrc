# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Background board polling, debounce and stale-result discard for the KiCad plugin.

KiCad's IPC API and SWIG pcbnew emit no event when the user edits a board. This module
polls a board-snapshot provider at a fixed interval, hashes the snapshot, waits until the
hash stays unchanged for a quiet window, and runs a check on a worker thread. If the board
changes while a check is in flight, the stale result is discarded and a fresh check runs
after the next quiet window.
"""
import hashlib
import os
import threading
import time

DEFAULT_POLL_INTERVAL_S = 0.25
DEFAULT_QUIET_TIME_S = 0.5


def normalize_snapshot(raw):
    """Normalize a snapshot provider result into (board_bytes, dru_bytes_or_none)."""
    if isinstance(raw, tuple):
        if len(raw) != 2:
            raise ValueError("snapshot tuple must have 2 items: (board, dru)")
        board_raw, dru_raw = raw
    else:
        board_raw, dru_raw = raw, None
    board_bytes = board_raw.encode("utf-8") if isinstance(board_raw, str) else bytes(board_raw)
    if dru_raw is None:
        dru_bytes = None
    else:
        dru_bytes = dru_raw.encode("utf-8") if isinstance(dru_raw, str) else bytes(dru_raw)
    return board_bytes, dru_bytes


def hash_snapshot(board_bytes, dru_bytes=None):
    """Hash a normalized (board_bytes, dru_bytes) snapshot with BLAKE2b."""
    h = hashlib.blake2b(digest_size=32)
    h.update(b"B:")
    h.update(str(len(board_bytes)).encode("ascii"))
    h.update(b":")
    h.update(board_bytes)
    if dru_bytes is None:
        h.update(b"|D:none")
    else:
        h.update(b"|D:")
        h.update(str(len(dru_bytes)).encode("ascii"))
        h.update(b":")
        h.update(dru_bytes)
    return h.digest()


def write_snapshot(work_dir, board_name, board_bytes, dru_bytes=None):
    """Atomically write board_bytes and optional dru_bytes into work_dir and return the board path."""
    os.makedirs(work_dir, exist_ok=True)
    copy = os.path.join(work_dir, board_name)
    staging = os.path.join(work_dir, ".staging-" + board_name)
    try:
        with open(staging, "wb") as f:
            f.write(board_bytes)
        os.replace(staging, copy)
    except Exception:
        if os.path.exists(staging):
            os.remove(staging)
        raise

    dst_rules = os.path.splitext(copy)[0] + ".kicad_dru"
    if dru_bytes is None:
        if os.path.exists(dst_rules):
            os.remove(dst_rules)
    else:
        dru_staging = os.path.join(work_dir, ".staging-" + os.path.basename(dst_rules))
        try:
            with open(dru_staging, "wb") as f:
                f.write(dru_bytes)
            os.replace(dru_staging, dst_rules)
        except Exception:
            if os.path.exists(dru_staging):
                os.remove(dru_staging)
            raise
    return copy


def read_optional_bytes(path):
    """Read file bytes if path exists, else return None."""
    if not path:
        return None
    try:
        with open(path, "rb") as f:
            return f.read()
    except FileNotFoundError:
        return None


def make_serve_runner(pool, board_key, binary, board_name="board.kicad_pcb", project=None, lock=None):
    """Return a thread-safe runner(board_bytes, dru_bytes) backed by ServePool."""
    run_lock = threading.Lock() if lock is None else lock

    def run(board_bytes, dru_bytes):
        with run_lock:
            work_dir = pool.work_dir_for(board_key)
            copy = write_snapshot(work_dir, board_name, board_bytes, dru_bytes)
            return pool.check(board_key, binary, copy, project)

    return run


class BackgroundChecker:
    """Poll a board snapshot, debounce edits, run checks in the background, and discard stale results."""

    def __init__(
        self,
        snapshot_provider,
        runner,
        on_result,
        on_error=None,
        *,
        poll_interval_s=DEFAULT_POLL_INTERVAL_S,
        quiet_time_s=DEFAULT_QUIET_TIME_S,
        clock=time.monotonic,
        initial_hash=None,
        dispatch_ui=None,
        submit=None,
        stop_event=None,
    ):
        if poll_interval_s <= 0:
            raise ValueError("poll_interval_s must be positive")
        if quiet_time_s < 0:
            raise ValueError("quiet_time_s must be non-negative")
        self._snapshot_provider = snapshot_provider
        self._runner = runner
        self._on_result = on_result
        self._on_error = on_error
        self._poll_interval_s = float(poll_interval_s)
        self._quiet_time_s = float(quiet_time_s)
        self._clock = clock
        self._dispatch_ui = dispatch_ui
        self._submit = submit

        self._lock = threading.Lock()
        self._stop_event = threading.Event() if stop_event is None else stop_event
        self._poll_thread = None
        self._worker_thread = None
        self._running = False
        self._stopped = False

        self._generation = 0
        self._last_hash = initial_hash
        self._last_change_time = None
        self._last_snapshot = None
        self._checked_hash = initial_hash
        self._inflight_gen = None
        self._inflight_hash = None

    @property
    def running(self):
        with self._lock:
            return self._running

    @property
    def inflight(self):
        with self._lock:
            return self._inflight_gen is not None

    @property
    def last_hash(self):
        with self._lock:
            return self._last_hash

    def start(self):
        """Start the background polling thread. Idempotent when already running."""
        with self._lock:
            if self._running:
                return
            self._stopped = False
            self._running = True
            self._stop_event.clear()
            t = threading.Thread(target=self._poll_loop, name="hyperdrc-bg-poll", daemon=True)
            self._poll_thread = t
        t.start()

    def stop(self, timeout=5.0):
        """Stop polling, discard any in-flight result, and join all helper threads."""
        with self._lock:
            self._stopped = True
            self._running = False
            self._generation += 1
            self._stop_event.set()
            poll_t = self._poll_thread
            worker_t = self._worker_thread
            self._poll_thread = None
        current = threading.current_thread()
        if poll_t is not None and poll_t is not current:
            poll_t.join(timeout=timeout)
        # Re-read worker thread in case the poll loop spawned one right before exiting.
        with self._lock:
            worker_t = self._worker_thread or worker_t
            self._worker_thread = None
        if worker_t is not None and worker_t is not current:
            worker_t.join(timeout=timeout)

    def _poll_loop(self):
        while not self._stop_event.is_set():
            self.tick()
            if self._stop_event.wait(self._poll_interval_s):
                break

    def _deliver(self, callback, arg):
        if callback is None:
            return
        with self._lock:
            if self._stopped:
                return
        if self._dispatch_ui is not None:
            self._dispatch_ui(callback, arg)
        else:
            callback(arg)

    def tick(self):
        """Poll once, update debounce state, and launch a check if ready. Returns True when dispatched."""
        with self._lock:
            if self._stopped:
                return False
        try:
            raw = self._snapshot_provider()
        except Exception as exc:
            self._deliver(self._on_error, exc)
            return False
        if raw is None:
            return False
        try:
            board_bytes, dru_bytes = normalize_snapshot(raw)
        except Exception as exc:
            self._deliver(self._on_error, exc)
            return False
        digest = hash_snapshot(board_bytes, dru_bytes)
        now = self._clock()

        dispatch = None
        with self._lock:
            if self._stopped:
                return False
            if digest != self._last_hash:
                self._last_hash = digest
                self._last_snapshot = (board_bytes, dru_bytes)
                self._last_change_time = now
                self._generation += 1
            if (
                self._inflight_gen is None
                and self._last_hash != self._checked_hash
                and self._last_change_time is not None
                and (now - self._last_change_time) >= self._quiet_time_s
            ):
                gen = self._generation
                snap = self._last_snapshot
                self._inflight_gen = gen
                self._inflight_hash = digest
                dispatch = (gen, digest, snap)

        if dispatch is None:
            return False
        self._launch(*dispatch)
        return True

    def _launch(self, gen, digest, snap):
        if self._submit is not None:
            self._submit(lambda: self._run_check(gen, digest, snap))
            return
        t = threading.Thread(
            target=self._run_check,
            args=(gen, digest, snap),
            name="hyperdrc-bg-check",
            daemon=True,
        )
        with self._lock:
            if self._stopped:
                self._inflight_gen = None
                self._inflight_hash = None
                return
            self._worker_thread = t
        t.start()

    def _run_check(self, gen, digest, snap):
        report = None
        err = None
        try:
            report = self._runner(snap[0], snap[1])
        except Exception as exc:
            err = exc

        deliver_cb = None
        deliver_arg = None
        with self._lock:
            if self._inflight_gen == gen:
                self._inflight_gen = None
                self._inflight_hash = None
            stale = self._stopped or gen != self._generation or digest != self._last_hash
            if not stale:
                self._checked_hash = digest
                if err is None:
                    deliver_cb = self._on_result
                    deliver_arg = report
                else:
                    deliver_cb = self._on_error
                    deliver_arg = err

        if deliver_cb is not None:
            self._deliver(deliver_cb, deliver_arg)
