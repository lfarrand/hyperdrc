# Roadmap

The aim: KiCad's DRC results, fast enough to run after every edit on complex boards. Each step
is measured against `kicad-cli pcb drc` with `tools/bench.py`, and nothing is called done
until the comparison shows no missed findings on the demo boards. Since items 1 to 10 below,
CI also fails on any extra finding.

## v0.1

- [x] `.kicad_pcb` reader (KiCad 6 to 10 formats) that skips what it doesn't check, fast. The
      demo boards of KiCad 6 to 9 give the same findings as their upgraded copies
      (`tools/old_formats.py`). Of an older file, what HyperDRC doesn't read is reported.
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
- **B. Speed** (4 to 6): per-item broad-phase margin (item 4) and a one-pass, wide-scanning
  reader (item 5); a reader that builds less (item 6). Targets, not measurements: the MPS board's
  check at 150 ms or less (557 ms before item 4), the Jetson board at 0.5 s or less end to end
  (0.66 s before item 5).
- **C. Connectivity** (7 to 9): dangling tracks and vias, unconnected items, isolated copper,
  starved thermals.
- **D. Copper graphics and text** (10 to 12): graphics, text sizes and mirroring, text
  geometry with KiCad's stroke font (its glyph data, GPL-3.0-or-later, with attribution in
  `NOTICE`).
- **E. Courtyards** (13).
- **G. The edit loop** (16, 17): incremental re-checking (`--watch`,
  `--serve`), the action plugin on persistent `--serve` with a selectable findings list that
  selects and zooms items in the editor, and the KiCad 10.0.9 IPC API spike. **IPC spike
  recommendation (no-go for structured IPC reading):** do not build a structured `GetItems`
  board reader because KiCad 10.0.9's IPC API omits board design rules, `.kicad_dru` custom
  rules, exact custom-pad arcs, thermal relief bridge settings and change events. Keep the
  stable temporary copy + persistent `--serve` path for the SWIG plugin, time
  `SaveDocumentToString` against `SaveBoard` inside a live GUI editor in item 46, and use the
  IPC API for the KiCad 11 plugin (item 47) and DRC markers via `InjectDrcError` (item 48,
  since SWIG `pcbnew` omits `RC_ITEM`/`DRC_ITEM`).
- **H. The long tail** (18 to 20): connection width and intersecting zones, silkscreen,
  solder mask bridges.

See [the plan](PLAN.md) for the status of items 21 to 120.

- **I. Parity upkeep** (21 to 28). The 52 failed seeds from issue #22 now match a result
  from KiCad 10.0.9 in local tests. Add these seeds to CI. Check the DRC changes in KiCad
  10.0.9. Match KiCad at the exact limits for arcs, turned polygons, holes and creepage.
- **J. Speed, second round** (29 to 39): a benchmark record and a gate for each commit, a
  measurement of scan time (item 30; keeps the item 5 scanner), integer conversion of
  coordinates (item 31), compiled rule conditions (item 32), batched narrow-phase tests
  (item 33), peak memory measurement and limits (item 35), and a measured go or no-go on
  a GPU broad phase.
  The benchmark measures peak resident memory on Linux and macOS and can check each
  result against a limit. See [BENCHMARKS.md](BENCHMARKS.md).
- **K. The edit loop, second round** (40 to 51; 46, 47, 48 and 49 in progress): a board from standard input,
  a written serve protocol with JSON Schemas (`docs/PROTOCOL.md`, `docs/schema/`, item 41),
  declared check reaches (item 42), incremental connectivity and creepage, zone refills diffed
  island by island (item 45), the live board through KiCad's IPC API
  (`tools/ipc_board_timing.py` ready for Lee's live Jetson GUI measurement; KiCad 10.0.9
  `SaveDocumentToString` source audit in [BENCHMARKS.md](BENCHMARKS.md), item 46 in progress),
  the plugin as a KiCad 10/11 IPC plugin (`kicad_plugin/plugin.json`,
  `kicad_plugin/hyperdrc/ipc_action.py`, item 47 in progress) sharing the serve client,
  findings dialog and background-check toggle with the SWIG plugin, opt-in DRC markers in the
  editor (item 48 in progress), background checks with debounce, stale-result discard and
  UI-thread SWIG marshaling (item 49 in progress), an edit-loop benchmark (`tools/edit_bench.py`,
  item 51), and a package for KiCad's Plugin and Content Manager. **KiCad 10.0.9
  `InjectDrcError` source audit (item 48):**
  `api/proto/board/board_commands.proto` and `pcbnew/api/api_handler_pcb.cpp` confirm that
  `InjectDrcError` takes `board`, `severity` (`DRS_WARNING` creates a `LAYER_DRC_WARNING` /
  `DRCE_GENERIC_WARNING` marker; `DRS_ERROR` and other values create a `LAYER_DRC_ERROR` /
  `DRCE_GENERIC_ERROR` marker), `message`, `position` (signed 32-bit nm) and `items`
  (`KIID`s), pushes one `PCB_MARKER` commit per call, and returns the marker UUID.
  `pcbnew/dialogs/dialog_drc.cpp` and `pcbnew/board.cpp` (`BOARD::DeleteMARKERs`) confirm that
  running KiCad's own DRC deletes all non-exclusion markers, including HyperDRC-injected ones.
  Live GUI trials in KiCad 10 and KiCad 11.0.0-rc1 still need Lee.
- **L. Board and item checks** (52 to 63): a map of all 67 KiCad finding types (see below), then track
  angle and segment length (in progress), outline validity, disabled layers, unresolved variables,
  assertions, padstacks, footprint types, schematic parity from a netlist, physical
  clearance.
- **M. The rule language** (64 to 71): `fromTo()`, groups and sheets (in progress), `getField()`, component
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
  SARIF, a baseline of known findings, `kicad-cli`'s options and exit codes, a C interface
  (item 109, in progress), a `pre-commit` hook, release v0.2.0.
- **T. Test depth** (112 to 120): tests by transformation, code that no compared board runs,
  the same report on each platform, older file formats, a second corpus of open-hardware
  boards, reader fuzzing, MSVC warnings as errors.

## KiCad's finding types

This table shows what HyperDRC does with each finding type of KiCad's DRC. "Checked" means that
HyperDRC gives the type for the item kinds that it reads, and that CI compares it with KiCad.
"Item N" means that item N of [PLAN.md](PLAN.md) adds the type.

Do not edit the table. Change `tools/kicad_types.json`, then run
`python3 tools/kicad_types.py --write`. The pull request that adds a check does this.

<!-- kicad-types:begin (made by tools/kicad_types.py --write; do not edit) -->

KiCad 10.0.9 has 67 finding types: 16 checked, 49 planned, 2 out of scope.

| KiCad type | Status |
|---|---|
| `unconnected_items` | item 8 |
| `shorting_items` | checked |
| `items_not_allowed` | checked |
| `text_on_edge_cuts` | item 54 |
| `clearance` | checked |
| `creepage` | checked |
| `tracks_crossing` | checked |
| `copper_edge_clearance` | checked |
| `zones_intersect` | item 18 |
| `isolated_copper` | item 9 |
| `starved_thermal` | item 9 |
| `via_dangling` | item 7 |
| `track_dangling` | item 7 |
| `hole_clearance` | checked |
| `hole_to_hole` | checked |
| `holes_co_located` | checked |
| `connection_width` | item 18 |
| `track_width` | checked |
| `track_angle` | checked |
| `track_segment_length` | checked |
| `annular_width` | checked |
| `drill_out_of_range` | checked |
| `via_diameter` | checked |
| `padstack` | item 58 |
| `padstack_invalid` | item 58 |
| `microvia_drill_out_of_range` | checked |
| `courtyards_overlap` | item 13 |
| `missing_courtyard` | item 13 |
| `malformed_courtyard` | item 13 |
| `pth_inside_courtyard` | item 13 |
| `npth_inside_courtyard` | item 13 |
| `item_on_disabled_layer` | item 55 |
| `invalid_outline` | item 54 |
| `duplicate_footprints` | item 60 |
| `missing_footprint` | item 60 |
| `extra_footprint` | item 60 |
| `net_conflict` | item 60 |
| `footprint_symbol_mismatch` | item 60 |
| `footprint_filters_mismatch` | item 60 |
| `footprint_symbol_field_mismatch` | item 60 |
| `lib_footprint_issues` | out of scope: the check needs the footprint libraries |
| `lib_footprint_mismatch` | out of scope: the check needs the footprint libraries |
| `unresolved_variable` | item 56 |
| `assertion_failure` | item 57 |
| `generic_warning` | item 56 |
| `generic_error` | item 56 |
| `copper_sliver` | item 80 |
| `solder_mask_bridge` | item 20 |
| `silk_over_copper` | item 19 |
| `silk_edge_clearance` | item 19 |
| `silk_overlap` | item 19 |
| `text_height` | item 11 |
| `text_thickness` | item 11 |
| `length_out_of_range` | item 73 |
| `skew_out_of_range` | item 74 |
| `too_many_vias` | item 75 |
| `diff_pair_gap_out_of_range` | item 76 |
| `diff_pair_uncoupled_length_too_long` | item 77 |
| `footprint` | item 59 |
| `footprint_type_mismatch` | item 59 |
| `through_hole_pad_without_hole` | item 58 |
| `mirrored_text_on_front_layer` | item 11 |
| `nonmirrored_text_on_back_layer` | item 11 |
| `missing_tuning_profile` | item 78 |
| `tuning_profile_track_geometries` | item 78 (KiCad gives no finding of this type: it is the severity of the rules that a tuning profile makes) |
| `track_on_post_machined_layer` | item 84 |
| `track_not_centered_on_via` | item 85 |

<!-- kicad-types:end -->

## Later

- Not planned: library parity (it needs the footprint libraries); air clearance through a
  slot in three dimensions; the tables of IEC 60664-1 as rule presets.
