#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Check the versioned --serve JSON Lines protocol and --watch against full runs."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import check_schema  # noqa: E402

try:
    import jsonschema  # noqa: F401
    HAS_JSONSCHEMA = True
except ImportError:
    HAS_JSONSCHEMA = False

BIN = os.environ.get("HD_BIN")
BOARD = """(kicad_pcb (version 20241229)
(layers (0 "F.Cu" signal) (2 "B.Cu" signal))
(net 1 "A") (net 2 "B")
(segment (start 1 0) (end 3 0) (width 0.2) (layer F.Cu) (net 1) (uuid "a"))
(segment (start 2 1) (end 2 -1) (width 0.3) (layer F.Cu) (net 2) (uuid "b"))
(via (at 3 0) (size 0.7) (drill 0.3) (layers F.Cu B.Cu) (net 1) (uuid "c"))
(footprint "J" (at 5 0) (layer F.Cu) (uuid "d")
 (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1) (uuid "pad")))
)"""


def stable(text):
    return re.sub(r'  "(?:seconds|threads)": [^,]*,', '', text.replace('\n', ''))


@unittest.skipUnless(BIN, "HD_BIN is not set")
class Serve(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.board = Path(tmp.name) / "first board.kicad_pcb"
        self.board.write_text(BOARD)
        self.req_validator = check_schema.make_validator(check_schema.REQUEST_SCHEMA) if HAS_JSONSCHEMA else None
        self.reply_validator = check_schema.make_validator(check_schema.REPLY_SCHEMA) if HAS_JSONSCHEMA else None
        self.report_validator = check_schema.make_validator(check_schema.REPORT_SCHEMA) if HAS_JSONSCHEMA else None

    def start(self, *args):
        child = subprocess.Popen([BIN, *args], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 text=True, encoding='utf-8')
        self.addCleanup(child.__exit__, None, None, None)
        self.addCleanup(child.kill)
        return child

    def validate_reply(self, line):
        reply = json.loads(line)
        if self.reply_validator is not None:
            errors = list(self.reply_validator.iter_errors(reply))
            self.assertEqual(errors, [], "reply failed schema: %s" % (errors,))
        return reply

    def send_raw(self, child, line):
        child.stdin.write(line + "\n")
        child.stdin.flush()
        out = child.stdout.readline()
        self.assertTrue(out, "expected one JSON line reply")
        return out

    def send_valid(self, child, obj):
        if self.req_validator is not None:
            errors = list(self.req_validator.iter_errors(obj))
            self.assertEqual(errors, [], "request failed schema: %s" % (errors,))
        return self.send_raw(child, json.dumps(obj))

    def hello(self, child):
        line = self.send_valid(child, {"op": "hello", "version": 1})
        reply = self.validate_reply(line)
        self.assertTrue(reply["ok"])
        self.assertEqual(reply["op"], "hello")
        self.assertEqual(reply["version"], 1)
        self.assertTrue(reply["hyperdrc_version"])
        return reply

    def check_board(self, child):
        line = self.send_valid(child, {"op": "check", "input": str(self.board)})
        reply = self.validate_reply(line)
        self.assertTrue(reply["ok"])
        self.assertEqual(reply["op"], "check")
        self.compare_check(line)
        return reply

    def quit_serve(self, child):
        line = self.send_valid(child, {"op": "quit"})
        reply = self.validate_reply(line)
        self.assertEqual(reply, {"ok": True, "op": "quit"})
        self.assertEqual(child.wait(timeout=30), 0)

    def compare_check(self, line):
        fresh = subprocess.run([BIN, "--input", str(self.board), "--report", "-", "--threads", "1"],
                               capture_output=True, text=True, check=False)
        reply = json.loads(line)
        self.assertEqual(reply["exit_code"], fresh.returncode)
        self.assertIn(fresh.returncode, (0, 2, 3))
        expected = '{"ok":true,"op":"check","exit_code":%d,"report":%s}\n' % (
            fresh.returncode, fresh.stdout.replace('\n', ''))
        self.assertEqual(stable(line), stable(expected))

    def compare_watch(self, line):
        fresh = subprocess.run([BIN, "--input", str(self.board), "--report", "-", "--threads", "1"],
                               capture_output=True, text=True, check=False)
        reply = json.loads(line)
        if self.report_validator is not None:
            errors = list(self.report_validator.iter_errors(reply["report"]))
            self.assertEqual(errors, [], "watch report failed schema: %s" % (errors,))
        self.assertEqual(reply["exit_code"], fresh.returncode)
        self.assertIn(fresh.returncode, (0, 2, 3))
        expected = '{"exit_code":%d,"report":%s}\n' % (fresh.returncode, fresh.stdout.replace('\n', ''))
        self.assertEqual(stable(line), stable(expected))

    def test_edits_and_rules(self):
        for threads in ("1", "8"):
            child = self.start("--serve", "--threads", threads)
            self.hello(child)
            for text in (BOARD, BOARD, BOARD.replace("3 0", "6 0"), BOARD.replace("1 0", "-20 0"),
                         BOARD.replace("5 0", "3 0").replace("size 1 1", "size 2 2"),
                         BOARD.replace("(net 1) (uuid", "(net 2) (uuid"),
                         BOARD.replace("(at 3 0)", "(at 5 0)"),
                         BOARD.replace("(2 \"B.Cu\"", '(1 "In1.Cu" signal) (2 "B.Cu"'),
                         "(kicad_pcb (zone (layer F.Cu) (net 1)))", BOARD):
                self.board.write_text(text)
                self.check_board(child)
            project = self.board.with_suffix(".kicad_pro")
            rules = self.board.with_suffix(".kicad_dru")
            project.write_text('{"board":{"design_settings":{"rules":{"min_track_width":0.4}}}}')
            self.check_board(child)
            rules.write_text('(version 1) (rule "width" (constraint track_width (min 0.5mm)))')
            self.check_board(child)
            rules.write_text('(version 1) (rule "width" (constraint track_width (min 0.1mm)))')
            self.check_board(child)
            rules.write_text('(bad')
            self.check_board(child)
            rules.unlink()
            project.write_text('{')
            reply = self.validate_reply(self.send_valid(child, {"op": "check", "input": str(self.board)}))
            self.assertFalse(reply["ok"])
            self.assertEqual(reply["code"], "check_failed")
            project.unlink()
            self.check_board(child)
            self.quit_serve(child)

    def test_handshake_failures_close_server(self):
        cases = [
            ('{"op":"hello","version":2}', "unsupported_version"),
            ('{"op":"hello","version":0}', "unsupported_version"),
            ('{"op":"hello","version":-1}', "unsupported_version"),
            ('{"op":"hello"}', "invalid_request"),
            ('{"op":"hello","version":"1"}', "invalid_request"),
            ('{"op":"hello","version":true}', "invalid_request"),
            ('{"op":"hello","version":1.5}', "invalid_request"),
            ('{"op":"hello","version":1,"extra":0}', "invalid_request"),
            ('{"op":"check","input":"' + str(self.board).replace('\\', '\\\\') + '"}', "handshake_required"),
            ('{"op":"quit"}', "handshake_required"),
            ('{"input":"' + str(self.board).replace('\\', '\\\\') + '"}', "invalid_request"),
            ('{', "invalid_request"),
            ('[]', "invalid_request"),
            ('', "invalid_request"),
            ('x' * 70000, "invalid_request"),
        ]
        for line, expected_code in cases:
            child = self.start("--serve")
            reply = self.validate_reply(self.send_raw(child, line))
            self.assertFalse(reply["ok"], line[:60])
            self.assertEqual(reply["exit_code"], 1)
            self.assertEqual(reply["code"], expected_code, line[:60])
            if expected_code == "unsupported_version":
                self.assertEqual(reply["supported_versions"], [1])
            # Server must refuse further commands and exit with status 1.
            self.assertEqual(child.wait(timeout=30), 1)
            self.assertEqual(child.stdout.readline(), "")

    def test_immediate_eof_exits_cleanly(self):
        child = self.start("--serve")
        child.stdin.close()
        self.assertEqual(child.stdout.readline(), "")
        self.assertEqual(child.wait(timeout=30), 0)

    def test_bad_requests_and_files(self):
        child = self.start("--serve")
        self.hello(child)
        self.check_board(child)
        bad_requests = [
            ('', "invalid_request"),
            ('{', "invalid_request"),
            ('[]', "invalid_request"),
            ('{}', "invalid_request"),
            ('{"op":""}', "invalid_request"),
            ('{"op":1}', "invalid_request"),
            ('{"op":"hello","version":1}', "invalid_request"),
            ('{"op":"quit","extra":1}', "invalid_request"),
            ('{"op":"unknown"}', "unknown_op"),
            ('{"op":"check"}', "invalid_request"),
            ('{"op":"check","input":true}', "invalid_request"),
            ('{"op":"check","input":""}', "invalid_request"),
            ('{"op":"check","input":"a","extra":0}', "invalid_request"),
            (json.dumps({"op": "check", "input": str(self.board) + '\x00wrong'}), "invalid_request"),
            ('{"op":"check","input":"' + ('a' * 70000) + '"}', "invalid_request"),
        ]
        for line, expected_code in bad_requests:
            reply = self.validate_reply(self.send_raw(child, line))
            self.assertFalse(reply["ok"], line[:60])
            self.assertEqual(reply["exit_code"], 1)
            self.assertEqual(reply["code"], expected_code, line[:60])
            self.assertNotIn('report', reply)

        self.board.unlink()
        reply = self.validate_reply(self.send_valid(child, {"op": "check", "input": str(self.board)}))
        self.assertEqual(reply["code"], "check_failed")

        self.board.write_text(BOARD[:-1])
        reply = self.validate_reply(self.send_valid(child, {"op": "check", "input": str(self.board)}))
        self.assertEqual(reply["code"], "check_failed")

        replacement = self.board.with_suffix(".tmp")
        replacement.write_text(BOARD)
        replacement.replace(self.board)
        self.check_board(child)

        self.board = self.board.with_name("other.kicad_pcb")
        self.board.write_text("(kicad_pcb)")
        self.check_board(child)

        # Truncated trailing line without newline before EOF.
        child.stdin.write('{"op":"check","input":')
        child.stdin.close()
        reply = self.validate_reply(child.stdout.readline())
        self.assertFalse(reply["ok"])
        self.assertEqual(reply["code"], "invalid_request")
        self.assertEqual(child.wait(timeout=30), 0)

    def test_watch(self):
        child = self.start("--watch", str(self.board), "--threads", "1")
        self.compare_watch(child.stdout.readline())
        self.board.unlink()
        self.assertIn('error', json.loads(child.stdout.readline()))
        replacement = self.board.with_suffix(".tmp")
        replacement.write_text(BOARD.replace("3 0", "9 0"))
        replacement.replace(self.board)
        self.compare_watch(child.stdout.readline())
        replacement.write_text('{}')
        replacement.replace(self.board.with_suffix(".kicad_pro"))
        self.compare_watch(child.stdout.readline())
        replacement.write_text('(version 1) (rule "w" (constraint track_width (min 0.4mm)))')
        replacement.replace(self.board.with_suffix(".kicad_dru"))
        self.compare_watch(child.stdout.readline())


if __name__ == "__main__":
    unittest.main()
