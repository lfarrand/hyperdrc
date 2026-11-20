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

## Findings: exact match

*Both*, *missed* and *extra* count findings of the types hyperdrc checks (`clearance`,
`shorting_items`, `tracks_crossing`, `hole_clearance`, `hole_to_hole`, `holes_co_located`,
`copper_edge_clearance`, `track_width`, `via_diameter`, `drill_out_of_range`,
`microvia_drill_out_of_range`, `annular_width`, `items_not_allowed`, `creepage`) whose items are all
items hyperdrc reads (tracks, arcs, vias, pads, zones, footprints, outline graphics), matched
by type and item uuids (`tools/bench.py`).

| Board | Both | Missed | Extra | Beyond KiCad's limit |
|---|---:|---:|---:|---:|
| ecc83-pp, pic_programmer, StickHub, complex_hierarchy, kit-dev-coldfire-xilinx_5213, video, vme-wren, MPS_Switching_Cell | 0 | 0 | 0 | 0 |
| interf_u | 1 | 0 | 0 | 0 |
| CM5_MINIMA_3 | 4 | 0 | 0 | 0 |
| tinytapeout-demo | 12 | 0 | 0 | 0 |
| RoyalBlue54L-Feather | 227 | 0 | 0 | 0 |
| One-Air-Max | 211 | 0 | 0 | 211 |
| jetson-agx-thor-baseboard | 357 | 0 | 0 | 0 |

and on the 39 fixture boards in `tests/kicad`, each isolating a case where the two must
agree:
- KiCad's per-type finding limit, via over via, arcs that touch, co-located holes;
- custom rules, pad shapes, pad rules (free pads included), pad holes, zone fills, keepouts,
  area rules, via types;
- two answers once verified only by hand, arcs in both directions, touching at a distance of 0,
  what randomised parity found, no hole to hole rule;
- 22 creepage cases (one a via re-netted by propagation, from the nightly run of 2026-11-20).

They give 346 findings both, none missed, none extra (locally on 2026-11-20, KiCad 10.0.8). Randomised
parity adds 200 generated boards on every pull request and 5,000 new ones nightly (998 s for
the first, run 44424503526). **No missed and no extra findings anywhere**; the
`kicad-compare` CI job fails on either.

Notes:

- **One-Air-Max**: hyperdrc reports all 410 vias whose 0.4 mm drill is under the project's
  0.508 mm minimum through hole; KiCad stops after 199 findings of a type (500 for
  clearances), so 211 are *beyond KiCad's limit*, not extra.
- **vme-wren** and **MPS_Switching_Cell**: their custom rules relax clearances in areas (under
  the FPGA and DDR on vme-wren) and between named nets; with the rules applied neither has a
  finding in scope. Before custom rules and area functions were applied, hyperdrc reported
  1,280 and 360 findings there that KiCad waives.
- **jetson-agx-thor-baseboard**: the 357 clearance findings are tracks and vias against its
  zone fills; its 34 footprint keepouts bar copper pours and footprints, and nothing breaks
  them.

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
segment drawn inside that footprint on B.Cu, a footprint graphic on a copper layer (item 10).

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
