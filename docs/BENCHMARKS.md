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

Notes on the findings, not yet confirmed against KiCad (next section):

- **jetson-agx-thor-baseboard** and **vme-wren** have custom rules (`.kicad_dru`), which
  HyperDRC doesn't apply yet; vme-wren's allow 0.1 mm clearance and 0.2 mm holes under its
  FPGA and DDR, which accounts for findings there.
- **One-Air-Max**'s project sets a 0.508 mm minimum through hole, larger than its 0.4 mm
  via drills; KiCad applies that minimum to via drills too.
- **RoyalBlue54L-Feather** has 183 "blind" vias with a 0.00001 mm drill.

## Against KiCad's DRC

Not measured yet: this environment can't install KiCad. The `kicad-compare` CI job runs
`tools/bench.py` with KiCad 10 on the demos, and its table (KiCad time, speed-up, and
findings both, missed and extra) will be recorded here. Bear in mind that KiCad's DRC also
checks pads, zones, footprints and more, which HyperDRC doesn't yet, so the speed-up is not
like for like until those land; the findings comparison is restricted to the types and items
HyperDRC checks.

## How to reproduce

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
python3 tools/bench.py --hyperdrc build/hyperdrc --demos --json bench.json      # with kicad-cli
python3 tools/bench.py --hyperdrc build/hyperdrc --no-kicad path/to/*.kicad_pcb  # hyperdrc only
```
