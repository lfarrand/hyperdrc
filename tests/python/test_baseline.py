#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""End-to-end tests of hyperdrc --baseline on every board of tests/kicad. Set HD_BIN to the
hyperdrc binary. Needs no KiCad."""
import collections
import copy
import glob
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BOARDS = sorted(glob.glob(os.path.join(ROOT, "tests", "kicad", "*.kicad_pcb")))
sys.path.insert(0, os.path.join(ROOT, "tests", "kicad"))
import make_boards  # noqa: E402


def without_run_fields(report):
    """The report less the fields that describe the run."""
    return {k: v for k, v in report.items() if k not in ("seconds", "threads", "timing")}


def places(violations):
    """How many findings there are of each type, on each items, at each place."""
    return collections.Counter((v["type"], tuple(sorted(i["uuid"] for i in v["items"])), v["layer"], tuple(v["pos"]))
                               for v in violations)


@unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
class BaselineTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.baseline = os.path.join(tmp.name, "baseline.json")

    def check(self, board, *args):
        """(exit code, report) of a run on `board`."""
        r = subprocess.run([os.path.abspath(os.environ["HD_BIN"]), "--input", board, "--report", "-"] + list(args),
                           capture_output=True, text=True, encoding="utf-8")
        self.assertIn(r.returncode, (0, 2, 3), r.stderr)
        return r.returncode, json.loads(r.stdout)

    def compare(self, board, baseline, *args):
        with open(self.baseline, "w", encoding="utf-8") as f:
            json.dump(baseline, f)
        return self.check(board, "--baseline", self.baseline, *args)

    def test_unconfirmed_exclusion_warnings_with_file_and_stdin(self):
        b = make_boards.exclusion_creepage_tie()
        b.severities = {"creepage": "warning"}
        folder = Path(self.baseline).parent
        b.write(folder)
        board = folder / (b.name + ".kicad_pcb")
        code, report = self.check(board)
        self.assertEqual(code, 2)
        self.assertEqual(self.compare(board, report)[0], 0)
        for source in (["--input", board], ["--input", "-", "--project", board.with_suffix(".kicad_pro"),
                                            "--rules", board.with_suffix(".kicad_dru")]):
            for options, expected, warn in [
                    ([], 2, True), (["-q"], 2, False), (["--severity-exclusions"], 3, True),
                    (["--baseline", self.baseline], 0, True), (["--baseline", self.baseline, "-q"], 0, False),
                    (["--report", "-", "--format", "kicad-json", "-q"], 2, True),
                    (["--report", "-", "--format", "kicad-report", "-q"], 2, True)]:
                with self.subTest(source=source, options=options):
                    run = subprocess.run([os.environ["HD_BIN"], *source, *options], capture_output=True,
                                         input=b.pcb() if source[1] == "-" else None, text=True, encoding="utf-8")
                    self.assertEqual(run.returncode, expected, run.stderr)
                    self.assertEqual(run.stderr.count("1 unconfirmed DRC exclusion"), int(warn))
                    if "--baseline" in options and warn:
                        self.assertIn("0 new violations, 2 known", run.stdout)

    def test_missing_profiles_have_one_marker_but_separate_baseline_keys(self):
        board = Path(ROOT, "tests", "kicad", "tuning.kicad_pcb")
        project = json.loads(board.with_suffix(".kicad_pro").read_text(encoding="utf-8"))
        override = Path(self.baseline).with_name("profiles.kicad_pro")
        args = ["--project", override]
        nil = "00000000-0000-0000-0000-000000000000"
        kind = "missing_tuning_profile"

        def write(x):
            project["board"]["design_settings"]["drc_exclusions"] = [[f"{kind}|{x}|0|{nil}|{nil}", "profiles"]]
            override.write_text(json.dumps(project), encoding="utf-8")

        def sarif():
            _, data = self.check(board, *args, "--baseline", self.baseline, "--format", "sarif")
            return [v for v in data["runs"][0]["results"] if v["ruleId"] == kind]

        write(0)
        _, excluded = self.check(board, *args)
        self.assertEqual([v.get("comment") for v in excluded["violations"] if v["type"] == kind], ["profiles"] * 2)
        self.assertEqual(self.compare(board, excluded, *args)[1]["baseline"]["new"], 0)
        self.assertEqual([v["suppressions"][0]["justification"] for v in sarif()], ["profiles"] * 2)
        write(1)
        _, moved = self.compare(board, excluded, *args)
        self.assertEqual(moved["baseline"]["new"], 2)
        self.assertEqual([v["baselineState"] for v in sarif()], ["new"] * 2)
        self.assertEqual(self.compare(board, moved, *args)[1]["baseline"]["new"], 0)
        fingerprints = [v["partialFingerprints"] for v in sarif()]
        ghost = next(c for c in project["net_settings"]["classes"] if c["name"] == "Ghost")
        ghost["tuning_profile"] = "ghost"
        write(1)
        _, changed = self.compare(board, moved, *args)
        new, = [v for v in changed["violations"] if not v["known"]]
        self.assertIn("Tuning Profile: ghost", new["rule"])
        first, second = sarif()
        self.assertNotEqual(first["partialFingerprints"], fingerprints[0])
        self.assertEqual(second["partialFingerprints"], fingerprints[1])

    def test_missing_profile_names_can_contain_the_display_separator(self):
        board = Path(ROOT, "tests", "kicad", "tuning.kicad_pcb")
        project = json.loads(board.with_suffix(".kicad_pro").read_text(encoding="utf-8"))
        override = Path(self.baseline).with_name("separator.kicad_pro")
        args = ["--project", override]

        def profiles(data):
            return [v for v in data["violations"] if v["type"] == "missing_tuning_profile"]

        def results(data):
            return [v for v in data["runs"][0]["results"] if v["ruleId"] == "missing_tuning_profile"]

        classes = project["net_settings"]["classes"]
        unused = next(c for c in classes if c["name"] == "Unused")
        first = dict(name="ABC, Tuning Profile: DEF", tuning_profile="GHI")
        second = dict(name="ABC", tuning_profile="DEF, Tuning Profile: GHI")

        def report(*options):
            override.write_text(json.dumps(project), encoding="utf-8")
            return self.check(board, *args, *options)

        unused.update(first)
        _, before = report()
        _, original = report("--format", "sarif")
        unused.update(second)
        override.write_text(json.dumps(project), encoding="utf-8")
        code, after = self.compare(board, before, *args)
        self.assertEqual(code, 2)
        self.assertEqual(after["baseline"], {"file": self.baseline, "new": 1, "known": len(before["violations"]) - 1})
        new, known = profiles(after)
        self.assertEqual(new["rule"], profiles(before)[0]["rule"])
        self.assertEqual((new["net_class"], new["tuning_profile"]), (second["name"], second["tuning_profile"]))
        self.assertFalse(new["known"])
        self.assertTrue(known["known"])
        _, sarif = report("--baseline", self.baseline, "--format", "sarif")
        changed, unchanged = results(sarif)
        self.assertEqual([changed["baselineState"], unchanged["baselineState"]], ["new", "unchanged"])
        old = results(original)
        self.assertNotEqual(changed["partialFingerprints"], old[0]["partialFingerprints"])
        self.assertEqual(unchanged["partialFingerprints"], old[1]["partialFingerprints"])

        classes.append(first)
        _, both = report("--threads", "1")
        self.assertEqual([v["net_class"] for v in profiles(both)], ["ABC", first["name"], "Ghost"])
        self.assertEqual(self.compare(board, both, *args, "--threads", "5")[0], 0)
        for v in profiles(both):
            del v["net_class"], v["tuning_profile"]
        self.assertEqual(self.compare(board, both, *args)[1]["baseline"]["new"], 3)

    def test_route_and_fill_markers(self):
        nil = "00000000-0000-0000-0000-000000000000"
        override = Path(self.baseline).with_name("marker.kicad_pro")
        args = ["--project", override]
        uncoupled = "diff_pair_uncoupled_length_too_long"
        # Board, type, position in the report, marker position in nm, number excluded.
        for name, kind, pos, marker, count in [
                ("lengths", "length_out_of_range", [3, 35], (5000000, 35000000), 1),
                ("skews", "skew_out_of_range", [3, 5], (3000000, 5000000), 1),
                ("via_counts", "too_many_vias", [18, 14], (18000000, 14000000), 1),
                ("diff_pairs", "diff_pair_gap_out_of_range", [9, 5.5], (9000000, 5500000), 2),
                ("diff_uncoupled", uncoupled, [40, 30], (40000000, 30000000), 1),
                ("diff_uncoupled", uncoupled, [5, 20], (5000000, 20000000), 1),
                ("thermals", "starved_thermal", [0, 0], (0, 0), 1),
                ("zone_islands", "isolated_copper", [5, 5], (5000000, 5000000), 1),
                ("unconnected", "track_dangling", [10, 2], (10000000, 2000000), 1),
                ("unconnected", "via_dangling", [2, 10], (2000000, 10000000), 1)]:
            with self.subTest(board=name, kind=kind, pos=pos):
                board = Path(ROOT, "tests", "kicad", name + ".kicad_pcb")
                project = json.loads(board.with_suffix(".kicad_pro").read_text(encoding="utf-8"))
                _, plain = self.check(board)
                v = next(v for v in plain["violations"] if v["type"] == kind and v["pos"] == pos)
                a, b = ([item["uuid"] for item in v["items"]] + [nil])[:2]
                x, y = marker
                suffix = "|F.Cu" if kind == "starved_thermal" else ""

                def write(x, main, aux, layer):
                    text = f"{kind}|{x}|{y}|{main}|{aux}{layer}"
                    project["board"]["design_settings"]["drc_exclusions"] = [[text, "match"]]
                    override.write_text(json.dumps(project), encoding="utf-8")

                write(x, a, b, suffix)
                _, exact = self.check(board, *args)
                self.assertEqual([v["comment"] for v in exact["violations"] if v.get("excluded")], ["match"] * count)
                variants = [(x + 1, a, b, suffix), (x, b, a, suffix)]
                if suffix:
                    write(x, a, b, "")  # Before KiCad 7 there was no layer.
                    self.assertEqual(self.check(board, *args)[1]["exclusions"]["excluded"], 1)
                    variants.append((x, a, b, "|B.Cu"))
                if name == "lengths":
                    variants.append((3000000, a, b, ""))  # The arc start is not the marker.
                for variant in variants:
                    write(*variant)
                    code, active = self.compare(board, exact, *args)
                    self.assertEqual(code, 2)
                    self.assertEqual(active["baseline"]["new"], count)
                    self.assertEqual(active["exclusions"]["excluded"], 0)
                    self.assertEqual(active["exclusions"]["unconfirmed"], 0)
                    _, data = self.check(board, *args, "--baseline", self.baseline, "--format", "sarif")
                    changed = [r for r in data["runs"][0]["results"] if r["baselineState"] == "new"]
                    self.assertEqual([r["ruleId"] for r in changed], [kind] * count)
                    self.assertFalse(any(r.get("suppressions") for r in changed))

    def test_zone_rule_checks_all_common_layers_per_area(self):
        board = Path(ROOT, "tests", "kicad", "zone_query_layers.kicad_pcb")
        rules = Path(self.baseline).with_name("prior.kicad_dru")
        rules.write_text("""(version 1)
(rule prior (severity exclusion) (condition "A.intersectsKeepout('top') && A.intersectsKeepout('right')")
  (constraint disallow zone))
""", encoding="utf-8")
        _, prior = self.check(board, "--rules", rules)
        self.assertEqual(prior["exclusions"], {"in_project": 0, "excluded": 1, "unconfirmed": 0})
        for args, known in [([], 4), (["--only", "items_not_allowed"], 0)]:
            with self.subTest(args=args):
                code, current = self.compare(board, prior, *args)
                self.assertEqual(code, 2)
                self.assertEqual(current["baseline"], {"file": self.baseline, "new": 1, "known": known})
                self.assertEqual(current["exclusions"], {"in_project": 0, "excluded": 0, "unconfirmed": 1})
                new, = [v for v in current["violations"] if not v["known"]]
                self.assertEqual(new["type"], "items_not_allowed")
                self.assertTrue(new["exclusion_unconfirmed"])

    def test_zone_origin_after_thermal_or_creepage_query(self):
        b = make_boards.zone_query_providers()
        # The areas on the left permit pours. Four keepouts on the right
        # intersect the fills. The project names only the four zone origins.
        b.items = [item.replace("not_allowed", "allowed") for item in b.items]
        pours = [item for item in b.items if "(filled_polygon " in item]
        constraints = ("zone_connection thermal_reliefs", "min_resolved_spokes 2",
                       "thermal_relief_gap (min 0.2mm)", "creepage (min 4mm)")
        nil = "00000000-0000-0000-0000-000000000000"
        for i, pour in enumerate(pours[:4]):
            x = 24 * i
            uuid = pour.split('(uuid "')[1].split('"')[0]
            b.exclusions.append([f"items_not_allowed|{(x + 9) * 1000000}|4000000|{uuid}|{nil}", f"origin {i}"])
            make_boards.rule_area(b, f"right{i}", ["In1.Cu"], make_boards.box(x + 18, 3, x + 21, 9),
                                  tracks=False, vias=False, pads=False, footprints=False)
        board = Path(self.baseline).with_name(b.name + ".kicad_pcb")

        def write(first, second, skip):
            rules = ["(version 1)"]
            for constraint in constraints:
                name = constraint.split()[0]
                query = f"A.intersects{first}('{name}')"
                test = "A.Type == 'Via'"
                condition = f"{test} && {query}" if skip else f"{query} && {test}"
                rules.append(f'(rule {name} (condition "{condition}") (constraint {constraint}))')
                rules.append(f"""(rule deny_{name} (condition "A.intersects{second}('{name}')") (constraint disallow zone))""")
            b.dru = "\n".join(rules) + "\n"
            b.write(board.parent)

        write("Keepout", "Area", True)
        _, prior = self.check(board)
        self.assertEqual(prior["exclusions"], {"in_project": 4, "excluded": 4, "unconfirmed": 0})
        for first, second in [("Keepout", "Area"), ("Area", "Keepout")]:
            write(first, second, False)
            for args, known in [([], 5), (["--only", "items_not_allowed"], 0)]:
                with self.subTest(first=first, args=args):
                    code, current = self.compare(board, prior, *args)
                    self.assertEqual(code, 2)
                    self.assertEqual(current["baseline"], {"file": self.baseline, "new": 4, "known": known})
                    self.assertEqual(current["exclusions"], {"in_project": 4, "excluded": 0, "unconfirmed": 4})
                    self.assertEqual(current["counts"]["items_not_allowed"], 4)

    def test_zone_rule_exclusions_need_both_orders(self):
        board = Path(ROOT, "tests", "kicad", "zone_query_severity.kicad_pcb")
        rules = Path(self.baseline).with_name("override.kicad_dru")
        # The last rule replaces the first only when the keepout tests the fill first.
        def override(level):
            rules.write_text(f"""(version 1)
(rule q (condition "A.intersectsArea('cut') && A.Type == 'Via'") (constraint clearance (min 0.12mm)))
(rule fallback (severity exclusion) (condition "A.Type == 'Zone'") (constraint disallow zone))
(rule later (severity {level}) (condition "!A.intersectsArea('cut')") (constraint disallow zone))
""", encoding="utf-8")

        override("exclusion")
        _, prior = self.check(board, "--rules", rules)
        self.assertEqual(prior["exclusions"], {"in_project": 0, "excluded": 1, "unconfirmed": 0})
        override("error")
        for args in ([], ["--rules", rules]):
            with self.subTest(args=args):
                code, current = self.compare(board, prior, *args)
                self.assertEqual(code, 2)
                self.assertEqual(current["exclusions"], {"in_project": 0, "excluded": 0, "unconfirmed": 1})
                self.assertEqual(current["baseline"], {"file": self.baseline, "new": 1, "known": 3})
                new, = [v for v in current["violations"] if not v["known"]]
                self.assertEqual((new["type"], new["severity"]), ("items_not_allowed", "error"))
                self.assertTrue(new["exclusion_unconfirmed"])
                code, filtered = self.check(board, *args, "--severity-exclusions")
                self.assertEqual(code, 3)
                self.assertFalse(filtered["complete"])
                self.assertEqual(filtered["violations"], [])
                code, sarif = self.check(board, *args, "--baseline", self.baseline, "--format", "sarif")
                self.assertEqual(code, 2)
                result, = [v for v in sarif["runs"][0]["results"] if v["baselineState"] == "new"]
                self.assertTrue(result["properties"]["exclusion_unconfirmed"])
                self.assertFalse(result.get("suppressions"))

        # A project marker cannot restore an uncertain exclusion from the rule.
        with_marker = board.with_name("zone_query_order.kicad_pcb")
        _, both = self.check(with_marker, "--rules", board.with_suffix(".kicad_dru"))
        self.assertEqual(both["exclusions"], {"in_project": 1, "excluded": 0, "unconfirmed": 1})

    def test_zone_marker_depends_on_provider_order(self):
        board = Path(ROOT, "tests", "kicad", "zone_query_order.kicad_pcb")
        rules = Path(self.baseline).with_name("prior.kicad_dru")
        # A stable custom rule uses the zone origin in both orders.
        for condition in ["A.Type == 'Zone'", "A.intersectsArea('right')"]:
            rules.write_text(f"""(version 1)
(rule force (condition "{condition}") (constraint disallow zone))
""", encoding="utf-8")
            _, prior = self.check(board, "--rules", rules)
            self.assertEqual(prior["exclusions"], {"in_project": 1, "excluded": 1, "unconfirmed": 0})
            self.assertEqual([v["comment"] for v in prior["violations"] if v.get("excluded")], ["Zone origin"])

        for args, known in [([], 3), (["--only", "items_not_allowed"], 0)]:
            with self.subTest(args=args):
                code, report = self.compare(board, prior, *args)
                self.assertEqual(code, 2)
                self.assertEqual(report["baseline"], {"file": self.baseline, "new": 1, "known": known})
                self.assertEqual(report["exclusions"], {"in_project": 1, "excluded": 0, "unconfirmed": 1})
                new, = [v for v in report["violations"] if not v["known"]]
                self.assertEqual((new["type"], new["rule"]), ("items_not_allowed", "force"))
                self.assertTrue(new["exclusion_unconfirmed"])
                code, sarif = self.check(board, *args, "--baseline", self.baseline, "--format", "sarif")
                self.assertEqual(code, 2)
                result, = [v for v in sarif["runs"][0]["results"] if v["baselineState"] == "new"]
                self.assertEqual(result["ruleId"], "items_not_allowed")
                self.assertTrue(result["properties"]["exclusion_unconfirmed"])
                self.assertFalse(result.get("suppressions"))

    def test_zone_origin_exclusion_does_not_hide_a_keepout(self):
        board = Path(ROOT, "tests", "kicad", "zone_query_marker.kicad_pcb")
        # The old rule queried the outline alone. Its marker was at the zone origin.
        rules = Path(self.baseline).with_name("prior.kicad_dru")
        rules.write_text("""(version 1)
(rule force (condition "A.intersectsArea('cut')") (constraint disallow zone))
""", encoding="utf-8")
        _, prior = self.check(board, "--rules", rules)
        self.assertEqual([v.get("comment") for v in prior["violations"] if v.get("excluded")],
                         ["Custom rule at the zone origin"])
        for args, known in [([], 1), (["--only", "items_not_allowed"], 0)]:
            with self.subTest(args=args):
                code, current = self.compare(board, prior, *args)
                self.assertEqual(code, 2)
                self.assertEqual(current["baseline"], {"file": self.baseline, "new": 1, "known": known})
                self.assertEqual(current["exclusions"], {"in_project": 1, "excluded": 0, "unconfirmed": 1})
                new, = [v for v in current["violations"] if not v["known"]]
                self.assertEqual((new["type"], new["rule"]), ("items_not_allowed", "keepout area 'right'"))
                self.assertTrue(new["exclusion_unconfirmed"])
                code, sarif = self.check(board, *args, "--baseline", self.baseline, "--format", "sarif")
                self.assertEqual(code, 2)
                result, = [v for v in sarif["runs"][0]["results"] if v["baselineState"] == "new"]
                self.assertEqual(result["ruleId"], "items_not_allowed")
                self.assertTrue(result["properties"]["exclusion_unconfirmed"])
                self.assertFalse(result.get("suppressions"))

    def test_mixed_zone_clearances_stay_new(self):
        board = Path(ROOT, "tests", "kicad", "zone_query_mixed.kicad_pcb")
        # Reproduce the earlier two errors with a single query per area.
        rules = Path(self.baseline).with_name("prior.kicad_dru")
        rules.write_text("(version 1)\n" + "".join(
            f"""(rule {name} (condition "A.intersectsArea('{name}')") (constraint clearance (min 0.12mm)))\n"""
            for name in ("either", "different", "reverse_either")), encoding="utf-8")
        _, prior = self.check(board, "--rules", rules)

        def pairs(report):
            return {v["items"][0]["net"]: v for v in report["violations"] if v["type"] == "clearance"}

        self.assertEqual(set(pairs(prior)), {"both", "reverse_both"})
        _, plain = self.check(board)
        current = pairs(plain)
        self.assertEqual(set(current), {"either", "different", "reverse_both"})
        project = json.loads(board.with_suffix(".kicad_pro").read_text(encoding="utf-8"))
        override = Path(self.baseline).with_name("mixed.kicad_pro")
        # KiCad marks the fill edge. HyperDRC cannot confirm this zone collision.
        for shift in (0, 1):
            markers = []
            for net, x in [("either", 38), ("different", 62), ("reverse_both", 86)]:
                track, zone = [item["uuid"] for item in current[net]["items"]]
                markers.append([f"clearance|{x * 1000000 + shift}|7000000|{track}|{zone}", net])
            project["board"]["design_settings"]["drc_exclusions"] = markers
            override.write_text(json.dumps(project), encoding="utf-8")
            for args, known in [([], 11), (["--only", "clearance"], 1)]:
                with self.subTest(shift=shift, args=args):
                    code, after = self.compare(board, prior, "--project", override, *args)
                    self.assertEqual(code, 2)
                    self.assertEqual(after["baseline"], {"file": self.baseline, "new": 2, "known": known})
                    self.assertEqual(after["exclusions"], {"in_project": 3, "excluded": 0, "unconfirmed": 3})
                    self.assertEqual({net for net, v in pairs(after).items() if not v["known"]}, {"either", "different"})
                    self.assertEqual(after["counts"]["clearance"], 3)

    def test_uncertain_connections_stay_active(self):
        override = Path(self.baseline).with_name("uncertain.kicad_pro")
        nil = "00000000-0000-0000-0000-000000000000"
        # KiCad can choose another member of a connection. A split net uses
        # the source position even when neither UUID in the project matches.
        for name, kind, pos in [
                ("lengths", "length_out_of_range", [3, 26]),
                ("via_counts", "too_many_vias", [4, 5]),
                ("skews", "skew_out_of_range", [3, 66]),
                ("diff_uncoupled", "diff_pair_uncoupled_length_too_long", [7, 30.7]),
                ("unconnected", "unconnected_items", [10, 2])]:
            with self.subTest(board=name, kind=kind):
                board = Path(ROOT, "tests", "kicad", name + ".kicad_pcb")
                project = json.loads(board.with_suffix(".kicad_pro").read_text(encoding="utf-8"))
                project["board"]["design_settings"]["drc_exclusions"] = []
                override.write_text(json.dumps(project), encoding="utf-8")
                _, plain = self.check(board, "--project", override)
                v = next(v for v in plain["violations"] if v["type"] == kind and v["pos"] == pos)
                ids = [i["uuid"] for i in v["items"]]
                pairs = [(ids[0], ids[1] if len(ids) > 1 else nil)]
                if kind == "unconnected_items":
                    pairs.extend([(ids[1], ids[0]), (nil, nil)])
                if kind == "too_many_vias":
                    pairs.append((ids[-1], nil))
                if name == "diff_uncoupled":
                    # The two B.Cu segments are absent from the report.
                    pairs.append(("bb713ac9-a631-5a40-a6b5-f6df13dcb4f7", "4ade2f04-02d7-5e3c-a986-c39a064ccf35"))
                x, y = (round(z * 1000000) for z in pos)
                prefix = "F.Cu|3|" if kind == "unconnected_items" else ""
                for a, b in pairs:
                    text = f"{kind}|{x}|{y}|{prefix}{a}|{b}"
                    project["board"]["design_settings"]["drc_exclusions"] = [[text, "uncertain"]]
                    override.write_text(json.dumps(project), encoding="utf-8")
                    code, active = self.check(board, "--project", override)
                    self.assertEqual(code, 2)
                    self.assertEqual(active["exclusions"], {"in_project": 1, "excluded": 0, "unconfirmed": 1})
                    self.assertEqual(active["counts"], plain["counts"])
                    self.assertTrue(any("1 finding(s) named by a DRC exclusion" in note for note in active["notes"]))
                    _, data = self.check(board, "--project", override, "--format", "sarif")
                    result, = [r for r in data["runs"][0]["results"] if r["properties"].get("exclusion_unconfirmed")]
                    self.assertEqual(result["ruleId"], kind)
                    self.assertFalse(result.get("suppressions"))

    def test_moved_ring_and_unconfirmed_creepage(self):
        # Add the first pad from annular_odd to the two equal creepage paths.
        b = make_boards.exclusion_creepage_tie()
        b.severities = {"creepage": "warning"}
        b.dru += "(rule low (constraint annular_width (max 0.328886mm)))\n"
        body = ('(size 1.600001 1.899999) (drill 0.531735 (offset -0.205246 -0.021692)) '
                '(layers "*.Cu" "*.Mask") (net %d "L0")' % b.net("L0"))
        b.footprint("J1", 5, 5, 0, [("1", "thru_hole", "rect", (0, 0), 43, body)])
        pad = b.items[-1].rsplit('(uuid "', 1)[1][:36]
        b.exclusions.append(["annular_width|5000000|5000000|%s|00000000-0000-0000-0000-000000000000" % pad, "ring"])
        folder = Path(self.baseline).parent
        b.write(folder)
        board = folder / (b.name + ".kicad_pcb")
        code, before = self.check(board)
        self.assertEqual(code, 2)
        self.assertEqual(before["counts"], {"creepage": 1, "unconnected_items": 1})
        self.assertEqual(before["exclusions"], {"in_project": 3, "excluded": 1, "unconfirmed": 1})
        self.assertEqual(self.compare(board, before)[0], 0)

        # Keep the same UUID. The old marker no longer covers the pad.
        board.write_text(b.pcb().replace("(at 5 5 0)", "(at 5.000001 5 0)"), encoding="utf-8")
        code, after = self.compare(board, before)
        self.assertEqual(code, 2)
        self.assertEqual(after["baseline"], {"file": self.baseline, "new": 1, "known": 2})
        found = {v["type"]: v for v in after["violations"]}
        ring = found["annular_width"]
        self.assertEqual(ring["pos"], [5.000001, 5])
        self.assertFalse(ring["known"] or ring.get("excluded"))
        self.assertIn("0.328887 mm > 0.328886 mm", ring["description"])
        self.assertTrue(found["creepage"]["known"] and found["creepage"]["exclusion_unconfirmed"])

        code, sarif = self.check(board, "--baseline", self.baseline, "--format", "sarif")
        self.assertEqual(code, 2)
        results = {v["ruleId"]: v for v in sarif["runs"][0]["results"]}
        self.assertEqual(results["annular_width"]["baselineState"], "new")
        self.assertFalse(results["annular_width"].get("suppressions"))
        self.assertIn("0.328887 mm > 0.328886 mm", results["annular_width"]["message"]["text"])
        self.assertEqual(results["unconnected_items"]["baselineState"], "unchanged")
        self.assertEqual(results["creepage"]["baselineState"], "unchanged")
        self.assertEqual(results["creepage"]["level"], "warning")
        self.assertTrue(results["creepage"]["properties"]["exclusion_unconfirmed"])

        for options, message in [
                (["--baseline", self.baseline], "1 new violation (annular_width: 1), 2 known"),
                (["--report", "-", "--format", "kicad-json"], '"type": "annular_width"'),
                (["--report", "-", "--format", "kicad-report"], "[annular_width]:")]:
            run = subprocess.run([os.environ["HD_BIN"], "--input", board, *options],
                                 capture_output=True, text=True, encoding="utf-8")
            self.assertEqual(run.returncode, 2)
            self.assertIn(message, run.stdout)
            self.assertIn("1 unconfirmed DRC exclusion", run.stderr)

    def test_text_and_footprint_graphic_anchors(self):
        # KiCad 10.0.9 marks the text box, even when the saved glyph is elsewhere.
        # The footprint on text_dims has a rotation of 90 degrees.
        cases = {
            "text_dims": [("text_thickness", x, 53) for x in (23, 31, 39)] + [
                ("text_height", 5, 45), ("text_height", 52, 15),
                ("nonmirrored_text_on_back_layer", 40, 15), ("text_thickness", 48, 15)],
            "graphic_members": [("items_not_allowed", 12, 10), ("items_not_allowed", 30, 9.9),
                                ("items_not_allowed", 36, 10)],
        }
        for name, anchors in cases.items():
            with self.subTest(board=name):
                board = Path(ROOT, "tests", "kicad", name + ".kicad_pcb")
                project = json.loads(board.with_suffix(".kicad_pro").read_text(encoding="utf-8"))
                override = Path(self.baseline).with_name(name + ".kicad_pro")
                args = ["--project", override]
                findings = self.check(board)[1]["violations"]
                markers = []
                for kind, x, y in anchors:
                    v, = [v for v in findings if v["type"] == kind and v["pos"] == [x, y]]
                    item, = v["items"]
                    markers.append([kind, round(x * 1e6), round(y * 1e6), item["uuid"], "00000000-0000-0000-0000-000000000000"])

                def write(entries):
                    project["board"]["design_settings"]["drc_exclusions"] = [
                        ["|".join(map(str, fields)), "anchor"] for fields in entries]
                    override.write_text(json.dumps(project), encoding="utf-8")

                write(markers)
                _, before = self.check(board, *args)
                self.assertEqual(before["exclusions"], {"in_project": len(markers), "excluded": len(markers), "unconfirmed": 0})
                _, sarif = self.check(board, *args, "--format", "sarif")
                suppressed = [v for v in sarif["runs"][0]["results"] if v.get("suppressions")]
                self.assertEqual(len(suppressed), len(markers))
                self.assertTrue(all(v["suppressions"][0]["justification"] == "anchor" for v in suppressed))
                for moved in ([[t, x + 1, y, a, b] for t, x, y, a, b in markers],
                              [[t, x, y, b, a] for t, x, y, a, b in markers]):
                    write(moved)
                    code, after = self.compare(board, before, *args)
                    self.assertEqual(code, 2)
                    self.assertEqual(after["baseline"]["new"], len(markers))
                    self.assertEqual(after["exclusions"]["excluded"], 0)
                    _, sarif = self.check(board, *args, "--baseline", self.baseline, "--format", "sarif")
                    results = sarif["runs"][0]["results"]
                    self.assertEqual(sum(v["baselineState"] == "new" for v in results), len(markers))
                    self.assertFalse(any(v.get("suppressions") for v in results))

    def test_every_board(self):
        self.assertGreater(len(BOARDS), 50)
        with_findings = 0
        for board in BOARDS:
            with self.subTest(board=os.path.basename(board)):
                code, plain = self.check(board)
                found = plain["violations"]
                counted = [v for v in found if not v.get("excluded")]
                with_findings += bool(found)
                clean = 0 if plain["complete"] else 3
                ambiguous = plain.get("ambiguous_paths", False)
                if ambiguous:
                    self.assertFalse(plain["complete"])
                self.assertEqual(code, 2 if counted and not ambiguous else clean)

                # Its own report as the baseline: nothing is new, for any number of threads.
                reports = []
                for threads in ("1", "5"):
                    code, same = self.compare(board, plain, "--threads", threads)
                    self.assertEqual(code, clean)
                    self.assertEqual(same["baseline"], {"file": self.baseline, "new": 0, "known": len(counted)})
                    self.assertTrue(all(v["known"] is True for v in same["violations"]))
                    reports.append(without_run_fields(same))
                self.assertEqual(*reports)

                # Every third finding taken out of the baseline: those are the new ones. Two findings
                # can have the same items and place (track_angle, in KiCad's two orders): then one of
                # the two is new, no matter which.
                part = copy.deepcopy(plain)
                part["violations"] = [v for i, v in enumerate(found) if i % 3]
                code, some = self.compare(board, part)
                new = [v for v in some["violations"] if not v["known"]]
                self.assertEqual(places(new), places(found[::3]))
                new = [v for v in new if not v.get("excluded")]
                self.assertEqual(code, 2 if new and not ambiguous else clean)
                self.assertEqual(some["baseline"], {"file": self.baseline, "new": len(new), "known": len(counted) - len(new)})

                # Less the marks, the report is the one without a baseline.
                del some["baseline"]
                for v in some["violations"]:
                    del v["known"]
                self.assertEqual(without_run_fields(some), without_run_fields(plain))
        self.assertGreater(with_findings, 40)


if __name__ == "__main__":
    unittest.main()
