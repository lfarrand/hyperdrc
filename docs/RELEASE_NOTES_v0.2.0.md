# HyperDRC v0.2.0 Release Notes (Draft)

> **Draft notice:** These release notes describe HyperDRC v0.2.0 as prepared on the merge train
> (including Groups B through K and release packaging items 50 and 111). Verify a candidate
> build via `workflow_dispatch` on all three operating systems before Lee pushes the `v0.2.0`
> tag.

## Summary

HyperDRC v0.2.0 extends the v0.1 checker with full pad, zone fill, connectivity, copper
graphic, text, length/skew, differential-pair, tuning-profile, keepout, custom rule, and
surface creepage checks, plus incremental `--serve` checking, a C API, SWIG and KiCad 10 IPC
plugins, deterministic cross-platform reports, and KiCad 10.0.9 parity. Use HyperDRC for fast
checks after each layout edit, and use KiCad's DRC for final sign-off.

## Highlights since v0.1

- **KiCad 10.0.9 parity and randomized testing.** CI checks 13 demo boards, 253 fixture
  boards, 200 fixed randomized seeds, and all seeds in `tools/parity_seeds.json`. It fails
  on missed or extra findings and severity differences in the checked scope. KiCad can give
  different answers for the same board when choosing a net for touching copper without a
  pad or choosing between equal creepage paths. For this nondeterminism, the fuzzer reruns
  KiCad on the same files and reports a seed as `kicad_varies` without failing only if an
  alternate KiCad result matches the original HyperDRC report. See `tools/parity_fuzz_ignore.json`.
- **Exact surface creepage:** HyperDRC computes exact shortest paths over both outer faces
  and through slots, cutouts, and unplated holes (physical model by default, or KiCad 10.0.9's
  model with `--creepage-kicad`).
- **Connectivity, copper graphics, text, and tuning checks:** Adds `unconnected_items`,
  `track_dangling`, `via_dangling`, `isolated_copper`, `starved_thermal`, copper graphics,
  stroke and verified outline-font text checks (`text_height`, `text_thickness`, front/back
  mirroring), `length_out_of_range`, `skew_out_of_range`, `too_many_vias`,
  `diff_pair_gap_out_of_range`, `diff_pair_uncoupled_length_too_long`, and
  `missing_tuning_profile`.
- **Footprints, pads, zones, and custom rules:** Supports all pad shapes, padstacks, slots,
  net ties, zone fills, rule areas (keepouts), courtyards, and `.kicad_dru` custom rules,
  including `fromTo()`, `track_angle`, `track_segment_length`, `memberOfGroup()`,
  `memberOfSheet()`, `memberOfSheetOrChildren()`, and KiCad 10.0.9 zone query semantics.
- **Edit loop, incremental `--serve`, and KiCad plugins:** Adds stdin input (`--input -`),
  persistent `--serve` mode (Protocol v1 with JSON Schemas in `docs/schema/`), incremental
  connectivity, creepage, and zone-refill updates, a static and shared C API
  (`include/hd/capi.h`), an updated SWIG action plugin (KiCad 9 and 10), and a KiCad 10.0.9
  IPC plugin (`kicad_plugin/plugin.json`, `toolbar.py`, `ipc_action.py`) with opt-in
  background checking and DRC marker injection.
- **Faster reader and broad phase:** Adds a wide-scanning parallel reader, per-item
  broad-phase margins, a compiled rule evaluator, batched narrow-phase checks, and a
  per-commit Callgrind instruction budget gate (`tools/bench_history.py`).
- **Cross-platform determinism and older formats:** CI verifies byte-identical reports across
  Linux x86-64, Windows x86-64, and macOS arm64 (`tools/platform_reports.py`) and checks
  KiCad 5 to 9 demo boards against their KiCad 10 upgraded copies (`tools/old_formats.py`).
- **Release and PCM archive verification:** Adds `tools/check_release_zip.py`,
  `tools/check_pcm.py`, multi-platform SWIG PCM packaging (`kicad_plugin/pcm/metadata.json`),
  and candidate builds through `workflow_dispatch` with no publication.

## Checked in this release

KiCad 10.0.9 defines 67 DRC finding types (`tools/kicad_types.json`). HyperDRC checks 57
types on the item kinds that it reads:

- **Copper, clearance, slivers, and zones:** `clearance`, `shorting_items`, `tracks_crossing`,
  `copper_edge_clearance`, `copper_sliver`, `connection_width`, `zones_intersect`, `creepage`.
- **Holes and drills:** `hole_clearance`, `hole_to_hole`, `holes_co_located`,
  `drill_out_of_range`, `microvia_drill_out_of_range`, `annular_width`.
- **Tracks, vias, outlines, and keepouts:** `track_width`, `track_angle`, `track_segment_length`,
  `track_not_centered_on_via`, `track_on_post_machined_layer`, `via_diameter`,
  `items_not_allowed`, `invalid_outline`, `text_on_edge_cuts`, `item_on_disabled_layer`.
- **Connectivity and zones:** `unconnected_items`, `track_dangling`, `via_dangling`,
  `isolated_copper`, `starved_thermal`.
- **Courtyards, footprints, padstacks, and netlist parity:** `courtyards_overlap`,
  `missing_courtyard`, `malformed_courtyard`, `pth_inside_courtyard`, `npth_inside_courtyard`,
  `padstack`, `padstack_invalid`, `through_hole_pad_without_hole`, `footprint`,
  `footprint_type_mismatch`, `duplicate_footprints`, `missing_footprint`, `extra_footprint`,
  `net_conflict`, `footprint_symbol_mismatch`, `footprint_filters_mismatch`,
  `footprint_symbol_field_mismatch`, `assertion_failure`.
- **Length, skew, and differential pairs:** `length_out_of_range`, `skew_out_of_range`,
  `too_many_vias`, `diff_pair_gap_out_of_range`, `diff_pair_uncoupled_length_too_long`,
  `missing_tuning_profile`.
- **Text:** `text_height`, `text_thickness`, `mirrored_text_on_front_layer`,
  `nonmirrored_text_on_back_layer`.

Supported inputs:

- `.kicad_pcb` files in KiCad 5 to 10 formats (tracks, arcs, vias, footprints, pads, copper
  graphics, text, filled zones, rule areas, board outlines).
- `.kicad_pro` constraints, net classes (including KiCad 9 priorities and patterns), diff pair
  gaps, tuning profiles, and rule severities.
- `.kicad_dru` custom rules with item, net, class, layer, area, courtyard, group, sheet,
  `getField()`, component class, and `fromTo()` conditions.
- KiCad netlists (`.net`) for schematic parity checks.

## Known limits and what is not checked yet

HyperDRC fails closed: when a board contains geometry or a rule that HyperDRC does not fully
evaluate, the report sets `"complete": false`, lists each cause in `notes`, and exits with
code `3` when no violation is found.

Not checked in this release (7 planned types and 3 out-of-scope types in
`tools/kicad_types.json`):

- **Silkscreen and solder mask:** `silk_over_copper`, `silk_edge_clearance`, `silk_overlap`,
  `solder_mask_bridge`.
- **Other planned checks:** `unresolved_variable`, `generic_warning`, `generic_error`.
- **Out of scope:** `lib_footprint_issues`, `lib_footprint_mismatch` (these checks need the
  footprint libraries), and `tuning_profile_track_geometries` (severity bucket applied to
  width, gap, and clearance rules).
- **Incomplete geometry cases:** Unresolved outline-font glyphs, large-radius arcs and circles
  (radius about 1.074 m or more), three-point arcs with equal ends, pre-KiCad-6 outline arcs,
  unfilled zones, backdrills/post-machining, ambiguous `fromTo()` paths, and time-domain
  (`ps`/`fs`) length or skew limits.

## Before publication

Run the release workflow via `workflow_dispatch` on a commit with a green `ci` run and verify
all four CLI ZIPs, all four single-platform SWIG plugin ZIPs, and the multi-platform SWIG PCM
package across Linux x86-64, Windows x86-64, and macOS arm64 (and static inspection of
macOS x86-64). The numeric version in the release tag must match `PROJECT_VERSION` (`0.2.0`)
in `CMakeLists.txt`, the checker binary, and `kicad_plugin/pcm/metadata.json`. Lee pushes the
`v0.2.0` release tag.

## Release archives and verification

Each release publishes nine ZIP archives and one checksum file across Linux x86-64, Windows
x86-64, macOS arm64, and macOS x86-64:

- `hyperdrc-<tag>-<platform>.zip`: command-line `hyperdrc` binary, `README.md`, `LICENSE`,
  and `NOTICE`.
- `hyperdrc-kicad-plugin-<tag>-<platform>.zip`: single-platform KiCad **SWIG** action plugin
  (`hyperdrc/*.py`), bundled binary (`hyperdrc/bin/hyperdrc[.exe]`), `LICENSE`, and `NOTICE`.
- `hyperdrc-pcm-<tag>.zip` and `hyperdrc-pcm-<tag>.zip.sha256`: multi-platform KiCad **SWIG**
  Plugin and Content Manager package (`runtime: "swig"`, KiCad 9 and 10) with all four
  platform binaries (`plugins/bin/<platform-arch>/`), `metadata.json`, and
  `resources/icon.png`.

Both plugin ZIP archives target KiCad's **SWIG** runtime only. For the **KiCad 10.0.9 IPC
plugin**, copy the `kicad_plugin/` folder (`plugin.json`, `toolbar.py`, `requirements.txt`,
`hyperdrc.png`, and `hyperdrc/`) from the source tree into KiCad's IPC plugins folder.

Before publication, the release workflow runs `tools/check_release_zip.py` and
`tools/check_pcm.py` on every archive to verify archive integrity, reject unsafe paths, check
POSIX execute permissions and OS/architecture headers, and verify plugin imports and binary
selection. For universal macOS binaries, both tools check each slice and require one for
the target CPU. The release ZIP checker also verifies the layout against the archive name.
Unless `--inspect-only` is passed, the tools require a matching host, run the extracted
binary on `tests/kicad/pad_rules.kicad_pcb` and compare its version with the numeric release
tag in the ZIP filename or the version in PCM metadata. You can run the same checks locally:

```bash
python3 tools/check_release_zip.py --board tests/kicad/pad_rules.kicad_pcb \
  --expect-exit 2 --min-violations 1 dist/hyperdrc-v0.2.0-linux-x86_64.zip \
  dist/hyperdrc-kicad-plugin-v0.2.0-linux-x86_64.zip
python3 tools/check_pcm.py --sha256 dist/hyperdrc-pcm-v0.2.0.zip.sha256 \
  --board tests/kicad/pad_rules.kicad_pcb --expect-exit 2 --min-violations 1 \
  dist/hyperdrc-pcm-v0.2.0.zip
```

## Licence

GNU Affero General Public License v3.0 or later (`AGPL-3.0-or-later`). See `LICENSE` and
`NOTICE` in each archive.
