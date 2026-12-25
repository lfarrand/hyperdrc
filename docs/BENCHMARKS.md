# Benchmarks

## hyperdrc against KiCad's DRC

KiCad's bundled demos (kicad-source-mirror `7c0933d`, file format 20241229) and the MPS
Switching Cell board (`lfarrand/mps-switching-cell` at `05f48ec`; 12 copper layers, 26 custom
rules), each checked with the rules in its own project and custom rules file. Measured on
2026-11-17 on a 2-core Intel Xeon 2.1 GHz cloud VM, both checkers on the same machine:
hyperdrc a Release build (GCC 13, `-O3`, 2 threads), best of three runs; KiCad 10.0.8
`kicad-cli pcb drc --severity-all --all-track-errors`, one run (the MPS board with its
creepage constraints taken out, `tools/bench.py --no-creepage`: KiCad's creepage check runs
out of memory on it). Times are wall clock for the whole command: reading the files,
checking, writing the report. *Check* is hyperdrc's checker alone.

| Board | File (MB) | Tracks + arcs | Vias | Pads | Zones | hyperdrc (ms) | Check (ms) | KiCad (s) | Speed-up |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| ecc83-pp | 0.2 | 59 | 0 | 33 | 1 | 4 | 0.5 | 0.68 | 170x |
| pic_programmer | 0.6 | 370 | 6 | 247 | 1 | 11 | 2.6 | 0.86 | 78x |
| interf_u | 0.6 | 731 | 84 | 379 | 1 | 11 | 2.7 | 0.76 | 69x |
| StickHub | 1.1 | 1,293 | 87 | 278 | 5 | 19 | 6.0 | 0.83 | 44x |
| complex_hierarchy | 0.9 | 364 | 0 | 165 | 166 | 15 | 5.9 | 0.88 | 59x |
| kit-dev-coldfire-xilinx_5213 | 2.8 | 2,935 | 253 | 825 | 3 | 47 | 12.4 | 1.34 | 29x |
| tinytapeout-demo | 4.5 | 2,143 | 405 | 757 | 2 | 63 | 12.5 | 5.04 | 80x |
| CM5_MINIMA_3 | 3.4 | 2,084 | 444 | 633 | 14 | 55 | 20.7 | 3.44 | 63x |
| RoyalBlue54L-Feather | 3.5 | 943 | 183 | 428 | 269 | 58 | 28.1 | 2.02 | 35x |
| One-Air-Max | 2.4 | 1,654 | 410 | 655 | 37 | 39 | 12.2 | 3.28 | 84x |
| video | 5.8 | 7,932 | 808 | 2,118 | 2 | 103 | 20.8 | 2.57 | 25x |
| jetson-agx-thor-baseboard | 84.8 | 22,151 | 3,235 | 4,862 | 131 | 660 | 219 | 48.2 | 73x |
| vme-wren | 69.6 | 26,650 | 4,374 | 6,883 | 128 | 797 | 264 | 114.2 | 143x |
| MPS_Switching_Cell | 19.9 | 7,066 | 1,497 | 1,649 | 85 | 788 | 557 | 64.7 | 82x |

*Zones* counts copper pours and rule areas, the footprints' own included.

## Findings before the text checks

*Both*, *missed* and *extra* count findings of the types hyperdrc checks (`clearance`,
`shorting_items`, `tracks_crossing`, `hole_clearance`, `hole_to_hole`, `holes_co_located`,
`copper_edge_clearance`, `track_width`, `via_diameter`, `drill_out_of_range`,
`microvia_drill_out_of_range`, `annular_width`, `items_not_allowed`, `creepage`, and since
2026-12-24 `track_angle` and `track_segment_length`) whose items are all
items hyperdrc reads (tracks, arcs, vias, pads, zones, footprints, outline and copper graphics), matched
by type and item UUIDs (`tools/bench.py`). Uppercase and lowercase letters in a UUID
identify the same item. For track angles the comparison keeps both directions and the
number of occurrences. It checks the angle at the precision that KiCad prints.

| Board | Both | Missed | Extra | Beyond KiCad's limit |
|---|---:|---:|---:|---:|
| ecc83-pp, pic_programmer, StickHub, complex_hierarchy, kit-dev-coldfire-xilinx_5213, video, vme-wren, MPS_Switching_Cell | 0 | 0 | 0 | 0 |
| interf_u | 1 | 0 | 0 | 0 |
| CM5_MINIMA_3 | 4 | 0 | 0 | 0 |
| tinytapeout-demo | 12 | 0 | 0 | 0 |
| RoyalBlue54L-Feather | 227 | 0 | 0 | 0 |
| One-Air-Max | 213 | 0 | 0 | 211 |
| jetson-agx-thor-baseboard | 357 | 0 | 0 | 0 |

## Item 11 on macOS

On 2026-12-25, the Release build matched 858 findings on 75 fixtures and 890 on
13 demo boards. KiCad 10.0.9 produced the reference reports on the same Mac.
The checks in scope had no missed findings, extra findings or severity differences.
The counts include 118 text findings. KiCad stopped before it could confirm 222
other findings. The test did not include the private board.

The text comparison includes height and mirroring for all text UUIDs. It compares
thickness for the stroke font. For item 11 the ledger included outline font thickness and copper geometry
findings. KiCad 10.0.9 reported two such thickness findings on
`tinytapeout-demo` on macOS. If both limits fail for one text item, the
comparison counts both findings.

The timing test used `bench.run_hyperdrc` with one thread and alternated the two Release builds.
The table gives the median CPU time of the child process in six runs per build.
Other tests ran on the same Mac. Wall times varied too much for a speed comparison.

The first series preceded the fixes for default field styles and visibility.
The second series includes those fixes. The base for both was `a3b8c67`.

| Board | First change | Second base, ms | Second with item 11, ms | Second change |
|---|---:|---:|---:|---:|
| text_dims | −2.3% | 3.316 | 3.462 | +4.4% |
| CM5_MINIMA_3 | +3.4% | 41.663 | 42.745 | +2.6% |
| tinytapeout-demo | +12.0% | 44.589 | 51.481 | +15.5% |

## Silkscreen checks on macOS

On 2026-12-25, the Release build matched 1,374 findings on 79 fixtures
and 1,641 on all 13 demos. The comparison used saved KiCad 10.0.9 reports
and fresh reports for the two new fixtures. No finding in scope was missing,
extra or different in severity. The test did not include the private board.

The totals include 209 silkscreen findings on the fixtures and 751 on the demos.
KiCad stops at 199 findings per silkscreen type per board. Its reporting limits
across all checks prevented comparison of 343 more findings.

The table gives median process CPU time in ms for six runs of each Release
build with one thread. The base was item 12 (`79d902d`). The two builds ran
in alternating order. Other jobs ran on the same Mac during the test.

| Board | Item 12 (ms) | Item 19 (ms) | Change |
|---|---:|---:|---:|
| silk_edges | 3.188 | 3.346 | +5.0% |
| interf_u | 8.919 | 9.691 | +8.7% |
| CM5_MINIMA_3 | 43.270 | 50.295 | +16.2% |
| tinytapeout-demo | 52.255 | 66.983 | +28.2% |

## Copper text checks

On 2026-12-25, HyperDRC matched 1,165 findings on 77 fixtures and 890 on all
13 demos against KiCad 10.0.9. The two new fixtures added 307 matching findings.
No in-scope finding was missing, extra or different in severity. KiCad stopped at its
limits before it could confirm 222 further findings. The comparison omits knockout
and outline glyph geometry, dimensions, tables and creepage with copper text.

The table gives median process CPU time in ms for six runs per build with one
thread on macOS. The order of the builds alternated. Other jobs ran at the same
time. The first two columns give the changes in two earlier runs of this test.
The last three columns give the final comparison against item 11 (`7227953`).
Item 11 skipped the copper strokes on `text_comb`.

| Board | First change | Second change | Item 11 (ms) | Item 12 (ms) | Final change |
|---|---:|---:|---:|---:|---:|
| text_comb | +68.6% | +42.4% | 4.492 | 6.325 | +40.8% |
| interf_u | −4.6% | +1.4% | 8.979 | 9.012 | +0.4% |
| CM5_MINIMA_3 | −2.7% | +2.0% | 42.164 | 43.143 | +2.3% |

## Test boards

The 80 test boards in `tests/kicad` include the following cases.

- KiCad's limit for each type of finding, vias over vias, touching arcs and co-located holes
- Custom rules, pad shapes, pad rules, holes, zone fills, keepouts, area rules and via types
- Arc centres, turned pads, net assignment, severity of shorts, severity of a pair on several
  layers and hole spacing at a limit
- Text height, effective pen width, mirroring, layer conditions and custom limits
- Silkscreen clearance to labels, graphics, edges, slots and mask openings on both faces
- Copper text, alignment, overbars, multiline text, footprint fields, boxes and area rules
- Solder mask openings, web width, local margins, mask clearance to copper and via tenting
- Track angles in each direction, segment lengths, group membership and sheet membership
- Copper graphics: each shape, net ties, groups and sheets; circles in custom pads; layer names with escapes
- 35 creepage cases, including rotated slots and four project tolerances for curved walls

On 2026-12-24, the combined build for items 52, 53 and 65 matched 650 findings on the 69 test
boards and 812 on the 13 public demos. The 650 matches include all eight findings on
`hole_spacing_limit`. There were no missed findings, extra findings or severity differences
on these boards. KiCad's limits prevented comparison of 222 further findings. This
macOS test used fresh KiCad 10.0.9 reports on the test boards and saved 10.0.9 reports on
the demos. It did not include the private board. The `custom_rules` test deliberately
uses an unsupported `fromTo` rule. HyperDRC reported that check as incomplete.

In a separate test, 230 pairs of pads on different nets overlapped. HyperDRC reported
230 shorts. In five runs, KiCad 10.0.9 reported 199 shorts and 29 to 31 clearances with
a gap of zero. The number depends on when each thread checks the limit. The comparison
counts 199 matches and 31 pairs beyond the limit. The table gives the number of these
pairs that KiCad reported as clearances. The JSON field `clearances_after_short_limit`
lists their UUIDs. The comparison reads the pad number, type and footprint reference
from the board. It checks the full pad description with the displayed net name.
A missing identity or an ambiguous net name leaves the clearance unmatched. The test generates this board in a temporary directory.

On each pull request the CI job compares 200 generated boards and then checks the seeds
in `tools/parity_seeds.json`. The nightly job compares
5,000 more. The random tests require a complete HyperDRC report. Each finding in scope
and its severity must agree with a KiCad result on the same file.

Notes:

- **One-Air-Max**: hyperdrc reports all 410 vias whose 0.4 mm drill is under the project's
  0.508 mm minimum through hole; KiCad stops after 199 findings of a type (499 for
  clearances), so 211 are *beyond KiCad's limit*, not extra.
- **vme-wren** and **MPS_Switching_Cell**: their custom rules relax clearances in areas (under
  the FPGA and DDR on vme-wren) and between named nets; with the rules applied neither had a
  finding in the earlier comparison. The text checks add ten findings on vme-wren. Before custom rules and area functions were applied, hyperdrc reported
  1,280 and 360 findings there that KiCad waives.
- **jetson-agx-thor-baseboard**: the 357 clearance findings are tracks and vias against its
  zone fills; its 34 footprint keepouts bar copper pours and footprints, and nothing breaks
  them.

## Solder mask bridges on macOS

On 2026-12-25, HyperDRC matched 1,214 findings on 78 fixtures and 961 on all
13 demos. The matches included 48 mask bridges on the fixtures and 71 on the
demos. There were no missed findings, extra findings or severity differences.
KiCad stopped at its limits before it could confirm 222 more findings.
The comparison used new KiCad 10.0.9 reports on the fixtures and saved
10.0.9 reports on the demos. It did not include the private board.

On the separate board with 230 pairs of overlapping pads, HyperDRC found
230 shorts and 230 mask bridges. KiCad stopped at 199 for each type.
This gave 398 matches and 62 findings above the limits.

The timing test used one thread on an ARM64 Mac with Apple Clang 21.
It used `bench.run_hyperdrc` and alternated the two Release builds.
The base included items 79, 10, 86, 11 and 12 (tree `1e86a559`).
Each series used the median process CPU time of four runs per build.
Other builds ran at the same time. The variation on video was larger
than the measured change.

| Board | First change | Second change | Final base (ms) | Final with item 20 (ms) | Final change |
|---|---:|---:|---:|---:|---:|
| video | -10.1% | +9.0% | 70.292 | 73.860 | +5.1% |
| vme-wren | +1.3% | -0.9% | 628.124 | 633.608 | +0.9% |
| jetson-agx-thor-baseboard | +2.1% | +0.8% | 515.548 | 533.549 | +3.5% |

## Items 21 to 23 on macOS

On 2026-12-24 we compared this change with `8f79e40` on the same Mac. Both were Release
builds. We used `tools/bench.py --no-kicad` with four HyperDRC threads. The table gives
the median of six runs per build in milliseconds from `timing.total`. We alternated the
order of the two builds. The first series ran during other tests. The second series ran
after those tests.

| Board | Before, busy | After, busy | Before, second series | After, second series |
|---|---:|---:|---:|---:|
| RoyalBlue54L-Feather | 31.033 | 28.699 | 23.043 | 22.708 |
| vme-wren | 681.542 | 708.128 | 245.671 | 247.870 |
| jetson-agx-thor-baseboard | 638.465 | 640.229 | 210.110 | 205.577 |
| creep_round_walls | 0.964 | 0.888 | 0.692 | 0.703 |
| creep_slot_limits | 1.124 | 1.120 | 0.880 | 0.883 |

The vme-wren time increased by 3.9% in the first series and 0.9% in the second.
The Jetson time increased by 0.3% in the first series and decreased by 2.2% in the second.
In the second series the two small boards took 0.011 and 0.003 ms longer. The earlier
build missed three findings on `creep_slot_limits`.

After the corrections for ignored shorts and small slots, we repeated the six runs with
the same baseline and settings. The times below are the medians in milliseconds.

| Board | Before | After | Change |
|---|---:|---:|---:|
| RoyalBlue54L-Feather | 24.457 | 23.923 | −2.2% |
| vme-wren | 250.683 | 258.731 | +3.2% |
| jetson-agx-thor-baseboard | 210.987 | 214.129 | +1.5% |
| creep_round_walls | 0.735 | 0.727 | −1.0% |
| creep_slot_limits | 0.874 | 0.917 | +5.0% |

After the arc checks started to report incomplete geometry, we ran the same test again.
The median for `creep_slot_limits` increased from 0.848 to 0.903 ms (+6.5%).
For `creep_round_walls` it increased from 0.709 to 0.710 ms (+0.2% before rounding).
The other medians decreased by 1.4% on RoyalBlue, 2.6% on vme-wren and 0.1% on Jetson.

We repeated the six runs after the full-circle change. Other builds ran on this Mac
during the test. The table gives the medians in milliseconds. These measurements
include the effect of the other work on the Mac.

| Board | Before | After | Change |
|---|---:|---:|---:|
| RoyalBlue54L-Feather | 23.977 | 24.218 | +1.0% |
| vme-wren | 284.629 | 262.255 | −7.9% |
| jetson-agx-thor-baseboard | 222.241 | 225.824 | +1.6% |
| creep_round_walls | 0.745 | 0.793 | +6.4% |
| creep_slot_limits | 0.955 | 1.010 | +5.8% |

## Polygon sets (item 79)

The [polygon union report](research/polygon-union/README.md) gives the processor times
and the point and area comparisons with KiCad 10.0.9. No DRC check uses the module yet.

On 2026-12-25 we ran `tools/bench.py --no-kicad` on vme-wren on a busy M5 Max.
For three runs of each Apple Clang 21 Release build, median wall time was 14.614 s
at `1771e2a0` and 11.337 s with the module. The two CLI executables were byte-identical.
The spread from 9.915 s to 17.043 s shows the variation under load. These measurements
give no evidence of a change in checker speed.

## What KiCad finds that HyperDRC doesn't check

Every KiCad finding outside the comparison's scope (a type hyperdrc doesn't check, an item it
doesn't read, and every unconnected item) is counted per board by `tools/bench.py` (`ledger`
in its JSON, by type and severity) and summed by family in a table under the comparison, so
the `kicad-compare` job's summary and artifact carry it on every run. From run 44312242400 on
`6d4ceb6` (KiCad 10.0.8, 13 demo boards and 11 fixture boards). KiCad stops at 199 findings
per type per board (499 for `clearance` and `unconnected_items`), so a count that includes a
board at the limit is a floor, marked ≥.

| Family | KiCad types (count) | Total | Boards |
|---|---|---:|---:|
| Library parity | `lib_footprint_issues` ≥1,139, `lib_footprint_mismatch` 1 | ≥1,140 | 13 |
| Silkscreen | `silk_overlap` ≥450, `silk_edge_clearance` 210, `silk_over_copper` 91 | ≥751 | 7 |
| Connectivity | `via_dangling` ≥321, `unconnected_items` 257, `track_dangling` 52, `isolated_copper` 10, `starved_thermal` 2 | ≥642 | 14 |
| Neck width | `connection_width` 193 | 193 | 1 |
| Text | `text_height` 39, `text_thickness` 28, `nonmirrored_text_on_back_layer` 16 | 83 | 5 |
| Solder mask | `solder_mask_bridge` 79 | 79 | 5 |
| Length and pairs | `length_out_of_range` 34, `diff_pair_gap_out_of_range` 28, `diff_pair_uncoupled_length_too_long` 6 | 68 | 1 |
| Courtyards | `courtyards_overlap` 47, `npth_inside_courtyard` 2, `pth_inside_courtyard` 2 | 51 | 6 |
| Padstack and footprint | `padstack_invalid` 24, `padstack` 13, `footprint_type_mismatch` 1 | 38 | 5 |
| Zone outlines | `zones_intersect` 14 | 14 | 3 |
| Other | `clearance` 2 | 2 | 1 |

It agrees with the count made by hand for [PLAN.md](PLAN.md) section 1.1 and adds two
`clearance` findings on One-Air-Max that the hand count missed: F2's pads against a copper
segment drawn inside that footprint on B.Cu, a footprint graphic on a copper layer. HyperDRC
finds these two since item 10 (2026-12-24).

## Stage times

`hyperdrc --timing` puts the time of each stage in the report, and `tools/bench.py` carries
them into its JSON (`hyperdrc_timing`). Measured on 2026-11-18 in a 2-core Intel Xeon 2.1 GHz
cloud container (not the benchmark VM above, and noisier: totals vary by about 10% from run to
run), the 10.0.8 demo files, 2 threads, `--all-track-errors`, the run with the lowest total of
five. Milliseconds:

| Stage | jetson-agx-thor-baseboard | vme-wren |
|---|---:|---:|
| map_file | 65.0 | 58.3 |
| scan | 94.2 | 117.7 |
| parse | 196.0 | 258.3 |
| build_board | 47.6 | 64.4 |
| read_fills | 105.5 | 151.2 |
| read_rules | 2.7 | 3.9 |
| *reading* | *511.0* | *653.8* |
| connectivity | 44.1 | 49.0 |
| area_classes | 0.0 | 9.6 |
| build_shapes | 16.6 | 45.5 |
| broad_phase | 2.5 | 3.2 |
| narrow_phase | 92.2 | 61.0 |
| zones | 113.5 | 178.1 |
| single_item_checks | 11.4 | 2.8 |
| keepouts | 8.0 | 2.3 |
| sort | 0.4 | 0.0 |
| *checking (`seconds`)* | *288.6* | *351.5* |
| write | 2.1 | 0.1 |
| **total** | **803.2** | **1008.3** |

Reading is about two thirds of the run on both, as the Callgrind profile in
[PLAN.md](PLAN.md) found; the serial `scan` alone is 12% of Jetson's run and 12% of vme-wren's.
The stages add up to the total within 0.3%. The timers themselves cost nothing measurable:
under Callgrind, video.kicad_pcb on one thread executes 731.96 million instructions against
731.81 million before (+0.02%), and the best of 30 interleaved Jetson runs is 0.768 s against
0.769 s.

## KiCad's own load and save

The action plugin saves the board before every check, so a check from KiCad's editor costs a
save plus hyperdrc's run. `tools/kicad_io_timing.py` times `pcbnew.LoadBoard` and
`pcbnew.SaveBoard` on the demo boards (best of three, into a temporary folder), in the
`kicad-compare` job (`kicad-io.json` in its artifact).

From run 44312242400 (`kicad-io.json`), on the GitHub Actions runner, not the benchmark VM:

| Board | File (MB) | KiCad load (s) | KiCad save (s) |
|---|---:|---:|---:|
| jetson-agx-thor-baseboard | 84.8 | 6.51 | 3.04 |
| vme-wren | 69.6 | 17.39 | 2.29 |
| video | 5.8 | 0.96 | 0.28 |
| tinytapeout-demo | 4.5 | 0.67 | 0.21 |

The save the plugin forces costs 2 to 3 s on the large boards, more than twice hyperdrc's whole
run on the same runner (0.85 s Jetson, 0.93 s vme-wren). vme-wren takes longer to load than
the larger Jetson file; this is not investigated here. The other demo boards are in the
artifact.

## Where the time goes

On the large boards the file is most of the cost: the Jetson board's 85 MB are 77% footprints
and 16% zone fills. hyperdrc builds only what it checks and reads fill coordinates with a
number-stream fast path; files of 4 MB and more are split across threads (the 2-core VM gains
little from that). The checker itself is a multithreaded uniform grid. On the MPS board most
of the check is custom rule evaluation: its rules require up to 8 mm between some nets, so
the broad phase pairs every shape with everything within 8 mm (1.6 million pairs).

The 0.6 s target for the Jetson board set in the plan for items 4 to 10 is missed on this VM:
0.66 s, against 0.27 s when only tracks, vias and the outline were read.

## How to reproduce

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
python3 tools/bench.py --hyperdrc build/hyperdrc --demos tests/kicad/*.kicad_pcb --json bench.json   # with kicad-cli
python3 tools/bench.py --hyperdrc build/hyperdrc --no-kicad path/to/*.kicad_pcb                       # hyperdrc only
python3 tools/bench.py --hyperdrc build/hyperdrc --no-creepage board.kicad_pcb                         # KiCad without its creepage rules
build/hyperdrc --input board.kicad_pcb -q -v                                                           # stage times on stderr
python3 tools/kicad_io_timing.py --demos --json kicad-io.json                                          # KiCad's load and save (pcbnew)
```
