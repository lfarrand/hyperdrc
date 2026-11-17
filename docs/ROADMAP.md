# Roadmap

The aim: KiCad's DRC results, fast enough to run after every edit on complex boards. Each step
is measured against `kicad-cli pcb drc` with `tools/bench.py`, and nothing is called done
until the comparison shows no missed findings on the demo boards. Since items 1 to 10 below,
CI also fails on any extra finding.

## v0.1

- [x] `.kicad_pcb` reader (KiCad 6 to 10 formats) that skips what it doesn't check, fast.
- [x] `.kicad_pro` rules: constraints, net classes with assignments, wildcard and regex
      patterns, KiCad 9 priorities, diff pair gaps, severities.
- [x] Tracks, exact arcs, vias and the board outline: clearance, shorts, crossings, hole
      clearance, hole to hole, co-located holes, copper to edge, track width, via diameter,
      via drill, annular ring. KiCad's epsilon and same-net rules.
- [x] Multithreaded uniform-grid broad phase; identical output for any thread count.
- [x] JSON report, KiCad action plugin, benchmark harness, CI (Linux, Windows, macOS,
      coverage, sanitizers, fuzzing).

## The next ten (done)

1. [x] **Parity on the v0.1 checks.** One-Air-Max's extras explained (KiCad stops at 199
       findings of a type; the comparison counts those as *beyond KiCad's limit*).
2. [x] **CI gate**: `--max-missed 0`, and now `--max-extra 0` (the extras allowlist is gone).
3. [x] **Polygon kernel**: polygons with holes, exact distances to segments, arcs and other
       polygons, an edge grid for large ones.
4. [x] **Footprints and pads**: placement, every pad shape, padstacks, holes and slots, net
       ties, overrides; every pad of 15 demo boards matches KiCad's own (`check_pads.py`).
5. [x] **Pad copper checks**, with KiCad's net propagation and flashing (connectivity).
6. [x] **Pad holes and slots**: hole clearance, hole to hole, co-located, drill size, annular
       ring.
7. [x] **Zone fills**: items, holes, outline and other pours against fills as KiCad left
       them; unfilled zones are reported and keep the exit code from 0.
8. [x] **Rule areas and courtyards**: keepouts (`items_not_allowed`), courtyards from
       graphics, and an area index for the custom-rule functions.
9. [x] **Custom rules (`.kicad_dru`)**: the rule language, applied to every item kind.
10. [x] **Custom rules with geometry conditions**: `intersectsArea`, `enclosedByArea`,
       `intersectsKeepout`/`insideArea`, `intersectsCourtyard` (front, back), custom
       `disallow` rules, `A.Net`, `A.Fabrication_Property`. No rule is left "not applied" on
       vme-wren, Jetson or the MPS Switching Cell board, and all three match KiCad exactly.

Missed: the Jetson board's 0.6 s target (0.66 s on the 2-core benchmark VM,
[BENCHMARKS.md](BENCHMARKS.md)).

## Next

1. **Speed.** Back under the Jetson target: the reader (footprints and fills are most of the
   time), and a per-item broad-phase margin so that a few nets with large custom clearances
   (the MPS board's 8 mm) don't widen the search for every shape.
2. **Connectivity checks**: unconnected items, dangling tracks and vias, isolated copper,
   starved thermals. The net propagation is already there.
3. **Microvias and blind/buried vias**: microvia diameter and drill minimums, layer-pair rules.
4. **Footprint copper graphics and text**, and the `text`/`graphic` disallow rules.
5. **Creepage.** KiCad's creepage check is the slowest part of its DRC on high-voltage boards
   and ran out of memory on the MPS Switching Cell board. An exact surface-path check, parallel
   by net pair, with a guaranteed lower bound and fail-closed rule bookkeeping. Design notes
   and two reference implementations are in
   [research/mps-switching-cell](research/mps-switching-cell/README.md); the raster checker
   becomes a test oracle.
6. **Incremental checking.** Keep the grid and results between runs and re-check only what
   changed, for sub-millisecond re-checks from the plugin (and an IPC API plugin for KiCad 9+).

## Later

- Silkscreen, solder mask, courtyard overlap and text checks.
- The remaining condition functions (`fromTo`, `memberOfGroup`, `memberOfSheet`,
  `getField`, component classes) and the `A`/`B` forms of the area functions.
- GPU broad phase, once the CPU path is complete enough to measure it against.
