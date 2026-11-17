"""creepage check (tools/creepage6.py): solver calibration against analytic cases, rule table, and runs on boards"""
import os, sys, json, math, subprocess, pytest
import numpy as np
HERE = os.path.dirname(__file__); V6 = os.path.abspath(os.path.join(HERE, '..'))
sys.path.insert(0, os.path.join(V6, 'tools'))
import creepage6 as C
RES = 0.05; T = 2.5
PROJ_DRU = os.path.join(V6, 'proj', 'MPS_Switching_Cell.kicad_dru')
PROJ_PCB = os.path.join(V6, 'proj', 'MPS_Switching_Cell.kicad_pcb')

def run(*args, ok=(0,), timeout=1500):
    r = subprocess.run([sys.executable] + [str(a) for a in args], cwd=V6, capture_output=True, text=True, timeout=timeout)
    assert r.returncode in ok, r.stdout[-3000:] + r.stderr[-3000:]
    return r

def blank(n=600, border=5):
    board = np.ones((2, n, n), bool)
    board[:, :border, :] = board[:, -border:, :] = board[:, :, :border] = board[:, :, -border:] = False
    return board, np.zeros((2, n, n), bool), np.zeros((2, n, n), bool)

def within(value, truth):
    """the tool's claim: the true value is not below raw - 1 % - res, and the raw value is not far above the truth"""
    lo, raw = C.bounds(value, RES)
    return lo <= truth + 1e-9 and raw <= truth * (1 + C.ALLOW) + RES

# ------------------------------------------------------------------------------------------------ solver calibration
def test_plain_gap_is_the_straight_distance():
    board, A, B = blank(); A[0, 280:320, 100:140] = True; B[0, 280:320, 340:380] = True
    q = C.check_pair(board, A | B, A, B, RES, T, 11.0)
    assert within(q['min_raw'], 10.0) and abs(q['straight'] - 10.0) < 0.06
    assert len(q['sites']) == 1 and q['sites'][0]['limit'] == 11.0
    p = q['sites'][0]['path']; assert A[0, p[0][1], p[0][2]] and B[0, p[-1][1], p[-1][2]]       # traced from A to B

def test_diagonal_gap():
    board, A, B = blank(); A[0, 280:320, 100:140] = True; B[0, 420:460, 300:340] = True
    assert within(C.check_pair(board, A | B, A, B, RES, T, 11.0)['min_raw'], math.hypot(8.0, 5.0))

def test_slot_is_credited_and_the_path_runs_round_its_end():
    board, A, B = blank(); A[0, 280:320, 100:140] = True; B[0, 280:320, 340:380] = True
    board[:, 200:400, 230:250] = False                    # 1 mm x 10 mm slot across the straight line
    q = C.check_pair(board, A | B, A, B, RES, T, 11.0)
    truth = 2 * math.hypot(4.5, 4.0) + 1.0                # corner of A -> slot end -> across its width -> corner of B
    assert within(q['min_raw'], truth) and q['min_raw'] > 12.9 and not q['sites']               # 13.04 mm: passes 11 mm

def test_path_just_over_the_limit_is_listed_for_watching_as_a_pass():
    board, A, B = blank(); A[0, 280:320, 100:140] = True; B[0, 280:320, 366:400] = True          # 11.3 mm gap
    q = C.check_pair(board, A | B, A, B, RES, T, 11.0)
    assert len(q['sites']) == 1 and C.verdict(q['sites'][0]['raw'], 11.0, RES) == 'PASS'
    B[:] = False; B[0, 280:320, 380:400] = True                                                   # 12 mm: not listed
    assert not C.check_pair(board, A | B, A, B, RES, T, 11.0)['sites']

def test_path_over_the_board_edge_to_the_other_face():
    board, A, B = blank(); A[0, 10:30, 100:140] = True; B[1, 10:30, 100:140] = True
    q = C.check_pair(board, A | B, A, B, RES, T, 11.0)
    assert within(q['min_raw'], 0.25 + T + 0.25)          # 0.25 mm to the edge, down the 2.5 mm wall, 0.25 mm back
    assert {p[0] for p in q['sites'][0]['path']} == {0, 1, 2}

def test_unplated_hole_wall_is_a_path_between_faces():
    board, A, B = blank(); board[:, 290:310, 290:310] = False
    A[0, 280:320, 250:270] = True; B[1, 280:320, 330:350] = True
    q = C.check_pair(board, A | B, A, B, RES, T, 11.0)
    assert 1.0 + T < q['min_raw'] < 1.0 + T + 3.5         # to the hole, through it, and on: far less than round the outside

def test_floating_copper_bridges_but_target_copper_does_not():
    board, A, B = blank(); A[0, 280:320, 100:140] = True; B[0, 280:320, 340:380] = True
    cu = A | B; cu[0, 280:320, 200:280] = True            # 4 mm of other copper in the 10 mm gap
    assert within(C.check_pair(board, cu, A, B, RES, T, 11.0)['min_raw'], 6.0)
    B2 = B.copy(); B2[0, 280:320, 200:280] = True         # same copper, now part of the target group: nearest target at 3 mm
    q = C.check_pair(board, A | B2, A, B2, RES, T, 11.0)
    assert within(q['min_raw'], 3.0)
    far = [s for s in q['sites'] if s['end'][2] >= 340]   # the far target is judged on its own: 10 mm, not 3 + 3
    assert far and within(far[0]['raw'], 10.0)

def test_limit_map_gives_the_package_pin_limit_inside_the_courtyard():
    board, A, B = blank(); A[0, 280:320, 100:140] = True; B[0, 280:320, 280:320] = True          # 7 mm gap
    lm = np.full(board.shape, 11.0); lm[:, 250:350, 250:350] = 6.5
    q = C.check_pair(board, A | B, A, B, RES, T, 11.0, lm)
    assert q['min_limit'] == 6.5 and within(q['by_limit'][6.5][0], 7.0)
    assert [(s['limit'], C.verdict(s['raw'], s['limit'], RES)) for s in q['sites']] == [(6.5, 'PASS')]      # listed (within 0.5 mm), passing
    q = C.check_pair(board, A | B, A, B, RES, T, 11.0)
    assert q['sites'] and q['sites'][0]['limit'] == 11.0 and C.verdict(q['sites'][0]['raw'], 11.0, RES) == 'FAIL'

def test_nothing_to_check():
    board, A, B = blank(200)
    assert C.check_pair(board, A, A, B, RES, T, 11.0)['at'] is None
    board2, A2, B2 = blank(900); A2[0, 20:30, 20:30] = True; B2[0, 850:860, 850:860] = True
    q = C.check_pair(board2, A2 | B2, A2, B2, RES, T, 11.0)
    assert q['at'] is None and q['straight'] > 40 and not q['sites']
    assert not np.isfinite(C.geodesic(board, A, np.zeros_like(A), RES, T, 5.0)).any()
    off = np.zeros_like(A); off[0, 0:3, 0:3] = True       # a source that is not on the board at all
    assert not np.isfinite(C.geodesic(board, off, off, RES, T, 5.0)).any()

def test_bounds_and_verdict():
    lo, raw = C.bounds(11.0, 0.05); assert raw == 11.0 and abs(lo - (11.0 * 0.99 - 0.05)) < 1e-12
    assert C.bounds(0.01, 0.05)[0] == 0.0
    assert C.verdict(11.3, 11.0, 0.05) == 'PASS' and C.verdict(11.05, 11.0, 0.05) == 'MARGINAL' and C.verdict(10.9, 11.0, 0.05) == 'FAIL'

def test_window_grows_only_on_the_touched_sides():
    assert C.grow((10, 20, 30, 40), (1, 0, 0, 1), (100, 100), 15) == (0, 20, 30, 55)
    assert C.grow((10, 20, 30, 40), (0, 1, 1, 0), (25, 100), 15) == (10, 25, 15, 40)

def test_long_floating_conductor_between_the_groups_cannot_hide_a_path():
    board, A, B = blank(1200); A[0, 580:620, 100:140] = True; B[0, 580:620, 760:800] = True      # 31 mm apart
    cu = A | B; cu[0, 590:610, 220:680] = True                                                    # 23 mm of other copper between
    q = C.check_pair(board, cu, A, B, RES, T, 11.0)
    assert within(q['min_raw'], 4.0 + 4.0) and q['sites'] and q['straight'] > 30                  # 4 mm + 4 mm of insulation

def test_same_conductor_on_both_faces_carries_the_path_through_the_board():
    board, A, B = blank(); A[0, 280:320, 100:140] = True; B[1, 280:320, 300:340] = True           # A on top, B on the bottom
    cu = A | B; cu[:, 290:310, 200:240] = True                                                    # a plated-through pad between them
    q = C.check_pair(board, cu, A, B, RES, T, 11.0)
    assert within(q['min_raw'], 3.0 + 3.0)                # 3 mm on top to the pad, 3 mm on the bottom from it
    link = np.zeros(board.shape[1:], bool)                # same place, but two different conductors: no way through there
    q = C.check_pair(board, cu, A, B, RES, T, 11.0, link=link)
    assert q['min_raw'] > 11.0 or q['at'] is None

def test_merge_sites_keeps_the_worst_per_place_and_notes_both_faces():
    s = [dict(raw=9.0, limit=11.0, end=(0, 100, 100)), dict(raw=9.5, limit=11.0, end=(1, 101, 100)), dict(raw=10.0, limit=11.0, end=(0, 400, 400))]
    out = C.merge_sites(s, 0.05)
    assert [o['raw'] for o in out] == [9.0, 10.0] and out[0]['faces'] == {0, 1} and out[1]['faces'] == {0}

def test_traceback_stops_at_the_source():
    Tm = np.full((3, 5, 30), np.inf); Tm[0, 2, :] = np.arange(30) * 0.05
    src = np.zeros((2, 5, 30), bool); src[0, 2, :4] = True
    p = C.traceback(Tm, (0, 2, 20), src); assert p[0] == (0, 2, 3) and p[-1] == (0, 2, 20)
    assert C.traceback(Tm, (0, 2, 20))[0] == (0, 2, 0)

# ------------------------------------------------------------------------------------------------ rule table
def test_net_groups():
    fl = C.RULES[0]; hv = C.RULES[1]; dr = C.RULES[2]; hg = C.RULES[3]; fd = C.RULES[4]
    assert fl['a']('/MOSFET_1_SOURCE') and fl['a']('ISOLATED_DC_OUT_5V_1') and fl['a']('/MOSFET_103_GATE') and fl['a']('Net-(C119-Pad2)')
    assert fl['b']('3_3V') and fl['b']('GND') and not fl['b']('') and not fl['b']('/MOSFET_1_DRAIN') and not fl['b']('/HV_GND')
    assert not fl['b']('unconnected-(PS1-Pad6)') and not fl['b']('/MOSFET_2_SOURCE')
    assert hv['a']('/MOSFET_101_DRAIN') and hv['a']('/HV_GND') and hv['a']('/RAIL_MOSFET_1_DRAIN') and not hv['a']('GND')
    assert hv['b']('DRV1_IN_N_FLT') and not hv['b']('/MOSFET_1_SOURCE')
    assert dr['a']('/RAIL_MOSFET_2_DRAIN') and dr['b']('/MOSFET_2_SOURCE') and dr.get('per_net') and dr['exempt'] == C.PIN_RULE
    assert hg['a']('/HV_GND') and hg['b']('THERMAL_PAD')
    assert fd['a']('/MOSFET_1_SOURCE') and fd['b']('/MOSFET_2_SOURCE') and not fd['a']('/MOSFET_2_SOURCE') and fd['b']('ISOLATED_DC_OUT_GND_2')
    assert fd['a']('/MOSFET_104_GATE') and fd['b']('/MOSFET_204_GATE')

def test_every_creepage_rule_of_the_project_is_accounted_for():
    rules = C.dru_creepage_rules(open(PROJ_DRU).read())
    assert len(rules) == 7 and {n for n, _, _ in rules} <= set(C.COVERED)
    lim = {n: l for n, l, _ in rules}
    for r in C.RULES: assert lim[r['name']] == r['limit']
    assert lim[C.PIN_RULE] == C.PIN_LIMIT
    cond = {n: c for n, _, c in rules}
    assert C.exempt_refs(cond[C.PIN_RULE]) == ['C119', 'C120', 'Q101', 'Q102', 'Q103', 'Q104', 'Q201', 'Q202', 'Q203', 'Q204']
    assert C.area_names(cond[C.AREA_RULE]) == ['ISO_DOMAIN']
    # the net patterns in the tool are the ones in the rule conditions
    for pat in C.FLOAT + C.DRAIN + C.HVGND: assert "'%s'" % pat in cond['Floating domain to control side creepage']
    for pat in C.FD1 + C.FD2: assert "'%s'" % pat in cond['A90 floating domain 1 to floating domain 2 creepage']

def test_dru_parser_ignores_rules_without_creepage_and_keeps_rules_apart():
    t = ('(version 1)\n(rule "no condition"\n (constraint creepage (min 2mm)))\n'
         '(rule "a"\n (constraint clearance (min 8mm))\n (condition "A.NetName == \'x)\'"))\n'
         '(rule "b"\n (constraint creepage (min 5.5mm))\n (layer outer)\n (condition "A.insideArea(\'Z\')"))')
    assert [b[:9] for b in C.rule_blocks(t)] == ['(rule "no', '(rule "a"', '(rule "b"']
    assert C.dru_creepage_rules(t) == [('no condition', 2.0, ''), ('b', 5.5, "A.insideArea('Z')")]

# ------------------------------------------------------------------------------------------------ synthetic boards (subprocess)
DRU = '''(version 1)
(rule "HV drain to floating domain creepage"
    (constraint creepage (min 11mm))
    (condition "A.NetName == '*MOSFET_*_DRAIN'"))
(rule "TO-247PLUS-4 package pin functional creepage"
    (constraint creepage (min 6.5mm))
    (condition "A.memberOfFootprint('C119') && B.memberOfFootprint('C119')"))
%s
'''
AREA = '(rule "Isolation: floating domain to control side (rule area)"\n (constraint creepage (min 11mm))\n (condition "A.insideArea(\'ISO_DOMAIN\')"))\n(rule "Some new creepage rule"\n (constraint creepage (min 3mm))\n (condition "A.NetName == \'x\'"))'

def make(tmp_path, variant, dru_extra=''):
    pcb = tmp_path / ('%s.kicad_pcb' % variant)
    run(os.path.join(HERE, 'mkboard.py'), pcb, variant)
    (tmp_path / ('%s.kicad_dru' % variant)).write_text(DRU % dru_extra)
    return pcb

def rows(outdir):
    return {r['rule']: r for r in json.load(open(os.path.join(outdir, 'creepage_report.json')))['rules']}

def test_board_with_a_short_gap_fails_and_is_pictured(tmp_path):
    pcb = make(tmp_path, 'gap'); out = tmp_path / 'o'
    r = run(os.path.join(V6, 'tools', 'creepage6.py'), pcb, out, '--no-rails', ok=(1,))
    assert 'ATTENTION' in r.stdout
    d = rows(out)['HV drain to floating domain creepage']
    assert d['verdict'] == 'FAIL' and abs(d['min_raw_mm'] - 7.0) < 0.15 and d['min_lower_mm'] <= 7.0
    s = d['sites'][0]
    assert s['a_net'] == '/MOSFET_1_DRAIN' and s['b_net'] == '/MOSFET_1_SOURCE' and s['both_faces'] and s['verdict'] == 'FAIL'
    assert abs(s['a_at'][0] - 11.0) < 0.2 and abs(s['b_at'][0] - 18.0) < 0.2
    assert os.path.getsize(out / 'creepage_site_01.png') > 5000
    md = open(out / 'creepage_report.md').read()
    assert 'Sites under the limit or within' in md and '**FAIL**' in md and 'Drain-rail tabs: not included' in md

def test_board_with_a_slot_between_passes(tmp_path):
    pcb = make(tmp_path, 'slot'); out = tmp_path / 'o'
    r = run(os.path.join(V6, 'tools', 'creepage6.py'), pcb, out, '--no-rails', '--res', '0.1')
    assert 'creepage: PASS' in r.stdout
    d = rows(out)['HV drain to floating domain creepage']
    assert d['verdict'] == 'PASS' and 'sites' in d and not d['sites'] and abs(d['straight_mm'] - 7.0) < 0.25
    assert 'No site is under its limit or within' in open(out / 'creepage_report.md').read()

def test_place_that_spans_two_limits_is_judged_under_each_of_them():
    """one piece of target copper, partly inside a package courtyard (6.5 mm) and partly outside (11 mm): the nearer,
    passing part inside the courtyard must not stand in for the failing part beside it"""
    board, A, B = blank(); A[0, 280:320, 100:140] = True
    B[0, 280:320, 280:320] = True                       # one piece of copper, 7.0 ... 9.0 mm from A
    lm = np.full(board.shape, 11.0); lm[:, 250:350, 250:282] = 6.5      # courtyard edge 0.1 mm into it: 7.0 mm passes at 6.5,
    #                                                                     7.1 mm right beside it fails at 11 (touching cells)
    q = C.check_pair(board, A | B, A, B, RES, T, 11.0, lm)
    got = sorted((s['limit'], C.verdict(s['raw'], s['limit'], RES)) for s in q['sites'])
    assert got == [(6.5, 'PASS'), (11.0, 'FAIL')]
    far = next(s for s in q['sites'] if s['limit'] == 11.0)
    assert within(far['raw'], 7.1) and q['min_limit'] == 11.0 and within(q['min_raw'], 7.1)     # the worst margin leads
    assert C.worst(['PASS', 'MARGINAL']) == 'MARGINAL' and C.worst(['MARGINAL', 'FAIL']) == 'FAIL' and C.worst([]) == 'PASS'

def test_limit_changed_in_the_rules_file_is_not_checked_against_the_old_value(tmp_path):
    rules = C.dru_creepage_rules(open(PROJ_DRU).read())
    assert C.limit_mismatches(rules) == {} and C.limit_mismatches([]) == {}
    changed = [(n, 12.0 if n == 'HV drain to floating domain creepage' else (7.0 if n == C.PIN_RULE else l), c) for n, l, c in rules]
    assert C.limit_mismatches(changed + [('Some new creepage rule', 3.0, '')]) == {
        'HV drain to floating domain creepage': (12.0, 11.0), C.PIN_RULE: (7.0, C.PIN_LIMIT)}
    # end to end: the slot board passes with the project limits, and is NOT CHECKED once the rules file asks for more
    import re
    pcb = make(tmp_path, 'slot'); dru = tmp_path / 'slot.kicad_dru'; out = tmp_path / 'o'
    text, n = re.subn(r'(rule "HV drain to floating domain creepage".*?\(min )11mm', r'\g<1>12mm', dru.read_text(), count=1, flags=re.S)
    assert n == 1; dru.write_text(text)
    r = run(os.path.join(V6, 'tools', 'creepage6.py'), pcb, out, '--no-rails', ok=(1,))
    row = rows(out)['HV drain to floating domain creepage']
    assert row['verdict'] == 'NOT CHECKED' and 'asks for 12 mm but creepage6.py checks 11 mm' in row['note']
    assert 'creepage: ATTENTION' in r.stdout

def test_package_pin_limit_rule_area_and_unknown_rule(tmp_path):
    pcb = make(tmp_path, 'pin', AREA); out = tmp_path / 'o'
    run(os.path.join(V6, 'tools', 'creepage6.py'), pcb, out, '--no-rails', ok=(1,))
    d = rows(out)
    pin = d[C.PIN_RULE]; gen = d['HV drain to floating domain creepage']
    assert pin['verdict'] == 'PASS' and abs(pin['min_raw_mm'] - 7.0) < 0.15          # 7 mm inside the C119 courtyard: 6.5 mm applies
    assert gen['verdict'] == 'FAIL' and abs(gen['min_raw_mm'] - 8.0) < 0.15 and gen['applies_limit'] == 11.0
    assert [s['b_net'] for s in gen['sites']] == ['/MOSFET_1_SOURCE']
    assert d[C.AREA_RULE]['verdict'] == 'NOT CHECKED' and d['Some new creepage rule']['verdict'] == 'NOT CHECKED'
    md = open(out / 'creepage_report.md').read()
    assert 'Fitted terminal bodies on the board: J9.' in md                           # J8 is not fitted: no body
    # windowed run without a rules file: no package-pin exemption, so the snubber pad is judged at 11 mm
    out2 = tmp_path / 'o2'
    run(os.path.join(V6, 'tools', 'creepage6.py'), pcb, out2, '--no-rails', '--window', '0,5,30,35', '--dru', tmp_path / 'none.dru', ok=(1,))
    g2 = rows(out2)['HV drain to floating domain creepage']
    assert g2['verdict'] == 'FAIL' and abs(g2['min_raw_mm'] - 7.0) < 0.15 and C.PIN_RULE not in rows(out2)

def test_terminal_body_counts_as_copper(tmp_path):
    pcb = make(tmp_path, 'pin')
    code = ("import sys; sys.path.insert(0, %r); import creepage6 as C; m = C.load(%r, 0.1, rails=False); "
            "i = m.nets.index('/MOSFET_1_SOURCE'); y = int(12 / 0.1) + 10; "
            "print(int(m.net[0, y, int(37.5 / 0.1) + 10] == i), int(m.net[0, y, int(52.5 / 0.1) + 10] == i), int(m.net[1, y, int(37.5 / 0.1) + 10] == i), "
            "int(m.board[0, int(31 / 0.1), int(41 / 0.1)]), m.bodies, m.areas, m.thick)" % (os.path.join(V6, 'tools'), str(pcb)))
    out = subprocess.run([sys.executable, '-c', code], capture_output=True, text=True).stdout.strip().splitlines()[-1]
    assert out.startswith("1 1 0 0 [('J9', '/MOSFET_1_SOURCE')] ['ISO_DOMAIN'] 2.5"), out   # 16 mm body on the top face only; hole is air

# ------------------------------------------------------------------------------------------------ the v6 board
need = pytest.mark.skipif(not os.path.exists(PROJ_PCB), reason='project board missing')

@need
def test_v6_terminal_area_passes_with_rails(tmp_path):
    out = tmp_path / 'o'
    r = run(os.path.join(V6, 'tools', 'creepage6.py'), PROJ_PCB, out, '--window', '165,40,265,95')
    d = rows(out)
    assert all(v['verdict'] in ('PASS', 'N/A') for v in d.values()), {k: v['verdict'] for k, v in d.items()}
    md = open(out / 'creepage_report.md').read()
    assert 'Fitted terminal bodies on the board: J9, J10.' in md and 'Drain-rail tabs: included' in md

@need
def test_v6_released_report_is_clean_and_current():
    p = os.path.join(V6, 'proj', 'production', 'docs', 'creepage_report.json')
    d = json.load(open(p))
    assert d['res'] == 0.05 and d['thickness'] == 2.5
    assert {r['rule']: r['verdict'] for r in d['rules']} == {
        'Floating domain to control side creepage': 'PASS', 'HV drain to control side creepage': 'PASS',
        'HV drain to floating domain creepage': 'PASS', 'Floating domain to heatsink HV_GND creepage': 'PASS',
        'A90 floating domain 1 to floating domain 2 creepage': 'PASS', C.AREA_RULE: 'N/A', C.PIN_RULE: 'PASS'}
    gen = [r for r in d['rules'] if r['rule'] == 'HV drain to floating domain creepage'][0]
    assert gen['min_lower_mm'] >= 11.3                                    # 11.1 before the drain planes were cut down to islands
    assert os.path.getmtime(p) >= os.path.getmtime(PROJ_PCB) - 1          # report was made from the board that ships
