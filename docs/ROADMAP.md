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
      clearance, hole to hole, co-located holes, copper to `Edge.Cuts` and `Margin`, track width, via diameter,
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

The working plan is [PLAN.md](PLAN.md): 160 numbered items with what to do, the tests and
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
  model on the fixtures and random boards. Both models completed the
  [private checks](BENCHMARKS.md#private-creepage-checks-on-2027-01-01).
  The raster comparison and two-core VM measurements remain open.
  See the [design notes](research/mps-switching-cell/README.md).
- **B. Speed** (4 to 6): per-item broad-phase margin (item 4) and a one-pass, wide-scanning
  reader (item 5); a reader that builds less (item 6). Targets, not measurements: the MPS board's
  check at 150 ms or less (557 ms before item 4), the Jetson board at 0.5 s or less end to end
  (0.66 s before item 5).
- **C. Connectivity** (7 to 9). Dangling tracks and vias, missing connections,
  isolated copper and starved thermals matched KiCad on the
  [235 public boards](BENCHMARKS.md#public-board-comparison-on-2026-12-28).
  Item 7 still needs the private comparison counts. Items 8 and 9 depend on it.
- **D. Copper graphics and text** (10 to 12). Item 10 needs a complete comparison
  of the private board (`complete: true`) or a verified total of 0 unchecked copper
  graphics in the `mps-board` comparison summary.
  Item 11 is done. HyperDRC checks text height, mirroring and stroke thickness.
  The optional font build can generate glyphs from font files.
  Item 12 adds stroke text to the copper checks.
- **E. Courtyards** (13, done). All five courtyard types and the
  `courtyard_clearance` custom rule matched KiCad 10.0.9 on the public boards,
  and `fuzz_courtyard` passed in CI on pull requests #60 and #61.
- **G. The edit loop** (16, 17): incremental re-checking (`--watch`, `--serve`), the plugin on
  top of it, and a measured answer on KiCad's IPC API.
- **H. The long tail** (18 to 20): Item 18 checks intersecting zones and copper
  connection width. Items 19 and 20 check silkscreen and solder mask bridges.

See [the plan](PLAN.md) for the status of items 21 to 160.

- **I. Parity upkeep** (21 to 28 and 123). CI checks every seed in
  [the regression list](../tools/parity_seeds.json). On 2026-12-28 the list had
  126 seeds. These included the first 53 from issue #22, six later cases from that issue,
  15 cases from Group L and four from run 52239740761.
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
- **K. The edit loop, second round** (40 to 51): a board from standard input, a written serve
  protocol, incremental connectivity and creepage, the live board through KiCad's IPC API,
  the plugin as an IPC plugin with markers in the editor, and a package for KiCad's Plugin
  and Content Manager.
- **L. Board and item checks** (52 to 63): scope map of all 67 KiCad finding types (see below),
  track angle and segment length (done), outline validity (`invalid_outline`, `text_on_edge_cuts`,
  done, including pre-KiCad-6 `Edge.Cuts` arcs),
  disabled layers (`item_on_disabled_layer`, done), assertions (`assertion_failure`, done),
  padstacks and net-tie copper (`padstack`, `padstack_invalid`, `through_hole_pad_without_hole`, done),
  footprint definitions (`footprint`, `footprint_type_mismatch`, done), schematic parity from a netlist
  (all seven types, done), net-class microvia sizes (done), and a unit scale check (63 in progress).
  Full scaled geometry waits for KiCad 11 in items 87 and 88. HyperDRC checks text
  variables (56, done) and physical clearance (61, done).
- **M. The rule language** (64 to 71): `fromTo()` (64, done). The report is incomplete if
  the neighbour order can change an evaluated call or the search limit prevents a decision.
  Groups and sheets (done), `getField()` (done), component classes (done), the `'A'` and `'B'`
  forms and old names (done), [rule properties](../tools/kicad_properties.json) (69, done).
  The [rule file comparison](../tools/rule_parity.py) checks acceptance and
  rule selection (70, done). All 5,000 seeds matched KiCad 10.0.9.
  The `disallow` check includes text and graphics (71, done).
- **N. Length and differential pairs** (72 to 78, done): net length as KiCad measures it,
  `length_out_of_range`, `skew_out_of_range`, `too_many_vias`, `diff_pair_gap_out_of_range`,
  `diff_pair_uncoupled_length_too_long`, and tuning profiles.
  The [path selection on vme-wren](BENCHMARKS.md#path-selection-on-vme-wren)
  can cause one missed length finding.
- **O. Polygon sets** (79 to 83). Lee approved [Clipper2](research/polygon-union/README.md)
  on 2026-12-24. The copper sliver, connection width and solder mask checks use the
  [curve conversions](ARCHITECTURE.md#curves-for-polygon-sets).
- **P. Item kinds of KiCad 9 and 10** (84 to 86, done). HyperDRC checks backdrills
  and post-machined layers, reports track ends off a via centre when enabled
  and notes item kinds the reader skips. See the [comparison and bore limits](BENCHMARKS.md#public-board-comparison-on-2026-12-28).
- **Q. KiCad 11** (87 to 97). The reader accepts RC1 boards and reports unsupported
  fields (87, done). The next items cover a second CI baseline when 11.0.0 is released,
  13 new finding types, 6 new rule functions and tools that work without the SWIG module.
- **R. Creepage, second round** (98 to 103, 121, 122, 126 and 127): KiCad's minimum groove width (item 98, done),
  the width in the physical model (item 99, done), the known limit at
  walls (item 100, done), KiCad's reported slot cases (item 101, done), creepage with copper
  graphics and text and a creepage table for a design review (items 102 and 103, done),
  overlapping cutouts and faster
  paths near rounded and filled edges (items 121 and 122, in progress).
  Items 126 and 127 are complete. The physical model separates the two faces of an
  unplated pad. Both models keep paths on a board inside a cutout.
- **S. Reports and integration** (104 to 111 and 124): KiCad's report formats,
  SARIF, a baseline of known findings, `kicad-cli` options and exit codes, project
  DRC exclusions (item 104, done; see the
  [remaining limits](USER_GUIDE.md#4a-findings-that-you-excluded-in-kicad)) and the
  [pre-commit hook and CI example](CI.md) are available.
  You can [compare findings before and after an edit](CI.md#compare-two-saved-boards).
  A C interface and release v0.2.0 are planned.
- **T. Test depth** (112 to 120, 125 and 128): tests by transformation, code that no compared board runs,
  the same report on each platform, older file formats, a second corpus of 37 open-hardware
  boards (`tools/corpus.json`, `tools/corpus.py`, `corpus-weekly.yml`), reader fuzzing, MSVC
  warnings as errors, and a shrinker for real boards (`tools/shrink_board.py`).
  The weekly job also compares five KiCad regression boards (`tools/kicad_qa.json`, item 125).
  Item 128 adds a seeded defect check on a temporary copy of a private board.

Post-v0.2.0 opt-in roadmap (planned 2026-12-31, keeping default KiCad parity untouched):

- **U. Short-term verification and tooling** (129 to 136): rule coverage and vacuous-rule
  audit with monotonic floor-rule decks, headless zone-fill freshness, SMT stencil/hole-fit/
  via-in-pad/tombstoning DFA, assembly variant/BOM/CPL and test-fixture reuse checks,
  exported Gerber X2 and Excellon netlist checks, net-tie bypass/Kelvin/power-corridor
  audits, read-only spatial `probe` queries in `--serve`/`capi.h`/MCP, and deterministic
  closest-point and 3D creepage witness SVGs and offline HTML review dossiers.
- **V. Medium-term physical, electrical and manufacturing analysis** (137 to 144): certified
  3D air clearance and solid DTI under tolerances (needs Lee's Section 3 decision), CAF
  weave-bias and partial-discharge screening, 2.5D DC sheet-resistance/ampacity/Kelvin/N-1
  via survival solver, return-current and decoupling loop-inductance checks, 2D quasi-static
  impedance/crosstalk/phase-skew engine, full IPC-2581C/ODB++/Gerber CAM equivalence,
  multi-board/cable electrical verification, and a stratified Datalog plus exact rational
  simplex relational rule engine.
- **W. Longer-term frontier assurance, 3D assemblies and advanced substrates** (145 to 154):
  proof-carrying `.hdcert` certificates with an independent small-kernel verifier, cross-EDA
  physical equivalence, 3D multi-board/enclosure/coating/potting safety solver, bounded-error
  3D dielectric field solver, correlated manufacturing tolerance-envelope DRC and yield
  bounds, rigid-flex 3D fold kinematics and bend strain, 1 pm multi-scale embedded-die and
  glass-core TGV substrate verification, multi-state SMT electrical safety and power
  sequencing, copy-on-write speculative transactions with a lawful free-space oracle and
  verified fix certificates, and a machine-readable safety assurance dossier.
- **X. Opt-in Local AI DRC companion** (155 to 160): shared offline out-of-process worker
  client and Ed25519-signed `.hrpack` loader (reusing HyperRoute's local models with zero
  weights in Git), `< 5 ms` Board-First instant facts and contextual `?` violation
  explainer, host-gated answer verifier and hash-chained per-claim provenance ledger,
  grammar-constrained (GBNF) `.kicad_dru` rule author/debugger verified by HyperDRC,
  pure-C++ offline PDF datasheet extractor and BOM citation bridge, and debounced Watch
  Mode badge with signed Hardware Design Review Pack export.

## KiCad's finding types

This table shows what HyperDRC does with each finding type of KiCad's DRC. "Checked" means that
HyperDRC gives the type for the item kinds that it reads, and that CI compares it with KiCad.
"Item N" means that item N of [PLAN.md](PLAN.md) adds the type.

Do not edit the table. Change `tools/kicad_types.json`, then run
`python3 tools/kicad_types.py --write`. The pull request that adds a check does this.

<!-- kicad-types:begin (made by tools/kicad_types.py --write; do not edit) -->

KiCad 10.0.9 has 67 finding types: 64 checked, 0 planned, 3 out of scope.

| KiCad type | Status |
|---|---|
| `unconnected_items` | checked |
| `shorting_items` | checked |
| `items_not_allowed` | checked |
| `text_on_edge_cuts` | checked |
| `clearance` | checked (includes `physical_clearance`) |
| `creepage` | checked |
| `tracks_crossing` | checked |
| `copper_edge_clearance` | checked |
| `zones_intersect` | checked |
| `isolated_copper` | checked |
| `starved_thermal` | checked |
| `via_dangling` | checked |
| `track_dangling` | checked |
| `hole_clearance` | checked (includes `physical_hole_clearance`) |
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
| `unresolved_variable` | checked |
| `assertion_failure` | checked |
| `generic_warning` | checked |
| `generic_error` | checked |
| `copper_sliver` | checked |
| `solder_mask_bridge` | checked |
| `silk_over_copper` | checked |
| `silk_edge_clearance` | checked |
| `silk_overlap` | checked |
| `text_height` | checked |
| `text_thickness` | checked (Stroke fonts, verified saved glyphs in board text boxes, and optional outline font files (-DHD_OUTLINE_FONTS=ON). A positive minimum with unresolved glyphs makes the check incomplete.) |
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
