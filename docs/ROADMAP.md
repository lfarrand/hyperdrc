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
      via drill, annular ring. KiCad's epsilon and same-net rules. Item 26 covers the
      incomplete checks for polygon outline arcs, large-radius arcs and three-point full circles.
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

The working plan is [PLAN.md](PLAN.md): 120 numbered items with what to do, the tests and
what counts as done for each, kept current by the pull request that completes an item. It
replaces the ten-item list that stood here. Its section 4 gives the order of work and a
dependency graph of the items; the letters below are names, not the order.

Items 1 to 20 (planned 2026-11-18):

- **A. Measurement and guardrails** (1 to 3, done): a ledger of what KiCad finds that
  HyperDRC doesn't check, stage timings; fixtures for what is only verified by hand, and gates
  that cannot pass without checking; randomised parity against KiCad on every pull request
  and nightly (`tools/parity_fuzz.py`).
- **F. Creepage** (14, 15), second since 2026-11-18, in progress: an exact surface-path
  engine over both faces and the walls (item 14, done), then the check (item 15, in
  progress: both models, 31 fixtures matching KiCad and creepage rules in the randomised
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

See [the plan](PLAN.md) for the status of items 21 to 120.

- **I. Parity upkeep** (21 to 28). The 52 failed seeds from issue #22 now match a result
  from KiCad 10.0.9 in local tests. Add these seeds to CI. Check the DRC changes in KiCad
  10.0.9. Match KiCad at the exact limits for arcs, turned polygons, holes and creepage.
- **J. Speed, second round** (29 to 39): a benchmark record and a gate for each commit, a
  bit-mask index in the reader, compiled rule conditions, batched narrow-phase tests, memory
  limits, and a measured go or no-go on a GPU broad phase.
- **K. The edit loop, second round** (40 to 51): a board from standard input, a written serve
  protocol, incremental connectivity and creepage, the live board through KiCad's IPC API,
  the plugin as an IPC plugin with markers in the editor, and a package for KiCad's Plugin
  and Content Manager.
- **L. Board and item checks** (52 to 63): a map of all 67 KiCad finding types, then track
  angle and segment length, outline validity, disabled layers, unresolved variables,
  assertions, padstacks, footprint types, schematic parity from a netlist, physical
  clearance.
- **M. The rule language** (64 to 71): `fromTo()`, groups and sheets, `getField()`, component
  classes, the `'A'` and `'B'` forms, every property KiCad's rules can name.
- **N. Length and differential pairs** (72 to 78): net length as KiCad measures it, length,
  skew, via count, pair gap and uncoupled length, tuning profiles.
- **O. Polygon sets** (79 to 83): a measured report on a polygon union (Lee decides), then
  copper slivers and the solder mask and silkscreen constraints that need one.
- **P. Item kinds of KiCad 9 and 10** (84 to 86): backdrills, and a note for every item kind
  that is not read.
- **Q. KiCad 11** (87 to 97): read the boards KiCad 11 writes, a second baseline in CI when
  11.0.0 is released, its 13 new finding types and 6 new rule functions, and tools that work
  without the SWIG module.
- **R. Creepage, second round** (98 to 103): KiCad's minimum groove width, the known limit at
  walls, creepage with copper graphics and text, a creepage table for a design review.
- **S. Reports and integration** (104 to 111): KiCad's DRC exclusions, KiCad's report formats,
  SARIF, a baseline of known findings, `kicad-cli`'s options and exit codes, a C interface,
  a `pre-commit` hook, release v0.2.0.
- **T. Test depth** (112 to 120): tests by transformation, code that no compared board runs,
  the same report on each platform, older file formats, a second corpus of open-hardware
  boards, reader fuzzing, MSVC warnings as errors.

## Later

- Not planned: library parity (it needs the footprint libraries); air clearance through a
  slot in three dimensions; the tables of IEC 60664-1 as rule presets.
