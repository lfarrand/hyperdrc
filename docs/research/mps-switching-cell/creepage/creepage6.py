"""Creepage check for the v6 board (outer layers), independent of KiCad's creepage engine (which runs out of memory here).

Method
  * both outer copper layers are rasterised (pads, tracks, vias, FILLED ZONES, copper graphics, the brass bodies of the
    fitted press-fit terminals, and the drain-rail tabs on the bottom side) together with the board body (outline, slots,
    unplated holes)
  * creepage = shortest path over insulating surface: along the top or bottom face, and over any board edge / slot wall /
    unplated-hole wall from one face to the other (board thickness).  Air cannot be crossed (slots ARE credited, and a
    path may run round a slot end).  Any other copper on the way counts as zero length (floating metal bridges).
  * a conductor that is on both faces (plated hole, via, two-sided plane) lets the path change face at no cost
  * the shortest path is found by fast marching (scikit-fmm) on a 3-level grid: top face, edge walls / through-connections,
    bottom face; the search window grows until the wave front (limit + 4 mm) no longer reaches its edge
  * rule pairs and limits follow the A93 creepage rules in the project .kicad_dru (see RULES); unlike those rules,
    zone fills are included

Accuracy: raster `res` (default 0.05 mm) plus a 1 % solver allowance (calibrated against analytic cases in the tests).
Each result carries a raw value and a lower bound (raw - 1 % - res); PASS needs the lower bound >= limit, FAIL means even
the raw value is short, MARGINAL is in between.

Not covered: other component bodies and leads above the board, solder-mask or coating credit, inner layers (no creepage there).

usage: creepage6.py board.kicad_pcb outdir [--res 0.05] [--window x0,y0,x1,y1] [--no-rails] [--dru file.kicad_dru]
"""
import sys, re, json, math, fnmatch, os
import numpy as np
from scipy import ndimage

# ------------------------------------------------------------------------------------------------ rule table (A93 dru91_full)
FLOAT = ['ISOLATED_DC_OUT_*', 'MURATA_DC_OUT_*', 'GATE_DRIVER_*OUT_*', '*MOSFET_*_GATE', '*MOSFET_*SOURCE', '*KELVIN_SENSE*',
         'Net-(C119-Pad2)', 'Net-(C120-Pad2)', '*IC20-SET*', 'THERMAL_PAD']
DRAIN = ['*MOSFET_*_DRAIN']
HVGND = ['*HV_GND']
UNCON = ['unconnected-*']
FD1 = ['ISOLATED_DC_OUT_*_1', 'MURATA_DC_OUT_*_1', 'GATE_DRIVER_1_*', '*MOSFET_1*_GATE', '*MOSFET_1_SOURCE', '*Q10?-KELVIN*',
       'Net-(C119-Pad2)', '*IC20-SET*']
FD2 = ['ISOLATED_DC_OUT_*_2', 'MURATA_DC_OUT_*_2', 'GATE_DRIVER_2_*', '*MOSFET_2*_GATE', '*MOSFET_2_SOURCE', '*Q20?-KELVIN*',
       'Net-(C120-Pad2)', '*IC25-SET*']
HV_CLASS = ['*DRAIN*', '/HV_GND']                   # project net class "HV": pattern *DRAIN* + assignment /HV_GND
PIN_RULE = 'TO-247PLUS-4 package pin functional creepage'
AREA_RULE = 'Isolation: floating domain to control side (rule area)'


def match(net, pats):
    return any(fnmatch.fnmatchcase(net, p) for p in pats)


RULES = [
    dict(name='Floating domain to control side creepage', limit=11.0,
         a=lambda n: match(n, FLOAT), b=lambda n: bool(n) and not match(n, FLOAT + DRAIN + HVGND + UNCON)),
    dict(name='HV drain to control side creepage', limit=11.0,
         a=lambda n: match(n, HV_CLASS), b=lambda n: bool(n) and not match(n, HV_CLASS + FLOAT + HVGND + UNCON)),
    dict(name='HV drain to floating domain creepage', limit=11.0, per_net=True, exempt=PIN_RULE,
         a=lambda n: match(n, DRAIN), b=lambda n: match(n, FLOAT)),
    dict(name='Floating domain to heatsink HV_GND creepage', limit=11.0,
         a=lambda n: match(n, HVGND), b=lambda n: match(n, FLOAT)),
    dict(name='A90 floating domain 1 to floating domain 2 creepage', limit=11.0,
         a=lambda n: match(n, FD1), b=lambda n: match(n, FD2)),
]
BODIES = {'Wurth_7461090': (16.0, 16.0)}             # fitted terminal blocks: brass body on the top face, at pad potential
PIN_LIMIT = 6.5                                     # PIN_RULE: inside the courtyard of the drain net's own device / snubber
COVERED = [r['name'] for r in RULES] + [PIN_RULE, AREA_RULE]


def rule_blocks(text):
    """the (rule ...) blocks of a .kicad_dru text, split by balanced parentheses (quotes respected)"""
    out = []; i = 0
    while True:
        i = text.find('(rule ', i)
        if i < 0: return out
        depth = 0; q = False; j = i
        while j < len(text):
            c = text[j]
            if c == '"' and text[j - 1] != '\\': q = not q
            elif not q and c == '(': depth += 1
            elif not q and c == ')':
                depth -= 1
                if depth == 0: break
            j += 1
        out.append(text[i:j + 1]); i = j + 1


def dru_creepage_rules(text):
    """[(name, min_mm, condition)] of every rule with a creepage constraint in a .kicad_dru text"""
    out = []
    for blk in rule_blocks(text):
        name = re.match(r'\(rule\s+"([^"]+)"', blk)
        c = re.search(r'\(constraint\s+creepage\s+\(min\s+([\d.]+)\s*mm\)\)', blk)
        cond = re.search(r'\(condition\s+"(.*)"\)', blk, re.S)
        if name and c: out.append((name.group(1), float(c.group(1)), cond.group(1) if cond else ''))
    return out


def exempt_refs(cond):
    """footprints named in memberOfFootprint('X') of the package-pin rule"""
    return sorted(set(re.findall(r"memberOfFootprint\('([^']+)'\)", cond)))


def area_names(cond):
    return sorted(set(re.findall(r"insideArea\('([^']+)'\)", cond)))


# ------------------------------------------------------------------------------------------------ geodesic core (pure numpy)
REACH = 4.0                                         # paths are followed this far beyond the limit (mm), to report the margin
WATCH = 0.5                                         # also list (as PASS) places whose lower bound is within this of the limit
ALLOW = 0.01                                        # numerical allowance of the fast-marching solver (calibrated in the tests)


def geodesic(board, copper, src, res, thick, limit, plain=None, link=None):
    """board, copper, src: bool arrays (2, h, w) = (top, bottom).  Returns the insulating path length (mm) from the src
    cells to every cell as an array (3, h, w), level 1 = edge walls and through-connections; inf where unreachable or
    farther than `limit`.  Fast marching (scikit-fmm, 2nd order) on the three-level grid.
      copper : 1000 x faster than insulation (zero length), except copper in `plain` (the target group: it must not
               carry the path on to other targets)
      link   : bool (h, w), places where the SAME conductor is on both faces (plated holes, vias, a net with copper on
               both sides): the path may change face there at no cost.  Default: wherever both faces carry copper."""
    import skfmm
    h, w = board.shape[1:]
    solid = board[0] | board[1]; air = ~solid
    wall = solid & (np.roll(air, 1, 0) | np.roll(air, -1, 0) | np.roll(air, 1, 1) | np.roll(air, -1, 1))
    wall[0, :] = wall[-1, :] = wall[:, 0] = wall[:, -1] = False
    if not src.any():
        return np.full((3, h, w), np.inf)
    cu = copper if plain is None else copper & ~plain
    thru = (cu[0] & cu[1]) if link is None else (link & cu[0] & cu[1])
    passable = np.stack([board[0], wall | thru, board[1]])
    speed = np.ones((3, h, w))
    speed[0][cu[0]] = 1e3; speed[2][cu[1]] = 1e3; speed[1][thru] = 1e3
    phi = np.ones((3, h, w)); phi[0][src[0] & board[0]] = -1; phi[2][src[1] & board[1]] = -1
    if not (phi < 0).any():
        return np.full((3, h, w), np.inf)
    T = skfmm.travel_time(np.ma.MaskedArray(phi, ~passable), speed, dx=[thick / 2.0, res, res], order=2, narrow=limit)
    return np.ma.filled(T, np.inf)


def traceback(T, end, src=None, maxsteps=200000):
    """steepest-descent path through the travel-time field from `end` (z, y, x) back to a source (stops on entering `src`,
    a bool (2, h, w) mask)"""
    path = [tuple(int(v) for v in end)]; z, y, x = path[0]
    nb = [(0, a, b) for a in (-1, 0, 1) for b in (-1, 0, 1) if a or b] + [(1, 0, 0), (-1, 0, 0)]
    for _ in range(maxsteps):
        best = None; cur = T[z, y, x]
        for dz, dy, dx in nb:
            q = (z + dz, y + dy, x + dx)
            if 0 <= q[0] < 3 and 0 <= q[1] < T.shape[1] and 0 <= q[2] < T.shape[2] and T[q] < cur and (best is None or T[q] < T[best]):
                best = q
        if best is None: break
        z, y, x = best; path.append(best)
        if src is not None and z != 1 and src[z // 2, y, x]: break
    return path[::-1]


def bounds(raw, res):
    """(lower bound, raw): the true creepage is not below `lower`"""
    return max(0.0, raw * (1 - ALLOW) - res), raw


def worst(verdicts):
    return 'FAIL' if 'FAIL' in verdicts else ('MARGINAL' if 'MARGINAL' in verdicts else 'PASS')


def verdict(raw, limit, res):
    lo, _ = bounds(raw, res)
    return 'PASS' if lo >= limit else ('FAIL' if raw < limit else 'MARGINAL')


def grow(win, touched, shape, step):
    """enlarge the window (y0, y1, x0, x1) by `step` cells on every side in `touched` (top, bottom, left, right)"""
    y0, y1, x0, x1 = win; h, w = shape
    return (max(0, y0 - step) if touched[0] else y0, min(h, y1 + step) if touched[1] else y1,
            max(0, x0 - step) if touched[2] else x0, min(w, x1 + step) if touched[3] else x1)


def check_pair(board, copper, A, B, res, thick, limit, limit_map=None, link=None, dB=None):
    """A, B: bool (2, h, w).  limit_map: optional float (2, h, w) per-B-cell limit (default `limit` everywhere).
    dB: optional precomputed straight-line distance map to B (mm), reused across calls with the same B.
    The search starts in a window round A and grows it until the wave front (limit + REACH of insulation, any length of
    bridging copper) no longer reaches the window edge, so a long conductor between the groups cannot hide a path.
    Returns dict(min_raw, at, sites=[...]) where sites are B clusters whose lower bound is under their limit + WATCH."""
    h, w = board.shape[1:]
    maxlim = limit if limit_map is None else float(max(limit, limit_map.max()))
    b2 = B[0] | B[1]; a2 = A[0] | A[1]
    out = dict(min_raw=float('inf'), at=None, sites=[], straight=float('inf'), by_limit={})
    if not b2.any() or not a2.any():
        return out
    if dB is None: dB = ndimage.distance_transform_edt(~b2) * res      # straight-line distance to B (either face)
    out['straight'] = float(dB[a2].min())
    ys, xs = np.nonzero(a2); halo = int(math.ceil((maxlim + REACH + 1.0) / res))
    win = grow((int(ys.min()), int(ys.max()) + 1, int(xs.min()), int(xs.max()) + 1), (1, 1, 1, 1), (h, w), halo)
    while True:
        wy, wx = slice(win[0], win[1]), slice(win[2], win[3])
        Bw = B[:, wy, wx]
        cum = geodesic(board[:, wy, wx], copper[:, wy, wx], A[:, wy, wx], res, thick, maxlim + REACH, plain=Bw,
                       link=None if link is None else link[wy, wx])
        fin = np.isfinite(cum).any(axis=0)
        touched = (bool(fin[:2].any()) and win[0] > 0, bool(fin[-2:].any()) and win[1] < h,
                   bool(fin[:, :2].any()) and win[2] > 0, bool(fin[:, -2:].any()) and win[3] < w)
        if not any(touched): break
        win = grow(win, touched, (h, w), 2 * halo)
    y0, x0 = win[0], win[2]
    d = np.stack([np.where(Bw[0], cum[0], np.inf), np.where(Bw[1], cum[2], np.inf)])
    if not np.isfinite(d).any():
        return out
    lim = np.full(d.shape, float(limit)) if limit_map is None else limit_map[:, wy, wx]
    i = np.unravel_index(np.argmin(d - lim), d.shape)
    out.update(min_raw=float(d[i]), at=(int(i[0]), y0 + int(i[1]), x0 + int(i[2])), min_limit=float(lim[i]))
    for lv in np.unique(lim[np.isfinite(d)]):
        dl = np.where(lim == lv, d, np.inf); j = np.unravel_index(np.argmin(dl), dl.shape)
        out['by_limit'][float(lv)] = (float(dl[j]), (int(j[0]), y0 + int(j[1]), x0 + int(j[2])))
    bad = (d * (1 - ALLOW) - res) < lim + WATCH
    srcw = A[:, wy, wx]
    # one site per connected place AND per limit: a place that lies partly inside a package courtyard (lower limit) and
    # partly outside it is two sites, so a passing path under the lower limit cannot stand in for a failing one beside it
    for k, lv in ((k, lv) for k in (0, 1) for lv in np.unique(lim[k][bad[k]])):
        lab, n = ndimage.label(bad[k] & (lim[k] == lv), structure=np.ones((3, 3)))
        if not n: continue
        idx = ndimage.minimum_position(d[k], lab, range(1, n + 1))
        for q in idx:
            path = traceback(cum, (0 if k == 0 else 2, int(q[0]), int(q[1])), srcw)
            out['sites'].append(dict(raw=float(d[k][q]), limit=float(lim[k][q]), layer=k, end=(k, y0 + int(q[0]), x0 + int(q[1])),
                                     start=({0: 0, 2: 1}.get(path[0][0], 0), y0 + path[0][1], x0 + path[0][2]),
                                     path=[(p[0], y0 + p[1], x0 + p[2]) for p in path]))
    return out


def merge_sites(sites, res, radius=3.0):
    """one entry per place: keep the shortest of the sites whose end points are within `radius` mm (either face)"""
    out = []
    for s in sorted(sites, key=lambda s: s['raw'] - s['limit']):
        near = [o for o in out if math.hypot(o['end'][1] - s['end'][1], o['end'][2] - s['end'][2]) * res <= radius]
        if near:
            near[0].setdefault('faces', {near[0]['end'][0]}).add(s['end'][0])
        else:
            s['faces'] = {s['end'][0]}; out.append(s)
    return out


# ------------------------------------------------------------------------------------------------ board -> rasters (pcbnew)
class Model:
    pass


def load(path, res=0.05, rails=True, window=None):
    import pcbnew
    from PIL import Image, ImageDraw
    b = pcbnew.LoadBoard(path); mm = pcbnew.ToMM
    bb = b.GetBoardEdgesBoundingBox()
    x0, y0, x1, y1 = mm(bb.GetLeft()) - 1, mm(bb.GetTop()) - 1, mm(bb.GetRight()) + 1, mm(bb.GetBottom()) + 1
    if window: x0, y0, x1, y1 = window
    W, H = int(math.ceil((x1 - x0) / res)), int(math.ceil((y1 - y0) / res))
    P = lambda x, y: ((x - x0) / res, (y - y0) / res)
    nets = ['']; nid = {'': 0}
    def net_id(n):
        if n not in nid: nid[n] = len(nets); nets.append(n)
        return nid[n]
    NONET = -1                                           # copper without a net: bridge only
    imgs = [Image.new('I', (W, H), 0) for _ in (0, 1)]; drs = [ImageDraw.Draw(i) for i in imgs]
    LAY = (pcbnew.F_Cu, pcbnew.B_Cu)
    def pts_of(chain):
        return [P(mm(chain.CPoint(k).x), mm(chain.CPoint(k).y)) for k in range(chain.PointCount())]
    def draw_ps(ps, dr, val, outline=True):
        for i in range(ps.OutlineCount()):
            pts = pts_of(ps.Outline(i))
            if len(pts) > 2: dr.polygon(pts, fill=val, outline=val if outline else None)
            for hh in range(ps.HoleCount(i)):
                pts = pts_of(ps.Hole(i, hh))
                if len(pts) > 2: dr.polygon(pts, fill=0)
    def poly(item, layer):
        ps = pcbnew.SHAPE_POLY_SET(); item.TransformShapeToPolygon(ps, layer, 0, pcbnew.FromMM(0.005), pcbnew.ERROR_OUTSIDE); return ps
    code = lambda n: net_id(n) if n else NONET
    for z in b.Zones():                                   # zones first: tracks and pads are drawn over them
        if z.GetIsRuleArea(): continue
        for k, L in enumerate(LAY):
            if z.IsOnLayer(L): draw_ps(z.GetFilledPolysList(L), drs[k], code(z.GetNetname()))
    for t in b.GetTracks():
        for k, L in enumerate(LAY):
            if t.IsOnLayer(L): draw_ps(poly(t, L), drs[k], code(t.GetNetname()))
    for d in b.GetDrawings():
        for k, L in enumerate(LAY):
            if d.GetLayer() == L and d.GetClass() == 'PCB_SHAPE': draw_ps(poly(d, L), drs[k], NONET)
    npth = []; court = {}; fp_pads = {}; m_bodies = []
    for f in b.GetFootprints():
        ref = f.GetReference()
        for key, (bw, bh) in BODIES.items():               # metal bodies standing on the board face
            if key in f.GetFPIDAsString() and not f.IsDNP():
                n = [p.GetNetname() for p in f.Pads() if p.GetNetname()]
                cx, cy_ = mm(f.GetPosition().x), mm(f.GetPosition().y); k = 1 if f.IsFlipped() else 0
                drs[k].rectangle([P(cx - bw / 2, cy_ - bh / 2), P(cx + bw / 2, cy_ + bh / 2)], fill=code(n[0] if n else ''))
                m_bodies.append((ref, n[0] if n else ''))
        for g in f.GraphicalItems():
            for k, L in enumerate(LAY):
                if g.GetLayer() == L and g.GetClass() == 'PCB_SHAPE': draw_ps(poly(g, L), drs[k], NONET)
        for p in f.Pads():
            bare = p.GetAttribute() == pcbnew.PAD_ATTRIB_NPTH and p.GetSize().x <= p.GetDrillSize().x + 1000      # hole only, no land
            for k, L in enumerate(LAY):
                if p.IsOnLayer(L) and not bare: draw_ps(poly(p, L), drs[k], code(p.GetNetname()))
            if p.GetAttribute() == pcbnew.PAD_ATTRIB_NPTH and p.GetDrillSize().x > 0:
                s = p.GetEffectiveHoleShape(); sg = s.GetSeg()
                npth.append((mm(sg.A.x), mm(sg.A.y), mm(sg.B.x), mm(sg.B.y), mm(s.GetWidth())))
            fp_pads.setdefault(ref, set()).add(p.GetNetname())
        cy = pcbnew.SHAPE_POLY_SET()
        for L in (pcbnew.F_CrtYd, pcbnew.B_CrtYd):
            c = f.GetCourtyard(L)
            if c.OutlineCount(): cy.Append(c)
        court[ref] = [[(mm(cy.Outline(i).CPoint(k).x), mm(cy.Outline(i).CPoint(k).y)) for k in range(cy.Outline(i).PointCount())]
                      for i in range(cy.OutlineCount())]
    m = Model(); m.res = res; m.origin = (x0, y0); m.shape = (H, W)
    if rails:                                             # drain-rail tabs lie on the bottom face of the drain teeth
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import rail6
        for bank in (1, 2):
            g = rail6.geometry(bank); v = net_id('/RAIL_MOSFET_%d_DRAIN' % bank)
            for (ax0, ay0, ax1, ay1) in g['add']:
                if ay1 > rail6.EDGE_Y:
                    drs[1].rectangle([P(ax0, max(ay0, rail6.EDGE_Y)), P(ax1, ay1)], fill=v)
    # board body: outline minus cut-outs minus unplated holes (air is drawn slightly small = conservative)
    bimg = Image.new('L', (W, H), 0); bd = ImageDraw.Draw(bimg)
    ps = pcbnew.SHAPE_POLY_SET(); b.GetBoardPolygonOutlines(ps, True)
    draw_ps(ps, bd, 1)
    for (ax, ay, bx, by, wd) in npth:
        r = max(wd / 2 - res / 2, res) / res
        (pax, pay), (pbx, pby) = P(ax, ay), P(bx, by)
        if (pax, pay) != (pbx, pby): bd.line([(pax, pay), (pbx, pby)], fill=0, width=int(2 * r))
        for (cx, cy_) in ((pax, pay), (pbx, pby)): bd.ellipse([cx - r, cy_ - r, cx + r, cy_ + r], fill=0)
    board = np.array(bimg, bool)
    net = np.stack([np.array(i, np.int32) for i in imgs])
    m.net = net; m.nets = nets; m.board = np.stack([board, board]); m.copper = (net != 0) & m.board
    m.court = court; m.fp_nets = fp_pads; m.bodies = m_bodies
    m.link = (net[0] == net[1]) & (net[0] != 0) & board     # same conductor on both faces (plated holes, vias, two-sided nets)
    m.thick = mm(b.GetDesignSettings().GetBoardThickness())
    m.areas = sorted(set(z.GetZoneName() for z in b.Zones() if z.GetIsRuleArea()))
    return m


def court_mask(m, refs):
    from PIL import Image, ImageDraw
    H, W = m.shape; img = Image.new('L', (W, H), 0); d = ImageDraw.Draw(img); x0, y0 = m.origin
    for r in refs:
        for pts in m.court.get(r, []):
            if len(pts) > 2: d.polygon([((x - x0) / m.res, (y - y0) / m.res) for x, y in pts], fill=1, outline=1)
    return np.array(img, bool)


def mm_of(m, idx):
    return (round(m.origin[0] + (idx[2] + 0.5) * m.res, 2), round(m.origin[1] + (idx[1] + 0.5) * m.res, 2))


def limit_mismatches(drules):
    """{rule name: (limit in the rules file, limit this tool applies)} for every known rule whose limit in the project
    rules file differs from the tool's own table. The tool checks against its table, so such a rule is NOT checked
    against what the project now asks for."""
    mine = {r['name']: r['limit'] for r in RULES}; mine[PIN_RULE] = PIN_LIMIT
    return {n: (lim, mine[n]) for n, lim, _ in drules if n in mine and abs(lim - mine[n]) > 1e-9}


def run(m, dru_text=None, log=print):
    """apply RULES to a loaded model; returns a list of result dicts (one per rule, plus bookkeeping rows)"""
    ex_refs = []; out = []
    drules = dru_creepage_rules(dru_text) if dru_text else []
    for name, lim, cond in drules:
        if name == PIN_RULE: ex_refs = exempt_refs(cond)
    lut = lambda f: np.array([bool(f(n)) for n in m.nets])
    def groups(f):
        l = lut(f); g = np.zeros(m.net.shape, bool); pos = m.net > 0; g[pos] = l[m.net[pos]]; return g & m.board
    for r in RULES:
        A, B = groups(r['a']), groups(r['b'])
        dB = ndimage.distance_transform_edt(~(B[0] | B[1])) * m.res if B.any() else None
        runs = []
        if r.get('per_net'):
            for i, n in enumerate(m.nets):
                if i and r['a'](n) and (m.net == i).any():
                    refs = [x for x in ex_refs if n in m.fp_nets.get(x, ())]
                    lm = None
                    if refs:
                        cm = court_mask(m, refs); lm = np.where(np.stack([cm, cm]), PIN_LIMIT, r['limit']).astype(float)
                    runs.append((n, (m.net == i) & m.board, lm, refs))
        else:
            runs.append((None, A, None, []))
        best = dict(min_raw=float('inf'), at=None, straight=float('inf')); sites = []; bylim = {}
        for n, a, lm, refs in runs:
            q = check_pair(m.board, m.copper, a, B, m.res, m.thick, r['limit'], lm, link=m.link, dB=dB)
            for s in q['sites']: s['a_net'] = n
            sites += q['sites']; best['straight'] = min(best['straight'], q['straight'])
            for lv, v in q['by_limit'].items():
                if v[0] < bylim.get(lv, (np.inf,))[0]: bylim[lv] = v
            margin = q['min_raw'] - q.get('min_limit', r['limit'])
            if q['at'] is not None and margin < best.get('margin', float('inf')):
                best.update(min_raw=q['min_raw'], at=q['at'], margin=margin, limit=q.get('min_limit', r['limit']))
        sites = merge_sites(sites, m.res)
        row = dict(rule=r['name'], limit=r['limit'], straight_mm=round(best['straight'], 2) if math.isfinite(best['straight']) else None)
        if best['at'] is None:
            row.update(verdict='PASS', note='no path shorter than %.0f mm (limit + %.0f mm search reach)' % (r['limit'] + REACH, REACH))
        else:
            lo, raw = bounds(best['min_raw'], m.res)
            row.update(min_raw_mm=round(raw, 2), min_lower_mm=round(lo, 2), applies_limit=best['limit'],
                       at=mm_of(m, best['at']), face='top' if best['at'][0] == 0 else 'bottom')
            vs = [verdict(s['raw'], s['limit'], m.res) for s in sites] + [verdict(best['min_raw'], best['limit'], m.res)]
            row['verdict'] = worst(vs)                          # the smallest margin counts even if no site was listed for it
        row['sites'] = []; row['_bylim'] = bylim
        for s in sites:
            lo, raw = bounds(s['raw'], m.res)
            na = m.nets[m.net[s['start'][0], s['start'][1], s['start'][2]]] if m.net[s['start'][0], s['start'][1], s['start'][2]] > 0 else s.get('a_net')
            nb = m.nets[m.net[s['end']]] if m.net[s['end']] > 0 else ''
            faces = sorted(set('top' if p[0] == 0 else ('edge' if p[0] == 1 else 'bottom') for p in s['path']))
            row['sites'].append(dict(raw_mm=round(raw, 2), lower_mm=round(lo, 2), limit=s['limit'], verdict=verdict(s['raw'], s['limit'], m.res),
                                     a_net=na, b_net=nb, a_at=mm_of(m, (0,) + tuple(s['start'][1:])), b_at=mm_of(m, s['end']),
                                     over=faces, both_faces=len(s.get('faces', ())) > 1, _path=s['path']))
        log('%-58s %-8s min %s (lower %s) limit %s, %d listed site(s)' % (r['name'][:58], row['verdict'], row.get('min_raw_mm'), row.get('min_lower_mm'),
                                                                   row.get('applies_limit', r['limit']), len(row['sites'])))
        out.append(row)
    # bookkeeping: every creepage rule of the .kicad_dru must be accounted for
    for name, lim, cond in drules:
        if name == AREA_RULE:
            present = [a for a in area_names(cond) if a in m.areas]
            out.append(dict(rule=name, limit=lim, verdict='NOT CHECKED' if present else 'N/A', sites=[],
                            note=('rule area %s exists: not implemented' % present) if present
                            else 'the rule area %s is not on this board; the pair is covered by the net-based rules' % area_names(cond)))
        elif name == PIN_RULE:
            row = dict(rule=name, limit=lim, sites=[], note='applied as the %.1f mm limit to floating-domain copper inside the courtyard of the drain net\'s own part (%s); everything outside those courtyards is held to the full limit' % (PIN_LIMIT, ', '.join(ex_refs)))
            src = [r for r in out if r.get('_bylim') is not None and PIN_LIMIT in r['_bylim']]
            if src:
                raw, at = src[0]['_bylim'][PIN_LIMIT]; lo, _ = bounds(raw, m.res)
                row.update(min_raw_mm=round(raw, 2), min_lower_mm=round(lo, 2), at=mm_of(m, at), face='top' if at[0] == 0 else 'bottom',
                           verdict=verdict(raw, lim, m.res))
                row['sites'] = [s for s in src[0]['sites'] if s['limit'] == PIN_LIMIT]
                src[0]['sites'] = [s for s in src[0]['sites'] if s['limit'] != PIN_LIMIT]
                gen = src[0]['_bylim'].get(src[0]['limit'])
                if gen:
                    lo, _ = bounds(gen[0], m.res)
                    src[0].update(min_raw_mm=round(gen[0], 2), min_lower_mm=round(lo, 2), at=mm_of(m, gen[1]), face='top' if gen[1][0] == 0 else 'bottom',
                                  applies_limit=src[0]['limit'])
                else:
                    for k in ('min_raw_mm', 'min_lower_mm', 'at', 'face', 'applies_limit'): src[0].pop(k, None)
                    src[0]['note'] = 'no path shorter than %.0f mm outside the package-pin courtyards' % (src[0]['limit'] + REACH)
                for r2, own in ((row, verdict(raw, lim, m.res)), (src[0], verdict(gen[0], src[0]['limit'], m.res) if gen else 'PASS')):
                    r2['verdict'] = worst([s['verdict'] for s in r2['sites']] + [own])     # own: the rule's smallest distance
            else:
                row['verdict'] = 'PASS'; row['note'] += '; no path shorter than %.0f mm there' % (PIN_LIMIT + REACH)
            out.append(row)
        elif name not in COVERED:
            out.append(dict(rule=name, limit=lim, verdict='NOT CHECKED', sites=[], note='rule not known to creepage6.py'))
    # fail closed: a limit changed in the rules file but not in this tool means the rule was checked against the old value
    for name, (theirs, mine) in limit_mismatches(drules).items():
        for row in out:
            if row['rule'] == name:
                row['verdict'] = 'NOT CHECKED'
                row['note'] = ('the rules file asks for %g mm but creepage6.py checks %g mm: update the tool\'s table; ' % (theirs, mine)
                               + row.get('note', '')).rstrip('; ')
    return out


def plot_site(m, s, fn, title):
    import matplotlib; matplotlib.use('Agg'); import matplotlib.pyplot as plt
    path = s['_path']; ys = [p[1] for p in path]; xs = [p[2] for p in path]
    pad = int(6 / m.res); H, W = m.shape
    y0, y1, x0, x1 = max(0, min(ys) - pad), min(H, max(ys) + pad), max(0, min(xs) - pad), min(W, max(xs) + pad)
    faces = [k for k in (0, 1) if any((p[0] == 0) == (k == 0) and p[0] != 1 for p in path)] or [0]
    fig, axs = plt.subplots(1, len(faces), figsize=(7 * len(faces), 6), squeeze=False)
    ext = [m.origin[0] + x0 * m.res, m.origin[0] + x1 * m.res, m.origin[1] + y1 * m.res, m.origin[1] + y0 * m.res]
    na = m.nets.index(s['a_net']) if s['a_net'] in m.nets else -9; nb = m.nets.index(s['b_net']) if s['b_net'] in m.nets else -9
    for ax, k in zip(axs[0], faces):
        n = m.net[k, y0:y1, x0:x1]; bd = m.board[k, y0:y1, x0:x1]
        img = np.ones(n.shape + (3,)); img[bd] = (0.80, 0.90, 0.80); img[(n != 0) & bd] = (0.72, 0.60, 0.35)
        img[(n == na) & bd] = (0.85, 0.15, 0.15); img[(n == nb) & bd] = (0.15, 0.30, 0.85)
        ax.imshow(img, extent=ext, interpolation='nearest')
        seg = [(m.origin[0] + (p[2] + .5) * m.res, m.origin[1] + (p[1] + .5) * m.res) for p in path if (p[0] == 0) == (k == 0) or p[0] == 1]
        ax.plot([q[0] for q in seg], [q[1] for q in seg], 'k-', lw=1.6); ax.plot([q[0] for q in seg], [q[1] for q in seg], 'y--', lw=0.8)
        ax.set_title('%s face' % ('top' if k == 0 else 'bottom'), fontsize=9); ax.set_xlabel('x (mm)'); ax.set_ylabel('y (mm)')
    fig.suptitle('%s\n%s  to  %s:  %.2f mm (not below %.2f), limit %.1f mm  [%s]  (drawn path is approximate)' % (title, s['a_net'], s['b_net'], s['raw_mm'], s['lower_mm'], s['limit'], s['verdict']), fontsize=9)
    fig.savefig(fn, dpi=110, bbox_inches='tight'); plt.close(fig)


def report(m, rows, outdir, board_name):
    os.makedirs(outdir, exist_ok=True)
    L = ['# Creepage check: %s' % board_name, '',
         'Tool `tools/creepage6.py`: shortest insulating surface path on the outer layers (top, bottom, and over board edges, slot',
         'walls and unplated holes), slots credited, zone fills included, other copper on the way counted as zero length.',
         'Fitted terminal bodies on the board: %s. Drain-rail tabs: %s.' % (', '.join(r for r, _ in m.bodies) or 'none', 'included' if any('RAIL_' in n for n in m.nets) else 'not included'),
         'Raster %.3f mm, board %.2f mm thick; a value is guaranteed not below its "lower" figure (raster + %.0f %% solver allowance).' % (m.res, m.thick, 100 * ALLOW), '',
         '| Rule | Limit | Shortest path | Not below | Straight line | Where (x, y) | Result |', '|---|---|---|---|---|---|---|']
    n = 0
    for r in rows:
        L.append('| %s | %s mm | %s | %s | %s | %s | **%s** |' % (
            r['rule'], ('%.1f' % r.get('applies_limit', r['limit'])), ('%.2f mm' % r['min_raw_mm']) if 'min_raw_mm' in r else '-',
            ('%.2f mm' % r['min_lower_mm']) if 'min_lower_mm' in r else '-', ('%.2f mm' % r['straight_mm']) if r.get('straight_mm') is not None else '-',
            ('%s, %s' % (r['at'], r['face'])) if 'at' in r else '-', r['verdict']))
    notes = [r for r in rows if r.get('note')]
    if notes:
        L += ['', '## Notes', ''] + ['- **%s**: %s' % (r['rule'], r['note']) for r in notes]
    bad = [(r, s) for r in rows for s in r['sites']]
    if bad:
        L += ['', '## Sites under the limit or within %.1f mm of it' % WATCH, '', '| Rule | From | To | Path | Not below | Limit | Runs over | Result | Picture |', '|---|---|---|---|---|---|---|---|---|']
        for r, s in bad:
            n += 1; fn = 'creepage_site_%02d.png' % n
            plot_site(m, s, os.path.join(outdir, fn), r['rule'])
            L.append('| %s | %s at %s | %s at %s | %.2f mm | %.2f mm | %.1f mm | %s | **%s** | [%s](%s) |' % (
                r['rule'], s['a_net'], s['a_at'], s['b_net'], s['b_at'], s['raw_mm'], s['lower_mm'], s['limit'], ' + '.join(s['over']) + (' (same on the other face)' if s.get('both_faces') else ''), s['verdict'], fn, fn))
    else:
        L += ['', 'No site is under its limit or within %.1f mm of it.' % WATCH]
    open(os.path.join(outdir, 'creepage_report.md'), 'w').write('\n'.join(L) + '\n')
    clean = [dict({k: v for k, v in r.items() if k != '_bylim'}, sites=[{k: v for k, v in s.items() if k != '_path'} for s in r['sites']]) for r in rows]
    json.dump(dict(board=board_name, res=m.res, thickness=m.thick, rules=clean), open(os.path.join(outdir, 'creepage_report.json'), 'w'), indent=1)
    return clean


def main(argv):
    opt = lambda k, d=None: argv[argv.index(k) + 1] if k in argv else d
    path, outdir = argv[1], argv[2]
    res = float(opt('--res', '0.05'))
    win = tuple(float(v) for v in opt('--window').split(',')) if opt('--window') else None
    dru = opt('--dru', os.path.splitext(path)[0] + '.kicad_dru')
    m = load(path, res, rails='--no-rails' not in argv, window=win)
    rows = run(m, open(dru).read() if os.path.exists(dru) else None)
    report(m, rows, outdir, os.path.basename(path))
    worst = [r['verdict'] for r in rows]
    ok = not any(v in ('FAIL', 'MARGINAL', 'NOT CHECKED') for v in worst)
    print('creepage:', 'PASS' if ok else 'ATTENTION', '-', os.path.join(outdir, 'creepage_report.md'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))
