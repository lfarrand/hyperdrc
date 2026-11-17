"""New prototype-only tests. Runs tiny fixtures, never the production board/suites."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import unittest
import uuid

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import run
import patch_provider

OPTIONS = None
EVIDENCE = []
TIE_EVIDENCE = {}


def uid(name):
    return str(uuid.uuid5(uuid.NAMESPACE_URL, "mps-native-creepage-prototype/" + name))


def fixture(directory, name, gap=1.0, back=False, slot=False, conditional=False,
            exempt=False, arc=False, via=False, zone=False, area=False, overlap=False):
    directory.mkdir()
    path = directory / (name + ".kicad_pcb")
    layers = '(layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))'
    pieces = ['(kicad_pcb (version 20241229) (generator "pcbnew")',
              '(general (thickness 1.6))', layers, '(setup (pad_to_mask_clearance 0))',
              '(net 0 "") (net 1 "A") (net 2 "B") (net 3 "C")']

    def line(x1, y1, x2, y2, key):
        pieces.append('(gr_line (start %s %s) (end %s %s) (stroke (width 0.05) (type default)) '
                      '(layer "Edge.Cuts") (uuid "%s"))' % (x1, y1, x2, y2, uid(name+key)))

    for i, coords in enumerate([(0, 0, 40, 0), (40, 0, 40, 30), (40, 30, 0, 30), (0, 30, 0, 0)]):
        line(*coords, "edge%d" % i)
    if slot:
        for i, coords in enumerate([(12, 10.6, 18, 10.6), (18, 10.6, 18, 11.4),
                                    (18, 11.4, 12, 11.4), (12, 11.4, 12, 10.6)]):
            line(*coords, "slot%d" % i)
    for layer in (["F.Cu", "B.Cu"] if back else ["F.Cu"]):
        for net, y in [(1, 10), (2, 11+gap), (3, 24)]:
            if via and net == 1 and not overlap:
                continue  # Unique via witness; overlapping tie is tested separately.
            pieces.append('(segment (start 14 %s) (end 16 %s) (width 1) (layer "%s") '
                          '(net %d) (uuid "%s"))' % (y, y, layer, net, uid(name+layer+str(net))))
    if arc:
        pieces.append('(arc (start 25 10) (mid 26 9) (end 27 10) (width 1) '
                      '(layer "F.Cu") (net 1) (uuid "%s"))' % uid(name+"arc"))
    if via:
        pieces.append('(via (at 15 10) (size 1) (drill 0.5) (layers "F.Cu" "B.Cu") '
                      '(net 1) (uuid "%s"))' % uid(name+"via"))
        pieces.append('(footprint "fixture:NPTH" (layer "F.Cu") (at 25 15) (uuid "%s") '
                      '(attr through_hole) (pad "" np_thru_hole oval (at 0 0) (size 2 4) '
                      '(drill oval 2 4) (layers "*.Cu" "*.Mask") (uuid "%s")))' %
                      (uid(name+"fp"), uid(name+"pad")))
    if zone:
        points = '(pts (xy 28 20) (xy 34 20) (xy 34 24) (xy 28 24))'
        pieces.append('(zone (net 3) (net_name "C") (layer "F.Cu") (uuid "%s") '
                      '(hatch edge 0.5) (connect_pads (clearance 0.5)) (min_thickness 0.25) '
                      '(filled_areas_thickness no) '
                      '(fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5)) '
                      '(polygon %s) (filled_polygon (layer "F.Cu") %s))' %
                      (uid(name+"zone"), points, points))
    if area:
        pieces.append('(zone (net 0) (net_name "") (layer "F.Cu") (uuid "%s") '
                      '(name "test-area") (hatch edge 0.5) (connect_pads (clearance 0)) '
                      '(min_thickness 0.25) (keepout (tracks allowed) (vias allowed) '
                      '(pads allowed) (copperpour allowed) (footprints allowed)) '
                      '(polygon (pts (xy 13 9) (xy 17 9) (xy 17 10.5) (xy 13 10.5))))' % uid(name+"area"))
    pieces.append(')')
    path.write_text('\n'.join(pieces), encoding="utf-8")
    run.write_json(path.with_suffix('.kicad_pro'), {
        "board": {"design_settings": {"rule_severities": {"creepage": "error"}}}})
    rules = ['(version 1)', '(rule "base" (constraint creepage (min %smm)))' % (0.5 if conditional or area else 2)]
    condition = "(A.NetName == 'A' && B.NetName == 'B') || (A.NetName == 'B' && B.NetName == 'A')"
    if conditional or exempt:
        rules.append('(rule "pair override" (condition "%s") (constraint creepage (min %smm)))' %
                     (condition, 0 if exempt else 3))
    if area:
        rules.append('(rule "area override" (condition "A.intersectsArea(\'test-area\') || '
                     'B.intersectsArea(\'test-area\')") (constraint creepage (min 3mm)))')
    path.with_suffix('.kicad_dru').write_text('\n'.join(rules), encoding='utf-8')
    return path


class ProtocolTests(unittest.TestCase):
    def test_empty_assignments_still_need_receipts(self):
        receipts = [dict(protocol=1, index=i, count=7, total_pairs=3,
                         completed_pairs=int(i < 3)) for i in range(7)]
        self.assertEqual(run.validate_receipts(receipts, 7), 3)
        with self.assertRaises(ValueError):
            run.validate_receipts(receipts[:3], 7)

    def test_missing_wrong_and_partial_receipts_fail(self):
        good = [{"protocol": 1, "index": i, "count": 2, "total_pairs": 3,
                 "completed_pairs": 2-i} for i in range(2)]
        self.assertEqual(run.validate_receipts(good, 2), 3)
        for bad in [good[:1], [good[1], good[0]], [dict(good[0], completed_pairs=1), good[1]],
                    [good[0], dict(good[1], total_pairs=4)],
                    [dict(good[0], protocol=2), good[1]]]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                run.validate_receipts(bad, 2)

    def test_patch_rejects_wrong_source(self):
        with self.assertRaises(ValueError):
            patch_provider.patch(b"not the pinned source")

    def test_missing_native_array_is_not_pass(self):
        with self.assertRaises(ValueError):
            run.creepage({})


class NativeTests(unittest.TestCase):
    def setUp(self):
        if OPTIONS is None:
            self.skipTest('Native comparisons require explicit stock/prototype/output CLI arguments')

    def test_equal_distance_native_witness_ambiguity(self):
        name = 'via_tie'
        board = fixture(OPTIONS.output / 'input-tie', name, via=True, back=True, overlap=True)
        allowed = {}
        for layer in ('F.Cu', 'B.Cu'):
            target = dict(description='Track [B] on %s, length 2.0000 mm' % layer,
                          pos=dict(x=14.0, y=12.0), uuid=uid(name+layer+'2'))
            sources = [dict(description='Track [A] on %s, length 2.0000 mm' % layer,
                            pos=dict(x=14.0, y=10.0), uuid=uid(name+layer+'1')),
                       dict(description='Via [A] on F.Cu - B.Cu', pos=dict(x=15.0, y=10.0), uuid=uid(name+'via'))]
            for source in sources:
                for items in ([target, source], [source, target]):
                    row = dict(description="Creepage violation (rule 'base' creepage 2.0000 mm; actual 1.0000 mm)",
                               items=items, severity='error', type='creepage')
                    allowed[run.canonical(row)] = layer

        def check(rows):
            # Analytic gap is exactly 1 mm on each face. Check the entire native
            # record against explicitly enumerated, equal-distance witnesses;
            # do not discard UUIDs, distances, coordinates or rule identity.
            self.assertEqual(len(rows), 2)
            keys = [run.canonical(row) for row in rows]
            self.assertTrue(all(key in allowed for key in keys), rows)
            self.assertEqual({allowed[key] for key in keys}, {'F.Cu', 'B.Cu'})
            return sorted(keys)

        variants = []
        env = dict(os.environ, KICAD_CONFIG_HOME=str(OPTIONS.config),
                   KICAD_STOCK_DATA_HOME=str(OPTIONS.stock.parent / 'data'))
        env = {k: v for k, v in env.items() if k not in run.ENV_KEYS}
        for i in range(3):
            report = OPTIONS.output / ('tie-stock-%d.json' % i)
            result = subprocess.run([str(OPTIONS.stock), 'pcb', 'drc', '--format', 'json',
                                     '--severity-all', '--exit-code-violations', '--output', str(report), str(board)],
                                    env=env, capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 5)
            variants.append(check(run.creepage(json.loads(report.read_text()))))
        parallel = []
        for workers in (1, 2, 3):
            result = run.execute(OPTIONS.prototype, board, OPTIONS.output / ('tie-parallel-%d' % workers),
                                 OPTIONS.config, workers, 120)
            parallel.append(check(result['violations']))
        TIE_EVIDENCE.update(case=name, analytic_gap_mm=1.0, violations_per_run=2,
                           stock_distinct_witness_sets=len({tuple(v) for v in variants}),
                           prototype_distinct_witness_sets=len({tuple(v) for v in parallel}),
                           all_records_match_explicit_equal_distance_witnesses=True,
                           exact_uuid_equivalence_claimed=False)

    @unittest.skipUnless(os.name == 'posix', 'Executable test doubles use POSIX shebangs')
    def test_worker_crash_and_timeout_are_incomplete(self):
        for mode in ('crash', 'timeout'):
            with self.subTest(mode=mode):
                binary = OPTIONS.output / ('fake-'+mode)
                binary.write_text('#!/usr/bin/env python3\nimport sys,time\n'
                                  'if sys.argv[1] == "version":\n print("10.0.8")\n'
                                  'else:\n ' + ('sys.exit(7)' if mode == 'crash' else 'time.sleep(30)') + '\n')
                binary.chmod(0o755)
                board = fixture(OPTIONS.output / ('input-'+mode), mode)
                output = OPTIONS.output / ('reject-'+mode)
                with self.assertRaises((RuntimeError, subprocess.TimeoutExpired)):
                    run.execute(binary, board, output, OPTIONS.config, 2, 0.2)
                self.assertFalse((output / 'creepage.json').exists())
                self.assertEqual(json.loads((output / 'failure.json').read_text())['status'], 'INCOMPLETE')

    def test_stock_equivalence_and_determinism(self):
        cases = [dict(name="short", expected=True), dict(name="clear", gap=3, expected=False),
                 dict(name="below", gap=1.99, expected=True),
                 dict(name="above", gap=2.01, expected=False),
                 dict(name="conditional", conditional=True, expected=True),
                 dict(name="rule_area", area=True, expected=True),
                 dict(name="exemption", exempt=True, expected=False),
                 dict(name="both_layers", back=True, expected=True),
                 dict(name="slot", slot=True, expected=False), dict(name="arc", arc=True, expected=True),
                 dict(name="via_npth", via=True, back=True, expected=True),
                 dict(name="filled_zone", zone=True, expected=True)]
        for case in cases:
            expected = case.pop("expected", None)
            name = case["name"]
            with self.subTest(case=name):
                board = fixture(OPTIONS.output / ("input-"+name), **case)
                original = {str(p): run.sha256(p) for p in board.parent.iterdir()}
                stock_dir = OPTIONS.output / ("stock-"+name)
                stock_dir.mkdir()
                stock_report = stock_dir / "native.json"
                env = {k: v for k, v in os.environ.items() if k not in run.ENV_KEYS}
                env["KICAD_CONFIG_HOME"] = str(OPTIONS.config)
                env["KICAD_STOCK_DATA_HOME"] = str(OPTIONS.stock.parent / "data")
                start = time.perf_counter()
                command = [str(OPTIONS.stock), "pcb", "drc", "--format", "json", "--severity-all",
                           "--exit-code-violations", "--output", str(stock_report), str(board)]
                with (stock_dir / 'stdout.log').open('w') as out, (stock_dir / 'stderr.log').open('w') as err:
                    result = subprocess.run(command, env=env, stdout=out, stderr=err, timeout=120)
                self.assertIn(result.returncode, (0, 5))
                baseline = run.creepage(json.loads(stock_report.read_text()))
                stock_seconds = time.perf_counter()-start
                if expected is not None:
                    self.assertEqual(bool(baseline), expected, "Fixture did not exercise intended stock outcome")
                timings = {}
                # Repeat under several independent process partitions.
                for workers in ((1, 2, 3, 7) if name == "clear" else (1, 2, 3)):
                    output = OPTIONS.output / ("parallel-%s-%d" % (name, workers))
                    actual = run.execute(OPTIONS.prototype, board, output, OPTIONS.config, workers, 120)
                    self.assertEqual(sorted(map(run.canonical, baseline)),
                                     sorted(map(run.canonical, actual["violations"])))
                    timings[str(workers)] = actual['provenance']['elapsed_seconds']
                # Stock KiCad may create a .kicad_prl preferences sidecar. The
                # board, project and full rules themselves must remain identical.
                self.assertEqual(original, {p: run.sha256(p) for p in original})
                EVIDENCE.append(dict(case=name, violations=len(baseline), stock_seconds=stock_seconds,
                                     worker_seconds=timings, exact_native_records_match=True))

    def test_unpatched_binary_cannot_masquerade_as_worker(self):
        board = fixture(OPTIONS.output / "input-unpatched", "unpatched")
        output = OPTIONS.output / "reject-unpatched"
        with self.assertRaises((FileNotFoundError, RuntimeError)):
            run.execute(OPTIONS.stock, board, output, OPTIONS.config, 2, 120)
        self.assertFalse((output / "creepage.json").exists())
        self.assertEqual(json.loads((output / "failure.json").read_text())["status"], "INCOMPLETE")


def main():
    global OPTIONS
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--stock', required=True, type=Path)
    ap.add_argument('--prototype', required=True, type=Path)
    ap.add_argument('--output', required=True, type=Path)
    OPTIONS = ap.parse_args()
    OPTIONS.output = OPTIONS.output.resolve()
    OPTIONS.output.mkdir(parents=True, exist_ok=False)
    OPTIONS.config = OPTIONS.output / 'config'
    OPTIONS.config.mkdir()
    for binary in (OPTIONS.stock, OPTIONS.prototype):
        version = subprocess.check_output([str(binary), 'version'], text=True,
            env=dict(os.environ, KICAD_STOCK_DATA_HOME=str(binary.parent / 'data'))).strip()
        if version != '10.0.8':
            raise ValueError('Expected KiCad 10.0.8, got '+version)
    result = unittest.TextTestRunner(verbosity=2).run(unittest.defaultTestLoader.loadTestsFromModule(sys.modules[__name__]))
    run.write_json(OPTIONS.output / 'summary.json', dict(passed=result.wasSuccessful(), tests=result.testsRun,
                   failures=len(result.failures), errors=len(result.errors), cases=EVIDENCE,
                   equal_distance_witness_ambiguity=TIE_EVIDENCE))
    return 0 if result.wasSuccessful() else 1


if __name__ == '__main__':
    raise SystemExit(main())
