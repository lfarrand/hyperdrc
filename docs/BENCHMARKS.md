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
`microvia_drill_out_of_range`, `annular_width`, `items_not_allowed`, `creepage`, and since
2026-12-24 `track_angle` and `track_segment_length`) whose items are all
items hyperdrc reads (tracks, arcs, vias, pads, zones, footprints, outline graphics), matched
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
| One-Air-Max | 211 | 0 | 0 | 211 |
| jetson-agx-thor-baseboard | 357 | 0 | 0 | 0 |

The 69 test boards in `tests/kicad` include the following cases.

- KiCad's limit for each type of finding, vias over vias, touching arcs and co-located holes
- Custom rules, pad shapes, pad rules, holes, zone fills, keepouts, area rules and via types
- Arc centres, turned pads, net assignment, severity of shorts, severity of a pair on several
  layers and hole spacing at a limit
- Track angles in each direction, segment lengths, group membership and sheet membership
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
  the FPGA and DDR on vme-wren) and between named nets; with the rules applied neither has a
  finding in scope. Before custom rules and area functions were applied, hyperdrc reported
  1,280 and 360 findings there that KiCad waives.
- **jetson-agx-thor-baseboard**: the 357 clearance findings are tracks and vias against its
  zone fills; its 34 footprint keepouts bar copper pours and footprints, and nothing breaks
  them.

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

### The reader of item 5, before and after

Measured on 2026-12-23 and 2026-12-24 on macOS 27.3 (18 cores, Apple clang 21, Release), with the
10.0.9 demo files. *Before* is commit `415a7b9`. **The host was very busy: the load average was
250 to 350.** Thus this section gives no wall times for the full run. It gives the instructions
that the whole process executed and its peak memory footprint (`/usr/bin/time -l`, the run with
the fewest instructions of three). The load of other programs changes these numbers very little.
They show the work that is saved, not the time.

| Board | Threads | Instructions before (10⁹) | After (10⁹) | Change | Peak footprint before (MB) | After (MB) |
|---|---:|---:|---:|---:|---:|---:|
| jetson-agx-thor-baseboard | 1 | 5.84 | 4.52 | -23% | 310 | 305 |
| jetson-agx-thor-baseboard | 2 | 5.84 | 4.96 | -15% | 310 | 311 |
| jetson-agx-thor-baseboard | 8 | 5.91 | 4.99 | -16% | 307 | 309 |
| vme-wren | 1 | 6.57 | 5.51 | -16% | 301 | 303 |
| vme-wren | 2 | 6.59 | 5.75 | -13% | 302 | 305 |
| vme-wren | 8 | 6.59 | 5.77 | -12% | 299 | 302 |

The footprint is almost the same, because the parser reads a private copy of the file, as before.
With more than one thread, the scan is a second pass over the items that are built, so the count
is higher than with one thread.

The private copy has a cost. An earlier version of this reader (commit `6dcc305`) mapped the file
and did not copy it. Its footprint was 225 to 235 MB, but a program that made the file shorter
during the run could stop HyperDRC with a bus error. The `map_file` stage on macOS, the best of
12 runs at a load average of about 150, in milliseconds:

| Board | Before | Mapped (`6dcc305`) | Two reads, compared (now) |
|---|---:|---:|---:|
| jetson-agx-thor-baseboard | 24 | 1.2 | 17.1 |
| vme-wren | 20 | 0.9 | 19.9 |

The second read is about 7 to 10 ms of this. It is there to find a change to the file that keeps
the size and the time of change.

The processor time of the scan alone, in one part, on the same busy host (the best of 15 runs, 5
for *before*):
20.5 ms against 50.9 ms on Jetson, and 12.9 ms against 43.2 ms on vme-wren.

**Still to measure, on an unloaded machine:** the stage times before and after, and the scan in 1
to 16 parts. The tables above this section, and the 0.66 s for Jetson, are from before this
change. The commands:

```bash
git worktree add ../hyperdrc-before 415a7b9
cmake -S ../hyperdrc-before -B build-before -DCMAKE_BUILD_TYPE=Release -DHD_BUILD_TESTS=OFF && cmake --build build-before
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
python3 tools/stage_compare.py --before build-before/hyperdrc --after build/hyperdrc \
  --repeat 15 --threads 1,2,4,8 --json stages.json jetson-agx-thor-baseboard.kicad_pcb vme-wren.kicad_pcb
HD_SCAN_BOARD=jetson-agx-thor-baseboard.kicad_pcb build/tests/hd_tests "[scan-benchmark]"
```

`tools/stage_compare.py` runs the two builds in turn, prints the load average, and fails if a
report differs.

## The record of each commit, and the instruction budget

The tables above were measured by hand. The `kicad-compare` job also measures each commit, with
`tools/bench_history.py`:

1. `record` counts the instructions that hyperdrc executes on three demo boards, under
   Callgrind. It writes `perf.json`: the counts, the stage times of each compared board (from
   `bench.json`), the commit, the machine and the tools. The file is in the job's artifact.
   Callgrind's profiles are there too (`perf-out/`). Open one with `callgrind_annotate`.
2. `check` compares the counts with `tools/perf_budget.json`. The job fails when a count is more
   than 2% above its budget. It also fails when it cannot compare: a board is missing, or its
   files are not the ones that the budget was measured on.
3. `self-test` counts `video` again with 5% more instructions, put in on purpose
   (`tools/perf_slowdown.c`). The job fails when the gate does not find them.

An instruction count is not a time. It does not show cache misses, or a processor that waits.
Measure times with `tools/bench.py`.

The first budget, for `415a7b9` with the 10.0.9 demo files (GCC 13.3.0, Valgrind 3.22, glibc
2.39, the versions of Ubuntu 24.04). Two runs each, in millions of instructions:

| Board | First run | Second run (the budget) | Difference |
|---|---:|---:|---:|
| video | 730.2 | 729.6 | 0.07% |
| vme-wren | 6,566.7 | 6,566.4 | 0.005% |
| jetson-agx-thor-baseboard | 6,083.5 | 6,083.6 | 0.001% |

These counts are from an x86-64 Ubuntu 24.04 container that ran under emulation on an Apple M5
Max, with much other work on the machine at the same time. They are not from the GitHub runner.
The load has no effect that these runs show on the counts, but no time from that session is
valid, and none is given here. An earlier count on an x86-64 machine agrees: `video` had 731.96
million instructions on 2026-11-18 (see *Stage times*), 0.3% from the budget.

The checker runs on one thread in this measurement. The reader uses each processor, up to 8,
and does not read `--threads`. On `video` (arm64), its counts for 2, 4 and 8 processors were
656.1, 656.8 and 656.0 million: a spread of 0.13%. One processor gave 596.5 million, because the
reader then has no threads. `record` thus stops on a machine with one processor.

**To change the budget:**

- Find the cause first. Compare the profile of the commit with the profile of `main`.
- Do not increase a budget to make the job green.
- Get `perf.json` from the artifact of the `kicad-compare` job. Then run
  `python3 tools/bench_history.py update --record perf.json --cause "the measured cause"`.
  The tool refuses an increase without a cause.
- Give the same cause, with its number, in the description of the pull request.
- Decrease the budget when a commit makes a count more than 2% smaller. The table in the job's
  summary says so. If you do not, a later slowdown can stay below the old budget.
- A new KiCad version can change the demo boards, and a new compiler can move a count with no
  change here. `check` names both. Measure the budget again, and give that as the cause.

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
number-stream fast path; files of 4 MiB and more are split across threads (the 2-core VM gained
little from that before item 5). The checker itself uses multithreaded uniform grids. At the time
of the table above, most of the check on the MPS board was custom rule evaluation: its rules
require up to 8 mm between some nets, and the broad phase paired every shape with everything within
8 mm (1.6 million pairs). The next section gives the effect of the per-item margins.

The 0.6 s target for the Jetson board set in the plan for items 4 to 10 is missed on this VM:
0.66 s, against 0.27 s when only tracks, vias and the outline were read.

## Pairs tested with per-item margins

Item 4 of [PLAN.md](PLAN.md) gives each kind of item its own margin in the broad phase. This
table compares `415a7b9` (before) with that change. Measured on 2026-12-24 on an Apple M5 Max
(Apple clang 21, Release), KiCad 10.0.9's demo files, `--threads 1 --all-track-errors
--creepage-kicad`. The reports are identical on all 19 demo boards and all 39 boards of
`tests/kicad`, with one and with more threads.

| Board | Pairs, before | Pairs, after | Instructions, before (million) | Instructions, after (million) | After / before |
|---|---:|---:|---:|---:|---:|
| generated high voltage board | 1,553,080 | 33,959 | 1,873 | 307 | 0.16 |
| jetson-agx-thor-baseboard | 829,305 | 220,935 | 5,838 | 5,408 | 0.93 |
| vme-wren | 619,547 | 316,315 | 6,570 | 6,396 | 0.97 |
| CM5_MINIMA_3 | 104,264 | 17,283 | 503 | 426 | 0.85 |
| video | 47,912 | 44,752 | 781 | 783 | 1.00 |
| tinytapeout-demo | 19,121 | 13,159 | 525 | 525 | 1.00 |
| kit-dev-coldfire-xilinx_5213 | 18,988 | 16,836 | 324 | 325 | 1.01 |
| StickHub | 15,904 | 12,193 | 149 | 149 | 1.00 |
| One-Air-Max | 12,359 | 9,851 | 307 | 305 | 1.00 |
| RoyalBlue54L-Feather | 9,479 | 7,753 | 539 | 539 | 1.00 |

The instructions are those of the whole process, reading included. On the boards with few pairs
the difference is within the variation between runs (up to about 3%). The generated board is a
stand-in for the MPS board: 7,000 tracks, 12 copper layers and a net class that needs 8 mm. Its
numbers are not those of the MPS board.

**There are no times here.** Other work ran on the computer (load average 70 to 390 with 18
logical CPUs), so the times were not usable. The pair count of the MPS board and its check
time are not measured yet. The `mps-board` job prints both numbers.

## How to reproduce

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
python3 tools/bench.py --hyperdrc build/hyperdrc --demos tests/kicad/*.kicad_pcb --json bench.json   # with kicad-cli
python3 tools/bench.py --hyperdrc build/hyperdrc --no-kicad path/to/*.kicad_pcb                       # hyperdrc only
python3 tools/bench.py --hyperdrc build/hyperdrc --no-creepage board.kicad_pcb                         # KiCad without its creepage rules
python3 tools/compare_builds.py --base old/hyperdrc --new build/hyperdrc --high-voltage --runs 15 board.kicad_pcb   # two builds
python3 tools/old_formats.py --hyperdrc build/hyperdrc --fetch demos-old                              # boards of KiCad 6 to 9, with kicad-cli
build/hyperdrc --input board.kicad_pcb -q -v                                                           # stage times on stderr
python3 tools/kicad_io_timing.py --demos --json kicad-io.json                                          # KiCad's load and save (pcbnew)
python3 tools/bench_history.py record --hyperdrc build/hyperdrc --bench bench.json --out perf.json     # instruction counts (Linux, Valgrind)
python3 tools/bench_history.py check --record perf.json                                                # against tools/perf_budget.json
```
