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
      patterns, KiCad 9 priorities, diff pair gaps, microvia diameters, severities.
- [x] Tracks, exact arcs, vias and the board outline: clearance, shorts, crossings, hole
      clearance, hole to hole, co-located holes, copper to edge, track width, via diameter,
      via drill, annular ring. KiCad's epsilon and same-net rules. Item 26 adds integer tests for arc
      tracks and curved edges. It includes polygon chords, Bezier curves and full circles.
      Item 27 adds integer tests for turned pads and zone fills.
- [x] Multithreaded uniform-grid broad phase; identical output for any thread count.
- [x] JSON and SARIF reports, KiCad action plugin, benchmark harness, CI (Linux, Windows, macOS,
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
       `disallow` rules, `A.Net`, `A.Fabrication_Property`. At that stage, the checks in
       scope matched KiCad on vme-wren, Jetson and the MPS Switching Cell board.

Missed: the Jetson board's 0.6 s target (0.66 s on the 2-core benchmark VM,
[BENCHMARKS.md](BENCHMARKS.md)).

## Next

The working plan is [PLAN.md](PLAN.md): 123 numbered items with what to do, the tests and
what counts as done for each, kept current by the pull request that completes an item. It
replaces the ten-item list that stood here. Its section 4 gives the order of work and a
dependency graph of the items; the letters below are names, not the order.

Items 1 to 20 (planned 2026-11-18):

- **A. Measurement and guardrails** (1 to 3, done): a ledger of what KiCad finds that
  HyperDRC doesn't check, stage timings; fixtures for what is only verified by hand, and gates
  that cannot pass without checking; randomised parity against KiCad on every pull request
  and nightly (`tools/parity_fuzz.py`).
- **F. Creepage** (14, 15). Item 14 supplies the engine for both faces and the
  walls. Item 15 checks creepage in both models. The comparison uses KiCad's
  model on the fixtures and random boards. The physical model still needs a
  complete check on the pinned MPS board and measurements of time and peak
  memory. See the [design notes](research/mps-switching-cell/README.md).
- **B. Speed** (4 to 6): per-item broad-phase margin (item 4) and a one-pass, wide-scanning
  reader (item 5); a reader that builds less (item 6). Targets, not measurements: the MPS board's
  check at 150 ms or less (557 ms before item 4), the Jetson board at 0.5 s or less end to end
  (0.66 s before item 5).
- **C. Connectivity** (7 to 9): dangling tracks and vias, missing connections,
  isolated copper and starved thermals. Items 7 to 9 await CI.
- **D. Copper graphics and text** (10 to 12). Item 10 awaits CI and the
  `mps-board` summary. HyperDRC checks text
  height, mirroring and stroke thickness. Item 11 remains open for outline
  fonts when KiCad regenerates the glyphs. Copper text geometry awaits item 11.
- **E. Courtyards** (13, in progress): `courtyards_overlap`, `pth_inside_courtyard`,
  `npth_inside_courtyard`, `malformed_courtyard`, `missing_courtyard`, and the
  `courtyard_clearance` custom rule constraint.
- **G. The edit loop** (16, 17): incremental re-checking (`--watch`, `--serve`), the plugin on
  top of it, and a measured answer on KiCad's IPC API.
- **H. The long tail** (18 to 20): intersecting zones and copper connection width (in
  progress), silkscreen and solder mask bridges.

See [the plan](PLAN.md) for the status of items 21 to 123.

- **I. Parity upkeep** (21 to 28 and 123). CI checks every seed in
  [the regression list](../tools/parity_seeds.json). On 2026-12-27 the list had
  124 seeds. These included the first 53 from issue #22, six later cases from that issue,
  15 cases from Group L, and three cases from pull request #49.
  Item 24 still needs three consecutive successful runs on the nightly schedule.
  Item 25 records the review of the KiCad 10.0.9 changes and the regression tests.
  Items 26 to 28 cover exact limits for arcs, turned polygons, holes and creepage.
  Item 123 covers circles inside rectangular pads.
- **J. Speed, second round** (29 to 39): a benchmark record and a gate for each commit
  (item 29), scan measurement keeping the item 5 scanner (item 30), integer coordinates
  (item 31), compiled rule conditions (item 32), batched narrow-phase tests (item 33),
  thread scaling (`tools/thread_sweep.py`, item 34 in progress), peak memory measurement and limits
  (item 35), opt-in LTO with measured LTO/PGO decision and CI report comparison (item 36; LTO
  and PGO stay off by default under the 5% Jetson gate), `--max-per-type` and low-memory
  large reports (item 37), `--only`/`--skip` check selection reading only required item kinds
  (item 38), and a measured no-go on a GPU broad phase (item 39). See
  [BENCHMARKS.md](BENCHMARKS.md).
- **K. The edit loop, second round** (40 to 51; 46, 47, 48, 49 and 50 in progress): a board from
  standard input, a written serve protocol with JSON Schemas (`docs/PROTOCOL.md`, `docs/schema/`,
  item 41), declared check reaches (item 42), incremental connectivity (item 43) and creepage,
  zone refills diffed island by island (item 45), the live board through KiCad's IPC API
  (item 46, measured with `tools/ipc_board_timing.py` on KiCad 10.0.9, with optional direct
  transfer to the checker and a temporary file by default), the KiCad 10.0.9 IPC plugin
  (`kicad_plugin/plugin.json`, `kicad_plugin/toolbar.py`, `kicad_plugin/hyperdrc/ipc_action.py`,
  item 47 in progress) sharing the serve client, findings dialog and background-check toggle with
  the SWIG plugin, opt-in DRC markers in the editor (item 48 in progress), background checks with
  debounce, stale-result discard and UI-thread SWIG marshaling (item 49 in progress), an
  edit-loop benchmark (`tools/edit_bench.py`, item 51), and a multi-platform SWIG package for
  KiCad's Plugin and Content Manager (`kicad_plugin/pcm/metadata.json`, `tools/check_pcm.py`,
  item 50 in progress; IPC plugin remains a source-tree install from `kicad_plugin/`). Release
  v0.2.0 preparation (`tools/check_release_zip.py`, `docs/RELEASE_NOTES_v0.2.0.md`, item 111) is
  in progress.
- **L. Board and item checks** (52 to 63): scope map of all 67 KiCad finding types (see below),
  track angle and segment length (done), outline validity (`invalid_outline`, `text_on_edge_cuts`, done),
  disabled layers (`item_on_disabled_layer`, done), assertions (`assertion_failure`, done),
  padstacks and net-tie copper (`padstack`, `padstack_invalid`, `through_hole_pad_without_hole`, done),
  footprint definitions (`footprint`, `footprint_type_mismatch`, done), schematic parity from a netlist
  (all seven types, done), net-class microvia sizes (done), and fail-closed scaled footprints (done;
  full scaled geometry waits for KiCad 11 in items 87 and 88). Unresolved variables (56) and physical
  clearance (61) wait for Group D.
- **M. The rule language** (64 to 71): `fromTo()` (in progress; the report is incomplete if
  changing the neighbour order changes the answer to a `fromTo()` call that a rule evaluates),
  groups and sheets (done), `getField()` (done), component classes (done), the `'A'` and `'B'`
  forms and old names (done), [rule properties](../tools/kicad_properties.json) (in progress).
  Item 69 depends on items 10 and 11.
- **N. Length and differential pairs** (72 to 78, in progress): net length as KiCad measures it,
  `length_out_of_range`, `skew_out_of_range`, `too_many_vias`, `diff_pair_gap_out_of_range`,
  `diff_pair_uncoupled_length_too_long`, and tuning profiles.
  The [path selection on vme-wren](BENCHMARKS.md#path-selection-on-vme-wren)
  can cause one missed length finding.
- **O. Polygon sets** (79 to 83). Lee approved [Clipper2](research/polygon-union/README.md)
  on 2026-12-24. The polygon set operations are complete. The copper sliver check and
  [curve conversions](ARCHITECTURE.md#curves-for-polygon-sets) are in progress.
  The solder mask check (item 20) must also use the conversions.
  The sliver check uses the saved copper fills and
  marks a layer incomplete if copper text or another unsupported shape prevents a full union.
- **P. Item kinds of KiCad 9 and 10** (84 to 86): backdrills and post-machined layers (84, in progress),
  `track_not_centered_on_via` (85, in progress), and a note for each item kind that the reader skips (86, done).
- **Q. KiCad 11** (87 to 97): read the boards KiCad 11 writes, a second baseline in CI when
  11.0.0 is released, its 13 new finding types and 6 new rule functions, and tools that work
  without the SWIG module.
- **R. Creepage, second round** (98 to 103, 121 and 122): KiCad's minimum groove width (item 98, done),
  the width in the physical model (item 99, in progress), the known limit at
  walls (item 100, done), KiCad's reported slot cases (item 101, done), creepage with copper graphics and text, a creepage table for a design review.
- **S. Reports and integration** (104 to 111): KiCad's report formats,
  SARIF, a baseline of known findings, `kicad-cli` options and exit codes, the C interface
  (`include/hd/capi.h`, item 109), and the [pre-commit hook and CI example](CI.md) are
  available. Support for KiCad's DRC exclusions is partial. See the
  [limits](USER_GUIDE.md#4a-findings-that-you-excluded-in-kicad). Release v0.2.0 (item 111)
  is in progress.
- **T. Test depth** (112 to 120): tests by transformation, code that no compared board runs,
  the same report on each platform, older file formats, a second corpus of 37 open-hardware
  boards (`tools/corpus.json`, `tools/corpus.py`, `corpus-weekly.yml`), reader fuzzing, MSVC
  warnings as errors, and a shrinker for real boards (`tools/shrink_board.py`).

## KiCad's finding types

This table shows what HyperDRC does with each finding type of KiCad's DRC. "Checked" means that
HyperDRC gives the type for the item kinds that it reads, and that CI compares it with KiCad.
"Item N" means that item N of [PLAN.md](PLAN.md) adds the type.

Do not edit the table. Change `tools/kicad_types.json`, then run
`python3 tools/kicad_types.py --write`. The pull request that adds a check does this.

<!-- kicad-types:begin (made by tools/kicad_types.py --write; do not edit) -->

KiCad 10.0.9 has 67 finding types: 57 checked, 7 planned, 3 out of scope.

| KiCad type | Status |
|---|---|
| `unconnected_items` | checked |
| `shorting_items` | checked |
| `items_not_allowed` | checked |
| `text_on_edge_cuts` | checked |
| `clearance` | checked |
| `creepage` | checked |
| `tracks_crossing` | checked |
| `copper_edge_clearance` | checked |
| `zones_intersect` | checked |
| `isolated_copper` | checked |
| `starved_thermal` | checked |
| `via_dangling` | checked |
| `track_dangling` | checked |
| `hole_clearance` | checked |
| `hole_to_hole` | checked |
| `holes_co_located` | checked |
| `connection_width` | checked |
| `track_width` | checked |
| `track_angle` | checked |
| `track_segment_length` | checked |
| `annular_width` | checked |
| `drill_out_of_range` | checked |
| `via_diameter` | checked |
| `padstack` | checked |
| `padstack_invalid` | checked |
| `microvia_drill_out_of_range` | checked |
| `courtyards_overlap` | checked |
| `missing_courtyard` | checked |
| `malformed_courtyard` | checked |
| `pth_inside_courtyard` | checked |
| `npth_inside_courtyard` | checked |
| `item_on_disabled_layer` | checked |
| `invalid_outline` | checked |
| `duplicate_footprints` | checked |
| `missing_footprint` | checked |
| `extra_footprint` | checked |
| `net_conflict` | checked |
| `footprint_symbol_mismatch` | checked |
| `footprint_filters_mismatch` | checked |
| `footprint_symbol_field_mismatch` | checked |
| `lib_footprint_issues` | out of scope: the check needs the footprint libraries |
| `lib_footprint_mismatch` | out of scope: the check needs the footprint libraries |
| `unresolved_variable` | item 56 |
| `assertion_failure` | checked |
| `generic_warning` | item 56 |
| `generic_error` | item 56 |
| `copper_sliver` | checked |
| `solder_mask_bridge` | item 20 |
| `silk_over_copper` | item 19 |
| `silk_edge_clearance` | item 19 |
| `silk_overlap` | item 19 |
| `text_height` | checked |
| `text_thickness` | checked (Stroke fonts and verified saved glyphs in board text boxes. A positive minimum with unresolved glyphs makes the check incomplete.) |
| `length_out_of_range` | checked |
| `skew_out_of_range` | checked |
| `too_many_vias` | checked |
| `diff_pair_gap_out_of_range` | checked |
| `diff_pair_uncoupled_length_too_long` | checked |
| `footprint` | checked |
| `footprint_type_mismatch` | checked |
| `through_hole_pad_without_hole` | checked |
| `mirrored_text_on_front_layer` | checked |
| `nonmirrored_text_on_back_layer` | checked |
| `missing_tuning_profile` | checked |
| `tuning_profile_track_geometries` | out of scope: KiCad uses this setting for the severity of profile geometry rules. It gives no finding of this type. |
| `track_on_post_machined_layer` | checked |
| `track_not_centered_on_via` | checked |

<!-- kicad-types:end -->

## Later

- Not planned: library parity (it needs the footprint libraries); air clearance through a
  slot in three dimensions; the tables of IEC 60664-1 as rule presets.
