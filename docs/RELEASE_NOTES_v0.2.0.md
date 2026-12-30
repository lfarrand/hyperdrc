# HyperDRC v0.2.0 release candidate

This candidate uses KiCad 10.0.9 as the reference. It adds one package for the
KiCad Plugin and Content Manager (PCM). The package contains the SWIG action
plugin and four executables. The plugin selects the executable for your computer.
See the [installation instructions](USER_GUIDE.md#1-get-it).

## Scope

HyperDRC checks 54 of the 67 KiCad DRC finding types on the items that it reads.
The [scope table](ROADMAP.md) gives the status of each type. The checks include
copper clearance, creepage, holes, tracks, vias, board outlines, pads, courtyards,
connectivity, zone fills, text and differential pairs. Schematic checks require
a netlist. The checker reads project settings and custom rules.

This candidate does not check these 13 types.

- Copper and zones include `copper_sliver`, `connection_width` and `zones_intersect`.
- Silkscreen and solder mask include `silk_over_copper`, `silk_edge_clearance`,
  `silk_overlap` and `solder_mask_bridge`.
- Other planned checks include `unresolved_variable`, `generic_warning` and `generic_error`.
- Library checks include `lib_footprint_issues` and `lib_footprint_mismatch`.
- KiCad uses `tuning_profile_track_geometries` for severity only.

Use KiCad DRC for the final check. See the [user guide](USER_GUIDE.md) for
limits on geometry, rules and zone fills. If a check is incomplete, the report
shows `"complete": false` and gives the causes. The checker returns 3 for an
incomplete check without violations. It returns 2 for violations.

KiCad can give different results for the same board. The parity tool accepts
an alternate KiCad result only if it matches the original HyperDRC report.
The tool records this case as `kicad_varies`. See `tools/parity_fuzz_ignore.json`
for the documented exception.

## Archives

The workflow makes a pair of ZIP files for each of `windows-x86_64`,
`linux-x86_64`, `macos-arm64` and `macos-x86_64`.

- `hyperdrc-<tag>-<platform>.zip` contains the command-line checker and the README.
- `hyperdrc-kicad-plugin-<tag>-<platform>.zip` contains the SWIG plugin and its checker.

The separate `hyperdrc-pcm-<tag>.zip` contains the plugin, metadata, a 64 × 64 icon
and all four executables in `plugins/bin/<platform>/`. The adjacent `.sha256` file
gives the checksum. Each archive includes the license and notice for
AGPL-3.0-or-later.

## Candidate checks

Use the manual release workflow on a commit that passed CI. Use the label
`v0.2.0-rc` for the candidate. The manual workflow does not publish a release.

The workflow checks the archive layout, executable headers, plugin imports and
host selection. It checks the Mach-O slices for the specified macOS CPU.
The Intel macOS job inspects the files only. The other three systems run
the extracted checker on a board with known violations.

Use only trusted archives. Both tools import Python code from the plugin ZIP
even with `--inspect-only`. These commands check the Windows candidate.

```sh
python3 tools/check_release_zip.py --expect-exit 2 --min-violations 1 \
  dist/hyperdrc-v0.2.0-rc-windows-x86_64.zip \
  dist/hyperdrc-kicad-plugin-v0.2.0-rc-windows-x86_64.zip
python3 tools/check_pcm.py --expect-exit 2 --min-violations 1 \
  --sha256 dist/hyperdrc-pcm-v0.2.0-rc.zip.sha256 dist/hyperdrc-pcm-v0.2.0-rc.zip
```

Lee submits the PCM package after the live plugin check. After items 24 and 50,
Lee can push the `v0.2.0` tag on the selected commit. The tag starts the release workflow.
