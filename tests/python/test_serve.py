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
sys.path.insert(0, str(ROOT / "kicad_plugin"))
import check_schema  # noqa: E402
from hyperdrc.serve_client import ProtocolError, ServeClient  # noqa: E402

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

    def start(self, *args, cwd=None, stderr=None):
        binary = os.path.abspath(BIN) if cwd is not None and os.path.dirname(BIN) else BIN
        child = subprocess.Popen([binary, *args], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 cwd=cwd, stderr=stderr, text=True, encoding='utf-8')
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

    def test_odd_pad_edits_and_project_changes(self):
        fixture = ROOT / "tests" / "kicad" / "annular_odd.kicad_pcb"
        original = fixture.read_text(encoding="utf-8")
        smaller = original.replace("1.600001", "1.599981", 1)
        self.board.with_suffix(".kicad_dru").write_bytes(fixture.with_suffix(".kicad_dru").read_bytes())
        project = json.loads(fixture.with_suffix(".kicad_pro").read_text(encoding="utf-8"))
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        for text, minimum, rings in ((original, 0, 4), (smaller, 0, 3), (smaller, 0.6, 3),
                                     (original, 0.6, 4), (original, 0, 4)):
            self.board.write_text(text, encoding="utf-8")
            project["board"]["design_settings"]["rules"]["min_through_hole_diameter"] = minimum
            self.board.with_suffix(".kicad_pro").write_text(json.dumps(project))
            for _ in range(2):
                report = self.check_board(child)["report"]
                self.assertTrue(report["complete"])
                self.assertEqual(report["stats"]["annular_widths_unchecked"], 0)
                self.assertEqual(report["counts"]["annular_width"], rings)
                self.assertEqual(report["counts"].get("drill_out_of_range", 0), 8 if minimum else 0)
        self.quit_serve(child)

    def test_unsupported_annular_width_stays_incomplete_until_the_pad_changes(self):
        # The two pads share a number. Only one pad changes shape.
        template = """(kicad_pcb (version 20241229)
(layers (0 F.Cu signal) (2 B.Cu signal) (25 Edge.Cuts user))
(net 1 GND)
(gr_rect (start -5 -5) (end 10 10) (stroke (width 0.05)) (fill no) (layer "Edge.Cuts") (uuid e0))
(footprint "J" (layer F.Cu) (at 0 0) (uuid fp)
 (pad "1" thru_hole {shape} (at 0 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu")
  (net 1) (uuid a) (options (anchor circle)))
 (pad "1" thru_hole circle (at 1.2 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu") (net 1) (uuid b)))
)"""
        self.board.with_suffix(".kicad_dru").write_text(
            "(version 1) (rule ring (constraint annular_width (max 2mm)))")
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        for shape in ("circle", "custom", "circle", "custom"):
            self.board.write_text(template.format(shape=shape))
            for _ in range(2):
                reply = self.check_board(child)
                report = reply["report"]
                unsupported = shape == "custom"
                self.assertEqual(reply["exit_code"], 3 if unsupported else 0)
                self.assertEqual(report["complete"], not unsupported)
                self.assertEqual(report["stats"]["annular_widths_unchecked"], 2 if unsupported else 0)
                notes = [n for n in report["notes"] if n.startswith("annular_width not fully checked")]
                self.assertEqual(len(notes), int(unsupported))
        self.quit_serve(child)

    def test_from_to_rechecks_unchanged_items_along_a_route(self):
        # Break the last segment only. The width, via and clearance checks
        # near the start depend on whether the far pad is still reachable.
        template = """(kicad_pcb (version 20241229)
(layers (0 F.Cu signal) (2 B.Cu signal))
(net 1 SIG) (net 2 OTHER)
(footprint "P" (layer F.Cu) (at 0 0) (uuid u) (property "Reference" "U1")
 (pad "1" smd circle (at 0 0) (size 1 1) (layers F.Cu) (net 1) (uuid up)))
(footprint "P" (layer B.Cu) (at 20 0) (uuid j) (property "Reference" "J1")
 (pad "1" smd circle (at 0 0) (size 1 1) (layers B.Cu) (net 1) (uuid jp)))
(segment (start 0 0) (end 10 0) (width 0.2) (layer F.Cu) (net 1) (uuid first))
(segment (start 2 0.6) (end 5 0.6) (width 0.2) (layer F.Cu) (net 2) (uuid other))
(via (at 10 0) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net 1) (uuid via))
(segment (start 10 0) (end {end} 0) (width 0.4) (layer B.Cu) (net 1) (uuid last))
)"""
        self.board.with_suffix(".kicad_dru").write_text("""(version 1)
(rule route (condition "A.fromTo('U1', 'J1')") (constraint track_width (min 0.3mm))
 (constraint via_diameter (min 0.8mm)) (constraint length (max 9mm)) (constraint via_count (max 0)))
(rule near (condition "A.fromTo('U1', 'J1') || B.fromTo('U1', 'J1')") (constraint clearance (min 0.6mm)))
""")
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        for end in (18, 20, 18, 20, 18):
            self.board.write_text(template.format(end=end))
            for _ in range(2):
                report = self.check_board(child)["report"]
                self.assertTrue(report["custom_rules"]["complete"])
                for kind in ("track_width", "via_diameter", "clearance", "length_out_of_range", "too_many_vias"):
                    self.assertEqual(kind in report["counts"], end == 20, (kind, end, report["counts"]))

        # Keep that server and route. Change the project and rules without
        # moving any copper, then change only the name of the second net.
        project = self.board.with_suffix(".kicad_pro")
        rules = self.board.with_suffix(".kicad_dru")
        original = rules.read_text()
        paired = template.format(end=20).replace("SIG", "DP+").replace("OTHER", "DP-")
        self.board.write_text(paired)

        def check(*expected):
            kinds = {"length_out_of_range", "too_many_vias", "diff_pair_gap_out_of_range", "missing_tuning_profile"}
            for _ in range(2):
                report = self.check_board(child)["report"]
                self.assertTrue(report["custom_rules"]["complete"])
                self.assertEqual(kinds.intersection(report["counts"]), set(expected))

        check("length_out_of_range", "too_many_vias")
        project.write_text(json.dumps({
            "board": {"design_settings": {"rules": {"use_height_for_length_calcs": False}}},
            "net_settings": {"classes": [{"name": "Unused", "tuning_profile": "Absent"}]},
        }))
        check("length_out_of_range", "missing_tuning_profile")
        rules.write_text(original.replace("max 9mm", "max 30mm") +
                         "(rule gap (constraint diff_pair_gap (max 0.3mm)))\n")
        check("diff_pair_gap_out_of_range", "missing_tuning_profile")
        self.board.write_text(paired.replace("DP-", "OTHER"))
        check("missing_tuning_profile")
        project.unlink()
        check("too_many_vias")
        self.board.write_text(paired)
        check("too_many_vias", "diff_pair_gap_out_of_range")
        rules.write_text(original)
        check("length_out_of_range", "too_many_vias")
        self.quit_serve(child)

    def test_from_to_order_after_width_project_and_rule_edits(self):
        # A wider second track reaches both pads. File order selects the
        # first track, even if the other one would violate the width rule.
        prefix = """(kicad_pcb (version 20241229)
(layers (0 F.Cu signal) (2 B.Cu signal)) (net 1 GND)
(footprint Test (layer F.Cu) (at 0 0) (uuid fp) (property "Reference" "J1")
 (pad "1" smd circle (at 0 0) (size 2 2) (layers F.Cu) (net 1 GND) (uuid p1))
 (pad "2" smd circle (at 10 0) (size 2 2) (layers F.Cu) (net 1 GND) (uuid p2)))
"""
        first = "(segment (start 0 -0.5) (end 10 -0.5) (width 0.4) (layer F.Cu) (net 1) (uuid first))\n"
        second = "(segment (start 0 1.15) (end 10 1.15) (width 0.2) (layer F.Cu) (net 1) (uuid second))\n"
        wide = second.replace("width 0.2", "width 0.35")
        single = prefix + first + second + ")"
        both = prefix + first + wide + ")"
        swapped = prefix + wide + first + ")"
        project = self.board.with_suffix(".kicad_pro")
        rules = self.board.with_suffix(".kicad_dru")
        route = """(version 1)
(rule route (condition "A.fromTo('J1-1','J1-2')") (constraint track_width (min 0.38mm)))
(rule missing (condition "A.fromTo('X','Y')") (constraint track_width (min 2mm)))
"""
        child = self.start("--serve", "--threads", "8")
        self.hello(child)
        for direct in (False, True):
            for text, rule, minimum, ambiguous, hit in (
                    (single, route, 0, False, None), (both, route, 0, True, None),
                    (swapped, route, 0, True, "second"), (both, route, 0, True, None),
                    (both, route, 0.37, True, "second"), (both, route, 0, True, None),
                    (both, route.replace("0.38mm", "0.5mm"), 0, True, "first"),
                    (both, "(version 1)", 0, False, None), (both, route, 0, True, None),
                    (single, route, 0, False, None)):
                self.board.write_text(text)
                project.write_text(json.dumps({"board": {"design_settings": {
                    "rule_severities": {"track_dangling": "ignore", "unconnected_items": "ignore", "invalid_outline": "ignore"},
                    "rules": {"min_track_width": minimum}}}}))
                rules.write_text(rule)
                for _ in range(2):
                    if direct:
                        report = self.compare_text(child, text.encode(), str(project), str(rules))
                    else:
                        report = self.check_board(child)["report"]
                    self.assertEqual(report["complete"], not ambiguous)
                    self.assertEqual(sum(n.startswith("fromTo() selected different items")
                                         for n in report["notes"]), int(ambiguous))
                    self.assertEqual(report["counts"], {"track_width": 1} if hit else {})
                    if hit:
                        self.assertEqual(report["violations"][0]["items"][0]["uuid"], hit)
        self.quit_serve(child)

    def test_from_to_warning_follows_disconnected_branches(self):
        # Each pair has a direct track. A branch on either net can change
        # the answer to the same wildcard call without changing that track.
        base = """(kicad_pcb (version 20241229) (layers (0 F.Cu signal) (2 B.Cu signal) (25 Edge.Cuts user))
(net 1 GND) (net 2 VCC)
(gr_rect (start -5 -5) (end 20 25) (stroke (width 0.05)) (fill no) (layer "Edge.Cuts") (uuid e0))
(footprint P (layer F.Cu) (at 0 0) (uuid j) (property "Reference" "J1")
 (pad "1" smd rect (at 0 0) (size 2 5) (layers F.Cu) (net 1) (uuid a))
 (pad "2" smd rect (at 10 0) (size 2 5) (layers F.Cu) (net 1) (uuid b)))
(footprint P (layer F.Cu) (at 0 15) (uuid k) (property "Reference" "K1")
 (pad "1" smd rect (at 0 0) (size 2 5) (layers F.Cu) (net 2) (uuid c))
 (pad "2" smd rect (at 10 0) (size 2 5) (layers F.Cu) (net 2) (uuid d)))
(segment (start 0 0) (end 10 0) (width 0.4) (layer F.Cu) (net 1) (uuid first))
(segment (start 0 15) (end 10 15) (width 0.4) (layer F.Cu) (net 2) (uuid second))
"""
        left = """(segment (start 5 1.5) (end 10 0) (width 0.2) (layer F.Cu) (net 1) (uuid e))
(segment (start 0 1) (end 5 1.5) (width 0.4) (layer F.Cu) (net 1) (uuid f))"""
        right = """(segment (start 5 16.5) (end 10 15) (width 0.2) (layer F.Cu) (net 2) (uuid g))
(segment (start 0 16) (end 5 16.5) (width 0.4) (layer F.Cu) (net 2) (uuid h))"""
        rules = self.board.with_suffix(".kicad_dru")
        rules.write_text("""(version 1)
(rule route (condition "A.fromTo('?1-2','?1-1')") (constraint track_width (min 0.3mm)))""")
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        for branch in ("", left, left + right, right, "", left + right, ""):
            self.board.write_text(base + branch + ")")
            for _ in range(2):
                reply = self.check_board(child)
                self.assertEqual(reply["exit_code"], 3 if branch else 0)
                report = reply["report"]
                self.assertFalse(report["violations"])
                self.assertEqual(report["complete"], not branch)
                self.assertEqual(sum(n.startswith("fromTo() selected different items")
                                     for n in report["notes"]), int(bool(branch)))
        self.quit_serve(child)

    def test_from_to_rechecks_a_zone_after_a_route_break(self):
        fixture = ROOT / "tests" / "kicad" / "from_to.kicad_pcb"
        original = fixture.read_text(encoding="utf-8")
        for suffix in (".kicad_pro", ".kicad_dru"):
            self.board.with_suffix(suffix).write_bytes(fixture.with_suffix(suffix).read_bytes())
        # The probe and the zone stay in place. Only the rule on their
        # clearance changes when the zone leaves the route.
        original = original.rstrip()[:-1] + (
            '(segment (start 2 31.2) (end 5 31.2) (width 0.2) (layer F.Cu) (net 1) (uuid probe)))')
        with self.board.with_suffix(".kicad_dru").open("a", encoding="utf-8") as rules:
            rules.write("""\n(rule probe (condition "B.fromTo('P3','P4')") (severity warning)
 (constraint clearance (min 0.2mm)))\n""")
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        # P3 and P4 still touch the same island. The path selector needs
        # another connection between them before it can select that island.
        broken = original.replace("(end 20 30)", "(end 18 30)")
        self.assertNotEqual(original, broken)
        for text in (original, broken, original):
            self.board.write_text(text, encoding="utf-8")
            for _ in range(2):
                report = self.check_board(child)["report"]
                self.assertEqual(any(v["rule"] == "plane" for v in report["violations"]), text == original)
                probe = [v for v in report["violations"] if v["type"] == "clearance"
                         and any(item["uuid"] == "probe" for item in v["items"])]
                self.assertEqual([v["severity"] for v in probe], ["warning" if text == original else "error"])
        self.quit_serve(child)

    def test_keepout_rechecks_the_zone_after_item_and_rule_edits(self):
        fixture = ROOT / "tests" / "kicad" / "zone_query_track.kicad_pcb"
        project = self.board.with_suffix(".kicad_pro")
        project.write_bytes(fixture.with_suffix(".kicad_pro").read_bytes())
        rules = self.board.with_suffix(".kicad_dru")
        query = fixture.with_suffix(".kicad_dru").read_bytes()
        near = fixture.read_bytes()
        far = near.replace(b"(start 14 7.2205) (end 16 7.2205)", b"(start 22 10) (end 23 10)")
        track = next(line for line in near.splitlines() if b"(segment " in line)
        via = near.replace(track, b'(via (at 15 10) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 1) (uuid via))')
        self.assertNotEqual(near, far)
        child = self.start("--serve", "--threads", "1")
        self.hello(child)

        # The fill stops at the keepout. A clearance check can ask about
        # the outline first. A track cannot trigger a hole check, and the
        # physical clearance rule can query the zone without another item.
        hole = query.replace(b"constraint clearance", b"constraint hole_clearance")
        physical = query.replace(b"constraint clearance", b"constraint physical_clearance")
        bore = query.replace(b"constraint clearance", b"constraint physical_hole_clearance")
        skip = query.replace(b"A.intersectsArea", b"A.Type == 'Track' || A.intersectsArea")
        unsupported = physical.replace(b"A.intersectsArea('cut')", b"A.intersectsArea('${CUT}')")
        for direct in (False, True):
            for board, rule, expected in (
                    (near, query, 1), (far, query, 0), (near, query, 1), (near, skip, 0),
                    (near, hole, 0), (via, hole, 1), (via, bore, 1), (near, bore, 0),
                    (far, physical, 1), (far, unsupported, 0), (far, physical, 1), (near, query, 1)):
                self.board.write_bytes(board)
                rules.write_bytes(rule)
                for _ in range(2):
                    if direct:
                        report = self.compare_text(child, board, str(project), str(rules))
                    else:
                        report = self.check_board(child)["report"]
                    self.assertEqual(report["complete"], rule != unsupported)
                    self.assertEqual(report["custom_rules"]["complete"], rule != unsupported)
                    if rule == unsupported:
                        self.assertTrue(any("custom rule 'q'" in note for note in report["notes"]))
                        self.assertEqual(report["custom_rules"]["rules"][0]["status"], "not applied")
                        self.assertTrue(any("0 applied, 1 not applied, 0 only" in n for n in report["notes"]))
                    elif rule in (physical, bore):
                        self.assertEqual(report["custom_rules"]["rules"][0]["status"], "not checked")
                        self.assertTrue(any("0 applied, 0 not applied, 1 only" in n for n in report["notes"]))
                    hits = [v["items"][0]["kind"] for v in report["violations"] if v["type"] == "items_not_allowed"]
                    self.assertEqual(hits, ["zone"] * expected)
        self.quit_serve(child)

    def test_zone_intersections_follow_the_first_call_after_edits(self):
        fixture = ROOT / "tests" / "kicad" / "zone_query_track.kicad_pcb"
        project = self.board.with_suffix(".kicad_pro")
        project.write_bytes(fixture.with_suffix(".kicad_pro").read_bytes())
        rules = self.board.with_suffix(".kicad_dru")
        banned = fixture.read_bytes()
        free = banned.replace(b"copperpour not_allowed", b"copperpour allowed")
        renamed = free.replace(b'(name "cut")', b'(name "off")')
        other_layer = free.replace(b'(layers "In1.Cu")', b'(layers "In2.Cu")')
        filled = free.replace(b"(xy 10 4)", b"(xy 9 4)").replace(b"(xy 10 16)", b"(xy 9 16)")
        self.assertEqual(len({free, banned, renamed, other_layer, filled}), 5)

        # The outline enters the area. The original fill stops at its edge.
        # Both selectors name the same area until the name or layer changes.
        area = "A.intersectsArea('cu*')"
        fill = "A.intersectsKeepout('10d0f6d9-d79f-54f6-9eff-3bad42c52b3b')"
        outline_first = area + " && " + fill
        fill_first = fill + " || " + area
        skipped = "A.Type == 'Via' && " + area
        queried = area + " && A.Type == 'Via'"
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        for direct in (False, True):
            for board, condition, clearance, keepout in (
                    (free, outline_first, 0, 0), (renamed, outline_first, 1, 0),
                    (free, outline_first, 0, 0), (other_layer, outline_first, 1, 0),
                    (free, outline_first, 0, 0), (free, fill_first, 1, 0),
                    (filled, fill_first, 0, 0), (free, fill_first, 1, 0),
                    (banned, fill_first, 1, 0), (banned, outline_first, 0, 1),
                    (banned, skipped, 1, 0), (banned, queried, 1, 1),
                    (banned, skipped, 1, 0), (free, outline_first, 0, 0)):
                self.board.write_bytes(board)
                rules.write_text(f'(version 1)\n(rule q (condition "{condition}") '
                                 '(constraint clearance (min 0.12mm)))\n', encoding="utf-8")
                for _ in range(2):
                    if direct:
                        report = self.compare_text(child, board, str(project), str(rules))
                    else:
                        report = self.check_board(child)["report"]
                    self.assertTrue(report["complete"])
                    self.assertEqual(report["counts"].get("clearance", 0), clearance)
                    self.assertEqual(report["counts"].get("items_not_allowed", 0), keepout)
        self.quit_serve(child)

    def test_fill_comments_whitespace_and_unsupported_vertices(self):
        project = self.board.with_suffix(".kicad_pro")
        for name in ("fill_layers", "fill_points"):
            fixture = ROOT / "tests" / "kicad" / (name + ".kicad_pcb")
            project.write_bytes(fixture.with_suffix(".kicad_pro").read_bytes())
            original = fixture.read_bytes()
            # Change only a fill. Leave the zone outline and its other three vertices intact.
            prefix, fill = original.split(b"(filled_polygon", 1)
            changed = prefix + b"(filled_polygon" + fill.replace(b"(xy 7 5)", b"( xy 6 3)", 1)
            arc = prefix + b"(filled_polygon" + fill.replace(
                b"(xy 7 5)", b"(arc (start 7 2) (mid 8 3) (end 7 5))", 1)
            self.assertNotEqual(original, changed)
            self.assertNotEqual(original, arc)
            annotated = b'# (segment (start 0 0) "\n' + original + b"\n# )"
            child = self.start("--serve", "--threads", "1")
            self.hello(child)
            for direct in (False, True):
                for data in (original, changed, arc, original, annotated, original):
                    self.board.write_bytes(data)
                    for _ in range(2):
                        if direct:
                            report = self.compare_text(child, data, str(project))
                        else:
                            report = self.check_board(child)["report"]
                        self.assertEqual(report["complete"], data != arc)
                        self.assertEqual(any("vertex other than xy" in note for note in report["notes"]), data == arc)
                        if data in (original, annotated):
                            self.assertEqual(report["counts"]["clearance"], 5)
            self.quit_serve(child)

    def test_saved_fill_edits_keep_other_islands_and_recover_after_errors(self):
        fixture = ROOT / "tests" / "kicad" / "fill_points.kicad_pcb"
        project = self.board.with_suffix(".kicad_pro")
        project.write_bytes(fixture.with_suffix(".kicad_pro").read_bytes())
        original = fixture.read_text(encoding="utf-8").encode()
        prefix, suffix = original.split(b"(filled_polygon", 1)
        # Leave space for a second island. The first one still has a
        # clearance finding when the reader skips the second one.
        first, rest = suffix.split(b"\n", 1)
        first = first.replace(b"(xy 2 ", b"(xy 5 ")
        start = prefix + b"(filled_polygon" + first[:-1] + b"\n (filled_polygon (layer F.Cu) (pts (xy 3 2) (xy 4 2) "
        end = b" (xy 3 3))))\n" + rest
        plain = start + b"(xy 4 3)" + end
        comment = start + b"(\n # (xy 10 10) ((\n xy 4 3)" + end
        arc = start + b"(arc (start 4 2) (mid 4.5 2.5) (end 4 3))" + end
        invalid = start + b"(xyz 4 3)" + end
        bad = start + b"( xy 4 bad)" + end
        child = self.start("--serve", "--threads", "8")
        self.hello(child)
        for direct in (False, True):
            for data in (plain, comment, arc, arc, comment, invalid, plain, bad, plain, original):
                self.board.write_bytes(data)
                if data == bad:
                    if direct:
                        _, reply = self.send_text(child, data, str(project))
                    else:
                        reply = self.validate_reply(self.send_valid(child, {"op": "check", "input": str(self.board)}))
                    cmd = [BIN, "--input", str(self.board), "--report", "-", "--threads", "1"]
                    fresh = subprocess.run(cmd, capture_output=True, timeout=30)
                    self.assertEqual(reply["code"], "check_failed")
                    self.assertEqual(reply["exit_code"], fresh.returncode)
                    self.assertEqual(fresh.returncode, 1)
                    self.assertIn(b"filled_polygon: bad coordinate", fresh.stderr)
                    self.assertIn("filled_polygon: bad coordinate", reply["error"])
                    continue
                report = self.compare_text(child, data, str(project)) if direct else self.check_board(child)["report"]
                skipped = data in (arc, invalid)
                self.assertEqual(report["complete"], not skipped)
                self.assertEqual(sum("vertex other than xy" in n for n in report["notes"]), int(skipped))
                self.assertEqual(report["counts"]["clearance"], 5)
        self.quit_serve(child)

    def test_via_propagates_a_remote_graphic_net_across_rule_edits(self):
        fixture = ROOT / "tests" / "kicad" / "graphic_routes.kicad_pcb"
        project = self.board.with_suffix(".kicad_pro")
        project.write_bytes(fixture.with_suffix(".kicad_pro").read_bytes())
        rules = self.board.with_suffix(".kicad_dru")
        base = fixture.with_suffix(".kicad_dru").read_text(encoding="utf-8")
        # Disconnect J1 so that only J2 assigns Route to the front graphic
        # through the via. A nearby probe makes the propagated net visible.
        original = fixture.read_text(encoding="utf-8").replace("(start 10 35)", "(start 12 35)")
        joined = original.rstrip()[:-1] + (
            "(segment (start 16 35.45) (end 18 35.45) (width 0.2) (layer F.Cu) (net 1) (uuid probe)))")
        split = joined.replace("(at 20 35)", "(at 21 35)")
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        for direct in (False, True):
            for board, severity in ((joined, "exclusion"), (split, "exclusion"), (split, "warning"),
                                    (joined, "warning"), (joined, "exclusion")):
                rules.write_text(base + f"(rule near (severity {severity}) (constraint clearance (min 0.45mm)))\n",
                                 encoding="utf-8")
                data = board.encode()
                self.board.write_bytes(data)
                for _ in range(2):
                    if direct:
                        report = self.compare_text(child, data, str(project), str(rules))
                    else:
                        report = self.check_board(child)["report"]
                    self.assertTrue(report["complete"])
                    hits = [v for v in report["violations"] if v["rule"] == "near"]
                    self.assertEqual(len(hits), 1)
                    if severity == "exclusion":
                        self.assertTrue(hits[0].get("excluded") or hits[0]["severity"] == "exclusion")
                    else:
                        self.assertEqual(hits[0]["severity"], severity)
                        self.assertFalse(hits[0].get("excluded", False))
                    graphic = [i["net"] for i in hits[0]["items"] if i["kind"] == "graphic"]
                    self.assertEqual(graphic, ["Route" if board == joined else "Old"])
                    self.assertEqual(report["counts"].get("via_dangling", 0), int(board == split))
        self.quit_serve(child)

    def test_graphic_contact_layer_and_remote_path(self):
        fixture = ROOT / "tests" / "kicad" / "graphic_routes.kicad_pcb"
        original = fixture.read_text(encoding="utf-8")
        # A clearance probe beside an unchanged graphic. Break the far
        # track to remove the graphic from the path without changing its net.
        near = '(segment (start 16 35.6) (end 18 35.6) (width 0.2) (layer F.Cu) (net 1) (uuid probe))'
        board = original.rstrip()[:-1] + near + ')'
        self.board.with_suffix(".kicad_pro").write_bytes(fixture.with_suffix(".kicad_pro").read_bytes())
        rules = fixture.with_suffix(".kicad_dru").read_text(encoding="utf-8")
        self.board.with_suffix(".kicad_dru").write_text(rules + """
(rule near (condition "A.fromTo('J1-1','J2-1') || B.fromTo('J1-1','J2-1')") (constraint clearance (min 0.6mm)))
""")
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        front = '(layer "F.Cu") (net 5) (uuid "a1d40062'
        for part, change in (("(end 25 35)", "(end 23 35)"),
                             ("(start 15 35)", "(start 16 35)"),
                             (front, front.replace("F.Cu", "B.Cu"))):
            self.assertIn(part, board)
            for text in (board, board.replace(part, change), board):
                self.board.write_text(text, encoding="utf-8")
                for _ in range(2):
                    report = self.check_board(child)["report"]
                    self.assertTrue(report["complete"])
                    self.assertEqual(report["counts"].get("track_width", 0), 2 if text == board else 0)
                    probes = [v for v in report["violations"] if v["rule"] == "near"]
                    self.assertEqual(len(probes), int(text == board))
                    if probes:
                        self.assertIn("graphic", [i["kind"] for i in probes[0]["items"]])
        self.quit_serve(child)

    def test_graphic_net_changes_after_a_track_edit(self):
        # The footprint graphic belongs to the shape list but has no
        # graph node. The board graphic gets its net through the track.
        board = """(kicad_pcb (version 20241229)
(layers (0 F.Cu signal) (2 B.Cu signal)) (net 1 A) (net 2 B)
(footprint P (layer F.Cu) (at 0 0) (uuid fp)
 (pad "1" smd circle (at 0 0) (size 1 1) (layers F.Cu) (net 1) (uuid pad))
 (fp_line (start 0 5) (end 2 5) (stroke (width 0.2)) (layer F.Cu) (uuid decoration)))
(segment (start 0 0) (end {end} 0) (width 0.2) (layer F.Cu) (net 1) (uuid bridge))
(gr_line (start 5 0) (end 10 0) (stroke (width 0.2)) (layer F.Cu) (net {net}) (uuid line))
(segment (start 7 0.3) (end 9 0.3) (width 0.2) (layer F.Cu) (net 2) (uuid probe)))"""
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        for end, net in ((4, 2), (5, 2), (4, 2), (4, 1), (4, 2), (5, 2)):
            self.board.write_text(board.format(end=end, net=net))
            for _ in range(2):
                report = self.check_board(child)["report"]
                self.assertEqual(report["stats"]["graphics"], 2)
                hits = [v for v in report["violations"] if v["type"] == "clearance"]
                self.assertEqual(len(hits), int(end == 5 or net == 1))
                if hits:
                    self.assertIn(("graphic", "A"), [(i["kind"], i["net"]) for i in hits[0]["items"]])
        self.quit_serve(child)

    def test_refill_relocates_graphics_and_text(self):
        board = """(kicad_pcb (version 20250210)
(layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user)) (net 1 A) (net 2 B)
(zone (net 1) (layer F.Cu) (uuid z) (fill yes)
 (polygon (pts (xy 0 0) (xy 4 0) (xy 4 4) (xy 0 4)))
 (filled_polygon {layer}{space}(pts (xy 0 0) (xy 4 0) (xy 4 4) (xy 0 4))))
(gr_line (start 1 4.2) (end 3 4.2) (stroke (width 0.2)) (layer F.Cu) (net 2) (uuid line))
(gr_text X (layer F.SilkS) (uuid text) (effects (font (size 0.5 0.5) (thickness 0.1)))))"""
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        # Explicit, escaped and inherited layer names all select the front.
        for layer, shift in (("(layer F.Cu)", 0), (r'(layer "\x46.Cu")', 1), ("", 2),
                             ("(layer B.Cu)", 1), ("(layer F.Cu)", 0)):
            self.board.write_text(board.format(layer=layer, space="\n" * shift))
            for _ in range(2):
                report = self.check_board(child)["report"]
                lines = {i["kind"]: i["line"] for v in report["violations"] for i in v["items"]}
                self.assertEqual(lines["text"], 7 + shift)
                self.assertEqual("clearance" in report["counts"], layer != "(layer B.Cu)")
                if layer != "(layer B.Cu)":
                    self.assertEqual(lines["graphic"], 6 + shift)
        self.quit_serve(child)

    def test_segment_and_footprint_graphic_properties(self):
        board = """(kicad_pcb (version 20241229)
(layers (0 F.Cu signal) (2 B.Cu signal) (1 F.Mask user)) (net 1 A)
(segment (start 0 0) (end 5 0) (width 0.2) {layer} (locked {locked}) (net 1) (uuid t))
(footprint P (layer F.Cu) (at 0 {y}) (uuid p)
 (fp_line (start 2 0) (end 3 0) (stroke (width 0.2)) (layer F.Cu) (uuid line))))"""
        self.board.with_suffix(".kicad_dru").write_text("""(version 1)
(rule width (condition "A.Locked || A.Soldermask") (constraint track_width (min 0.3mm)))""")
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        for locked, mask, y in (("no", False, 1), ("yes", False, 1), ("no", False, 1),
                                ("no", True, 1), ("no", False, 1), ("no", False, 0.3), ("no", False, 1)):
            layer = "(layers F.Cu F.Mask)" if mask else "(layer F.Cu)"
            self.board.write_text(board.format(locked=locked, layer=layer, y=y))
            for _ in range(2):
                report = self.check_board(child)["report"]
                self.assertEqual("track_width" in report["counts"], locked == "yes" or mask)
                self.assertEqual("clearance" in report["counts"], y < 1)
        self.quit_serve(child)

    def test_outline_glyph_and_copper_text_edits(self):
        board = """(kicad_pcb (version 20241229)
(layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user))
(gr_text_box "I" (start 0 0) (end 5 5) (layer {layer}) (uuid box)
 (effects (font (face "FreeMono") (size 1 1)))
 (render_cache "{glyph}" 0 (polygon (pts (xy 0 0) (xy {w} 0) (xy {w} 1) (xy 0 1))))))"""
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        # The implicit minimum applies only on silkscreen. Set a positive
        # minimum on both layers to exercise both warnings together.
        self.board.with_suffix(".kicad_dru").write_text(
            '(version 1) (rule thickness (constraint text_thickness (min 0.08mm)))')
        for glyph, width, layer in (("I", 1, "F.SilkS"), ("I", 0.04, "F.SilkS"), ("X", 0.04, "F.SilkS"),
                                    ("X", 1, "F.Cu"), ("I", 1, "F.Cu"), ("I", 1, "F.SilkS")):
            self.board.write_text(board.format(glyph=glyph, layer=layer, w=width))
            for _ in range(2):
                report = self.check_board(child)["report"]
                self.assertEqual(report["stats"]["items_not_checked"], int(layer == "F.Cu"))
                self.assertEqual(report["stats"]["text_thickness_unchecked"], int(glyph != "I"))
                self.assertEqual(report["complete"], glyph == "I" and layer == "F.SilkS")
                self.assertEqual(sum("text_thickness not fully checked" in n for n in report["notes"]), int(glyph != "I"))
                self.assertEqual(report["counts"].get("text_thickness", 0), int(glyph == "I" and width < 0.08))
        self.quit_serve(child)

    def test_unread_copper_with_unconnected_ignored(self):
        self.board.with_suffix(".kicad_pro").write_text(
            '{"board":{"design_settings":{"rule_severities":{"unconnected_items":"ignore"}}}}')
        board = """(kicad_pcb (version 20241229)
(layers (0 "F.Cu" signal) (2 "B.Cu" signal))
(net 1 "A")
(segment (start 10 10) (end {end} 10) (width 0.25) (layer F.Cu) (net 1) (uuid "a"))
(footprint "P" (at 10 10) (layer F.Cu) (uuid "b")
 (pad "1" smd circle (at 0 0) (size 0.8 0.8) (layers "F.Cu") (net 1) (uuid "pad")))
({graphic} (stroke (width 0.2) (type solid)) (layer "F.Cu") (net 1) (uuid "c"))
)"""
        curve = "gr_curve (pts (xy 20 10) (xy 21 11) (xy 23 11) (xy 25 10))"
        rect = "gr_rect (start 20 9) (end 25 11) (fill yes)"
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        unsupported = "gr_rect (start 20 9) (end 25 11) (fill (pattern x))"
        for graphic in (unsupported, curve, rect, unsupported):
            for end in (20, 18, 20):
                self.board.write_text(board.format(graphic=graphic, end=end))
                report = self.check_board(child)["report"]
                self.assertEqual(report["complete"], graphic != unsupported)
                notes = report["notes"]
                self.assertEqual(sum("dangling items not fully checked" in n for n in notes), int(graphic == unsupported))
                self.assertFalse(any("unconnected_items not fully checked" in n for n in notes))
        self.quit_serve(child)

    def test_large_arc_search_after_local_edit(self):
        fixture = ROOT / "tests" / "kicad" / "large_arc_search.kicad_pcb"
        original = fixture.read_text(encoding="utf-8")
        self.board.with_suffix(".kicad_pro").write_bytes(fixture.with_suffix(".kicad_pro").read_bytes())
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        # The UUID order decides which box KiCad expands. Move one segment
        # just outside the search, then restore it, in each order.
        for inside, outside in (("7.699999", "7.699998"), ("7.799998", "7.799997")):
            self.assertEqual(original.count(inside), 2)
            for y, expected in ((inside, 7), (outside, 6), (inside, 7)):
                self.board.write_text(original.replace(inside, y), encoding="utf-8")
                report = self.check_board(child)["report"]
                self.assertEqual(sum(v["type"] == "shorting_items" for v in report["violations"]), expected)
        self.quit_serve(child)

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

    def test_serve_and_watch_reject_report_files(self):
        project = self.board.with_suffix(".kicad_pro")
        project.write_bytes(b"{}\n")
        rules = self.board.with_suffix(".kicad_dru")
        rules.write_bytes(b"(version 1)\n")
        baseline = self.board.with_suffix(".json")
        baseline.write_bytes(b"previous report\n")
        originals = {p: p.read_bytes() for p in (self.board, project, rules, baseline)}
        alias = self.board.with_name("rules-alias")
        os.link(rules, alias)
        for mode in (["--serve"], ["--watch", str(self.board)]):
            for output in [*originals, alias]:
                with self.subTest(mode=mode, output=output):
                    result = subprocess.run([BIN, *mode, "--report", str(output)], input="", text=True,
                                            capture_output=True, timeout=10, check=False)
                    self.assertEqual(result.returncode, 64)
                    self.assertIn("write to stdout", result.stderr)
                    self.assertEqual(output.read_bytes(), originals.get(output, originals[rules]))
        for path, data in originals.items():
            self.assertEqual(path.read_bytes(), data)

    def send_text(self, child, data, pro=None, dru=None):
        header = {"op": "check_text", "bytes": len(data), "project": pro, "rules": dru}
        ready = self.validate_reply(self.send_valid(child, header))
        self.assertEqual(ready, {"ok": True, "op": "check_text", "ready": True, "bytes": len(data)})
        child.stdin.buffer.write(data + b"\n")
        child.stdin.buffer.flush()
        line = child.stdout.readline()
        reply = self.validate_reply(line)
        self.assertEqual(reply["op"], "check_text")
        return line, reply

    def compare_text(self, child, data, pro=None, dru=None, flags=("--threads", "1")):
        line, reply = self.send_text(child, data, pro, dru)
        cmd = [BIN, "--input", "-", "--report", "-", *flags]
        cmd += ["--project", pro] if pro else ["--no-project"]
        if dru:
            cmd += ["--rules", dru]
        fresh = subprocess.run(cmd, input=data, capture_output=True, timeout=30)
        self.assertIn(fresh.returncode, (0, 2, 3), fresh.stderr)
        self.assertEqual(reply["exit_code"], fresh.returncode)
        self.assertEqual(reply["report"]["source"], "-")
        expected = '{"ok":true,"op":"check_text","exit_code":%d,"report":%s}' % (
            fresh.returncode, fresh.stdout.decode().replace("\r\n", "\n"))
        self.assertEqual(stable(line), stable(expected))
        return reply["report"]

    def test_net_class_patterns_follow_project_and_net_edits(self):
        fixture = ROOT / "tests" / "kicad" / "netclass_patterns.kicad_pcb"
        original = fixture.read_bytes()
        large = original.replace(b'"AXX"', b'"D[0..4096]"')
        self.assertNotEqual(large, original)
        long_net = original.replace(b'X' * 256, b'X' * 257)
        self.assertNotEqual(long_net, original)
        project = self.board.with_suffix(".kicad_pro")
        settings = json.loads(fixture.with_suffix(".kicad_pro").read_bytes())
        net = settings["net_settings"]
        saved = net["netclass_patterns"]
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        bus = "net class assignments not fully checked: unsupported bus expansion"
        regex = "net class assignments not fully checked: regex or net name exceeds 256 characters"
        # The default report shows one clearance per via pair across its two layers.
        for direct in (False, True):
            for board, pattern, count, warning in (
                    (original, None, 15, None), (original, "Z[0..1]", 2, None),
                    (original, "Z[0..4096]", 0, bus), (original, "none", 0, None),
                    (large, "none", 0, bus), (original, "none", 0, None),
                    (original, "(X|Y)+", 1, None), (long_net, "(X|Y)+", 0, regex),
                    (long_net, "XXX*", 1, None), (original, "(X|Y)" + "X" * 255 + "$", 0, regex),
                    (original, None, 15, None)):
                self.board.write_bytes(board)
                net["netclass_patterns"] = saved if pattern is None else [{"pattern": pattern, "netclass": "Strong"}]
                project.write_text(json.dumps(settings), encoding="utf-8")
                for _ in range(2):
                    if direct:
                        report = self.compare_text(child, board, str(project))
                    else:
                        report = self.check_board(child)["report"]
                    self.assertEqual(report["counts"], {"clearance": count} if count else {})
                    self.assertEqual(report["complete"], warning is None)
                    for note in (bus, regex):
                        self.assertEqual(report["notes"].count(note), int(warning == note))
        self.quit_serve(child)

    def test_check_text_is_byte_framed_and_matches_fresh_stdin(self):
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        project = self.board.with_suffix(".kicad_pro")
        rules = self.board.with_suffix(".kicad_dru")
        project.write_bytes(b'{"board":{"design_settings":{"rules":{"min_track_width":0.4}}}}')
        rules.write_bytes(b'(version 1) (rule "width" (constraint track_width (min 0.5mm)))')

        # Longer than a JSON request, including multibyte text, CRLF and Windows EOF.
        big = BOARD.replace('(net 1 "A")', '(net 1 "µ\x1a' + "x" * 90000 + '")').replace("\n", "\r\n")
        for text, pro, dru in [(big, None, None), (big, None, None), (BOARD, str(project), str(rules)),
                               (BOARD, str(project), None), (BOARD, None, str(rules)), (BOARD, None, None)]:
            data = text.encode("utf-8")
            self.compare_text(child, data, pro, dru)
        self.assertEqual(self.send_text(child, b"(kicad_pcb")[1]["code"], "check_failed")
        project.unlink()
        self.assertEqual(self.send_text(child, BOARD.encode(), str(project))[1]["code"], "check_failed")
        rules.unlink()
        self.assertEqual(self.send_text(child, BOARD.encode(), None, str(rules))[1]["code"], "check_failed")
        self.check_board(child)
        self.quit_serve(child)

    def test_check_text_preserves_each_serialization_line_across_source_changes(self):
        # KiCad 10.0.9 CLIPBOARD_IO adds three footprint header lines and
        # compacts each stroke to one line. The file writer uses four lines.
        header = '(version 20260206)\n(generator "pcbnew")\n(generator_version "10.0")\n'
        stroke = '(stroke\n(width 0.15)\n(type solid)\n)'
        footprint = ('(footprint "J"\n(layer "F.Cu") (at 5 0) (uuid "d")\n'
                     '(fp_line (start 0 0) (end 1 0) %s (layer "F.SilkS"))\n'
                     '(fp_line (start 1 0) (end 1 1) %s (layer "F.SilkS")))\n' % (stroke, stroke))
        track = '(segment (start 1 0) (end 3 0) (width 0.2) (layer F.Cu) (net 1) (uuid "a"))'
        saved = ('(kicad_pcb (version 20260206)\n(layers (0 "F.Cu" signal) (2 "B.Cu" signal))\n'
                 '(net 1 "A")\n' + footprint + track + '\n)')
        live = saved.replace('(footprint "J"\n', '(footprint "J"\n' + header).replace(
            stroke, '(stroke (width 0.15) (type solid))')
        self.assertEqual(saved.count("\n") - live.count("\n"), 3)
        self.board.write_bytes(saved.encode())
        project = self.board.with_suffix(".kicad_pro")
        rules = self.board.with_suffix(".kicad_dru")
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        for minimum, custom, count in ((0.3, None, 1), (0.1, None, 0), (0.1, 0.4, 1), (0.1, 0.1, 0)):
            project.write_bytes(json.dumps({"board": {"design_settings": {
                "rules": {"min_track_width": minimum}}}}).encode())
            rule = "" if custom is None else ' (rule width (constraint track_width (min %smm)))' % custom
            rules.write_bytes(("(version 1)" + rule).encode())
            for op, text in (("check_text", live), ("check_text", live), ("check_text", saved),
                             ("check", saved), ("check", saved), ("check_text", live)):
                with self.subTest(op=op, minimum=minimum, custom=custom, lines=text.count("\n")):
                    if op == "check":
                        report = self.check_board(child)["report"]
                    else:
                        report = self.compare_text(child, text.encode(), str(project), str(rules))
                    self.assertEqual(report["counts"].get("track_width", 0), count)
                    line = text.splitlines().index(track) + 1
                    refs = [item for v in report["violations"] for item in v["items"] if item["uuid"] == "a"]
                    self.assertTrue(refs)
                    self.assertEqual({item["line"] for item in refs}, {line})
        self.quit_serve(child)

    def test_check_text_and_a_file_named_dash_have_separate_caches(self):
        # Both report source "-". Only the file can discover adjacent rules.
        folder = self.board.parent
        data = BOARD.encode()
        (folder / "-").write_bytes(data)
        (folder / "-.kicad_dru").write_bytes(b'(version 1) (rule wider (constraint track_width (min 0.4mm)))')
        flags = ["--threads", "1", "--min-track-width-um", "250", "--keep-nets", "--all-track-errors"]
        with tempfile.TemporaryFile() as log:
            child = self.start("--serve", "-v", *flags, cwd=folder, stderr=log)
            self.hello(child)
            for direct in (False, False, True, True, False, False):
                if direct:
                    report = self.compare_text(child, data, flags=flags)
                else:
                    reply = self.validate_reply(self.send_valid(child, {"op": "check", "input": "-"}))
                    report = reply["report"]
                self.assertEqual(report["source"], "-")
                self.assertEqual(report["counts"]["track_width"], 1 if direct else 2)
                self.assertEqual(report["custom_rules"] is None, direct)
            self.quit_serve(child)
            log.seek(0)
            checks = re.findall(rb"(full|local) check, (\d+) elements parsed", log.read())
            self.assertEqual(checks, [(b"full", b"9"), (b"local", b"0")] * 3)

    def test_check_text_rejects_bad_headers_before_ready(self):
        child = self.start("--serve")
        self.hello(child)
        header = {"op": "check_text", "bytes": 1, "project": None, "rules": None}
        for changes in ({"bytes": 0}, {"bytes": -1}, {"bytes": 268435457}, {"bytes": 1.2},
                        {"bytes": True}, {"project": ""}, {"rules": 1}, {"rules": "a\x00b"}, {"extra": 1}):
            reply = self.validate_reply(self.send_raw(child, json.dumps(dict(header, **changes))))
            self.assertEqual(reply["code"], "invalid_request")
        for key in ("bytes", "project", "rules"):
            bad = header.copy()
            del bad[key]
            self.assertEqual(self.validate_reply(self.send_raw(child, json.dumps(bad)))["code"], "invalid_request")
        self.check_board(child)
        self.quit_serve(child)
        for flags in (["--no-project"], ["--project", "a.kicad_pro"],
                      ["--no-custom-rules"], ["--rules", "a.kicad_dru"]):
            child = self.start("--serve", *flags)
            self.hello(child)
            self.assertEqual(self.validate_reply(self.send_valid(child, header))["code"], "invalid_request")
            self.quit_serve(child)

    def test_check_text_framing_failure_is_terminal(self):
        data = BOARD.encode()
        for payload in (data[:-1], data, data + b'X\n{"op":"quit"}\n'):
            child = self.start("--serve")
            self.hello(child)
            header = {"op": "check_text", "bytes": len(data), "project": None, "rules": None}
            self.assertTrue(self.validate_reply(self.send_valid(child, header))["ready"])
            child.stdin.buffer.write(payload)
            child.stdin.close()
            self.assertEqual(self.validate_reply(child.stdout.readline())["code"], "invalid_request")
            self.assertEqual(child.wait(timeout=10), 1)
            self.assertEqual(child.stdout.read(), "")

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
        for number in ("+1", "01", "-01", ".1e1", "1.", "1.e0", "1e", "1e+", "1e-", "1x", "1 0"):
            cases.append(('{"op":"hello","version":%s}' % number, "invalid_request"))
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
            ('{"op":"check_text","bytes":01,"project":null,"rules":null}', "invalid_request"),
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

    def test_severity_exclusion_exit_codes_across_check_and_check_text(self):
        project = self.board.with_suffix(".kicad_pro")
        rules = self.board.with_suffix(".kicad_dru")
        project.write_text(json.dumps({
            "board": {"design_settings": {"rule_severities": {"track_dangling": "ignore", "invalid_outline": "ignore"}}},
            "net_settings": {"classes": [{"name": "Default", "clearance": 0.2}]},
        }), encoding="utf-8")
        rules.write_text(
            '(version 1)\n'
            '(rule accept (severity exclusion) (condition "A.NetName == \'A\' || B.NetName == \'A\'") '
            '(constraint clearance (min 0.2mm)))\n',
            encoding="utf-8",
        )
        base = """(kicad_pcb (version 20241229) (layers (0 "F.Cu" signal))
(net 1 "A") (net 2 "B") (net 3 "C") (net 4 "D")
(segment (start 0 0) (end 10 0) (width 0.25) (layer "F.Cu") (net 1) (uuid "a1"))
(segment (start 0 0.4) (end 10 0.4) (width 0.25) (layer "F.Cu") (net 2) (uuid "b1"))
"""
        clean = base + ")\n"
        incomplete = base + (
            '(zone (net 1) (net_name "A") (layer "F.Cu") (uuid "z1") '
            '(polygon (pts (xy 20 0) (xy 25 0) (xy 25 5) (xy 20 5))))\n)\n'
        )
        mixed = base + (
            '(segment (start 0 5) (end 10 5) (width 0.25) (layer "F.Cu") (net 3) (uuid "c1"))\n'
            '(segment (start 0 5.4) (end 10 5.4) (width 0.25) (layer "F.Cu") (net 4) (uuid "d1"))\n)\n'
        )
        child = self.start("--serve", "--threads", "1")
        self.hello(child)
        for direct in (False, True):
            for text, want_code, want_complete, want_counts in (
                (clean, 0, True, {}),
                (incomplete, 3, False, {}),
                (mixed, 2, True, {"clearance": 1}),
            ):
                data = text.encode("utf-8")
                self.board.write_bytes(data)
                if direct:
                    report = self.compare_text(child, data, str(project), str(rules))
                    reply_code = 2 if want_counts else (0 if want_complete else 3)
                    self.assertEqual(reply_code, want_code)
                else:
                    reply = self.check_board(child)
                    self.assertEqual(reply["exit_code"], want_code)
                    report = reply["report"]
                self.assertEqual(report["complete"], want_complete)
                self.assertEqual(report["counts"], want_counts)
                self.assertEqual(sum(v.get("excluded") is True or v["severity"] == "exclusion" for v in report["violations"]), 1)
        self.quit_serve(child)

    def test_serve_only_matches_fresh_stats_and_findings(self):
        fixture = ROOT / "tests" / "kicad" / "disabled_layer.kicad_pcb"
        fresh = subprocess.run(
            [BIN, "--input", str(fixture), "--report", "-", "--only", "track_width"],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(fresh.returncode, 2, fresh.stderr)
        fresh_report = json.loads(fresh.stdout)
        client = ServeClient(BIN, extra_args=("--only", "track_width"))
        try:
            for _ in range(2):
                report = client.check(str(fixture))
                self.assertEqual(report["stats"], fresh_report["stats"])
                self.assertEqual(report["counts"], fresh_report["counts"])
                self.assertEqual(report["violations"], fresh_report["violations"])
                self.assertEqual(report["complete"], fresh_report["complete"])
            # Copy and edit one segment to exercise selective re-read after an edit.
            copy = self.board.parent / "disabled_copy.kicad_pcb"
            src_pro = fixture.with_suffix(".kicad_pro")
            if src_pro.exists():
                copy.with_suffix(".kicad_pro").write_bytes(src_pro.read_bytes())
            text = fixture.read_text(encoding="utf-8")
            copy.write_text(text, encoding="utf-8")
            r1 = client.check(str(copy))
            self.assertEqual(r1["stats"], fresh_report["stats"])
            edited = text.replace("(width 0.1)", "(width 0.12)", 1)
            copy.write_text(edited, encoding="utf-8")
            r2 = client.check(str(copy))
            fresh2 = json.loads(subprocess.run(
                [BIN, "--input", str(copy), "--report", "-", "--only", "track_width"],
                capture_output=True, text=True, check=False,
            ).stdout)
            self.assertEqual(r2["stats"], fresh2["stats"])
            self.assertEqual(r2["counts"], fresh2["counts"])
            self.assertEqual(r2["violations"], fresh2["violations"])
        finally:
            client.close()

    def test_serve_client_accepts_batch3_to_5_cli_options(self):
        disabled = ROOT / "tests" / "kicad" / "disabled_layer.kicad_pcb"
        exclusion = ROOT / "tests" / "kicad" / "severity_exclusion.kicad_pcb"
        baseline = self.board.parent / "disabled_baseline.json"
        base_run = subprocess.run(
            [BIN, "--input", str(disabled), "--report", str(baseline)],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(base_run.returncode, 2, base_run.stderr)

        validator = check_schema.make_validator(check_schema.REPLY_SCHEMA) if HAS_JSONSCHEMA else None
        cases = [
            (exclusion, ("--severity-exclusions",), 2),
            (exclusion, ("--severity-all",), 2),
            (exclusion, ("--max-per-type", "0"), 0),
            (disabled, ("--exit-code-violations",), 5),
            (disabled, ("--max-per-type", "0"), 2),
            (disabled, ("--max-per-type", "1"), 2),
            (disabled, ("--baseline", str(baseline)), 0),
            (disabled, ("--baseline", str(baseline), "--max-per-type", "0"), 0),
        ]
        for board, opts, want_exit in cases:
            with self.subTest(board=board.name, opts=opts):
                fresh = subprocess.run(
                    [BIN, "--input", str(board), "--report", "-", *opts],
                    capture_output=True, text=True, check=False,
                )
                self.assertEqual(fresh.returncode, want_exit, fresh.stderr)
                fresh_report = json.loads(fresh.stdout)
                client = ServeClient(BIN, extra_args=opts)
                try:
                    reply = client._exchange({"op": "check", "input": str(board)})
                    self.assertTrue(reply["ok"], reply)
                    self.assertEqual(reply["exit_code"], want_exit)
                    if validator is not None:
                        self.assertEqual(list(validator.iter_errors(reply)), [])
                    report = client._report(reply, "check")
                    self.assertEqual(report["stats"], fresh_report["stats"])
                    self.assertEqual(report["counts"], fresh_report["counts"])
                    self.assertEqual(report.get("removed"), fresh_report.get("removed"))
                    self.assertEqual(report.get("baseline"), fresh_report.get("baseline"))
                    self.assertEqual(len(report["violations"]), len(fresh_report["violations"]))
                finally:
                    client.close()

    def test_serve_client_rejects_malformed_batch3_to_5_replies(self):
        v_err = {"type": "clearance", "severity": "error"}
        v_known = {"type": "clearance", "severity": "error", "known": True}
        v_new = {"type": "clearance", "severity": "error", "known": False}
        bad_cases = [
            (4, {"complete": True, "counts": {}, "violations": []}),
            (True, {"complete": True, "counts": {}, "violations": []}),
            (5, {"complete": True, "counts": {}, "violations": []}),
            (2, {"complete": True, "max_per_type": -1, "counts": {}, "violations": []}),
            (2, {"complete": True, "max_per_type": True, "counts": {}, "violations": []}),
            (2, {"complete": True, "max_per_type": 0, "counts": {"clearance": 1}, "violations": [v_err]}),
            (2, {"complete": True, "max_per_type": 0, "removed": {"clearance": 1}, "counts": {"clearance": 1}, "violations": [v_err]}),
            (2, {"complete": True, "max_per_type": 1, "removed": {"clearance": 1}, "counts": {"clearance": 1}, "violations": []}),
            (2, {"complete": True, "removed": {"clearance": 1}, "counts": {"clearance": 1}, "violations": []}),
            (2, {"complete": True, "max_per_type": 0, "removed": {"clearance": 1}, "violations": []}),
            (2, {"complete": True, "max_per_type": 1, "removed": {"clearance": 1}, "counts": {"clearance": 3}, "violations": [v_err]}),
            (2, {"complete": True, "max_per_type": 1, "removed": {"clearance": 1}, "counts": {}, "violations": [v_err]}),
            (2, {"complete": True, "max_per_type": 1, "removed": {"clearance": 1},
                 "included_severities": ["error", "exclusion"], "counts": {"clearance": 1}, "violations": [v_err]}),
            (2, {"complete": True, "max_per_type": 0, "removed": {"clearance": 1}, "counts": {"clearance": 1},
                 "violations": [{"type": "", "severity": "error"}]}),
            (0, {"complete": True, "baseline": "bad", "counts": {}, "violations": []}),
            (0, {"complete": True, "baseline": {"file": 1, "new": 0, "known": 0}, "counts": {}, "violations": []}),
            (0, {"complete": True, "baseline": {"file": "b.json", "new": -1, "known": 0}, "counts": {}, "violations": []}),
            (0, {"complete": True, "baseline": {"file": "b.json", "new": 0, "known": True}, "counts": {}, "violations": []}),
            (0, {"complete": True, "baseline": {"file": "b.json", "new": 0, "known": 2}, "counts": {"clearance": 1}, "violations": [v_known]}),
            (0, {"complete": True, "baseline": {"file": "b.json", "new": 0, "known": 1}, "counts": {"clearance": 1}, "violations": [v_err]}),
            (0, {"complete": True, "baseline": {"file": "b.json", "new": 0, "known": 1}, "counts": {"clearance": 1}, "violations": [v_new]}),
            (0, {"complete": True, "baseline": {"file": "b.json", "new": 1, "known": 1},
                 "max_per_type": 2, "removed": {"clearance": 1}, "counts": {"clearance": 2},
                 "violations": [v_known, v_known]}),
            (0, {"complete": True, "baseline": {"file": "b.json", "new": 1, "known": 0}, "counts": {"clearance": 1}, "violations": [v_new]}),
            (3, {"complete": False, "baseline": {"file": "b.json", "new": 1, "known": 0}, "counts": {"clearance": 1}, "violations": [v_new]}),
            (2, {"complete": True, "baseline": {"file": "b.json", "new": 0, "known": 1}, "counts": {"clearance": 1}, "violations": [v_known]}),
            (2, {"complete": True, "max_per_type": 0, "removed": {"clearance": 2},
                 "exclusions": {"in_project": 0, "excluded": 0, "unconfirmed": 0},
                 "counts": {"clearance": 1}, "violations": []}),
            (0, {"complete": True, "max_per_type": 0, "removed": {"clearance": 2},
                 "exclusions": {"in_project": 0, "excluded": 0, "unconfirmed": 0},
                 "counts": {}, "violations": []}),
            (0, {"complete": True, "max_per_type": 0, "removed": {"clearance": 2},
                 "counts": {}, "violations": []}),
            (0, {"complete": True, "exclusions": "bad", "counts": {}, "violations": []}),
            (0, {"complete": True, "exclusions": {"excluded": -1}, "counts": {}, "violations": []}),
            (0, {"complete": True, "exclusions": {"excluded": 0}, "counts": {},
                 "violations": [{"type": "clearance", "severity": "error", "excluded": True}]}),
            (0, {"complete": True, "severity_counts": "bad", "counts": {}, "violations": []}),
            (0, {"complete": True, "severity_counts": {"error": -1}, "counts": {}, "violations": []}),
            (2, {"complete": True, "included_severities": ["error"], "severity_counts": {"error": 2},
                 "counts": {"clearance": 1}, "violations": [v_err]}),
            (2, {"complete": True, "max_per_type": 0, "removed": {"clearance": 2},
                 "exclusions": {"in_project": 1, "excluded": 1, "unconfirmed": 0},
                 "counts": {"clearance": 2}, "violations": []}),
        ]
        for code, report in bad_cases:
            with self.subTest(code=code, report=report):
                with self.assertRaises(ProtocolError):
                    ServeClient._report({"ok": True, "op": "check", "exit_code": code, "report": report}, "check")

    def test_serve_client_rejects_capped_count_contradictions(self):
        import copy
        from hyperdrc.findings import summary

        disabled = ROOT / "tests" / "kicad" / "disabled_layer.kicad_pcb"
        for extra_args in (("--severity-error", "--max-per-type", "0"), ("--max-per-type", "0")):
            with self.subTest(extra_args=extra_args):
                client = ServeClient(BIN, extra_args=extra_args)
                try:
                    reply = client._exchange({"op": "check", "input": str(disabled)})
                    self.assertTrue(reply["ok"], reply)
                    self.assertEqual(reply["exit_code"], 2)
                    rep = client._report(reply, "check")
                    total = sum(rep["counts"].values())
                    self.assertEqual(total, sum(rep["removed"].values()))
                    self.assertIn("%d violations (" % total, summary(rep).splitlines()[0])
                    self.assertIn("%d findings omitted by --max-per-type 0." % total, summary(rep))

                    for label in ("zero", "under", "over", "falsecomplete", "wrongcode"):
                        tampered = copy.deepcopy(reply)
                        if label == "zero":
                            tampered["exit_code"] = 0
                            tampered["report"]["counts"] = {}
                        elif label == "under":
                            tampered["report"]["counts"]["clearance"] -= 1
                        elif label == "over":
                            tampered["report"]["counts"]["clearance"] += 1
                        elif label == "falsecomplete":
                            tampered["report"]["complete"] = True
                            tampered["exit_code"] = 3
                        elif label == "wrongcode":
                            tampered["exit_code"] = 0
                        with self.assertRaises(ProtocolError, msg=(extra_args, label)):
                            client._report(tampered, "check")
                finally:
                    client.close()

    def test_serve_client_rejects_exclusions_and_severity_counts_contradictions(self):
        import copy
        import io
        from unittest import mock
        from hyperdrc import ipc_action
        from hyperdrc.findings import summary, violation_count

        sev_excl = ROOT / "tests" / "kicad" / "severity_exclusion.kicad_pcb"
        exclusions_board = ROOT / "tests" / "kicad" / "exclusions.kicad_pcb"

        # 1. --severity-exclusions with --max-per-type 0 and 1: both count as 1 violation and IPC exits 2.
        for cap in ("0", "1"):
            client = ServeClient(BIN, extra_args=("--severity-exclusions", "--max-per-type", cap))
            try:
                reply = client._exchange({"op": "check", "input": str(sev_excl)})
                self.assertEqual(reply["exit_code"], 2)
                rep = client._report(reply, "check")
                self.assertEqual(violation_count(rep), 1)
                self.assertIn("1 violation (clearance: 1), 1 excluded", summary(rep).splitlines()[0])
                out = io.StringIO()
                with mock.patch.object(ipc_action, "connect_kicad"), \
                        mock.patch.object(ipc_action, "open_board"), \
                        mock.patch.object(ipc_action, "_BoardSession"), \
                        mock.patch.object(ipc_action, "check_ipc_board", return_value=rep):
                    rc = ipc_action.run_ipc_action(
                        binary=BIN, kipy_mod=object(), show_ui=False, inject_markers=False, out=out,
                    )
                self.assertEqual(rc, 2)
                self.assertIn("1 violation (clearance: 1), 1 excluded", out.getvalue().splitlines()[0])

                if cap == "0":
                    # mismatch: exclusions.excluded=0 vs severity_counts.exclusion=1
                    bad_mismatch = copy.deepcopy(reply)
                    bad_mismatch["report"]["exclusions"]["excluded"] = 0
                    with self.assertRaises(ProtocolError):
                        ServeClient._report(bad_mismatch, "check")

                    # contradictory-clean: exclusions.excluded=1 vs severity_counts.exclusion=0, exit 0
                    bad_clean = copy.deepcopy(reply)
                    bad_clean["report"]["removed"] = {}
                    bad_clean["report"]["counts"] = {}
                    bad_clean["report"]["severity_counts"]["exclusion"] = 0
                    bad_clean["exit_code"] = 0
                    with self.assertRaises(ProtocolError):
                        ServeClient._report(bad_clean, "check")
            finally:
                client.close()

        # 2. zero-warnings: severity_counts.warning=0 contradicts a listed warning violation.
        client = ServeClient(BIN, extra_args=("--severity-all", "--max-per-type", "1"))
        try:
            reply = client._exchange({"op": "check", "input": str(exclusions_board)})
            self.assertEqual(reply["exit_code"], 2)
            ServeClient._report(reply, "check")
            bad_warn = copy.deepcopy(reply)
            bad_warn["report"]["severity_counts"]["error"] += bad_warn["report"]["severity_counts"]["warning"]
            bad_warn["report"]["severity_counts"]["warning"] = 0
            with self.assertRaises(ProtocolError):
                ServeClient._report(bad_warn, "check")
        finally:
            client.close()

        # 3. Synthetic listed violation outside included_severities or uncapped severity_counts mismatch.
        for bad in (
            {"complete": True, "included_severities": ["error"], "severity_counts": {"error": 1},
             "counts": {"clearance": 1}, "violations": [{"type": "clearance", "severity": "warning"}]},
            {"complete": True, "included_severities": ["error", "warning"],
             "severity_counts": {"error": 1, "warning": 0},
             "counts": {"clearance": 1}, "violations": [{"type": "clearance", "severity": "warning"}]},
            {"complete": True, "included_severities": ["error", "warning"],
             "severity_counts": {"error": 0, "warning": 2},
             "counts": {"clearance": 2}, "violations": [
                 {"type": "clearance", "severity": "error"},
                 {"type": "clearance", "severity": "warning"},
             ]},
        ):
            with self.assertRaises(ProtocolError, msg=repr(bad)):
                ServeClient._report({"ok": True, "op": "check", "exit_code": 2, "report": bad}, "check")


if __name__ == "__main__":
    unittest.main()
