#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Runs hyperdrc on a board that is cut short during the run: it must give the report of the
whole board or an error, and must not crash. Needs HD_BIN, the program to test."""
import os
import re
import subprocess
import sys
import tempfile
import time
import unittest

HD_BIN = os.environ.get("HD_BIN")
ROUNDS = 40


def board(tracks):
    """A board of more than 4 MiB for 60,000 tracks, so that it is read on several threads."""
    lines = ['(kicad_pcb (version 20260206) (generator "test")',
             '  (general (thickness 1.6)) (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))',
             '  (net 0 "") (net 1 "A")']
    for i in range(tracks):
        x, y = i % 300, i // 300
        lines.append('  (segment (start %d %d) (end %d.5 %d) (width 0.2) (layer "F.Cu") (net 1))' % (x, y, x, y))
    return ("\n".join(lines) + "\n)\n").encode()


def findings(report):
    """The report without the fields that describe the run."""
    return re.sub(rb'"(seconds|threads)": [^\n]*\n', b"", report)


@unittest.skipUnless(HD_BIN, "HD_BIN is not set")
class CutShort(unittest.TestCase):
    def command(self, path, threads):
        return [HD_BIN, "--input", path, "-q", "--threads", str(threads), "--report", "-"]

    def test_a_board_cut_short_during_the_run(self):
        text = board(60000)
        self.assertGreater(len(text), 4 << 20)
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "cut.kicad_pcb")
            with open(path, "wb") as f:
                f.write(text)
            whole = subprocess.run(self.command(path, 2), capture_output=True)
            self.assertIn(whole.returncode, (0, 2, 3), whole.stderr)
            self.assertTrue(whole.stdout)
            started = time.monotonic()
            subprocess.run(self.command(path, 2), capture_output=True)
            took = time.monotonic() - started
            seen = {"whole": 0, "error": 0}
            for k in range(ROUNDS):
                with open(path, "wb") as f:
                    f.write(text)
                p = subprocess.Popen(self.command(path, 1 + k % 3), stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                time.sleep(took * k / ROUNDS)
                try:
                    os.truncate(path, 0 if k % 2 else len(text) // 2)
                except OSError:
                    self.assertEqual(os.name, "nt")  # Windows refuses this while the file is mapped
                out, err = p.communicate()
                self.assertGreaterEqual(p.returncode, 0, "stopped by signal %d" % -p.returncode)
                self.assertLess(p.returncode, 128, err)  # Windows: an exception code
                if p.returncode == whole.returncode and findings(out) == findings(whole.stdout):
                    seen["whole"] += 1
                else:
                    self.assertRegex(err, rb"changed while it was read|unterminated|empty input|expected")
                    seen["error"] += 1
            print("cut short: %(whole)d whole reports, %(error)d errors" % seen, file=sys.stderr)


if __name__ == "__main__":
    unittest.main()
