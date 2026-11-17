# Roadmap

The aim: KiCad's DRC results, fast enough to run after every edit on complex boards. Each step
is measured against `kicad-cli pcb drc` with `tools/bench.py`, and nothing is called done
until the comparison shows no missed findings on the demo boards.

## v0.1 (now)

- [x] `.kicad_pcb` reader (KiCad 6 to 10 formats) that skips what it doesn't check, fast.
- [x] `.kicad_pro` rules: constraints, net classes with assignments, wildcard and regex
      patterns, KiCad 9 priorities, diff pair gaps, severities.
- [x] Tracks, exact arcs, vias and the board outline: clearance, shorts, crossings, hole
      clearance, hole to hole, co-located holes, copper to edge, track width, via diameter,
      via drill, annular ring. KiCad's epsilon and same-net rules.
- [x] Multithreaded uniform-grid broad phase; identical output for any thread count.
- [x] JSON report with KiCad's type names and item uuids; KiCad action plugin; benchmark
      harness against `kicad-cli`; CI on Linux, Windows and macOS with coverage, sanitizers
      and fuzzing.

## Next

1. **Establish parity on the in-scope checks.** First KiCad 10 comparison: no missed
   findings on 13 demo boards ([BENCHMARKS.md](BENCHMARKS.md)). Still to do: explain
   One-Air-Max's 211 extra `drill_out_of_range` findings (KiCad flags 199 of its 410 vias,
   HyperDRC all of them), then make the `kicad-compare` job fail on any missed finding
   (`--max-missed 0`). Creepage comparisons will need to allow for equal-distance ties, where
   KiCad itself reports different item pairs on repeated runs. Also to confirm on boards that
   exercise them: whether KiCad reports a
   via-to-via finding once or once per shared layer, arcs touching straight tracks
   (`tracks_crossing` is straight-only in KiCad), and severities of `holes_co_located`.
2. **Pads.** Footprint placement (position, rotation, flip), pad shapes (circle, rect,
   round-rect, oval, trapezoid, chamfered, custom polygons), pad holes and slots, per-layer
   padstacks, pad-to-everything clearance, pad hole clearance, hole to hole with pads,
   net ties.
3. **Zones.** Filled polygons from the file (no refill): zone-to-item clearance, isolated
   copper, starved thermals; rule areas (keepouts for tracks, vias, pads, pours, footprints).
4. **Custom rules (`.kicad_dru`).** The rule language subset that covers clearance, hole,
   width and diameter constraints with net, net class, layer and area conditions. Acceptance
   case: the MPS Switching Cell board, whose 33 rules (`A.NetName`/`B.NetName` wildcards,
   `memberOfFootprint`, `intersectsCourtyard`, `insideArea`, `(layer outer)`) account for the
   360 findings HyperDRC reports there today
   ([research/mps-switching-cell](research/mps-switching-cell/README.md)).
5. **Microvia** diameter and drill rules; blind/buried via layer-pair rules.
6. **Connectivity**: unconnected items, dangling tracks and vias (union-find over the shapes
   the broad phase already pairs).
7. **Creepage.** KiCad's creepage check is the slowest part of its DRC on high-voltage boards
   and ran out of memory on the MPS Switching Cell board. An exact surface-path check (outer
   faces, board edges, slot and unplated-hole walls; floating copper bridges; zone fills
   included), parallel by net pair, with a guaranteed lower bound and fail-closed rule
   bookkeeping. Design notes and two reference implementations (a raster fast-marching
   checker and a sharded native KiCad prototype) are in
   [research/mps-switching-cell](research/mps-switching-cell/README.md); the raster checker
   becomes a test oracle.
8. **Incremental checking.** Keep the grid and results between runs and re-check only what
   changed, for sub-millisecond re-checks from the plugin (and an IPC API plugin for KiCad 9+).

## Later

- Silkscreen, solder mask, courtyard and text checks.
- GPU broad phase, once the CPU path is complete enough to measure it against (the same
  plan as HyperRoute).
