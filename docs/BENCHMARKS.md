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
`microvia_drill_out_of_range`, `annular_width`, `items_not_allowed`) whose items are all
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

and on the 11 fixture boards in `tests/kicad` (each isolating a case where the two must
agree: KiCad's per-type finding limit, via over via, arcs that touch, co-located holes,
custom rules, pad shapes, pad rules, pad holes, zone fills, keepouts, area rules), 264 findings
both, none missed, none extra. **No missed and no extra findings anywhere**; the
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
```
