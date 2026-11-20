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

The working plan is [PLAN.md](PLAN.md): twenty numbered items with what to do, the tests and
what counts as done for each, kept current by the pull request that completes an item. It
replaces the ten-item list that stood here. In order:

- **A. Measurement and guardrails** (1 to 3, done): a ledger of what KiCad finds that
  HyperDRC doesn't check, stage timings; fixtures for what is only verified by hand, and gates
  that cannot pass without checking; randomised parity against KiCad on every pull request
  and nightly (`tools/parity_fuzz.py`).
- **F. Creepage** (14, 15), second since 2026-11-18, in progress: an exact surface-path
  engine over both faces and the walls (item 14, done), then the check (item 15, in
  progress: both models, 21 fixtures matching KiCad and creepage rules in the randomised
  parity run; KiCad's model reproduces KiCad's arc tracks and touching copper; the MPS board
  next). Design
  notes and two reference implementations are in
  [research/mps-switching-cell](research/mps-switching-cell/README.md).
- **B. Speed** (4 to 6): per-item broad-phase margin; a one-pass, wide-scanning reader; a
  reader that builds less. Targets, not measurements: the MPS board's check at 150 ms or less
  (557 ms today), the Jetson board at 0.5 s or less end to end (0.66 s today).
- **C. Connectivity** (7 to 9): dangling tracks and vias, unconnected items, isolated copper,
  starved thermals.
- **D. Copper graphics and text** (10 to 12): graphics, text sizes and mirroring, text
  geometry with KiCad's stroke font (its glyph data, GPL-3.0-or-later, with attribution in
  `NOTICE`).
- **E. Courtyards** (13).
- **G. The edit loop** (16, 17): incremental re-checking (`--watch`, `--serve`), the plugin on
  top of it, and a measured answer on KiCad's IPC API.
- **H. The long tail** (18 to 20): connection width and intersecting zones, silkscreen,
  solder mask bridges.

## Later

- Length, skew, via count and diff pair coupling.
- Padstack and footprint checks.
- The remaining condition functions (`fromTo`, `memberOfGroup`, `memberOfSheet`,
  `getField`, component classes) and the `A`/`B` forms of the area functions.
- GPU broad phase, once the CPU path is complete enough to measure it against.
- Not planned: library parity (it needs the footprint libraries).
