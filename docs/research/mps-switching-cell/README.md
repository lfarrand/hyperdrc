# DRC work from the MPS Switching Cell project

Copied on 2026-11-17 from `lfarrand/mps-switching-cell` at commit `05f48ec` (2026-11-17),
where it was written to get a fast, trustworthy DRC gate on the 12-layer, 2 kV MPS Switching
Cell power board. The files are kept **as they were there**, for reference: nothing here is
built, tested or shipped by HyperDRC. Paths inside them (`/home/claude/v6/...`, `../proj/...`)
point into that repository.

| Folder | From | What it is |
|---|---|---|
| `gate/drc_fast.sh` | `power-board/tools/` | The "fast DRC": KiCad's DRC with the creepage rules taken out of the custom rules (same clearances), because KiCad's creepage engine ran out of memory on this board (killed after 8 min in a 7 GB container). |
| `gate/drc_gate.py` | `power-board/tools/` | Summary of a `kicad-cli` DRC report and a fail-closed gate on it. |
| `creepage/creepage6.py` | `power-board/tools/` | An independent creepage checker: shortest insulating surface path by fast marching on a raster of both outer faces. About a minute on that board. |
| `creepage/test_creepage6.py` | `power-board/tests/` | Its calibration against cases with known answers and its board tests. |
| `native-creepage/` | `power-board/tools/native_creepage/` | A multicore prototype of KiCad 10.0.8's own creepage check, sharded across processes, with its differential validation against stock KiCad. |

## What carried over into HyperDRC

- **Fail-closed reports** (`drc_gate.py`, and the pipeline fixes in that project's
  `VERIFICATION.md`): delete a report before the run that writes it, and treat a missing or
  unreadable report as an error, never a pass. `tools/bench.py` now does both, for hyperdrc's
  and KiCad's reports. (hyperdrc itself already writes its report atomically and exits 1
  without one.)
- **Running KiCad without its creepage rules** (`drc_fast.sh`): `tools/bench.py --no-creepage`
  runs `kicad-cli` on a temporary copy whose `.kicad_dru` has its creepage constraints removed
  (a rule left with no constraint is dropped). HyperDRC doesn't check creepage, so the
  comparison is unaffected, and boards like this one can be compared at all. The project
  hand-maintained a separate "fast" rule file; generating it removes the risk of the two
  drifting apart (its README warns that the fast file "has to be made again" when the rules
  change).
- **The MPS board as a benchmark.** HyperDRC checks it (19.9 MB file, 12 copper layers, 7,066
  tracks and arcs, 1,497 vias) in 0.10 s end to end, 17 ms of it the check. It reports 360
  `clearance` findings that KiCad doesn't: all are between nets of one floating gate-drive
  domain (`ISOLATED_DC_OUT_*`, one with `MURATA_DC_OUT_*`), which the board's custom rule
  "Floating domain internal low-voltage clearance (item 16)" relaxes from 0.35 mm to 0.2 mm. That makes it the
  acceptance case for custom-rule support (roadmap item 4): 33 rules, most of them conditions
  on `A.NetName`/`B.NetName` with wildcards, `memberOfFootprint`, `intersectsCourtyard` and
  `insideArea`, plus `(layer outer)` scoping.

## What it means for the roadmap

**Creepage is the slowest and least scalable part of KiCad's DRC on high-voltage boards**, so
it is now a HyperDRC roadmap item (see [ROADMAP.md](../../ROADMAP.md)). The two approaches tried
in that project set the design constraints:

*Raster geodesic checker (`creepage6.py`).* Both outer faces are rasterised (0.05 mm) with the
board body (outline, slots, unplated holes) on a three-level grid: top face, walls (board
edges, slot and unplated-hole walls, crossing the board thickness), bottom face. Copper is a
zero-length bridge (speed × 1000) except the target group, so floating metal shortens paths
but a path can't hop through another target; a conductor on both faces (via, plated hole)
lets the path change face for free. Fast marching (scikit-fmm, second order) gives the
distance field from one rule group; the search window grows until the front at limit + 4 mm
no longer touches its edge, so a long floating conductor can't hide a path. Every value
carries a guaranteed lower bound (raw − 1 % − one cell; the 1 % solver allowance is
calibrated against analytic cases), giving PASS, MARGINAL or FAIL. It also fails closed on
bookkeeping: every creepage rule in the `.kicad_dru` must be checked, or reported as N/A or
NOT CHECKED; a limit changed in the rules file but not in the tool is NOT CHECKED. Its
weaknesses for a general tool: its rule table is hard-coded for that board (net patterns,
terminal bodies, drain rails), it needs KiCad's Python module, and raster accuracy costs
memory and time.

*Sharded native KiCad (`native-creepage/`).* KiCad's own provider, patched (SHA-pinned source)
so that net pairs are dealt to worker processes by ordinal modulo the worker count, with
**every layer of a pair in the same worker** (that keeps KiCad's cross-layer deduplication).
Each worker writes a receipt; any missing or malformed receipt, crash, timeout or error-limit
truncation makes the result INCOMPLETE, never a pass. It matched stock KiCad's complete
creepage records at 1, 2 and 3 workers on 12 synthetic fixtures, and completed on the MPS
board with 4 workers (0 violations). Speed-up was not measured.

For HyperDRC's own creepage check the lessons are:

1. Model the same physics as both: outer faces only; paths along a face, over board edges,
   slot walls and unplated-hole walls through the thickness; slots credited; zone fills
   included (KiCad's rules leave them out); floating copper bridges; a conductor on both faces
   joins them.
2. Compute it exactly rather than on a raster: a visibility graph over the insulating region's
   polygon (copper, outline, slot and hole boundaries as obstacles and portals) gives exact
   shortest paths with no cell error to bound, at far less memory. Keep the raster checker as
   an oracle in the tests.
3. Partition by net pair, all layers together, across threads (not processes): pairs are
   independent once the geometry is built, which is what the native prototype relied on.
4. Report a lower bound and fail closed on every rule it can't evaluate, as `creepage6.py`
   does.
5. Expect equal-distance ties: stock KiCad picked different item pairs (witnesses) for the same
   1 mm path on repeated runs. Matching findings by item uuids, as `tools/bench.py` does,
   needs a tie-aware comparison for creepage.

## Licence

These files were written for, and are kept as in, the private `lfarrand/mps-switching-cell`
repository; they are not covered by this repository's AGPL licence unless their author says
otherwise. `native-creepage/patch_provider.py` contains fragments of KiCad's
`drc_test_provider_creepage.cpp`, which remain under KiCad's licence (GPL-3.0-or-later).
HyperDRC's code uses none of this material: the ideas above are re-implemented independently.
