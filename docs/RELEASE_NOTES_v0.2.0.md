# HyperDRC v0.2.0 Release Notes (Draft)

> **Draft notice:** These release notes match `main` at `6771b35`. Review the pending items
> section and update the version string (`0.1.0` to `0.2.0` in `CMakeLists.txt`,
> `include/hd/report.hpp`, and `src/cli.cpp`) before you push the `v0.2.0` tag.

## Summary

HyperDRC v0.2.0 extends the v0.1 checker with full pad, zone fill, keepout, custom rule, and
surface creepage checks, plus deterministic cross-platform reports and KiCad 10.0.9 parity.
Use HyperDRC for fast checks after each layout edit, and use KiCad's DRC for final sign-off.

## Highlights since v0.1

- **KiCad 10.0.9 parity and randomized testing:** CI compares HyperDRC against KiCad 10.0.9
  on 13 demo boards, 58 fixture boards, 200 fixed randomized seeds, and all seeds in
  `tools/parity_seeds.json` with zero missed findings, zero extra findings, and zero severity
  differences in its checked scope.
- **Exact surface creepage:** HyperDRC computes exact shortest paths over both outer faces
  and through slots, cutouts, and unplated holes (physical model by default, or KiCad 10.0.9's
  model with `--creepage-kicad`).
- **Footprints, pads, zones, and custom rules:** Supports all pad shapes, padstacks, slots,
  net ties, zone fills, rule areas (keepouts), courtyards, and `.kicad_dru` custom rules,
  including `track_angle`, `track_segment_length`, `memberOfGroup()`, `memberOfSheet()`, and
  `memberOfSheetOrChildren()`.
- **Faster reader and broad phase:** Adds a one-pass wide-scanning reader, per-item
  broad-phase margins, a flat constraint cache, and a per-commit Callgrind instruction budget
  gate (`tools/bench_history.py`).
- **Cross-platform determinism and older formats:** CI verifies byte-identical reports across
  Linux x86-64, Windows x86-64, and macOS arm64 (`tools/platform_reports.py`) and checks
  KiCad 6 to 9 demo boards against their KiCad 10 upgraded copies (`tools/old_formats.py`).
- **Release archive verification:** Adds `tools/check_release_zip.py` and candidate builds
  through `workflow_dispatch` with no publication.

## Checked in this release

KiCad 10.0.9 defines 67 DRC finding types (`tools/kicad_types.json`). HyperDRC checks 16
types on the item kinds that it reads:

- **Copper and clearance:** `clearance`, `shorting_items`, `tracks_crossing`,
  `copper_edge_clearance`, `creepage`.
- **Holes and drills:** `hole_clearance`, `hole_to_hole`, `holes_co_located`,
  `drill_out_of_range`, `microvia_drill_out_of_range`, `annular_width`.
- **Tracks, vias, and keepouts:** `track_width`, `track_angle`, `track_segment_length`,
  `via_diameter`, `items_not_allowed`.

Supported inputs:

- `.kicad_pcb` files in KiCad 6 to 10 formats (tracks, arcs, vias, footprints, pads, filled
  zones, rule areas, board outlines).
- `.kicad_pro` constraints, net classes (including KiCad 9 priorities and patterns), diff pair
  gaps, and rule severities.
- `.kicad_dru` custom rules with item, net, class, layer, area, courtyard, group, and sheet
  conditions.

## Known limits and what is not checked yet

HyperDRC fails closed: when a board contains geometry or a rule that HyperDRC does not fully
evaluate, the report sets `"complete": false`, lists each cause in `notes`, and exits with
code `3` when no violation is found.

Not checked in this release (49 planned types and 2 out-of-scope types in
`tools/kicad_types.json`):

- **Connectivity:** `unconnected_items`, `track_dangling`, `via_dangling`, `isolated_copper`,
  `starved_thermal`.
- **Copper graphics and text:** Graphics and text on copper layers (`text_height`,
  `text_thickness`, `mirrored_text_on_front_layer`, `nonmirrored_text_on_back_layer`), and
  `disallow text` / `disallow graphic` rules. A board with copper graphics or text marks
  creepage incomplete.
- **Courtyards, silkscreen, solder mask, and copper slivers:** `courtyards_overlap`,
  `missing_courtyard`, `malformed_courtyard`, `pth_inside_courtyard`, `npth_inside_courtyard`,
  `silk_over_copper`, `silk_edge_clearance`, `silk_overlap`, `solder_mask_bridge`,
  `copper_sliver`.
- **Connection width and intersecting zones:** `connection_width`, `zones_intersect`.
- **Length, skew, and differential pair tuning:** `length_out_of_range`, `skew_out_of_range`,
  `too_many_vias`, `diff_pair_gap_out_of_range`, `diff_pair_uncoupled_length_too_long`,
  `missing_tuning_profile`, `tuning_profile_track_geometries`.
- **Other board, footprint, and schematic checks:** `invalid_outline`, `text_on_edge_cuts`,
  `item_on_disabled_layer`, `unresolved_variable`, `assertion_failure`, `generic_warning`,
  `generic_error`, `padstack`, `padstack_invalid`, `through_hole_pad_without_hole`,
  `footprint`, `footprint_type_mismatch`, `track_on_post_machined_layer`,
  `track_not_centered_on_via`, and schematic netlist parity checks (`duplicate_footprints`,
  `missing_footprint`, `extra_footprint`, `net_conflict`, `footprint_symbol_mismatch`,
  `footprint_filters_mismatch`, `footprint_symbol_field_mismatch`).
- **Out of scope:** `lib_footprint_issues` and `lib_footprint_mismatch` (these checks need the
  footprint libraries).
- **Incomplete geometry cases:** Arcs in `Edge.Cuts` polygons, large-radius arcs and circles
  (radius about 1.074 m or more), three-point arcs with equal ends, Bezier curves on
  `Edge.Cuts`, pre-KiCad-6 arcs, unfilled zones, and custom rule functions not yet implemented
  (`fromTo()`, `getField()`, component classes, `'A'`/`'B'` area forms).

## Pending items under review before tagging v0.2.0

The items below are not merged into `main` at `5593b38`. Update this file if any of them merge
before Lee creates and pushes the `v0.2.0` tag:

- Plan items 15, 24, 52, 53, and 65 (final CI close-out on `main`).
- Plan item 18 and item 79 (Clipper2 polygon union, `connection_width`, and `zones_intersect`).
- Plan item 103 (`--creepage-table` export for design reviews).
- Plan item 120 (`tools/shrink_board.py` real-board shrinker).
- Pre-tag version bump (`0.1.0` to `0.2.0` in `CMakeLists.txt`, `include/hd/report.hpp`, and
  `src/cli.cpp`).

## Release archives and verification

Each release publishes nine ZIP archives and one checksum file across Linux x86-64, Windows
x86-64, macOS arm64, and macOS x86-64:

- `hyperdrc-<tag>-<platform>.zip`: command-line `hyperdrc` binary, `README.md`, `LICENSE`,
  and `NOTICE`.
- `hyperdrc-kicad-plugin-<tag>-<platform>.zip`: KiCad action plugin (`hyperdrc/*.py`),
  bundled binary (`hyperdrc/bin/hyperdrc[.exe]`), `LICENSE`, and `NOTICE`.
- `hyperdrc-pcm-<tag>.zip` and `hyperdrc-pcm-<tag>.zip.sha256`: multi-platform KiCad Plugin
  and Content Manager package with all four platform binaries (`plugins/bin/<platform-arch>/`),
  `metadata.json`, and `resources/icon.png`.

Before publication, the release workflow runs `tools/check_release_zip.py` and
`tools/check_pcm.py` on every archive to verify archive integrity, reject unsafe paths, check
POSIX execute permissions and binary headers, and run the extracted binary on
`tests/kicad/pad_rules.kicad_pcb`. You can run the same checks locally:

```bash
python3 tools/check_release_zip.py --board tests/kicad/pad_rules.kicad_pcb \
  --expect-exit 2 --min-violations 1 dist/hyperdrc-*.zip
python3 tools/check_pcm.py --sha256 dist/hyperdrc-pcm-<tag>.zip.sha256 \
  --board tests/kicad/pad_rules.kicad_pcb --expect-exit 2 --min-violations 1 \
  dist/hyperdrc-pcm-<tag>.zip
```

## Licence

GNU Affero General Public License v3.0 or later (`AGPL-3.0-or-later`). See `LICENSE` and
`NOTICE` in each archive.
