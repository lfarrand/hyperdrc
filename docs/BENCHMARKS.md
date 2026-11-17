# Benchmarks

## hyperdrc on KiCad's demo boards

KiCad's bundled demos at kicad-source-mirror `7c0933d` (2026-11-17; file format 20241229),
each checked with the rules in its own project. Measured on a 2-core Intel Xeon 2.1 GHz cloud
VM; Release build (GCC 13, `-O3`); best of three runs. *Total* is the whole command (reading
the files, checking, writing the JSON report); *check* is the checker alone.

| Board | File (MB) | Tracks + arcs | Vias | Outline items | Total (ms) | Check (ms) | Findings |
|---|---:|---:|---:|---:|---:|---:|---|
| ecc83-pp | 0.2 | 59 | 0 | 4 | 6 | 0.3 | none |
| pic_programmer | 0.6 | 370 | 6 | 5 | 7 | 0.3 | none |
| interf_u | 0.6 | 731 | 84 | 9 | 8 | 0.5 | none |
| StickHub | 1.1 | 1,293 | 87 | 20 | 12 | 1.1 | none |
| kit-dev-coldfire-xilinx_5213 | 2.8 | 2,935 | 253 | 4 | 20 | 1.5 | none |
| tinytapeout-demo | 4.5 | 2,143 | 405 | 11 | 23 | 1.3 | none |
| CM5_MINIMA_3 | 3.4 | 2,084 | 444 | 30 | 23 | 2.1 | none |
| RoyalBlue54L-Feather | 3.5 | 943 | 183 | 8 | 17 | 1.0 | drill_out_of_range 183 |
| One-Air-Max | 2.4 | 1,654 | 410 | 58 | 21 | 1.9 | clearance 3, drill_out_of_range 410 |
| video | 5.8 | 7,932 | 808 | 22 | 44 | 3.8 | none |
| jetson-agx-thor-baseboard | 84.8 | 22,151 | 3,235 | 6 | 268 | 20.9 | clearance 31 |
| vme-wren | 69.6 | 26,650 | 4,374 | 29 | 283 | 39.9 | clearance 504, drill_out_of_range 853, shorting_items 1 |

Also measured on the same VM: the MPS Switching Cell board (`lfarrand/mps-switching-cell` at
`05f48ec`; 19.9 MB, 12 copper layers, 7,066 tracks and arcs, 1,497 vias): 100 ms total, 17 ms
check, 360 `clearance` findings, all waived on that board by its custom rule "Floating domain
internal low-voltage clearance (item 16)", which HyperDRC doesn't apply yet. KiCad's full DRC
of that board ran out of memory in its creepage check
([research/mps-switching-cell](research/mps-switching-cell/README.md)).

Notes on the findings (compared with KiCad in the next section):

- **jetson-agx-thor-baseboard** and **vme-wren** have custom rules (`.kicad_dru`), which
  HyperDRC doesn't apply yet; vme-wren's allow 0.1 mm clearance and 0.2 mm holes under its
  FPGA and DDR, which accounts for findings there.
- **One-Air-Max**'s project sets a 0.508 mm minimum through hole, larger than its 0.4 mm
  via drills; KiCad applies that minimum to via drills too.
- **RoyalBlue54L-Feather** has 183 "blind" vias with a 0.00001 mm drill.

## Against KiCad's DRC

From the `kicad-compare` CI job (GitHub `ubuntu-24.04` runner, 4 cores, KiCad 10 from the
KiCad PPA and its bundled demos, first run on 2026-11-17). Both times are wall clock for the
whole command, process start included. *Both*, *missed* and *extra* count findings of the
types hyperdrc checks whose items are all tracks, arcs, vias or outline graphics, matched by
type and item uuids (see `tools/bench.py`).

| Board | hyperdrc (s) | KiCad DRC (s) | Speed-up | Both | Missed | Extra |
|---|---:|---:|---:|---:|---:|---:|
| ecc83-pp | 0.003 | 0.70 | 239x | 0 | 0 | 0 |
| interf_u | 0.007 | 0.79 | 119x | 0 | 0 | 0 |
| pic_programmer | 0.005 | 0.84 | 164x | 0 | 0 | 0 |
| StickHub | 0.010 | 0.86 | 84x | 0 | 0 | 0 |
| complex_hierarchy | 0.006 | 0.90 | 156x | 0 | 0 | 0 |
| kit-dev-coldfire-xilinx_5213 | 0.020 | 1.34 | 67x | 0 | 0 | 0 |
| video | 0.045 | 2.20 | 49x | 0 | 0 | 0 |
| CM5_MINIMA_3 | 0.021 | 3.61 | 169x | 0 | 0 | 0 |
| tinytapeout-demo | 0.021 | 5.12 | 239x | 0 | 0 | 0 |
| RoyalBlue54L-Feather | 0.015 | 2.14 | 140x | 183 | 0 | 0 |
| One-Air-Max | 0.018 | 4.36 | 244x | 201 | 0 | 212 |
| vme-wren | 0.301 | 152.15 | 505x | 0 | 0 | 1,358 |
| jetson-agx-thor-baseboard | 0.286 | 70.20 | 245x | 0 | 0 | 31 |

**No missed findings** on any board. The extras:

- **vme-wren** (1,358) and **jetson-agx-thor-baseboard** (31): both boards have custom rules
  (`.kicad_dru`) that relax clearances and hole sizes in places; HyperDRC doesn't apply
  custom rules yet (roadmap item 4), so these are expected.
- **One-Air-Max** (211 `drill_out_of_range`, 1 `clearance`): KiCad flags 199 of the board's
  410 vias for drill size and HyperDRC flags all 410. Not yet explained; next on the parity
  list (roadmap item 1).

The speed-up is not like for like yet: KiCad's DRC also checks pads, zones, footprints,
connectivity and more, which HyperDRC doesn't. It shows what a re-check of the routing costs.

## How to reproduce

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
python3 tools/bench.py --hyperdrc build/hyperdrc --demos --json bench.json      # with kicad-cli
python3 tools/bench.py --hyperdrc build/hyperdrc --no-kicad path/to/*.kicad_pcb  # hyperdrc only
python3 tools/bench.py --hyperdrc build/hyperdrc --no-creepage board.kicad_pcb    # KiCad without its creepage rules
```
