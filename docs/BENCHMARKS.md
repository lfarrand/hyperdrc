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

### The reader of item 6

On 2026-12-25 we used the 10.0.9 demos on macOS 27.3 (18 cores, Apple Clang 21,
Release). The base was `1771e2a0` with the approved item 5 patch. Before this change,
we sampled the reader alone on Jetson with one thread. Of 6,110 samples, 3,576 were
in the parser. The samples included calls to grow node vectors. Polygon index
construction accounted for 400 samples at the top of the stack. This profile covers
file input and board construction. It excludes the checker.

We ran each build three times for each thread count. We reversed the order on the
second run. We used `--timing --all-track-errors` and wrote the report to standard
output. The one-minute load average was 339 to 379. **The machine was too busy to
measure the minimum time on an idle system.** The tables give local results only.
The targets of 500 ms for Jetson and 600 ms for vme-wren still need a test on the
benchmark machine.

The first table gives the lowest instruction count and the lowest peak memory
footprint from `/usr/bin/time -l`. We took each minimum separately. Instructions
are in billions and memory is in MB.

| Board | Threads | Instructions before | After | Change | Memory before | After |
|---|---:|---:|---:|---:|---:|---:|
| video | 1 | 0.689 | 0.588 | -14.65% | 53.2 | 48.4 |
| video | 8 | 0.729 | 0.622 | -14.61% | 55.7 | 52.5 |
| vme-wren | 1 | 5.606 | 5.132 | -8.45% | 301.7 | 254.2 |
| vme-wren | 8 | 5.856 | 5.364 | -8.40% | 302.1 | 268.6 |
| Jetson | 1 | 4.614 | 3.930 | -14.82% | 313.2 | 229.5 |
| Jetson | 8 | 5.092 | 4.423 | -13.14% | 312.1 | 237.5 |

Each cell below gives the time before and after the change, in ms. The stages
come from the run with the lowest `timing.total` for each build. Reading includes
file input and the scan. The last column gives the median total of the three runs.

| Board | Threads | Parse | Build board | Read fills | All reading | Best total | Median total |
|---|---:|---:|---:|---:|---:|---:|---:|
| video | 1 | 254.67 → 29.86 | 10.78 → 191.53 | 560.08 → 214.32 | 828.86 → 437.54 | 1375.16 → 722.33 | 1836.40 → 2236.45 |
| video | 8 | 23.61 → 32.60 | 113.32 → 5.04 | 257.66 → 37.58 | 409.33 → 95.18 | 551.70 → 430.02 | 829.78 → 628.64 |
| vme-wren | 1 | 3489.69 → 2122.72 | 1571.37 → 1340.42 | 5583.71 → 5189.99 | 10708.14 → 8909.42 | 18636.92 → 16458.91 | 19343.01 → 16867.81 |
| vme-wren | 8 | 915.71 → 633.83 | 1391.87 → 829.31 | 2449.07 → 651.59 | 4843.68 → 2322.50 | 6424.40 → 5742.67 | 9231.91 → 7461.60 |
| Jetson | 1 | 2714.44 → 2021.12 | 535.79 → 651.66 | 1966.78 → 2487.86 | 5236.39 → 5315.86 | 14166.24 → 13791.23 | 18912.95 → 15840.96 |
| Jetson | 8 | 1009.77 → 628.39 | 1305.46 → 393.53 | 2056.79 → 647.12 | 5021.61 → 2026.66 | 6479.35 → 3401.54 | 6486.82 → 5613.93 |

With one thread, the median total for video increased by 21.78%. On Jetson with
one thread, reading took 79.48 ms longer in the fastest full runs. With eight threads,
the median totals decreased by 24.24% on video, 19.18% on vme-wren and 13.46% on
Jetson. The load makes the size of each time change uncertain.

The item 5 and item 6 reports were identical on 69 test boards and 19 demos with
one and eight threads after removal of `seconds`, `threads` and `timing`. The exit
codes also matched. The comparison with KiCad 10.0.9 used new reports for the 69
test boards and saved reports for the 13 demos in the comparison suite. It matched
650 and 812 findings respectively. There were no missed findings, extra findings
or differences in severity.

### Peak resident memory (item 35)

On Linux and macOS, `tools/bench.py` gets the peak resident set size (RSS) of each
HyperDRC process from `wait4`. This excludes KiCad and earlier boards. The table
uses decimal MB. The JSON field `hyperdrc_peak_rss_bytes` gives bytes. A dash in the
table and `null` in JSON mean that the value is unavailable. The optional limit
applies to each board. The benchmark fails if a peak exceeds the limit or a value
is unavailable. The limit does not stop a running process.

To check the Jetson demo with a limit of 339 MB, use this command in the source
directory. Set `JETSON` to the path of the board file.

```sh
python3 tools/bench.py --hyperdrc build/hyperdrc --no-kicad --max-peak-rss-mb 339 \
    --json peak.json "$JETSON" -- --threads 8
```

On 2026-12-25 we compared item 6 with item 35 on the KiCad 10.0.9 demos. We used
macOS 27.3, 18 cores, Apple Clang 21, Release and eight threads. We ran each build
seven times with `--all-track-errors --creepage-kicad --timing`. We alternated the
order of the two builds. The table gives the median of each measurement.
The times are `timing.total` in ms.

| Board | File (bytes) | Peak RSS before (bytes) | Peak RSS after (bytes) | RSS change | Time before | Time after | Time change |
|---|---:|---:|---:|---:|---:|---:|---:|
| video | 5,818,113 | 55,050,240 | 47,136,768 | −14.38% | 499.030 | 62.939 | −87.39% |
| vme-wren | 69,638,531 | 272,138,240 | 200,556,544 | −26.30% | 3,273.244 | 3,890.821 | +18.87% |
| Jetson | 84,806,775 | 238,190,592 | 192,544,768 | −19.16% | 2,358.272 | 2,925.088 | +24.04% |

The target on Jetson is four times the file size (339,227,100 bytes). The largest
peak in the seven runs of item 35 was 195,411,968 bytes, or 2.30 times the file size.
The RSS values here and the peak memory footprint in the item 6 table are different
system measurements.

**The one-minute load average was 241 to 263.** The times varied widely. For
example, video took 29.909 to 1,055.367 ms with item 35. The slower runs on Jetson
and vme-wren need a repeat on an idle machine. In a separate test, the lowest
instruction counts in three runs with `/usr/bin/time -l` decreased by 0.10% on
video, 1.14% on vme-wren and 0.81% on Jetson.

After a change to handle a mapping at address zero, we repeated the comparison
three times. The load average was 314 to 324. The medians again show less memory
on all three boards. On Jetson the time change reversed.

| Board | Peak RSS before (bytes) | Peak RSS after (bytes) | Time before (ms) | Time after (ms) | Time change |
|---|---:|---:|---:|---:|---:|
| video | 55,312,384 | 47,316,992 | 853.894 | 114.853 | −86.55% |
| vme-wren | 271,368,192 | 203,030,528 | 5,157.171 | 6,306.331 | +22.28% |
| Jetson | 237,371,392 | 192,462,848 | 4,207.944 | 3,556.265 | −15.49% |

We also measured the storage of the item 6 reader on Jetson with one thread.
The three largest arrays or groups of arrays were the file copy (84,806,775 bytes),
the node arrays (74,604,320 bytes) and the polygon edge arrays (17,174,368 bytes).
We counted the capacity of the arrays in bytes. This excludes the allocator's
overhead. The tree had 928,322 nodes, including the root.
The polygon indexes used a further 6,411,836 bytes. Item 35 reserves space for
tracks and vias before it reads them. It releases the tree and file copy before
it builds the edges and indexes of zone fills.

The item 6 and item 35 reports and exit codes agreed on 69 test boards and 19
demos with one and eight threads. We removed only `seconds`, `threads` and `timing`
before the byte comparison. We compared the results with saved KiCad 10.0.9 reports
for the 69 test boards and 13 demos. We matched 650 and 812 findings respectively,
with no misses, extra findings or severity differences. KiCad's limits prevented
comparison of 222 more findings. All 82 runs passed the 339 MB limit.

### Item 30. Keep the item 5 scanner

On 2026-12-25 we measured the reader at `c616a647` (items 5 and 31) on an 18-core
Arm Mac with macOS 27.3, Apple Clang 21 and Release builds (NEON). We used the
KiCad 10.0.9 demos (`video`, `vme-wren` and `jetson-agx-thor-baseboard`). The
one-minute load average was 8.66 at the start and 38.13 at the end. A single
thread skips the scan stage.

**Scan share of read time.** For each of 15 runs of `load_board` we divided
`scan` by the sum of `map_file`, `scan`, `parse`, `build_board` and `read_fills`
(in milliseconds). The best column gives the run with the lowest read time.

| Board | Threads | Median read (ms) | Median scan (ms) | Median share | Best read (ms) | Scan in best (ms) | Best share |
|---|---:|---:|---:|---:|---:|---:|---:|
| video | 8 | 17.82 | 0.49 | 2.72% | 15.79 | 0.39 | 2.46% |
| vme-wren | 8 | 118.17 | 2.97 | 2.62% | 105.53 | 2.95 | 2.79% |
| jetson-agx-thor-baseboard | 2 | 217.09 | 11.09 | 9.00% | 101.83 | 9.83 | 9.65% |
| jetson-agx-thor-baseboard | 4 | 249.19 | 6.69 | 6.13% | 92.07 | 5.67 | 6.15% |
| jetson-agx-thor-baseboard | 8 | 97.52 | 4.69 | 4.34% | 88.11 | 3.19 | 3.62% |

On Jetson with eight threads (the default on this Mac), the median scan share
was **4.34%** and the share in the best run was **3.62%**. At two, four and
eight threads, both the median share and the best-run share on Jetson were below
the 10% limit in the plan.

We kept the production code unchanged. We also measured two separate NEON
bit-mask prototypes. Each prototype removed escaped quotes and used `vmull_p64`
to calculate the prefix XOR of the remaining quotes. Each tracked depth only on
parentheses outside strings. Both kept the same chunk boundaries and join code.
The **six-mask prototype** made separate masks for `(`, `)`, `"`, `\`, `\n` and
white space, and skipped blocks of white space alone. The **five-mask prototype**
loaded each 64-byte block one time into four NEON registers and made masks for
`(`, `)`, `"`, `\` and `\n` with no white-space mask. All runs gave the same
top-level element offsets and line numbers as the item 5 scanner.

We rotated the order of the three versions after each run. CPU time is process
time across all threads (in milliseconds).

**Scan only.** We loaded each file into memory first and timed the call that
finds the top-level elements. Each column gives the median of 15 runs per
version and thread count. One thread here means a direct call with one chunk.

| Board | Threads | CPU, item 5 | CPU, 6-mask | CPU, 5-mask | Elapsed, item 5 | Elapsed, 6-mask | Elapsed, 5-mask |
|---|---:|---:|---:|---:|---:|---:|---:|
| video | 1 | 1.384 | 1.315 | 1.044 | 1.384 | 1.337 | 1.045 |
| video | 8 | 1.688 | 1.639 | 1.339 | 0.467 | 0.470 | 0.409 |
| vme-wren | 1 | 12.942 | 11.523 | 8.686 | 12.977 | 11.687 | 8.717 |
| vme-wren | 8 | 13.409 | 13.717 | 10.525 | 3.075 | 2.490 | 3.324 |
| jetson-agx-thor-baseboard | 1 | 20.411 | 13.818 | 11.286 | 20.659 | 14.265 | 11.342 |
| jetson-agx-thor-baseboard | 8 | 20.324 | 16.013 | 12.883 | 2.908 | 2.468 | 1.984 |

**Full reader.** We measured `load_board` with eight threads for 15 runs per
version. We rotated the order of the three versions after each run. Elapsed time
is the sum of the five reader stages in each run. It excludes the DRC.

| Board | CPU med (item 5 / 6-mask / 5-mask) | Elapsed med (item 5 / 6-mask / 5-mask) | Elapsed best (item 5 / 6-mask / 5-mask) | Scan med (item 5 / 6-mask / 5-mask) |
|---|---:|---:|---:|---:|
| video | 33.22 / 32.64 / 33.45 | 19.34 / 20.26 / 20.04 | 18.08 / 17.61 / 17.44 | 0.55 / 0.59 / 0.51 |
| vme-wren | 172.08 / 174.55 / 182.43 | 175.64 / 170.46 / 190.15 | 108.32 / 109.12 / 108.09 | 2.77 / 2.35 / 1.94 |
| jetson-agx-thor-baseboard | 177.56 / 170.86 / 172.69 | 105.67 / 120.04 / 107.65 | 89.59 / 86.88 / 90.15 | 3.16 / 2.60 / 2.24 |

In isolation, the five-mask prototype decreased scan CPU time by 20.7% to 44.7%.
It decreased Jetson eight-thread scan elapsed time from 2.908 ms to 1.984 ms
(-31.8%). In the full reader, scan is only 2.6% to 4.3% of read time. The
five-mask prototype saved less than 1 ms on `jetson-agx-thor-baseboard` (3.16 ms
to 2.24 ms) and on `vme-wren` (2.77 ms to 1.94 ms). That saving is less than 1%
of the full read time. Neither prototype beat the item 5 scanner across the
three boards in median or best full-read time. We keep the item 5 scanner.

### Item 31. Coordinate conversion

On 2026-12-25, the item 5 reader spent 134 of 1,561 CPU samples (8.6%) in
`parse_number` on Jetson. This exceeds the 5% limit in the plan. We set a flag
during each call and sampled it with `ITIMER_PROF` at 1 ms intervals while one
thread loaded the board repeatedly. The timing runs below had no sampling code.

We used the KiCad 10.0.9 demos, macOS 27.3 on Arm, and Apple Clang 21 in Release mode.
The baseline was `1771e2a` with the approved item 5 patch (local commit `675e890`).
We measured one call to `load_board(path, nullptr, 1)` per process. This includes the
file checks and the construction of the board. It excludes the DRC and the destruction
of the board. We used `std::clock` for process CPU time and `proc_pid_rusage` for
instruction counts. Each column gives the median of six runs. We changed the order
of the two builds after each pair.

| Board | CPU ms before | CPU ms after | Change | Million instructions before | Million instructions after |
|---|---:|---:|---:|---:|---:|
| video | 34.80 | 29.72 | -14.6% | 521.0 | 431.4 |
| vme-wren | 230.01 | 200.25 | -12.9% | 3382.6 | 2752.4 |
| jetson-agx-thor-baseboard | 209.88 | 191.64 | -8.7% | 3067.2 | 2684.2 |

The 18-core host had a load average above 250. Elapsed times varied widely.
In the single run for report comparison, the one-thread Jetson read increased from
5.45 s to 7.56 s (+38.7%). The eight-thread read decreased from 3.61 s to 2.96 s.
Use an idle host to measure the change in elapsed time.

`tools/stage_compare.py --threads 1,8 --repeat 1` gave identical exit codes and reports
for both builds on 69 fixtures and 13 demos after removal of the run fields. A separate
comparison with `strtod` checked 7,146,980 numeric atoms in these boards and the four
board files in `fuzz/corpus`. All conversions agreed.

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

## Item 32. Compile rule conditions once

On 2026-12-25 we compared the local item 4 build (`f4f8247`, its patch on
`1771e2a`) with item 32. Both builds used Apple Clang 21 in Release mode.
We used one checker thread, `--all-track-errors` and `--creepage-kicad`.
Each build ran five times. The order changed after each pair of runs.

On the Jetson demo, the share of checker samples in rule evaluation and constraint
resolution decreased from 14.0% (3,299 of 23,517) to 7.1% (1,049 of 14,712).
We used macOS `sample` at 1 ms intervals during five runs per build. We counted
main-thread samples in `run_drc` with a frame for condition evaluation, partial
evaluation, board preparation for conditions or constraint resolution. Each sample
counts once. These are wall-clock samples on a busy Mac. The Callgrind percentages
in section 1.2 of the plan use instructions across the full command on a different machine.

We measured CPU time and instructions for the check in a separate set of five runs
per build. A local test program read the process counters with `proc_pid_rusage`
before and after `run_drc`. We converted the sum of user and system time to ms
with `mach_timebase_info`. The table gives the medians. CPU time increased by
0.14% on vme-wren and by 2.22% on the board with four rules. It decreased by
2.21% on Jetson and by 17.90% on the board with 28 rules.

| Board | CPU before (ms) | CPU after (ms) | Before (million instructions) | After (million instructions) |
|---|---:|---:|---:|---:|
| video | 18.46 | 18.46 | 155.87 | 155.42 |
| vme-wren | 190.65 | 190.91 | 2,041.77 | 2,058.63 |
| Jetson | 124.53 | 121.78 | 1,121.53 | 1,077.65 |
| Generated high voltage, 4 rules | 9.87 | 10.09 | 90.16 | 76.58 |
| Generated high voltage, 28 rules | 22.97 | 18.86 | 356.18 | 193.96 |

We also ran `tools/compare_builds.py`. The table below gives median elapsed check
time from `seconds` and the smallest instruction count for the full command from
`/usr/bin/time -l`. The one-minute load average was 303 at the start and 327 at
the end on 18 logical CPUs. **The elapsed times include long waits for the CPU.**
For example, the median elapsed time on vme-wren increased by 13.0%.

| Board | Before (ms) | After (ms) | Before (million instructions) | After (million instructions) |
|---|---:|---:|---:|---:|
| video | 472.9 | 400.5 | 779.8 | 779.2 |
| vme-wren | 6,037.3 | 6,822.8 | 6,482.9 | 6,473.5 |
| Jetson | 2,593.2 | 2,498.5 | 5,473.7 | 5,438.7 |
| Generated high voltage, 4 rules | 168.8 | 109.5 | 323.5 | 310.0 |
| Generated high voltage, 28 rules | 284.0 | 253.4 | 672.7 | 509.2 |

For the last two rows we used `tools/compare_builds.py --write-high-voltage`.
For the last row we added 24 clearance rules with a 0.2 mm minimum. Each rule
used `A.NetName == 'SIGn*' && B.NetClass == 'Default'` with one integer from 1 to 24
in place of `n`. Both boards are public test data. We did not run the private board.

We compared the JSON reports from item 4 with one thread and item 32 with one
and eight threads. All 69 fixtures and 13 public demos gave identical bytes after
removal of `seconds` and `threads`. We ran without `--timing` and kept the pair counts.
The saved KiCad 10.0.9 reports gave 650 matches on fixtures and 812 on demos, with
no missed findings, extra findings or severity differences. KiCad's limits prevented
comparison of 222 more findings.

## Incremental re-check (item 16)

Item 16 of [PLAN.md](PLAN.md) adds `--serve` and `--watch` to keep the parsed board,
connectivity, grids and findings in memory across edits. Measured on 2026-12-25 on an Apple
M5 Max (Apple clang 21, Release, `--threads 8 --all-track-errors --timing`) on KiCad 10.0.9's
demo files. Each warm edit moves one segment's endpoints by 0.125 mm and atomically replaces
the board file; every warm report matched a fresh full run byte for byte (`local check, 1
elements parsed` on all five edits per board).

Other work ran on the computer during the measurements (load average 179 to 189 across 18
logical CPUs), so wall times include heavy scheduler contention. Process CPU time
(`ru_utime + ru_stime`, averaged over 10 warm single-track edits) does not depend on host
load. Milliseconds:

| Board | File (MB) | Fresh CPU | Warm edit CPU | CPU speed-up | Fresh wall (best / med) | Warm edit wall (best / med) | Unchanged `--serve` wall |
|---|---:|---:|---:|---:|---:|---:|---:|
| video | 5.8 | 59.5 | 11.2 | 5.3x | 35.9 / 59.8 | 7.8 / 9.0 | 6.5 |
| vme-wren | 69.6 | 420.4 | 84.9 | 5.0x | 2,100.7 / 2,191.7 | 374.1 / 682.8 | 631.3 |
| jetson-agx-thor-baseboard | 84.8 | 362.9 | 73.4 | 4.9x | 2,149.0 / 2,359.8 | 696.6 / 868.8 | 151.6 |

On Jetson, warm single-track edits used 73.4 ms of total CPU across 8 threads (4.9x less than
the 362.9 ms of a fresh run), with `read_fills` at 0.0 ms, `build_board` at 1.8 ms, `scan` at
6.2 ms, `parse` at 7.0 ms, `build_shapes` at 6.1 ms, `broad_phase` at 1.8 ms, `narrow_phase`
at 0.6 ms and `zones` at 0.08 ms in uncontended stage minimums. The 50 ms wall-time target on
Jetson is not confirmed under load average 189 and needs a measurement on a quiet machine.

### Zone refill as an edit (item 45)

Item 45 of [PLAN.md](PLAN.md) diffs zone fills island by island and re-checks only changed
islands and the items in their search boxes. Measured on 2026-12-25 on an Apple M5 Max (18
logical CPUs, Apple Clang 21, Release, `--threads 8 --all-track-errors --timing`) on KiCad
10.0.9's `jetson-agx-thor-baseboard.kicad_pcb` (84.8 MB, 125 zones, 120 filled polygons, 167
`generated` groups). The one-minute host load average was 24.6 to 25.0 during the test.

Each warm series ran 10 edits through `--serve` after one cold read; fresh runs averaged 5
independent processes. Every warm report matched a fresh full run byte for byte. Milliseconds:

| Scenario | Elements parsed | Process CPU (avg) | CPU speed-up | Wall (best / med) | `timing.total` (best / med) |
|---|---:|---:|---:|---:|---:|
| Fresh full run (5 runs) | 28,535 | 300.6 | 1.0x | 141.1 / 143.8 | 132.0 / 133.5 |
| All 125 zones rewritten + 1 island changed | 125 | 98.5 | 3.1x | 43.0 / 45.5 | 42.0 / 44.6 |
| 1 zone rewritten + 124 zones shifted + 1 island changed | 1 | 59.8 | 5.0x | 31.8 / 34.7 | 30.9 / 33.7 |

In the fastest run where all 125 zones were rewritten and only one island changed, stage times
were: `map_file` 9.25 ms, `scan` 3.03 ms, `parse` 3.96 ms, `build_board` 1.95 ms, `read_fills`
8.95 ms (119 unchanged islands reused), `connectivity` 3.83 ms, `build_shapes` 4.66 ms,
`broad_phase` 1.24 ms, `narrow_phase` 0.22 ms, `zones` 0.24 ms, `keepouts` 2.15 ms, `write`
1.01 ms (`total` 42.01 ms). When one zone was rewritten and the remaining 124 zones and 167
generated blocks shifted lines, `read_fills` dropped to 0.02 ms and `total` was 30.92 ms. Both
cases meet the 100 ms target on Jetson.

## Edit-loop benchmark (item 51)

Item 51 of [PLAN.md](PLAN.md) adds `tools/edit_bench.py`. It plays a fixed sequence of
four edit types through `hyperdrc --serve --timing` using serve protocol v1 (`hello`,
`check`, `quit`): move a track, add a via, delete a footprint and refill a zone. Between edit
types, the tool restores the original board with one unmeasured sync request so each edit type
starts from the same state.

Measured on 2026-12-25 on an Apple M5 Max (18 cores, Apple Clang 21, Release) at commit
`f2f4c4b` with `--threads 8 --repeats 10 --all-track-errors` on the KiCad 10.0.9 demo
files. **The host was busy during the run: the load average was 88.60, 107.15, 150.99
before the run and 73.10, 102.14, 147.92 after.** Wall times include scheduler contention and
will be refreshed on an idle host. The initial cold check took 229.3 ms wall (101.2 ms check,
357 findings) on Jetson and 222.5 ms wall (109.6 ms check, 93 findings) on vme-wren.

| Board | Edit | Wall median (ms) | Wall p95 (ms) | Check median (ms) | Check p95 (ms) |
|---|---|---:|---:|---:|---:|
| jetson-agx-thor-baseboard | Move a track | 51.9 | 63.7 | 19.1 | 21.2 |
| jetson-agx-thor-baseboard | Add a via | 152.0 | 338.8 | 90.6 | 188.1 |
| jetson-agx-thor-baseboard | Delete a footprint | 322.9 | 431.0 | 190.6 | 267.5 |
| jetson-agx-thor-baseboard | Zone refill | 150.2 | 167.8 | 89.4 | 101.1 |
| vme-wren | Move a track | 64.3 | 66.4 | 40.5 | 42.7 |
| vme-wren | Add a via | 175.9 | 178.9 | 107.5 | 111.3 |
| vme-wren | Delete a footprint | 177.5 | 298.8 | 97.6 | 105.2 |
| vme-wren | Zone refill | 172.3 | 335.7 | 106.3 | 111.4 |

`tools/edit_bench.py --json` includes a compact `bench_record` summary, and the module
exposes `to_bench_record` and `merge_into_record` so item 29's commit benchmark record can
embed these edit-loop times.

## KiCad 10.0.9 IPC API spike (item 17)

We audited KiCad 10.0.9's IPC API (`api/proto/board/*.proto`,
`api/proto/common/commands/editor_commands.proto`, `pcbnew/api/api_handler_pcb.cpp`,
`pcbnew/kicad_clipboard.cpp`, and `common/api/api_server.cpp`) and compared its two routes
against `pcbnew.SaveBoard` plus incremental `--serve` (items 1 and 16).

| Path | Jetson (84.8 MB) | Parity with KiCad 10.0.9 | Requirements |
|---|---|---|---|
| `SaveBoard` + warm `--serve` (item 17) | 3.04 s save (CI runner) + 73.4 ms CPU incremental check (macOS) | Exact (0 missed, 0 extra) | SWIG plugin; stable temp file per board |
| IPC `GetItems` + `GetBoardStackup` + `GetNets` + `GetNetClasses` | Not measured (fails parity) | Incomplete: cannot match KiCad DRC | Running GUI editor with IPC enabled; still reads `.kicad_pro` and `.kicad_dru` from disk |
| IPC `SaveDocumentToString` (`Board.get_as_string()`) | Not measured headless (needs live GUI editor; item 46) | Exact (same S-expression formatter as `SaveBoard`) | Running GUI editor with IPC enabled; needs `--input -` / inline text protocol (item 40) |

Audit findings from KiCad 10.0.9 source:

- **Structured `GetItems` cannot give 0-diff parity.** `BoardDesignRules` in
  `api/proto/board/board.proto` is empty (`message BoardDesignRules {}`), and no IPC handler
  returns board-wide constraints, severities or `.kicad_dru` custom rules. Custom pad curves
  are exposed only as chorded polygons (`GetPadShapeAsPolygon`), thermal relief bridge settings
  are absent from the protos, and the IPC server emits no board-change notifications.
- **`SaveDocumentToString` does not remove KiCad's formatting cost.**
  `API_HANDLER_PCB::handleSaveDocumentToString` calls `CLIPBOARD_IO::SaveBoard`, which runs
  the same S-expression `Format(aBoard)` and `KICAD_FORMAT::Prettify` as `SaveBoard`, then
  copies the 85 MB board text through `wxString`, UTF-8 protobuf and the NNG Unix socket
  (`ipc:///tmp/kicad/api.sock`). It avoids temporary-file disk I/O only, not formatting time.
- **DRC markers require the IPC API.** `API_HANDLER_PCB::handleInjectDrcError` creates real
  `PCB_MARKER` items with `DRC_ITEM::Create`, message, position and item `KIID`s. In contrast,
  live KiCad 10.0.9 SWIG `pcbnew` exposes `PCB_MARKER` but omits `RC_ITEM` and `DRC_ITEM`, so
  a SWIG action plugin cannot construct markers.

Recommendation (recorded in [ROADMAP.md](ROADMAP.md)): do not build a structured IPC board
reader for KiCad 10.0.9. Keep `SaveBoard` into a stable per-board temporary copy with the
persistent `--serve` process for item 17. Defer live GUI timing of `SaveDocumentToString` to
item 46 (after item 40), KiCad 11 IPC plugin migration to item 47, and `InjectDrcError`
markers to item 48.

## Live board through IPC (`SaveDocumentToString`, item 46)

We audited KiCad 10.0.9's live-board IPC handlers (`pcbnew/api/api_handler_pcb.cpp`,
`pcbnew/kicad_clipboard.cpp`, `pcbnew/pcb_io/kicad_sexpr/pcb_io_kicad_sexpr.cpp`, and
`common/api/api_server.cpp`):

- **Unsaved edits:** `API_HANDLER_PCB::handleSaveDocumentToString` (exposed by `kipy` as
  `Board.get_as_string()`) serializes `frame()->GetBoard()` directly from memory, so unsaved
  edits are included with no disk write.
- **Differences from `SaveBoard` / `SaveCopyOfDocument`:** Both `CLIPBOARD_IO::SaveBoard` and
  `PCB_IO_KICAD_SEXPR::FormatBoardToFormatter` write the same `(kicad_pcb (version ...)
  (generator "pcbnew") (generator_version ...))` header, run the same `Format(aBoard)`, and
  run `KICAD_FORMAT::Prettify` (`COMPACT_TEXT_PROPERTIES`). `CLIPBOARD_IO::SaveBoard` skips
  `EmbedFonts()` / `ClearEmbeddedFonts()` (not read by HyperDRC, though embedded-font
  changes can differ by bytes) and omits `checkForBusy()`. Unlike `SaveCopyOfDocument` (which
  writes `.kicad_pcb` and by default `.kicad_pro` to disk), `SaveDocumentToString` writes no
  files but copies the full board string through `std::string`, `wxString`, UTF-8 protobuf,
  and the NNG Unix socket (`ipc:///tmp/kicad/api.sock`).
- **UI thread blocking:** `common/api/api_server.cpp` dispatches every IPC request via
  `QueueEvent` onto KiCad's wxWidgets main loop, so both `SaveDocumentToString` and
  `SaveCopyOfDocument` block the GUI thread during `Format(aBoard)` and `Prettify`.

**Pending live measurement (needs Lee):** KiCad's IPC server runs only inside the interactive
GUI editor, so the Jetson timing is not measured headless. Open
`jetson-agx-thor-baseboard.kicad_pcb` in KiCad 10 with the IPC API enabled and run:

```bash
python3 tools/ipc_board_timing.py --repeat 3 --hyperdrc build/hyperdrc --markdown --json ipc-jetson.json
```

The command times `Board.get_as_string()` and `Board.save_copy()`, checks byte equality,
verifies identical HyperDRC reports, and prints the Markdown table row for this section. If
`save_copy()` is faster than `get_as_string()`, the IPC plugin supports
`--board-transport save_copy` (or `HYPERDRC_IPC_TRANSPORT=save_copy`) without code changes.

## How to reproduce

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
python3 tools/bench.py --hyperdrc build/hyperdrc --demos tests/kicad/*.kicad_pcb --json bench.json   # with kicad-cli
python3 tools/bench.py --hyperdrc build/hyperdrc --no-kicad path/to/*.kicad_pcb                       # hyperdrc only
python3 tools/bench.py --hyperdrc build/hyperdrc --no-creepage board.kicad_pcb                         # KiCad without its creepage rules
python3 tools/compare_builds.py --base old/hyperdrc --new build/hyperdrc --high-voltage --runs 15 board.kicad_pcb   # two builds
python3 tools/old_formats.py --hyperdrc build/hyperdrc --fetch demos-old                              # boards of KiCad 6 to 9, with kicad-cli
python3 tools/edit_bench.py --hyperdrc build/hyperdrc --demos --threads 8 --repeats 10 --all-track-errors --json edit-bench.json   # edit loop
build/hyperdrc --input board.kicad_pcb -q -v                                                           # stage times on stderr
python3 tools/kicad_io_timing.py --demos --json kicad-io.json                                          # KiCad's load and save (pcbnew)
python3 tools/bench_history.py record --hyperdrc build/hyperdrc --bench bench.json --out perf.json     # instruction counts (Linux, Valgrind)
python3 tools/bench_history.py check --record perf.json                                                # against tools/perf_budget.json
python3 tools/ipc_board_timing.py --repeat 3 --hyperdrc build/hyperdrc --markdown                      # KiCad 10/11 live IPC get_as_string() vs save_copy()
```
