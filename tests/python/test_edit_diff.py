#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for a read-only comparison of two saved revisions."""
from contextlib import redirect_stderr, redirect_stdout
import copy
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

try:
    import jsonschema
except ImportError:
    jsonschema = None

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests/kicad"))
import edit_diff as diff  # noqa: E402
import make_boards  # noqa: E402

HD_BIN = os.environ.get("HD_BIN")
SCHEMA = json.loads((ROOT / "schemas/edit_diff.v1.json").read_text(encoding="utf-8"))


def finding(**fields):
    return {**dict(type="clearance", severity="warning", rule="space", actual=0.1,
                   gap=0.1, required=0.2, layer="F.Cu", pos=[0, 1],
                   items=[{"uuid": "a"}, {"uuid": "b"}]), **fields}


def report(**fields):
    return {**dict(hyperdrc_version="0.1", units="mm", complete=True, counts={"clearance": 1},
                   exclusions={"unconfirmed": 0, "excluded": 0}, checks={"checked": ["clearance"]},
                   violations=[finding()]), **fields}


def check_indices(case, result, old, new):
    for side, category, n in (("before", "disappeared", old), ("after", "added", new)):
        indices = result[category] + result["unpaired"][side]
        for name in ("changed", "unchanged"):
            indices += [pair[side] for pair in result[name]]
        case.assertEqual(sorted(indices), list(range(n)))


class PairTests(unittest.TestCase):
    def compare(self, old, new):
        result = diff.compare(old, new)
        check_indices(self, result, len(old), len(new))
        return result

    def test_change_and_move_are_independent_of_item_order_case_and_line(self):
        moved = finding(items=[{"uuid": "B", "line": 1}, {"uuid": "A"}], pos=[4, 5], layer="B.Cu")
        self.assertEqual(self.compare([finding()], [moved])["unchanged"], [{"before": 0, "after": 0}])
        for field, value in dict(actual=0, gap=-0.1, required=0.3, rule="other", rule_index=0,
                                 severity="error", excluded=True).items():
            with self.subTest(field=field):
                changed, = self.compare([finding()], [{**moved, field: value}])["changed"]
                self.assertEqual(changed["to"][field], value)
                self.assertNotEqual(changed["from"][field], value)

    def test_two_joints_exact_match_first_and_spare_duplicates(self):
        a, b = finding(type="track_angle"), finding(type="track_angle", pos=[1, 2])
        c = dict(a, severity="error")
        r = self.compare([a, b, a], [c, a, dict(b, actual=0)])
        self.assertEqual(r["unchanged"], [{"before": 0, "after": 1}])
        self.assertEqual([(p["before"], p["after"]) for p in r["changed"]], [(1, 2), (2, 0)])
        self.assertEqual(self.compare([a, b, a], [b, a])["disappeared"], [2])
        self.assertEqual(self.compare([b, a], [a, b, a])["added"], [2])

    def test_same_place_precedes_a_move_and_severity_breaks_a_tie(self):
        a, b = finding(), finding(severity="error")
        new = [dict(b, rule="B"), dict(a, rule="A")]
        for rows in (new, [new[0], dict(new[1], pos=[4, 2])]):
            r = self.compare([a, b], rows)
            self.assertEqual([p["after"] for p in r["changed"]], [1, 0])

    def test_no_guess_for_two_moved_joints_or_for_a_missing_id(self):
        a, b = finding(), finding(pos=[5, 0])
        c = finding(type="other")
        r = self.compare([a, b, c], [dict(b, pos=[3, 4]), c])
        self.assertTrue(r["errors"])
        self.assertEqual(r["unpaired"], {"before": [0, 1], "after": [0]})
        self.assertEqual(r["disappeared"], [])
        for items in ([], [{}], [{"uuid": "a"}, {"uuid": ""}]):
            unknown = finding(items=items)
            r = self.compare([a, c], [unknown])
            self.assertTrue(r["errors"])
            self.assertEqual(r["disappeared"], [1])
            self.assertEqual(r["unpaired"], {"before": [0], "after": [0]})
            self.assertEqual(self.compare([unknown], [a])["added"], [])

    def test_only_ascii_letters_in_ids_fold(self):
        self.assertNotEqual(diff.identity(finding(items=[{"uuid": "Ä"}])),
                            diff.identity(finding(items=[{"uuid": "ä"}])))

    def test_special_keys_preserve_case_and_multiplicity(self):
        profile = finding(type="missing_tuning_profile", items=[], net_class="A", tuning_profile="B")
        footprint = finding(type="missing_footprint", items=[], description="missing: R1")
        rows = [profile, footprint, finding(type="invalid_outline", items=[]),
                finding(items=[{"kind": "board", "uuid": ""}])]
        self.assertEqual(len(self.compare(rows, rows[::-1])["unchanged"]), 4)
        for a, b in ((profile, dict(profile, net_class="a")), (profile, dict(profile, tuning_profile="b")),
                     (footprint, dict(footprint, description="missing: R2")),
                     (finding(items=[{"uuid": "x"}]), finding(items=[{"uuid": "x"}] * 2))):
            self.assertEqual(self.compare([a], [b])["added"], [0])
        for row in (dict(profile, net_class=""), dict(footprint, description="")):
            self.assertTrue(self.compare([row], [row])["errors"])


class CommandTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def invoke(self, before, after, code, *options):
        out = self.root / str(len(list(self.root.iterdir())))
        stdout = io.StringIO()
        with redirect_stdout(stdout):
            self.assertEqual(diff.main([str(before), str(after), "--out", str(out), *options]), code)
        data = (out / "diff.json").read_bytes()
        self.assertEqual(data, stdout.getvalue().encode())
        result = json.loads(data)
        if jsonschema:
            jsonschema.Draft7Validator(SCHEMA).validate(result)
        self.assertEqual(result["comparable"], code == 0)
        return result, out

    def test_failed_or_inconsistent_runs_never_report_removal(self):
        good = json.dumps(report()).encode()
        for status, data in [(1, good), (3, good), (-9, b""), (0, good), (2, b"["), (2, b"null"),
                             (2, b"{}"), (2, b'{"complete": false, "complete": true}'), (2, b'{"violations": {}}'), (2, b"\xff")]:
            with self.subTest(status=status, data=data):
                result, folder = self.simulate(status, data)
                self.assertEqual((folder / "after.json").read_bytes(), data)
                self.assertEqual(result["after_exit"], status)
        for override in (dict(complete=False), dict(complete=1), dict(counts={"clearance": 2}),
                         dict(counts={"clearance": True}), dict(violations=[]), dict(max_per_type=5),
                         dict(removed={}), dict(included_severities=[]), dict(baseline={}),
                         dict(checks=None),
                         dict(checks={"checked": ["clearance", "shorting_items"]}),
                         dict(checks={"checked": ["clearance"], "not_checked": ["creepage"]}),
                         dict(checks={"checked": ["clearance"], "not_checked": None}),
                         dict(hyperdrc_version="0.2"), dict(checks={"checked": []}),
                         dict(exclusions={"unconfirmed": 1, "excluded": 0}),
                         dict(exclusions={"unconfirmed": 0, "excluded": 1}),
                         dict(exclusions={"unconfirmed": False, "excluded": 0})):
            with self.subTest(override=override):
                self.simulate(2, json.dumps(report(**override)).encode())
        for row in (None, finding(pos=[0]), finding(actual=False), finding(gap=float("nan")),
                    finding(severity="ignore"), finding(items=[None]), finding(rule_index=-1),
                    finding(exclusion_unconfirmed=True), finding(items=[{}])):
            with self.subTest(row=row):
                self.simulate(2, json.dumps(report(violations=[row])).encode())

    def simulate(self, status, data):
        runs = [subprocess.CompletedProcess([], 2, json.dumps(report()).encode()),
                subprocess.CompletedProcess([], status, data)]
        with patch.object(diff.subprocess, "run", side_effect=runs) as run:
            result, folder = self.invoke("first", "second", 1)
            self.assertEqual([call.args[0][3:] for call in run.call_args_list],
                             [["--report", "-"]] * 2)
        self.assertEqual(result["disappeared"], [])
        self.assertEqual(result["unpaired"]["before"], [0])
        self.assertTrue(result["errors"])
        return result, folder

    def test_missing_executable_existing_output_and_bad_threads(self):
        result, folder = self.invoke("a", "b", 1, "--hyperdrc", str(self.root / "absent"))
        self.assertIsNone(result["before_exit"])
        self.assertIsNone(result["after_exit"])
        saved = (folder / "diff.json").read_bytes()
        with redirect_stderr(io.StringIO()):
            args = ["a", "b", "--out", str(folder)]
            self.assertEqual(diff.main(args), 1)
            for n in ("0", "1025"):
                with self.assertRaises(SystemExit):
                    diff.main(args + ["--threads", n])
        self.assertEqual((folder / "diff.json").read_bytes(), saved)

    @unittest.skipUnless(jsonschema, "CI installs jsonschema")
    def test_strict_schema(self):
        jsonschema.Draft7Validator.check_schema(SCHEMA)
        validator = jsonschema.Draft7Validator(SCHEMA)
        result = diff.compare([finding()], [finding(severity="error")])
        result.update(comparable=True, before_exit=2, after_exit=2)
        validator.validate(result)
        for fields in (dict(unknown=[]), dict(added=[-1]), dict(added=[1, 1]), dict(before_exit=3),
                       dict(errors=["bad"]), dict(comparable=False), dict(unpaired={"before": [0], "after": []}),
                       dict(unchanged=[{"before": 0, "after": True}])):
            self.assertFalse(validator.is_valid({**result, **fields}))
        for key, value in (("severity", "ignore"), ("extra", 1), ("excluded", 0), ("gap", "0")):
            invalid = copy.deepcopy(result)
            invalid["changed"][0]["to"][key] = value
            self.assertFalse(validator.is_valid(invalid))
        del result["changed"][0]["from"]["required"]
        self.assertFalse(validator.is_valid(result))

    def board(self, name, severity="warning", y=1, gap=0.1, empty=False, rule=None, exclude=False, first_id=0):
        folder = self.root / name
        folder.mkdir()
        dru = None
        if rule:
            dru = f'(version 1)\n(rule {rule} (constraint clearance (min 0.3mm)))\n'
        if exclude:
            dru = '(version 1)\n(rule accept (severity exclusion) (constraint clearance (min 0.2mm)))\n'
        b = make_boards.Board("pcb", severities={"track_dangling": "ignore", "clearance": severity}, dru=dru)
        b.outline(0, 0, 100, 100)
        b.n += first_id
        if not empty:
            b.track(1, y, 4, y, 0.2, "F.Cu", "A")
            b.track(1, y + 0.2 + gap, 4, y + 0.2 + gap, 0.2, "F.Cu", "B")
        b.write(folder)
        return folder / "pcb.kicad_pcb"

    def run_boards(self, old, new):
        result, out = self.invoke(old, new, 0, "--hyperdrc", HD_BIN)
        a, b = [json.loads((out / name).read_bytes()) for name in ("before.json", "after.json")]
        self.assertEqual([a["source"], b["source"]], [str(old.absolute()), str(new.absolute())])
        check_indices(self, result, len(a["violations"]), len(b["violations"]))
        return result

    @unittest.skipUnless(HD_BIN, "HD_BIN not set")
    def test_projects_rules_exclusions_and_smaller_gap(self):
        warning = self.board("old copy")
        error = self.board("new copy", severity="error")
        excluded = self.board("excluded", exclude=True)
        for a, b, field, old, new in [(warning, error, "severity", "warning", "error"),
                                      (error, warning, "severity", "error", "warning"),
                                      (warning, excluded, "excluded", False, True),
                                      (excluded, warning, "excluded", True, False)]:
            with self.subTest(field=field, old=old):
                r = self.run_boards(a, b)
                change, = r["changed"]
                self.assertEqual((change["from"][field], change["to"][field]), (old, new))
                self.assertEqual((r["before_exit"], r["after_exit"]), (0 if a == excluded else 2,
                                                                       0 if b == excluded else 2))
        change, = self.run_boards(warning, self.board("nearer", gap=0.05, rule="wide"))["changed"]
        self.assertEqual((change["from"]["gap"], change["to"]["gap"]), (0.1, 0.05))
        self.assertEqual((change["from"]["required"], change["to"]["required"]), (0.2, 0.3))
        self.assertIn("wide", change["to"]["rule"])

    @unittest.skipUnless(HD_BIN, "HD_BIN not set")
    def test_empty_identical_moved_and_replaced(self):
        empty = self.board("empty", empty=True)
        old, moved = self.board("old"), self.board("moved", y=80)
        self.assertEqual(self.run_boards(empty, empty)["unchanged"], [])
        self.assertEqual(self.run_boards(empty, old)["added"], [0])
        self.assertEqual(self.run_boards(old, empty)["disappeared"], [0])
        for board in (old, moved):
            self.assertEqual(self.run_boards(old, board)["unchanged"], [{"before": 0, "after": 0}])
        replacement = self.board("elsewhere", y=80, first_id=2)
        r = self.run_boards(old, replacement)
        self.assertEqual((r["disappeared"], r["added"]), ([0], [0]))

    @unittest.skipUnless(HD_BIN, "HD_BIN not set")
    def test_creepage_model_applies_to_both_revisions(self):
        for name, physical, kicad in (("creep_wall_visibility", 1, 0),
                                      ("creep_target_alone", 1, 0), ("creep_block", 2, 1)):
            board = ROOT / "tests/kicad" / (name + ".kicad_pcb")
            for options, expected in (([], physical), (["--creepage-kicad"], kicad)):
                with self.subTest(board=name, options=options):
                    result, folder = self.invoke(board, board, 0, "--hyperdrc", HD_BIN, *options)
                    for side in ("before", "after"):
                        rows = json.loads((folder / (side + ".json")).read_bytes())["violations"]
                        self.assertEqual(sum(v["type"] == "creepage" for v in rows), expected)
                        self.assertEqual(len(result["unchanged"]), len(rows))

    @unittest.skipUnless(HD_BIN, "HD_BIN not set")
    def test_command_line_byte_order_and_inputs(self):
        old = ROOT / "tests/kicad/track_shape.kicad_pcb"
        new = self.root / old.name
        for source in old.parent.glob("track_shape.kicad_*"):
            (self.root / source.name).write_bytes(source.read_bytes())
        project = new.with_suffix(".kicad_pro")
        settings = json.loads(project.read_bytes())
        settings["board"]["design_settings"]["rule_severities"] = {"track_dangling": "error"}
        project.write_text(json.dumps(settings), encoding="utf-8")
        files = {p: p.read_bytes() for p in self.root.glob("track_shape.*")}
        outputs = []
        for threads in ("1", "8"):
            folder = self.root / threads
            run = subprocess.run([sys.executable, diff.__file__, old, new, "--hyperdrc", HD_BIN,
                                  "--threads", threads, "--out", folder], capture_output=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            for name in ("before.json", "after.json"):
                self.assertEqual(json.loads((folder / name).read_bytes())["threads"], int(threads))
            outputs.append((folder / "diff.json").read_bytes())
            self.assertEqual(run.stdout.decode().splitlines(), outputs[-1].decode().splitlines())
        self.assertEqual(outputs[0], outputs[1])
        result = json.loads(outputs[0])
        self.assertGreater(len(result["changed"]), 1)
        self.assertGreater(len(result["unchanged"]), 1)
        self.assertEqual(files, {p: p.read_bytes() for p in files})

    @unittest.skipUnless(HD_BIN, "HD_BIN not set")
    def test_real_missing_profiles_and_exit_two_with_incomplete_check(self):
        board = ROOT / "tests/kicad/tuning.kicad_pcb"
        r, folder = self.invoke(board, board, 0, "--hyperdrc", HD_BIN, "--threads", "1")
        rows = json.loads((folder / "before.json").read_bytes())["violations"]
        self.assertEqual(sum(v["type"] == "missing_tuning_profile" for v in rows), 2)
        self.assertEqual(len(r["unchanged"]), len(rows))
        partial = self.board("partial")
        partial.write_text(partial.read_text().rstrip()[:-1] +
                           '(zone (net 1) (layer "F.Cu") (fill (thermal_gap 0.5)) '
                           '(polygon (pts (xy 50 50) (xy 51 50) (xy 51 51)))))')
        r, folder = self.invoke(board, partial, 1, "--hyperdrc", HD_BIN)
        self.assertEqual(r["after_exit"], 2)
        self.assertFalse(json.loads((folder / "after.json").read_bytes())["complete"])
        self.assertEqual(r["disappeared"], [])
        check_indices(self, r, len(rows), 1)


if __name__ == "__main__":
    unittest.main()
