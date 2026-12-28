# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Background board polling, debounce and stale-result discard for the KiCad plugin.

KiCad's IPC API and SWIG pcbnew emit no event when the user edits a board. This module
polls a board-snapshot provider at a fixed interval, waits until the inputs stay unchanged
for a quiet window, and runs a check on a worker thread. If the board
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
    """Accept board text or a tuple with custom rules and optional project settings."""
    parts = raw if isinstance(raw, tuple) else (raw, None)
    if len(parts) not in (2, 3) or not parts[0]:
        raise ValueError("expected (board, rules) or (board, rules, project)")
    return tuple(part.encode("utf-8") if isinstance(part, str) else bytes(part) if part is not None else None
                 for part in parts)


def hash_snapshot(board_bytes, dru_bytes=None, project_bytes=None):
    """Include each input's length. An absent file differs from an empty file."""
    h = hashlib.blake2b(digest_size=32)
    for data in (board_bytes, dru_bytes, project_bytes):
        if data is None:
            h.update(b"-")
        else:
            h.update(str(len(data)).encode("ascii"))
            h.update(b":")
            h.update(data)
    return h.digest()


def write_snapshot(work_dir, board_name, board_bytes, dru_bytes=None, project_bytes=None):
    """Stage the exact inputs that produced the hash. Remove obsolete settings."""
    os.makedirs(work_dir, exist_ok=True)
    copy = os.path.join(work_dir, board_name)
    base = os.path.splitext(copy)[0]
    for path, data in ((copy, board_bytes), (base + ".kicad_dru", dru_bytes),
                       (base + ".kicad_pro", project_bytes)):
        if data is None:
            if os.path.exists(path):
                os.remove(path)
            continue
        staging = os.path.join(work_dir, ".staging-" + os.path.basename(path))
        try:
            with open(staging, "wb") as f:
                f.write(data)
            os.replace(staging, path)
        except Exception:
            if os.path.exists(staging):
                os.remove(staging)
            raise
    return copy


def read_optional_bytes(path):
    """Read file bytes if path exists, else return None."""
    if not path:
        return None
    try:
        os.lstat(path)
    except FileNotFoundError:
        return None
    # A broken link or a file lost during capture is a failed snapshot.
    with open(path, "rb") as f:
        return f.read()


def board_snapshot(board_bytes, src):
    """Read both saved rule files for the open board."""
    if not src:
        return board_bytes, None, None
    base = os.path.splitext(src)[0]
    return board_bytes, read_optional_bytes(base + ".kicad_dru"), read_optional_bytes(base + ".kicad_pro")


def make_serve_runner(pool, board_key, binary, board_name="board.kicad_pcb", lock=None, direct=False,
                      cancel_event=None):
    """Check one snapshot. Send the board directly when both ends support it."""
    run_lock = threading.Lock() if lock is None else lock

    def run(board_bytes, dru_bytes, project_bytes=None):
        with run_lock:
            if cancel_event is not None and cancel_event.is_set():
                return None
            work_dir = pool.work_dir_for(board_key)
            # Protocol v1's null project disables KiCad defaults. Only a file
            # check can express a missing project while keeping those defaults.
            if direct and project_bytes is not None:
                # Keep the hashed sidecars stable even if the user saves during
                # the check. No board file is needed for a direct transfer.
                copy = write_snapshot(work_dir, board_name, None, dru_bytes, project_bytes)
                base = os.path.splitext(copy)[0]
                project = base + ".kicad_pro"
                rules = base + ".kicad_dru" if dru_bytes is not None else None
                digest = hash_snapshot(board_bytes, dru_bytes, project_bytes)
                report = pool.check_text(board_key, binary, board_bytes, project, rules, digest)
                if report is not None:
                    return report
                # The server has not accepted a body. Use exactly the same
                # bytes for an older server or a board above the frame limit.
            copy = write_snapshot(work_dir, board_name, board_bytes, dru_bytes, project_bytes)
            return pool.check(board_key, binary, copy)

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
        include_hash=False,
        validate_result=None,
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
        self._include_hash = include_hash
        self._validate_result = validate_result
        self._on_error = on_error
        self._poll_interval_s = float(poll_interval_s)
        self._quiet_time_s = float(quiet_time_s)
        self._clock = clock
        self._dispatch_ui = dispatch_ui
        self._submit = submit

        self._lock = threading.Lock()
        self._snapshot_lock = threading.Lock()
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
            self._checked_hash = None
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

    def _deliver(self, callback, arg, generation=None, *, result=False, confirm=None):
        if callback is None:
            return
        if confirm is None:
            confirm = result
        with self._lock:
            if self._stopped:
                return
            if generation is None:
                generation = self._generation

        def deliver(value):
            # wx.CallAfter can run after an edit, a stop or a restart.
            with self._lock:
                if self._stopped or generation != self._generation:
                    return
            if confirm and self._validate_result is not None:
                try:
                    self._validate_result()
                except Exception as exc:
                    self.invalidate(exc, generation)
                    return
                # The editor can take long enough to answer for another poll.
                with self._lock:
                    if self._stopped or generation != self._generation:
                        return
            if confirm and self._dispatch_ui is not None:
                # The board or either settings file can change while wx queues the result or error.
                if self._refresh(delivery=generation) != generation:
                    return
            callback(value)

        if self._dispatch_ui is not None:
            self._dispatch_ui(deliver, arg)
        else:
            deliver(arg)

    def invalidate(self, error, generation=None):
        """An unreadable board invalidates both queued and running checks."""
        with self._lock:
            if self._stopped or (generation is not None and generation != self._generation):
                return
            self._generation += 1
            generation = self._generation
            self._last_snapshot = self._last_hash = self._checked_hash = None
            self._last_change_time = None
        self._deliver(self._on_error, error, generation)

    def _refresh(self, delivery=None):
        # A SWIG poll can hold the staging lock while waiting for this UI
        # thread to save the board. Let that poll retry even on identical bytes.
        if not self._snapshot_lock.acquire(blocking=delivery is None):
            with self._lock:
                if delivery == self._generation:
                    self._checked_hash = None
            return
        try:
            with self._lock:
                if self._stopped:
                    return
                generation = self._generation
                previous = self._last_hash
                previous_snapshot = self._last_snapshot
            try:
                raw = self._snapshot_provider()
                if raw is None:
                    if previous is None:
                        return
                    raise RuntimeError("The board snapshot is unavailable.")
                snapshot = normalize_snapshot(raw)
                # The last snapshot holds immutable bytes for all inputs.
                # Compare them before hashing a large unchanged board again.
                digest = previous if snapshot == previous_snapshot else hash_snapshot(*snapshot)
            except Exception as exc:
                self.invalidate(exc, generation)
                return
            with self._lock:
                if self._stopped or generation != self._generation:
                    return
                if digest != self._last_hash:
                    self._last_hash = digest
                    self._checked_hash = None
                    self._last_snapshot = snapshot
                    self._last_change_time = self._clock()
                    self._generation += 1
                elif previous_snapshot is None:
                    # The toolbar supplied only a hash. Its first matching
                    # poll can retain the bytes without starting a new check.
                    self._last_snapshot = snapshot
                return self._generation
        finally:
            self._snapshot_lock.release()

    def tick(self):
        """Poll once, update debounce state, and launch a check if ready. Returns True when dispatched."""
        generation = self._refresh()
        dispatch = None
        with self._lock:
            if self._stopped or generation != self._generation:
                return False
            now = self._clock()
            digest = self._last_hash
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
            report = self._runner(*snap)
        except Exception as exc:
            err = exc

        # Confirm the inputs once. Queued checks do this at UI delivery.
        with self._lock:
            current = not self._stopped and gen == self._generation
        if current and self._dispatch_ui is None:
            self._refresh()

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
                    # A later poll can change last_hash before the UI callback runs.
                    deliver_arg = (report, digest) if self._include_hash else report
                else:
                    deliver_cb = self._on_error
                    deliver_arg = err

        if deliver_cb is not None:
            self._deliver(deliver_cb, deliver_arg, gen, result=err is None, confirm=True)
