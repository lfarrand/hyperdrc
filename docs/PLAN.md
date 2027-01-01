# HyperDRC: the plan (items 1 to 160)

Use section 4 for the status on `main` and the order of work. Section 5 gives the tests
for each item. A check can be in the scope map before its item passes all the tests.

The first plan covered items 1 to 20 on 2026-11-18 (`d1eb284`). The revision of
2026-12-22 added items 21 to 120 (`e46b1e7`). Sections 1 and 7 record the evidence
available at those dates. The revision of 2026-12-27 covers all 123 items after
pull request #57 (`271cac2c`). The review of 2026-12-29 adds items 124 and 125
after pull request #58 (`e53e08c`). The audit of 2026-12-30 closes item 13 and
adds items 126 to 128 after pull request #60 (`5f07aab`). The roadmap revision of
2026-12-31 adds items 129 to 160 (Groups U, V, W and X) after pull request #71
(`a613c45`).

**Keeping this file current:** the pull request that completes an item does three things.

1. It changes the item's row in the table in section 4 to `done YYYY-MM-DD`.
2. It adds `(done YYYY-MM-DD)` to the item's heading in section 5.
3. It runs `python3 tools/plan_graph.py --write`. This makes the graph in section 4 again.

A pull request that adds a finding type also updates the scope map:

1. It adds the type to `TYPES` in `tools/bench.py`.
2. In `tools/kicad_types.json`, it changes the entry of the type to `{"status": "checked"}`. If
   the entry has `"in_project": false`, that field stays.
3. If no code of KiCad gives the type, it uses the status `out of scope` and writes the cause.
4. It runs `python3 tools/kicad_types.py --write`. This makes the table in `ROADMAP.md` again.

`tests/python/test_docs.py` fails when the table and the headings disagree.
`tests/python/test_plan_graph.py` fails when the graph is not the one that the tables give.
`tests/python/test_kicad_types.py` fails when the scope map and `TYPES` disagree. It also fails
when a type waits for an item that is done.

## 1. Reassessment

Sections 1.1 to 1.6 record the state on 2026-11-18. Sections 1.7 to 1.11 record the
state on 2026-12-22. Later decisions have a date.

### 1.1 What KiCad finds that HyperDRC doesn't check (measured)

From the `kicad-compare` artifact of run 44250996838 on `d1eb284` (KiCad 10.0.8, 13 demo
boards and 11 fixture boards). Counts are KiCad findings outside HyperDRC's scope. KiCad
stops at 199 per type per board (499 for `clearance` and `unconnected_items`), so a board's
count that reaches its limit is a floor, and so are the totals below that include one.

| Family | KiCad types (count) | Total | Boards | In this plan |
|---|---|---:|---:|---|
| Library parity | `lib_footprint_issues` 1,139, `lib_footprint_mismatch` 1 | 1,140 | 13 | No: needs the footprint libraries. Out of scope. |
| Silkscreen | `silk_overlap` 450, `silk_edge_clearance` 210, `silk_over_copper` 91 | 751 | 7 | Item 19 |
| Connectivity | `via_dangling` 321, `unconnected_items` 257, `track_dangling` 52, `isolated_copper` 10, `starved_thermal` 2 | 642 | 14 | Items 7 to 9 |
| Neck width | `connection_width` 193 | 193 | 1 (vme-wren) | Item 18 |
| Solder mask | `solder_mask_bridge` 79 | 79 | 5 | Item 20 |
| Text | `text_height` 39, `text_thickness` 28, `nonmirrored_text_on_back_layer` 16 | 83 | 5 | Item 11 |
| Length and pairs | `length_out_of_range` 34, `diff_pair_gap_out_of_range` 28, `diff_pair_uncoupled_length_too_long` 6 | 68 | 1 (vme-wren) | After this plan |
| Courtyards | `courtyards_overlap` 47, `pth_inside_courtyard` 2, `npth_inside_courtyard` 2 | 51 | 6 | Item 13 |
| Padstack and footprint | `padstack_invalid` 24, `padstack` 13, `footprint_type_mismatch` 1 | 38 | 5 | After this plan |
| Zone outlines | `zones_intersect` 14 | 14 | 3 | Item 18 |

- Copper graphics and copper text cost nothing in parity today: every KiCad finding of a type
  HyperDRC checks is matched on all 24 boards. They remain a hole in "proven clean" (the note
  "footprint graphics on copper layers not checked yet" appears on vme-wren 11 times,
  tinytapeout 9, One-Air-Max 3, and on the MPS board 6), so they stay in the plan but behind
  connectivity.
- Connectivity is the most widespread family HyperDRC can check (14 of 24 boards), and its
  findings are the ones a routing edit creates.

### 1.2 Where the Jetson board's time goes (measured)

Callgrind, one checker thread, Release with debug info, the 84.8 MB Jetson demo, in a 2-core
cloud container. Shares are of instructions executed, not wall time.

| Stage | Share |
|---|---:|
| Reading the board | about 66% |
| of which the serial scan for top-level item starts (`parallel_parse`, `sexpr.cpp`) | 14.8% |
| of which `Reader::skip_list` (byte at a time, the same bytes a second time) | 12.4% |
| of which `malloc`/`free`/`SNode` vector growth | about 15% |
| of which `Loader::read_zone` | 13.3% |
| Checking (`run_drc`) | about 33% |
| of which custom-rule `eval` and `Checker::resolved` | 8.5% + 4.2% |
| of which `Polygon` construction and `build_index` | 5.8% + 5.1% |

The file is walked twice a byte at a time, and the first walk is serial, so more cores cannot
help it. `--threads N` does not reach the reader, which always uses `hardware_concurrency()`
(`sexpr.cpp:387`, confirmed in the source on 2026-11-18).

### 1.3 The MPS board is now checked in CI (2026-11-18)

Until 2026-11-18 the `mps-board` job had no token, logged a notice and ended green. Lee set
`MPS_REPO_TOKEN`; run 44250996838 attempt 2 then checked the board with KiCad 10.0.8: pinned
`05f48ec` 0 missed, 0 extra, 26 rules applied, 0.789 s against 73.7 s; live head `c2a6e6a`
0 missed, 0 extra, 24 rules applied, 0.735 s against 70.4 s. On both, 7 rules have only
constraints HyperDRC doesn't check. The token has an expiry date, and the job is
`continue-on-error`, so an expired token would again pass silently (item 2).

### 1.4 What block 1's reviews showed

- The clockwise-arc bug (pull request #5) reached `main` because no KiCad-compared board had
  a clockwise arc in a polygon outline. The gate proves the fixtures, not the code. Item 3
  (randomised parity) is the answer.
- Three review threads on pull request #3 are still unresolved (checked through the API on
  2026-11-18): `src/drc.cpp:1478` (courtyard layers against a one-sided keepout),
  `src/drc.cpp:916` (annular rule on one layer), `src/board.cpp:487` (clockwise arcs, fixed
  by #5). The first two were answered "matches KiCad, verified by hand" and have no fixture.
  Item 2 pins all three.

### 1.5 Found by inspecting the repository on 2026-11-18

Each was verified by reading the named file or running the named command.

| Finding | How it was obtained | Goes to |
|---|---|---|
| Nothing checks that the boards in `tests/kicad` are what `make_boards.py` writes. Today they are: running it leaves `git status` clean. | Ran it; read `ci.yml` | Item 2 |
| CI installs whatever KiCad the `kicad-10.0-releases` PPA serves and never asserts the version. A 10.0.9 would move the baseline, and `expect.json` would fail without saying why. | Read `ci.yml`, `check_kicad.py`, `bench.py` | Item 2 |
| `release.yml` builds from any `v*` tag: no check that the commit has a green `ci` run, and it skips the Python tests. | Read `release.yml` | Item 2 |
| `README.md` says CI fails on a missed or extra finding on the MPS board. It does not: the job is report-only (`continue-on-error`, `\|\| true`). | Read `README.md`, `ci.yml` | Item 2 |
| `main` has no branch protection, so "no merge without a completed green run" is a convention. | `gh api .../branches/main/protection` returned 404 | Section 3 |
| `docs/ROADMAP.md` listed the superseded ten-item block as *Next*. | Read it | Fixed with this plan |
| The Python coverage gate covers `tools/` and `kicad_plugin/` only; `tests/kicad/*.py` (`make_boards.py`, `check_kicad.py`, `check_pads.py`) have no unit tests. | Read `ci.yml` | Item 118; new tools go in `tools/` |
| MSVC warnings are not errors (`HD_WERROR=OFF` on Windows). | Read `ci.yml` | Not planned |

### 1.6 What this does to the order

The order of the plan written earlier on 2026-11-18 stands, with one change made later the
same day: creepage moves up to second place (below). The findings in 1.5 are cheap and
all protect the gate, so they join item 2 and do not become items of their own.

The expensive checks are the `kicad-compare` job (about 7 minutes, 45-minute limit), the
benchmark tables in `BENCHMARKS.md` (re-measured by hand on a benchmark VM), and item 3's
5,000-seed nightly run. So:

1. **Trust first** (items 1 to 3): everything after depends on the gate meaning what it says.
   Item 3 can still force rework in anything already built, so it comes before new checks.
2. **Creepage** (items 14, 15): the check KiCad cannot finish on the MPS board in less than
   3 h 20 min. Moved here from sixth place on 2026-11-18 (Lee): his KiCad projects now run DRC
   in three tiers, HyperDRC and a creepage-free KiCad DRC on every push and the stock full-rule
   DRC nightly (`lfarrand/shared-github-actions`), and creepage is the one check the fast tiers
   cannot give. Until item 15 lands, a high-voltage board's creepage is proven only overnight.
3. **Speed** (items 4 to 6), from the profile. Re-measure the benchmark tables once, at the
   end of the group, not per item.
4. **Connectivity** (items 7 to 9).
5. **Copper completeness** (items 10 to 12). Text is split so sizes and mirroring (83
   findings) do not wait for the stroke font.
6. **Courtyards** (item 13).
7. **The edit loop** (items 16, 17), last among the engine work so it caches a settled set of
   checks and is not built on a reader and broad phase that items 4 to 6 are about to change.
8. **The long tail by count** (items 18 to 20).

Creepage is only as complete as the copper that is read, and it now lands before items 10 and
12. So until they are done, a board with copper graphics or text on an outer layer must report
creepage as not fully checked (exit 3); item 15's tests cover that case. Item 14 does not
depend on item 4 (it only helps), so nothing in group B has to come first.

### 1.7 The state on 2026-12-22

Each line was checked against the repository or GitHub on 2026-12-22.

| Subject | State | How it was checked |
|---|---|---|
| Pull requests | None is open. #1 to #19 and #21 are merged. #20 and #22 are issues. | `gh pr list` |
| `main` | `e46b1e7`, from 2026-11-20. No commit came after it. | `git fetch`, `git log` |
| `ci` on `main` | Green on `e46b1e7`. | `gh run list --workflow ci` |
| `parity-nightly` | Red. Of its last 45 runs (2026-11-19 to 2026-12-22), 36 failed, 8 passed and 1 was cancelled. | `gh run list --workflow parity-nightly` |
| `mps-board` | Failed on 2026-12-22: GitHub refused `MPS_REPO_TOKEN` ("Bad credentials"), and each `ci` run was red. Before that, the job last passed on 2026-11-20. A refused token fails the run on purpose (item 2). Lee renewed the secret on 2026-12-23. The job then passed on `main` (`0af3c00`), and `ci` was green. | Run 51000823870, on the pull request of this revision. Run 51004097357, attempt 4, after the renewal |
| Issues | #20 is closed (2026-11-20). #22 is open and gets one comment for each failed night. | `gh issue view` |
| Tests without KiCad | 244 of 244 pass. | A Release build and `ctest` on macOS |
| KiCad | 10.0.9 has the tag date 2026-12-11. 11.0.0-rc1 has the tag date 2026-12-15. The baseline on 2026-12-22 was 10.0.8. Lee selected 10.0.9 on 2026-12-23. | The tags of KiCad's repository |

No status in the table of section 4 changed. Each status was compared with the commits on
`main`.

| Items | Status | Evidence on `main` |
|---|---|---|
| 1, 2 | done 2026-11-18 | Pull requests #8 and #9. |
| 3 | done 2026-11-19 | Pull requests #13 and #14. Two later corrections are merged: #19 (KiCad's integer ties on turned geometry) and #21 (the witness point of an arc that is almost straight). |
| 14 | done 2026-11-19 | Pull request #15. |
| 15 | in progress | Pull requests #15 to #18 are merged. Two parts are open: the MPS board in the physical model, and the times in `BENCHMARKS.md`. The first part needs item 4. |
| 4 to 13, 16 to 20 | not started | No commit on `main` and no branch has work for them. |

These parts of the first plan were not items. Each one is now an item, so that none is lost.

| Earlier text | Where it was | Now |
|---|---|---|
| Length, skew, via count, differential-pair coupling | Section 6, "after these 20" | Items 72 to 77 |
| Padstack and footprint checks | Section 6 | Items 58 and 59 |
| `fromTo`, `getField`, component classes | Section 6 | Items 64, 66 and 67 |
| The `A` and `B` forms of the area functions | Section 6 | Item 68 |
| GPU broad phase | Section 6 | Item 39 |
| Unit tests for `tests/kicad/*.py` | Section 1.5, "not planned" | Item 118 |
| MSVC warnings as errors | Section 1.5, "not planned" | Item 119 |
| Creepage across a wall: the known limit | Item 15, "known limit, not fixed" (text removed) | Item 100, done |
| Integer ties on turned polygons, arcs, curved edges, hole to hole and creepage | [AGENTS.md](../AGENTS.md), "At exact ties" | Items 26, 27 and 28 |
| The PPA moves past KiCad 10.0.8 | Section 3 | Item 25 |

### 1.8 The nightly parity run is red (measured)

The nightly run compares 5,000 new seeds with KiCad each night. Issue #22 holds the results of
25 nights, 2026-11-22 to 2026-12-22. They show 52 seeds that differ from KiCad. No seed
appears two times.

| Difference | Seeds | Item |
|---|---:|---|
| Missed `creepage` | 17 | 21 |
| Extra `creepage` | 12 | 21 |
| Missed and extra `creepage` on one board | 5 | 21 |
| Extra `hole_to_hole` | 13 | 22 |
| Missed `clearance` (seed 103902843) | 1 | 23 |
| Extra `via_diameter` (seed 103913726) | 1 | 23 |
| Extra `microvia_drill_out_of_range`, missed `drill_out_of_range` (seed 103941488) | 1 | 23 |
| Missed `track_width` (seed 103946669) | 1 | 23 |
| Extra `clearance`, missed `shorting_items` (seed 104042263) | 1 | 23 |

- A difference is about 2 seeds in each 5,000. The 200 fixed seeds of a pull request do not
  show it, so `ci` stays green.
- Issue #22 holds only the reports of the runs. Items 21 to 23 now give the causes.
- Most `hole_to_hole` seeds shrink to 3 or 10 items and no rule. That points to one cause.
- The nightly run does not run again the seeds that failed. Item 24 adds that.

### 1.9 What KiCad checks (read from KiCad's source)

`pcbnew/drc/drc_item.cpp` at the tag `10.0.8` defines 67 finding types. It was read on
2026-12-22. At the tag `10.0.9` it also defines 67 (read on 2026-12-23).

| State of the type | Types |
|---|---:|
| Checked by HyperDRC (`TYPES` in `tools/bench.py`) | 16 |
| Added by items 7 to 20 | 20 |
| Planned in items 54 to 85 | 29 |
| Out of scope: `lib_footprint_issues`, `lib_footprint_mismatch` | 2 |

- The first plan had no full list of the types. Item 52 puts the list into the repository and
  makes CI compare it with the installed KiCad. The status of each type is in
  `tools/kicad_types.json`, and `ROADMAP.md` shows it.
- On 2026-12-22, no check that was read gave three of the types. At the tag `10.0.9` the code is
  there. `drc_test_provider_disallow.cpp` gives `text_on_edge_cuts` (item 54).
  `drc_test_provider_connectivity.cpp` gives `track_on_post_machined_layer` (item 84) and
  `track_not_centered_on_via` (item 85). The default severity of `track_not_centered_on_via` is
  `ignore`.
- KiCad gives no finding of the type `tuning_profile_track_geometries`. `drc_engine.cpp` uses its
  severity for the rules that a tuning profile makes: track width, pair gap and clearance. The
  default is `ignore` (item 78).
- The same file at the tag `11.0.0-rc1` defines 78 types. 13 are new. `text_thickness` has the
  new name `line_width`. `zones_intersect` is not there. `pcbexpr_functions.cpp` has 6 new
  functions. Group Q holds this work.
- KiCad 10.0.9 has 117 commits after 10.0.8. Some change DRC results: creepage paths from a
  segment to an arc, backdrilled copper in the creepage graph, collinear arcs, net class
  patterns, zone islands, solder mask expansion on vias, and the from-to cache. Item 25 moves
  the baseline.
- KiCad uses Clipper2 2.0.1 at `10.0.8` and Clipper2 3.0.0 at `11.0.0-rc1`.
- `m_MinGrooveWidth` is a board setting at `10.0.8`, and `drc_creepage_utils.cpp` uses it.
  HyperDRC does not read it. Item 98 adds it.

### 1.10 Research taken in on 2026-12-22

Five research reports were made for this revision (parsing speed, DRC algorithms, creepage,
KiCad's programming interfaces, polygon geometry). A service generated them; they are not in
the repository. Each line below is a hypothesis, not a result. The evidence labels are:

- **read:** the source was read for this plan.
- **reported:** a generated report gives it, and the source was not read.
- **idea:** no measurement is behind it.

| Research item | Evidence | Verdict |
|---|---|---|
| A bit-mask index of the file structure, as simdjson makes for JSON (Langdale and Lemire, arXiv 1902.08318) | reported; measured on JSON, not on S-expressions | Taken: item 30, with a measurement first |
| Numbers read as integers, with no `strtod` | idea | Taken: item 31 |
| Speculative parsing of chunks in parallel (Pison) | reported | Kept for later. Item 5 gives a parallel split first. Bring it forward if the scan stays serial after items 5 and 30. |
| Narrow-phase tests in batches of 4 or 8 | idea | Taken: item 33 |
| GPU broad phase (PDRC, DAC 2024: 55 ms against 12,821 ms for 1,097,664 segments; X-Check; OpenDRC) | reported; measured on chip layouts | Taken as a go or no-go measurement: item 39 |
| An R-tree or a bounding-volume tree in place of the grids | reported | Rejected for now. Item 4 measures the two grids first. |
| Parse again only the changed text, as tree-sitter does | idea | Rejected for now. Item 16 already reads again only the items that changed. |
| KiCad's IPC API gives the live board as text, with the edits that are not saved | reported, from a review by a third party | Taken: item 46. It starts with a test on Lee's machine. |
| The IPC API has no change events | reported | Taken: item 49 polls, and measures the cost |
| DRC markers through the IPC API (`InjectDrcError`); KiCad's own DRC clears them | reported | Taken: item 48 |
| KiCad 11 removes the SWIG `pcbnew` module and adds `kicad-cli api-server` | reported; the tag `11.0.0-rc1` was read for the DRC files only | Taken: items 47 and 96 |
| The layout of a package for KiCad's Plugin and Content Manager | reported | Taken: item 50 |
| DRC exclusions are in the project file (`board.design_settings.drc_exclusions`) | reported | Taken: item 104 |
| KiCad's report schema `resources/schemas/drc.v1.json` | read: the file is at the tag | Taken: item 105 |
| SARIF as a report format | idea | Taken: item 106 |
| KiCad's minimum groove width setting | read: `board_design_settings.h` at the tag | Taken: item 98 |
| IEC 60664-1 groove widths of 0.25 mm, 1.0 mm and 1.5 mm for pollution degrees 1, 2 and 3 | reported, from a secondary source; the standard was not read | Item 99. Lee confirmed the values on 2026-12-24. Keep the project width as the default. |
| KiCad issues #23578 and #24523: creepage paths round slots that KiCad misses | reported; the issues were not read | Taken: item 101 pins the cases |
| KiCad issues #19488 and #21482: creepage is slow or stops | reported | No item. They agree with the reason for items 14 and 15. |
| Clipper2 for polygon union; its warning about fused multiply-add; KiCad's arc error of 0.005 mm | Clipper2's versions were read; the remainder is reported | Taken: items 79, 83 and 97. `-ffp-contract=off` is already set. |
| Tests by transformation (move, turn, mirror; the findings must agree) | idea | Taken: item 112 |
| An exact geometry library (CGAL) as a test oracle | idea | Kept for later. Bring it forward if item 112 finds a fault that the brute-force oracles cannot decide. Its licence must be checked first. |
| The tables of IEC 60664-1 as rule presets | reported | Kept for later. The tables are copyright, so this needs Lee. |
| "Continuous Dijkstra" for creepage | reported | Rejected. The visibility graph of item 14 is already exact. |
| Air clearance through a slot, in three dimensions | idea | Not planned. It is Lee's decision (section 3). |

Counts: 17 taken, 3 kept for later, 3 rejected, 1 with no item, 1 for Lee's decision.

### 1.11 What this does to the order

Lee gave the priorities on 2026-12-22: "Completeness, Speed and edit loop". Lee did not select
"Trust and robustness" or "Keep present order".

- **The gate stays first.** Items 21 to 24 are trust work, which Lee did not select. They are
  first because [AGENTS.md](../AGENTS.md) says that a difference from KiCad is a bug, and
  because each new check is measured against this gate. This is a working assumption
  (section 3).
- **Completeness and speed go at the same time.** The first plan put all of speed before
  connectivity. The two priorities are now equal, and the two sets of items touch different
  files. Section 4 gives two tracks.
- **What moves forward:** connectivity, copper graphics, text and courtyards (items 7 to 13)
  no longer wait for group B. The types that the first plan left for later (items 53 to 85)
  now have items.
- **What moves back:** group T (test depth) is last. The cost is that 100 items add code
  before the deeper tests exist. Items 112 and 113 are cheap and can go earlier.
- **The cost of two tracks:** item 4 changes `build_shapes` in `src/drc.cpp`. An item that
  adds a shape kind (10, 12, 19, 20) must merge `main` after item 4 lands.
- **KiCad 11 has a date.** The release is expected in the first months of 2027. This is not a
  commitment of KiCad's project. Item 87 is cheap and goes early. The other items of group Q
  start at the release.
- **The expensive checks** are the same as in section 1.6. Re-measure the benchmark tables one
  time at the end of group B and one time at the end of group J. Item 29 then records each
  commit.

### 1.12 What the Backplane review adds on 2026-12-29

The [source review and five board runs](research/backplane/README.md) suggest two
follow-ups. Backplane tells the caller what disappeared after an edit. Item 107 tells
us which findings are new, but a known warning can become an error. Item 124 compares
both sides without changing what the baseline counts.

The experimental KiCad Blood editor tests its DRC on KiCad's own regression boards.
Item 116 samples other designers' boards. Item 125 uses the same comparison tools on
a separate selection from the KiCad 10.0.9 tag. The five local runs were HyperDRC
only. KiCad's test code changes some settings in memory, so compare both programs
on the same saved files.

### 1.13 What the historic pull-request audit adds on 2026-12-30

On 2026-12-30, an audit checked all 52 pull requests (#1 to #61) and all 3 issues
(#20, #22 and #55) against `origin/main` (`5f07aab`).

- **Item 13 is complete.** The CI `fuzz` job built and ran `fuzz_courtyard` cleanly
  on pull request #61 (run `52487902122`, job `162378424913`, step 12, 61 s) and
  pull request #60 (run `52515638958`, job `162472048041`, steps 13 and 20, 62 s and
  61 s). This change removes the duplicate `fuzz_courtyard` step in
  `.github/workflows/ci.yml`.
- **The audit found two creepage defects from pull request #16 on `5f07aab`.**
  Item 126 separates floating copper on the two faces of an unplated pad.
  Item 127 restores paths on a board inside a cutout. The other two open threads
  from pull request #16 were already fixed (wall search cap in item 100, propagated
  nets in pull request #19).
- **This change adds open issue #55 to the plan.** Item 128 tracks the seeded defect
  test on a temporary copy of a private board.
- **Pull request #42 is superseded.** All 128 files, 125 C++ tests, 35 Python tests,
  13 fixtures and 16 finding types from pull request #42 landed in pull request #60
  (`5f07aab`).
- **Issue #22.** The audit found four seeds missing from the list. Item 24 now
  includes all four. Three consecutive scheduled runs must still pass.

### 1.14 Short-, medium- and longer-term roadmap research on 2026-12-31

On 2026-12-31, six independent deep-research studies (two parallel models per horizon:
short-term, medium-term and longer-term) surveyed gaps beyond KiCad 10.0.9 and KiCad 11
parity against `main` (`91b89f4`, items 1 to 128). A companion audit of `lfarrand/hyperroute`
(`781b00cf`, same `AGPL-3.0-or-later` licence) also identified strictly DRC-oriented
read-only C++ audit modules and out-of-process Local AI companion components that can be
reused without turning HyperDRC into a router or duplicating model weights. The combined
synthesis adds 32 non-overlapping items (129 to 160) across four new groups (Groups U, V,
W and X) with explicit dependency constraints onto items 1 to 128 and across horizons.

All 32 items obey five standing rules:

- **Default KiCad parity stays pure.** Every new check is opt-in (enabled only by an
  explicit flag, rule deck or profile) so default `hyperdrc --input board.kicad_pcb` runs
  keep zero missed findings, zero extra findings and zero instruction-budget regression.
- **No silent approximations.** Missing profiles, unread layers, scaled footprints or
  unbounded models fail closed (`complete: false`, exit code `3`).
- **No embedded vendor or copyrighted tables.** Users supply explicit numeric limits or
  external rule decks.
- **Deterministic and local.** Reports, witnesses and certificates stay byte-identical
  across thread counts and platforms with zero cloud dependencies.
- **DRC authority stays deterministic.** Any opt-in Local AI companion (Group X) runs
  out-of-process, shares HyperRoute's signed `.hrpack` model packs with zero weights in
  Git, never mutates board files and never alters deterministic pass/fail verdicts or
  exit codes.

## 2. Rules for the implementer

The standing rules (gates, how work is done, the report format, traps) are in
[AGENTS.md](../AGENTS.md) and are not repeated here. Speed figures below marked *target* are
estimates, not measurements.

## 3. Decisions that are Lee's

Settled: KiCad's stroke-font glyph data may be included, with attribution in `NOTICE`
(2026-11-17); creepage second, straight after the guardrails and ahead of speed and connectivity (2026-11-18,
replacing "connectivity before creepage" decided earlier that day); the nightly parity workflow that
opens an issue is wanted (2026-11-18); `MPS_REPO_TOKEN` is set (2026-11-18); the priorities
for items 21 to 120 are "Completeness, Speed and edit loop" (2026-12-22, the first row of
that date in the table below).

Use each decision below. For an open question, use the working assumption.

| Decision | Working assumption | What reverses it |
|---|---|---|
| Protect `main` (require the `ci` checks before merge)? | Not protected; the implementer waits for a completed green run and Lee merges. | Lee enables protection. Nothing in the plan changes. |
| What happens when the PPA moves past KiCad 10.0.8? | Nothing, since 2026-11-18: CI installs the version `ci.yml` names from the package store (`lfarrand/kicad-packages`), which keeps every KiCad version it has stored, and item 2's check still fails with a message naming the installed and expected versions if the two ever differ. Moving the baseline is its own pull request that updates `expect.json`, the `version` in `ci.yml` and the docs. | Lee prefers following the latest release automatically. |
| Should a release tag need a green `ci` run on its commit? | Yes: item 2 makes `release.yml` refuse otherwise. | Lee wants to be able to release from any commit. |
| The two open Codex threads on #3 where HyperDRC matches KiCad but Codex suggested otherwise. | KiCad's behaviour wins; item 2 pins it with fixtures and resolves the threads. | Lee wants HyperDRC to differ from KiCad there (it would then need an allowed-difference list in the gate). |
| Creepage from arc tracks in KiCad's model (item 15): KiCad 10.0.8 gives no distance, or another distance than the surface one, in several cases. | **Decided by Lee, 2026-11-19: match KiCad.** `--creepage-kicad` joins copper by KiCad's own candidate connections (`src/kicad_creep.cpp`, a port of `CU_SHAPE_*::Paths`), arc tracks and touching copper included; generated boards with creepage rules have arc tracks again. | — |
| Creepage where two nets' copper touches (a short): KiCad's distance is a small number of its own, HyperDRC's is 0. | The comparison pairs the two by rule and nets when ours is exactly 0 (`bench.creepage_keys`). | Lee wants KiCad's number reproduced. |
| The physical model when the rules ask different amounts on the two outer faces. | Each face is also searched by itself and judged by its own rules; a path from one face to the other is asked the larger amount. | Lee wants a rule for one face to apply only to paths wholly on that face, or to every path between the nets. |
| What gets priority in items 21 to 120? | **Decided by Lee, 2026-12-22: "Completeness, Speed and edit loop".** Lee did not select "Trust and robustness" or "Keep present order". Sections 1.11 and 4 give the order. | — |
| Do items 21 to 24 (the nightly gate) come before new checks, although trust is not a priority? | Yes. A red gate hides new faults, and the brief says that a difference from KiCad is a bug. | Lee wants new checks first. Items 21 to 24 then go after group H. |
| Can two groups proceed at the same time? | Prepare independent changes in parallel. Integrate each batch in the order in section 4. | Lee changes the order. |
| Move the baseline from KiCad 10.0.8 to 10.0.9 (item 25)? | **Lee decided on 2026-12-23 to use KiCad 10.0.9 for all remaining items.** The package store has this version. Use it for items 21 to 24. Item 25 records the review and the tests. | Lee selects a different version. |
| A second baseline for KiCad 11 (item 88)? | Add it when KiCad 11.0.0 is released. Until then, item 87 only reads the files that 11.0.0-rc1 writes. KiCad 10 stays the gate. | Lee wants a gate on a release candidate, or wants no KiCad 11 work. |
| Which polygon union (items 18, 20, 79, 80 and 83)? | **Lee approved the Clipper2 2.0.1 copy from KiCad 10.0.9 on 2026-12-24.** Use the `hd::polyset` interface. See [the measurements and licence](research/polygon-union/README.md). | Item 97 covers the change for KiCad 11. |
| Schematic parity (item 60): KiCad needs the schematic. | HyperDRC reads a netlist that `kicad-cli sch export netlist` writes. It does not read schematic files. | Lee wants HyperDRC to read `.kicad_sch` files, or wants no schematic parity. |
| Library parity (`lib_footprint_issues`, `lib_footprint_mismatch`) | Out of scope, as before. It needs the footprint libraries. | Lee wants it. It then becomes a new group. |
| Which width applies to a groove in the physical model (item 99)? | **Lee confirmed the IEC 60664-1 values on 2026-12-24.** Use the project width from item 98 by default. If the user selects pollution degree 1, 2 or 3, use 0.25 mm, 1.0 mm or 1.5 mm respectively. Include the insulating link across the tip of a V-groove in the path length. | Lee changes the default. |
| Air clearance through a slot, in three dimensions | Planned as opt-in items 137 and 147 (2026-12-31); awaits Lee's confirmation before implementation. Default KiCad parity remains 2D/2.5D. | Lee approves items 137 and 147, or removes them. |
| Who sends the package of item 50 to KiCad's official repository, and who pushes the tag of item 111? | Lee. The agent builds and tests the package and prepares the release notes. | — |
| Does the `mps-board` job stay report-only? | Yes (`continue-on-error`), as today. | Lee wants a difference on that board to fail the run. |
| How should HyperDRC handle text without valid saved glyphs (item 11)? | **Lee decided on 2026-12-27.** Add `-DHD_OUTLINE_FONTS=ON` for exact font files with FreeType, HarfBuzz and Fontconfig. Keep the default `OFF`. Link no font libraries in the default build. | — |
| How should HyperDRC handle long net-class regular expressions (PR #37)? | **Lee decided on 2026-12-27.** If the expression or net name exceeds 256 Unicode characters, keep the bounded iterative match for supported forms. It takes O(P+N) time for P pattern bytes and N name bytes. If the matcher cannot decide, report an incomplete check. Return exit code 3 unless a finding takes precedence. Add no third-party regex library. | — |
| Which creepage runs count for item 113? | **Lee decided on 2026-12-27.** Keep the physical runs of fixtures with creepage rules in `tools/compared_coverage.py`. Batch 5 extends these runs to the groove options. Use the physical model for coverage only. Keep the KiCad comparison strictly in `--creepage-kicad` mode. | — |

## 4. The items

**Baseline on 2026-12-27.** Batch 1 (PR #56) merged at `97c02c69`. Batch 2 (PR #57)
merged at `271cac2c11575dfa237287f312099f77fbcdbff1`. All 12 jobs passed in
[the run on main](https://github.com/lfarrand/hyperdrc/actions/runs/52145053580).
The comparison used KiCad 10.0.9, 183 fixture boards and 13 demo boards. CI also ran
200 fixed seeds and 107 saved seeds. The `mps-board` comparison is for information only.
A successful job does not prove that an item met its acceptance criteria.

**Updates through 2026-12-30.** Batch 3 (PR #58, `e53e08c`), plan reconciliation
(PR #59), main hygiene and closures (PR #61, `8eb73f2`) and Batch 4 (PR #60,
`5f07aab`) merged into `main`. All 13 CI jobs passed on PR #60 with 270 public boards
and KiCad 10.0.9. The `mps-board` creepage step still exited 1 (`continue-on-error`),
so item 15 stays open.

*Where*: **agent** means buildable and testable with CMake and Python alone; **CI** means the
proof needs KiCad, which the `kicad-compare` job provides; **Lee's machine** means it needs
KiCad's editor; **needs Lee** means that Lee must decide or do one step of the item.

| # | Item | Where | Touches | Depends on | Status |
|---:|---|---|---|---|---|
| 1 | Scope ledger, stage timings, loop timing | agent, CI | `tools/bench.py`, `src/cli.cpp`, `src/report.cpp`, `docs/BENCHMARKS.md` | none | done 2026-11-18 |
| 2 | Pin what is only verified by hand; honest gates | agent, CI | `tests/kicad`, `.github/workflows`, `README.md` | 1 | done 2026-11-18 |
| 3 | Randomised parity against KiCad | agent, CI | `tools/parity_fuzz.py`, `.github/workflows` | 2 | done 2026-11-19 |
| 4 | Per-item broad-phase margin, flat constraint cache | agent, CI | `src/drc.cpp`, `src/constraints.cpp`, `src/margins.cpp` | 1 | in progress |
| 5 | Reader: one pass, wide scanning | agent, CI | `src/sexpr.cpp`, `src/board.cpp`, `src/cli.cpp` | 1 | in progress |
| 6 | Reader: build less | agent | `src/board.cpp`, `src/sexpr.cpp`, `src/polygon.cpp` | 5 | done 2026-12-25 |
| 7 | Zone islands in connectivity; dangling tracks and vias | agent, CI | `src/connectivity.cpp`, `src/drc.cpp`, `tests/kicad` | none | in progress |
| 8 | Unconnected items | agent, CI | `src/connectivity.cpp`, `tools/bench.py`, `tests/kicad` | 7 | in progress |
| 9 | Isolated copper, starved thermals | agent, CI | `src/connectivity.cpp`, `src/board.cpp`, `src/dru.cpp` | 8 | in progress |
| 10 | Copper graphics | agent, CI | `src/board.cpp`, `src/graphic.cpp`, `src/drc.cpp` | none | in progress |
| 11 | Text items: sizes and mirroring | agent, CI | `src/board.cpp`, `src/drc.cpp`, `src/outline_font.cpp` | 10, 79 | done 2026-12-31 |
| 12 | Copper text geometry | agent, CI | new text module, `NOTICE` | 11 | done 2026-12-31 |
| 13 | Courtyard checks | agent, CI | `src/courtyard.cpp`, `src/areas.cpp`, `src/drc.cpp` | none | done 2026-12-30 |
| 14 | Creepage engine | agent | new creepage module, `fuzz/` | none (4 helps) | done 2026-11-19 |
| 15 | Creepage as a check | agent, CI | `src/dru.cpp`, `src/constraints.cpp`, `tools/bench.py` | 14, 4 | in progress |
| 16 | Incremental re-check | agent | `src/cli.cpp`, `src/sexpr.cpp`, `src/drc.cpp` | 4, 5, 6, 9 | not started |
| 17 | Plugin on the serve mode; IPC spike | agent, Lee's machine | `kicad_plugin/hyperdrc/action.py` | 16, 1, 41 | not started |
| 18 | Connection width, intersecting zones | agent, CI | `src/connection_width.cpp`, `src/zone_outline.cpp`, `src/drc.cpp` | 79 | done 2026-12-30 |
| 19 | Silkscreen | agent, CI | `src/board.cpp`, `src/drc.cpp` | 12 | done 2026-12-31 |
| 20 | Solder mask bridges | agent, CI | `src/board.cpp`, `src/drc.cpp` | 12, 79 | done 2026-12-31 |
| 21 | Nightly parity: the creepage differences | agent, CI | `src/kicad_creep.cpp`, `src/creepage.cpp`, `src/creepage_board.cpp`, `src/drc.cpp`, `tests/kicad` | none | done 2026-12-24 |
| 22 | Nightly parity: the extra `hole_to_hole` findings | agent, CI | `src/drc.cpp`, `src/kicad_int.cpp`, `tools/parity_fuzz.py` | none | done 2026-12-23 |
| 23 | Nightly parity: the five single seeds | agent, CI | `src/kicad_arc.cpp`, `src/board.cpp`, `src/pad.cpp`, `tools/parity_fuzz.py`, `tests/kicad` | none | done 2026-12-24 |
| 24 | Failed seeds become a permanent list | agent, CI | `tools/parity_fuzz.py`, `tools/parity_seeds.json` (new), `.github/workflows` | 21, 22, 23 | in progress |
| 25 | Move the baseline to KiCad 10.0.9 | CI | `.github/workflows/ci.yml`, `tests/kicad/expect.json`, `docs` | 24 | done 2026-12-27 |
| 26 | KiCad's integer ties: arc tracks and curved board edges | agent, CI | `src/kicad_int.cpp`, `src/geometry.cpp`, `tools/parity_fuzz.py` | 24 | in progress |
| 27 | KiCad's integer ties: turned polygons | agent, CI | `src/kicad_int.cpp`, `src/polygon.cpp`, `tools/parity_fuzz.py` | 26 | in progress |
| 28 | KiCad's integer ties: hole to hole, and creepage | agent, CI | `src/kicad_int.cpp`, `src/kicad_creep.cpp`, `tools/parity_fuzz.py` | 22, 27 | done 2026-12-27 |
| 29 | A benchmark record for each commit, and a gate | agent, CI | `tools/bench_history.py` (new), `tools/perf_budget.json` (new), `.github/workflows/ci.yml` | none | done 2026-12-25 |
| 30 | Reader: a bit-mask index of the structure | agent | `src/sexpr.cpp` | 5 | done 2026-12-25 |
| 31 | Reader: numbers as integers | agent | `src/sexpr.cpp` | 5 | done 2026-12-25 |
| 32 | Rule conditions: compile one time | agent | `src/dru.cpp`, `src/constraints.cpp` | 4 | done 2026-12-25 |
| 33 | Narrow phase: tests in batches | agent | `src/drc.cpp`, `src/geometry.cpp` | 4 | done 2026-12-25 |
| 34 | Thread scaling on Lee's machines | Lee's machine | `tools/thread_sweep.py` (new), `docs/BENCHMARKS.md` | 5, 6 | in progress |
| 35 | Peak memory: measured and limited | agent | `tools/bench.py`, `src/board.cpp`, `docs/BENCHMARKS.md` | 6 | done 2026-12-25 |
| 36 | Release builds: link-time and profile-guided optimisation | agent, CI | `CMakeLists.txt`, `.github/workflows/release.yml` | 29 | done 2026-12-25 |
| 37 | Large reports in limited memory | agent | `src/report.cpp`, `src/cli.cpp`, `README.md` | none | done 2026-12-25 |
| 38 | Select the checks; read only what they use | agent | `src/checks.cpp`, `src/cli.cpp`, `src/board.cpp`, `src/drc.cpp` | none | done 2026-12-25 |
| 39 | GPU broad phase: go or no-go | agent | `docs/BENCHMARKS.md`, `docs/ROADMAP.md` | 4, 33 | done 2026-12-25 |
| 40 | Read a board from standard input | agent | `src/cli.cpp`, `src/input.cpp` (new), `README.md` | none | done 2026-12-25 |
| 41 | The serve protocol: a specification and schemas | agent | `docs/PROTOCOL.md` (new), `docs/schema` (new), `tests/python` | 16 | not started |
| 42 | Each check declares its reach | agent | `src/drc.cpp`, `include/hd/drc.hpp`, `tests` | 16 | not started |
| 43 | Incremental connectivity | agent | `src/connectivity.cpp` | 16, 8 | not started |
| 44 | Incremental creepage | agent, CI | `src/creepage_board.cpp`, `src/drc.cpp` | 16, 15, 43, 45 | not started |
| 45 | A zone refill as an edit | agent | `src/board.cpp`, `src/drc.cpp` | 16 | not started |
| 46 | The live board through the IPC API, with no save | agent, Lee's machine | `kicad_plugin/hyperdrc`, `docs/BENCHMARKS.md` | 17, 40 | not started |
| 47 | The plugin as an IPC plugin | agent, Lee's machine | `kicad_plugin/hyperdrc`, `README.md` | 46 | not started |
| 48 | Findings as markers in the editor | agent, Lee's machine | `kicad_plugin/hyperdrc` | 47 | not started |
| 49 | Checks in the background | agent, Lee's machine | `kicad_plugin/hyperdrc` | 47, 16 | not started |
| 50 | A PCM package with the binaries | agent, CI | `.github/workflows/release.yml`, `tools/check_pcm.py` (new) | 47 | not started |
| 51 | A benchmark of the edit loop | agent | `tools/edit_bench.py` (new), `docs/BENCHMARKS.md` | 16 | not started |
| 52 | A scope map of all KiCad finding types | agent, CI | `tools/kicad_types.json` (new), `tools/bench.py`, `docs/ROADMAP.md` | none | done 2026-12-27 |
| 53 | `track_angle` and `track_segment_length` | agent, CI | `src/dru.cpp`, `src/drc.cpp`, `tests/kicad` | none | done 2026-12-27 |
| 54 | `invalid_outline` and `text_on_edge_cuts` | agent, CI | `src/board.cpp`, `src/drc.cpp`, `tests/kicad` | none | done 2026-12-30 |
| 55 | `item_on_disabled_layer` | agent, CI | `src/board.cpp`, `src/drc.cpp` | none | done 2026-12-25 |
| 56 | `unresolved_variable`, `generic_warning` and `generic_error` | agent, CI | `src/board.cpp`, `src/drc.cpp` | 11 | done 2026-12-31 |
| 57 | `assertion_failure` | agent, CI | `src/dru.cpp`, `src/drc.cpp` | none | done 2026-12-25 |
| 58 | `padstack`, `padstack_invalid` and `through_hole_pad_without_hole` | agent, CI | `src/pad.cpp`, `src/drc.cpp`, `tests/kicad` | none | done 2026-12-25 |
| 59 | `footprint` and `footprint_type_mismatch` | agent, CI | `src/board.cpp`, `src/drc.cpp` | 58 | done 2026-12-25 |
| 60 | Schematic parity from a netlist | agent, CI | `src/netlist.cpp` (new), `src/cli.cpp`, `tools/bench.py` | none | done 2026-12-25 |
| 61 | `physical_clearance` and `physical_hole_clearance` | agent, CI | `src/dru.cpp`, `src/drc.cpp` | 10 | done 2026-12-31 |
| 62 | The microvia sizes of a net class | agent, CI | `src/project.cpp`, `src/constraints.cpp` | none | done 2026-12-25 |
| 63 | Scaled footprints | agent, CI | `src/board.cpp`, `tests/kicad` | 88 | in progress |
| 64 | `fromTo()` | agent, CI | `src/dru.cpp`, `src/connectivity.cpp` | 8 | done 2026-12-31 |
| 65 | `memberOfGroup()`, `memberOfSheet()` and `memberOfSheetOrChildren()` | agent, CI | `src/board.cpp`, `src/dru.cpp` | none | done 2026-12-27 |
| 66 | `getField()` and footprint fields | agent, CI | `src/board.cpp`, `src/dru.cpp` | none | done 2026-12-25 |
| 67 | Component classes | agent, CI | `src/board.cpp`, `src/project.cpp`, `src/dru.cpp` | none | done 2026-12-25 |
| 68 | The `'A'` and `'B'` forms, and the old function names | agent, CI | `src/dru.cpp`, `src/areas.cpp` | none | done 2026-12-25 |
| 69 | Each property of the rule language | agent, CI | `src/dru.cpp`, `tools/kicad_properties.json` | 10, 11 | done 2026-12-31 |
| 70 | Rule files: compare what KiCad accepts | agent, CI | `tools/rule_parity.py`, `src/dru.cpp` | 69 | done 2026-12-31 |
| 71 | `disallow` for text and graphics | agent, CI | `src/dru.cpp`, `src/drc.cpp` | 10, 11 | done 2026-12-31 |
| 72 | The length of a net as KiCad measures it | agent, CI | `src/length.cpp` (new), `src/connectivity.cpp` | 8 | done 2026-12-31 |
| 73 | `length_out_of_range` | agent, CI | `src/dru.cpp`, `src/drc.cpp` | 72 | done 2026-12-31 |
| 74 | `skew_out_of_range` | agent, CI | `src/dru.cpp`, `src/drc.cpp` | 73, 76 | done 2026-12-31 |
| 75 | `too_many_vias` | agent, CI | `src/dru.cpp`, `src/drc.cpp` | 8 | done 2026-12-31 |
| 76 | Differential pairs and `diff_pair_gap_out_of_range` | agent, CI | `src/diffpair.cpp` (new), `src/drc.cpp` | 8 | done 2026-12-31 |
| 77 | `diff_pair_uncoupled_length_too_long` | agent, CI | `src/diffpair.cpp`, `src/drc.cpp` | 76, 72 | done 2026-12-31 |
| 78 | Tuning profiles | agent, CI | `src/project.cpp`, `src/length.cpp`, `src/drc.cpp` | 72 | done 2026-12-31 |
| 79 | A polygon union: the options, measured | agent, CI | `src/polyset.cpp` (new), `third_party` (new), `NOTICE` | none | done 2026-12-25 |
| 80 | `copper_sliver` | agent, CI | `src/sliver.cpp`, `src/polyset.cpp`, `src/drc.cpp` | 79 | done 2026-12-30 |
| 81 | Solder mask constraints in rules | agent, CI | `src/dru.cpp`, `src/drc.cpp` | 20 | done 2026-12-31 |
| 82 | `silk_clearance` in rules | agent, CI | `src/dru.cpp`, `src/drc.cpp` | 19, 20 | done 2026-12-31 |
| 83 | Curves as polygons, as KiCad makes them | agent, CI | `src/polyset.cpp`, `src/polygon.cpp` | 79, 18, 20, 80 | done 2026-12-31 |
| 84 | Backdrills and post-machined layers | agent, CI | `src/machining.cpp`, `src/board.cpp`, `src/drc.cpp`, `src/creepage_board.cpp` | none | done 2026-12-28 |
| 85 | `track_not_centered_on_via` | agent, CI | `src/via_centre.cpp`, `src/connectivity.cpp`, `src/drc.cpp` | none | done 2026-12-28 |
| 86 | Item kinds that are not read give a note | agent, CI | `src/item_kinds.cpp` (new), `src/board.cpp`, `src/cli.cpp`, `tests/test_item_kinds.cpp` (new) | none | done 2026-12-25 |
| 87 | Read the boards that KiCad 11 writes | agent, CI | `src/board.cpp`, `tests/kicad` | 86 | done 2026-12-31 |
| 88 | A second baseline in CI: KiCad 11 | CI, needs Lee | `.github/workflows/ci.yml`, `tests/kicad`, `tools/bench.py` | 87, 25 | not started |
| 89 | The finding type names of KiCad 11 | agent, CI | `src/report.cpp`, `src/cli.cpp`, `tools/kicad_types.json` | 88, 52 | not started |
| 90 | `copper_outside_board` and `hole_aspect_ratio` | agent, CI | `src/drc.cpp`, `src/dru.cpp` | 88 | not started |
| 91 | Microvia stacks | agent, CI | `src/board.cpp`, `src/drc.cpp`, `src/dru.cpp` | 88 | not started |
| 92 | Via stitching, thieving zones and guard zones | agent, CI | `src/board.cpp`, `src/drc.cpp` | 87, 88 | not started |
| 93 | Net chains | agent, CI | `src/board.cpp`, `src/dru.cpp`, `src/drc.cpp` | 88, 72 | not started |
| 94 | `customProperty()`, `hasCustomProperty()` and `Parent` | agent, CI | `src/dru.cpp` | 88, 69 | not started |
| 95 | `footprint_scaled_with_pads` | agent, CI | `src/drc.cpp` | 88, 63 | not started |
| 96 | The tools without the SWIG module | agent, CI | `tests/kicad/check_pads.py`, `tools/kicad_io_timing.py` | 88 | not started |
| 97 | Clipper2 3.0.0 for the KiCad 11 baseline | agent, CI | `third_party`, `src/polyset.cpp` | 79, 88, 18, 20, 80 | not started |
| 98 | The minimum groove width in KiCad's model | agent, CI | `src/project.cpp`, `src/kicad_creep.cpp`, `tests/kicad` | none | done 2026-12-30 |
| 99 | The groove width in the physical model | agent | `src/creepage.cpp`, `src/cli.cpp` | 98 | done 2026-12-30 |
| 100 | Creepage across a wall: the known limit | agent | `src/creepage.cpp`, `fuzz/fuzz_creepage.cpp` | none | done 2026-12-25 |
| 101 | Pin KiCad's reported slot cases | agent, CI | `tests/kicad`, `src/board.cpp`, `src/creepage_board.cpp`, `tools/parity_fuzz.py` | none | done 2026-12-25 |
| 102 | Creepage with copper graphics and text | agent, CI | `src/creepage_board.cpp`, `src/cli.cpp` | 10, 12, 15 | done 2026-12-31 |
| 103 | A creepage table for a design review | agent | `src/cli.cpp`, `src/report.cpp`, `README.md` | 15 | done 2026-12-31 |
| 104 | DRC exclusions from the project file | agent, CI | `src/project.cpp`, `src/report.cpp`, `tools/bench.py` | none | done 2026-12-29 |
| 105 | A report in KiCad's formats | agent, CI | `src/kicad_report.cpp`, `src/cli.cpp` | none | done 2026-12-25 |
| 106 | A SARIF report | agent, CI | `src/report.cpp`, `src/cli.cpp`, `tests/sarif` (new) | none | done 2026-12-25 |
| 107 | A baseline: only the new findings | agent | `src/cli.cpp`, `src/report.cpp` | none | done 2026-12-25 |
| 108 | The options and exit codes of `kicad-cli` | agent, CI | `src/cli.cpp`, `src/drc.cpp`, `src/report.cpp`, `README.md` | none | done 2026-12-25 |
| 109 | A C interface for callers in one process | agent | `include/hd/capi.h` (new), `src/capi.cpp` (new), `CMakeLists.txt` | 16 | not started |
| 110 | A `pre-commit` hook and a CI recipe | agent | `.pre-commit-hooks.yaml` (new), `docs/CI.md` (new) | 106, 108 | done 2026-12-25 |
| 111 | Release v0.2.0 | needs Lee | `.github/workflows/release.yml`, `tools/check_release_zip.py` (new) | 24, 50 | not started |
| 112 | Tests by transformation | agent | `tools/metamorphic.py`, `tests/python`, `tests/CMakeLists.txt`, `src/drc.cpp` | none | done 2026-12-25 |
| 113 | Code that no compared board runs | agent, CI | `.github/workflows/ci.yml`, `tools/compared_coverage.py` (new), `src/dru.cpp`, `src/rules.cpp`, `src/project.cpp`, `tests/kicad` | none | in progress |
| 114 | The same report on each platform | CI | `.github/workflows/ci.yml`, `tools/platform_reports.py` (new) | none | done 2026-12-25 |
| 115 | Boards in the formats of KiCad 6 to 9 | agent, CI | `tools/old_formats.py` (new), `.github/workflows` | none | done 2026-12-25 |
| 116 | A second corpus: open-hardware boards | agent, CI | `tools/corpus.json` (new), `tools/corpus.py` (new), `.github/workflows/corpus-weekly.yml` (new) | 24 | done 2026-12-25 |
| 117 | Reader fuzzing with structure | agent, CI | `fuzz/fuzz_board.cpp`, `.github/workflows/ci.yml` | none | done 2026-12-25 |
| 118 | Unit tests for the fixture scripts | agent | `tests/kicad`, `tests/python`, `.github/workflows/ci.yml` | none | done 2026-12-25 |
| 119 | MSVC warnings as errors | agent, CI | `CMakeLists.txt`, `.github/workflows/ci.yml` | none | done 2026-12-25 |
| 120 | A shrinker for real boards | agent | `tools/shrink_board.py` (new) | 116 | done 2026-12-25 |
| 121 | Overlapping cutouts in creepage | agent | `src/creepage_board.cpp`, `src/creepage.cpp` | 15 | in progress |
| 122 | Physical creepage speed near rounded edges and filled `Edge.Cuts` shapes | agent | `src/creepage_board.cpp`, `src/creepage.cpp` | 15 | in progress |
| 123 | Bare hole and circle inside axis-aligned rectangular pad | agent | `src/pad.cpp`, `src/core_shape.hpp`, `src/drc.cpp` | none | done 2026-12-25 |
| 124 | Findings before and after an edit | agent | `tools/edit_diff.py` (new), `tests/python/test_edit_diff.py` (new), `tests/CMakeLists.txt`, `docs/CI.md` | 107, 108 | done 2026-12-30 |
| 125 | KiCad's own DRC regression boards | agent, CI | `tools/kicad_qa.json` (new), `tools/corpus.py`, `tests/python/test_corpus.py`, `.github/workflows/corpus-weekly.yml` | 116 | done 2026-12-30 |
| 126 | Separate unplated floating-pad copper by face in physical creepage | agent | `src/drc.cpp`, `tests/test_drc_creepage.cpp` | 15 | done 2026-12-30 |
| 127 | Preserve material islands nested inside cutouts in creepage | agent, CI | `src/creepage_board.cpp`, `src/drc.cpp`, `tests/test_drc_creepage.cpp`, `tests/kicad` | 15 | done 2026-12-30 |
| 128 | Seeded defect check on a temporary copy of a private board | agent, CI | `tools/private_summary.py`, `.github/workflows/ci.yml`, `tests/python/test_tools.py` | 2 | in progress |
| 129 | Rule coverage audit, vacuous-rule gate and monotonic floor-rule decks | agent, CI | `src/dru.cpp`, `src/constraints.cpp`, `src/margins.cpp`, `src/drc.cpp`, `src/report.cpp`, `src/cli.cpp` | 4, 7, 32, 69, 104 | not started |
| 130 | Headless zone-fill freshness check (`--check-zone-freshness`) | agent, CI | `src/zone_freshness.cpp` (new), `src/drc.cpp`, `src/cli.cpp`, `src/report.cpp` | 7, 9, 18, 25, 79, 83 | not started |
| 131 | Finished-hole fit, SMT stencil paste, via-in-pad wicking and passive tombstoning (`--dfa`) | agent, CI | `include/hd/dfa.hpp` (new), `src/dfa.cpp` (new), `src/board.cpp`, `src/cli.cpp`, `src/report.cpp` | 10, 20, 58, 79, 81, 83, 84 | not started |
| 132 | Assembly variant, BOM, placement and test-fixture reuse checks (`--verify-assembly`) | agent | `include/hd/assembly_parity.hpp` (new), `src/assembly_parity.cpp` (new), `src/cli.cpp`, `fuzz/fuzz_assembly.cpp` (new) | 7, 13, 20, 59, 60, 66, 79, 86, 106 | not started |
| 133 | Exported Gerber X2 and Excellon drill verification against board netlist (`--verify-fab`) | agent, CI | `include/hd/fab_verify.hpp` (new), `src/fab_verify.cpp` (new), `src/gerber_reader.cpp` (new), `src/excellon_reader.cpp` (new), `src/cli.cpp`, `fuzz/fuzz_fab_verify.cpp` (new) | 25, 58, 60, 79, 84, 106 | not started |
| 134 | Net-tie bridge isolation, Kelvin sense taps and power-corridor necks (`--power-audit`) | agent, CI | `include/hd/power_audit.hpp` (new), `src/power_audit.cpp` (new), `src/connectivity.cpp`, `src/cli.cpp` | 7, 10, 18, 58, 79 | not started |
| 135 | Spatial queries, clearance-slack witnesses and read-only `probe` ops in `--serve`, `capi.h` and MCP | agent | `src/check_runner.cpp`, `include/hd/capi.h`, `src/capi.cpp`, `docs/PROTOCOL.md`, `tools/hyperdrc_mcp.py` (new) | 4, 16, 41, 109 | not started |
| 136 | Closest-point and 3D creepage witness SVGs and offline HTML review dossier | agent | `src/drc.cpp`, `src/report.cpp`, `src/creepage.cpp`, `tools/render_witness.py` (new), `docs/CI.md` | 15, 99, 103, 114, 124 | not started |
| 137 | Certified 3D air clearance and solid insulation (DTI) under manufacturing tolerances | agent, CI, needs Lee | `include/hd/insulation3d.hpp` (new), `src/insulation3d.cpp` (new), `src/step_mesh.cpp` (new), `src/board.cpp`, `fuzz/fuzz_insulation3d.cpp` (new) | 4, 14, 15, 61, 79, 84, 102, 121, 126, 127 | not started |
| 138 | Conductive anodic filament (CAF) weave-bias and partial-discharge field-crowding screening | agent | `include/hd/hv_reliability.hpp` (new), `src/hv_reliability.cpp` (new), `src/dru.cpp`, `fuzz/fuzz_hv_reliability.cpp` (new) | 4, 15, 28, 79, 80, 84, 137 | not started |
| 139 | 2.5D DC sheet-resistance, electrothermal ampacity, Kelvin error and single-via survival solver | agent | `include/hd/dc_drop.hpp` (new), `src/dc_drop.cpp` (new), `src/kelvin_sense.cpp` (new), `fuzz/fuzz_dc_drop.cpp` (new) | 7, 8, 9, 10, 18, 58, 60, 72, 79, 84, 91, 134 | not started |
| 140 | Reference-plane return-current continuity, stitching-via and decoupling loop-inductance checks | agent | `include/hd/return_path.hpp` (new), `src/return_path.cpp` (new), `src/decap_loop.cpp` (new), `fuzz/fuzz_return_path.cpp` (new) | 7, 8, 60, 66, 67, 72, 79, 84, 93 | not started |
| 141 | 2D quasi-static cross-section impedance, crosstalk window and dynamic phase-skew engine | agent | `include/hd/impedance.hpp` (new), `src/impedance.cpp` (new), `src/crosstalk.cpp` (new), `fuzz/fuzz_impedance.cpp` (new) | 4, 72, 74, 76, 77, 78, 79, 84, 140 | not started |
| 142 | Post-CAM package (IPC-2581C, ODB++, Gerber X2/X3) netlist and lifted net-tie equivalence | agent, CI | `include/hd/cam_verify.hpp` (new), `src/cam_ipc2581.cpp` (new), `src/cam_odb.cpp` (new), `src/cam_equiv.cpp` (new), `fuzz/fuzz_cam.cpp` (new) | 10, 54, 58, 60, 79, 83, 84, 131, 133, 134 | not started |
| 143 | Multi-board, connector and cable-harness electrical verification | agent | `include/hd/system_net.hpp` (new), `src/system_net.cpp` (new), `src/cli.cpp`, `fuzz/fuzz_system_net.cpp` (new) | 7, 60, 66, 67, 132 | not started |
| 144 | Declarative relational and worst-case tolerance rule engine (stratified Datalog and exact rational simplex) | agent | `include/hd/rel_rules.hpp` (new), `src/rel_rules.cpp` (new), `src/rational_simplex.cpp` (new), `rules/dfm_assembly.hdrc` (new), `fuzz/fuzz_rel_rules.cpp` (new) | 16, 20, 32, 60, 66, 67, 79, 84, 91, 92, 106, 129, 131 | not started |
| 145 | Proof-carrying physical DRC certificates (`.hdcert`) and independent small-kernel verifier | agent, CI | `include/hd/cert.hpp` (new), `src/cert.cpp` (new), `tools/hd_cert_check.cpp` (new), `schemas/hdcert.v1.json` (new) | 14, 15, 28, 79, 114, 136 | not started |
| 146 | Cross-EDA physical equivalence across KiCad, Altium, Allegro and CAM exports | agent, CI | `include/hd/eda_equiv.hpp` (new), `src/eda_equiv.cpp` (new), `src/cam_equiv.cpp` | 114, 142, 145 | not started |
| 147 | 3D multi-board, enclosure, heatsink, conformal-coating and potting safety solver | agent, CI, needs Lee | `include/hd/assembly3d.hpp` (new), `src/clearance3d.cpp` (new), `src/creepage3d.cpp` (new), `src/step_mesh.cpp` | 136, 137, 143, 145 | not started |
| 148 | Bounded-error 3D dielectric field and partial-discharge solver with optional GPU acceleration | agent | `include/hd/field3d.hpp` (new), `src/field3d.cpp` (new), `docs/BENCHMARKS.md` | 39, 138, 147 | not started |
| 149 | Correlated manufacturing tolerance-envelope DRC and deterministic yield bounds | agent, CI | `include/hd/fab_envelope.hpp` (new), `src/fab_envelope.cpp` (new), `schemas/fab_envelope.v1.json` (new), `src/margins.cpp`, `src/machining.cpp` | 114, 131, 137, 144, 145 | not started |
| 150 | Rigid-flex 3D fold kinematics, neutral-axis bend strain and swept-collision verification | agent, CI | `include/hd/rigid_flex.hpp` (new), `src/rigid_flex.cpp` (new), `src/fold_kinematics.cpp` (new), `fuzz/fuzz_rigid_flex.cpp` (new) | 13, 20, 54, 79, 84, 87, 137, 143 | not started |
| 151 | Multi-scale (1 pm) embedded-die, cavity, RDL and glass-core TGV substrate verification | agent, CI | `include/hd/substrate.hpp` (new), `src/substrate.cpp` (new), `src/tgv.cpp` (new), `src/hier_grid.cpp` (new), `include/hd/geometry.hpp` | 4, 33, 58, 79, 84, 91, 149 | not started |
| 152 | Multi-state SMT electrical safety, galvanic-isolation cut-sets and power-sequencing verification | agent, CI | `include/hd/electrical.hpp` (new), `src/smt_contracts.cpp` (new), `src/isolation_cut.cpp` (new), `schemas/electrical_contracts.v1.json` (new) | 60, 139, 140, 143, 144 | not started |
| 153 | Copy-on-write speculative transactions, lawful free-space oracle and verified fix certificates | agent | `include/hd/txn.hpp` (new), `src/txn.cpp` (new), `src/free_space.cpp` (new), `schemas/repair_policy.v1.json` (new), `include/hd/capi.h`, `src/capi.cpp` | 16, 41, 43, 44, 109, 135, 145 | not started |
| 154 | Machine-readable safety assurance dossier bundling certificates and evidence | agent, CI | `tools/dossier.py` (new), `schemas/dossier.v1.json` (new), `docs/CI.md` | 106, 136, 145, 146, 147, 149, 152, 153 | not started |
| 155 | Shared offline AI worker client, signed `.hrpack` loader and hardware backend selector | agent | `include/hd/ai_worker.hpp` (new), `src/ai_worker.cpp` (new), `src/ai_hrpack.cpp` (new), `src/cli.cpp`, `fuzz/fuzz_ai_proto.cpp` (new) | 106, 114 | not started |
| 156 | Board-first instant facts (`< 5 ms`) and contextual DRC violation explainer (`--explain`, plugin `?`) | agent | `include/hd/ai_explain.hpp` (new), `src/ai_explain.cpp` (new), `kicad_plugin/hyperdrc`, `src/cli.cpp` | 47, 105, 136, 155 | not started |
| 157 | Host-gated AI answer verifier and hash-chained per-claim provenance ledger | agent | `include/hd/ai_verify.hpp` (new), `src/ai_verify.cpp` (new), `src/ai_provenance.cpp` (new), `schemas/ai_provenance.v1.json` (new) | 106, 114, 155, 156 | not started |
| 158 | Grammar-constrained (GBNF) `.kicad_dru` rule author and debugger verified by HyperDRC | agent, CI | `include/hd/ai_dru_author.hpp` (new), `src/ai_dru_author.cpp` (new), `src/cli.cpp` | 69, 70, 129, 155, 157 | not started |
| 159 | Pure-C++ offline PDF datasheet extractor and BOM citation bridge for DRC | agent | `include/hd/pdf_datasheet.hpp` (new), `src/pdf_datasheet.cpp` (new), `src/bom_citations.cpp` (new), `fuzz/fuzz_pdf_datasheet.cpp` (new) | 59, 60, 66, 157 | not started |
| 160 | Debounced DRC Watch Mode badge and signed Hardware Design Review Pack exporter | agent | `include/hd/watch_review.hpp` (new), `src/watch_review.cpp` (new), `src/cli.cpp`, `docs/CI.md` | 16, 124, 136, 154, 157, 159 | not started |

Use one branch and pull request per group unless the order of work combines groups.

| Group | Items | Theme |
|---|---|---|
| A | 1, 2, 3 | Measurement and guardrails |
| B | 4, 5, 6 | Speed |
| C | 7, 8, 9 | Connectivity |
| D | 10, 11, 12 | Copper graphics and text |
| E | 13 | Courtyards |
| F | 14, 15 | Creepage |
| G | 16, 17 | Incremental checking and the plugin |
| H | 18, 19, 20 | Neck width, silkscreen, solder mask |
| I | 21 to 28, 123 | Parity upkeep |
| J | 29 to 39 | Speed, second round |
| K | 40 to 51 | The edit loop, second round |
| L | 52 to 63 | Board and item checks |
| M | 64 to 71 | The rule language |
| N | 72 to 78 | Length and differential pairs |
| O | 79 to 83 | Polygon sets |
| P | 84 to 86 | Item kinds of KiCad 9 and 10 |
| Q | 87 to 97 | KiCad 11 |
| R | 98 to 103, 121, 122, 126, 127 | Creepage, second round |
| S | 104 to 111, 124 | Reports and integration |
| T | 112 to 120, 125, 128 | Test depth |
| U | 129 to 136 | Short-term verification and tooling |
| V | 137 to 144 | Medium-term physical, electrical and manufacturing analysis |
| W | 145 to 154 | Longer-term frontier assurance, 3D assemblies and advanced substrates |
| X | 155 to 160 | Opt-in Local AI DRC companion |

### Order of work

The table records work on `main`. A pull request number has a `#` prefix. An item
number has no prefix. Use the batches below to integrate changes. Use the dependencies
in the table to decide when to close each item. You can prepare a change while a
dependency is open. Keep the item open until its dependencies and tests pass.

**After Batch 2.** Keep the checks from PRs #35, #47, #31 and #37. Check
the private comparison counts for 7 before closing 8 and 9 in order.
Item 13 is complete after `fuzz_courtyard` passed in CI on PRs #60 and #61.
Check the evidence for graphics (10).
The Car 3 dates cover the public KiCad 10.0.9 tests for 11, 56, 61 and 69 to 71.
The separate private board comparison for 10 stays open.

**Earlier results.** Items 6, 30 to 33 and 39 used the code from 4 or 5. Their
results stand while the measurements for 4 and 5 remain open. The results for
25 and 116 do not meet the nightly requirement of 24. The seed range for 28
differs from the range for 27. Keep these completion dates and verify each
open requirement separately.

1. **Batch 3, PR #58 (merged at `e53e08c`).** Combined #29, #41 and #43.
   Added rule fields, classes, area functions (66 to 68), wall paths, slots
   (100 and 101) and report formats, baselines and CI (104 to 108 and 110).
   PR #61 (`8eb73f2`) then closed items 84, 85 and 104.
2. **Batch 4, PR #60 (merged at `5f07aab`, supersedes #42).** Added the Group L
   checks (54, 55, 57 to 60 and 62), kept the disabled-layer filters from #57
   and checked all seven schematic types. Batch 5 completes item 54.
   Item 63 stays open for scaled geometry after 88.
3. **Batch 5, PR #68.** This change covers legacy `Edge.Cuts` arcs (54),
   groove widths (98 and 99), unplated pads (126) and nested boards (127).
   It extends physical coverage for 113. Items 121 and 122 still depend on 15.
   It supersedes PRs #52 and #66 and items 98 and 99 of PR #34.
   Keep PR #34 open until Car 5 adds the CSV report (103).
4. **Batch 6, PR #40 then #51, with #45.** Check 16 after 4 to 6 and 9. Test
   the protocol (41) before the plugin (17). Check reach (42), connectivity (43),
   refills (45), the edit benchmark (51) and the C interface (109). Test the plugin
   changes for 46 to 49. Keep PR #54 (44) separate.
5. **Batch 7, PR #71.** Car 2 includes the width, zone intersection and copper
   sliver checks (18 and 80) and the curve converter (83). Compare reports after
   edits and run Callgrind on the combined code. Item 20 uses this converter for
   the solder mask openings.
6. **Batch 8, PR #39.** Prepare the Plugin and Content Manager (PCM) package and
   release candidate (50 and 111). Test all four binaries. Preparation alone
   does not complete either item.

**At each merge**

- Base the next change on the accepted `main`. Keep the earlier fixes, fixtures and
  saved seeds. Check the result of each job on the new commit. Do not count a skipped
  job as a pass. Retire a source pull request only after its replacement merges.
- For each new type, update `tools/bench.py`, the fixture, the generator and the
  scope map together. Regenerate the roadmap and the graph from their tables.
- Measure item 113 on each combined tree. For Batches 3 to 6, use the accepted
  `tools/compared_coverage.json` from the preceding batch. Add fixtures for lines
  that the boards miss. Use `--update` only after a verified run. An increase needs
  `--cause` and evidence that no compared board can reach the lines.
- Require zero missed findings, zero extra findings and zero severity differences
  in scope. Check the instruction budgets, coverage and deterministic reports again.

**Follow-on changes**

1. After Batch 4, test old `Edge.Cuts` arcs with item 54. Keep the contact tests
   from Batch 5. Replay the arc and polygon ties. Check seed 4975 with the
   disabled-layer fixes. Close 26 after 24, then 27 after 26.
2. After 10, test both builds for 11. Check the resolved font, shaping and glyph
   geometry against KiCad. Keep incomplete checks visible in both builds.
3. Integrate the text and rule changes (Batch 6b) once. Combine 12, 56 and 61
   with the existing tests for 64 and 69. Check `fromTo()` against 72 to 74.
   Test 70 after 69, and 71 after 10 and 11. Test 19 and 20 after 12, then 81
   and 82. Check that 20 uses the same converter as 18 and 80. Test the reader
   for KiCad 11.0.0-rc1 (87) separately from the second CI baseline.
4. Use the existing engine of 15 to prepare the graphics and text cases for 102
   after 10 and 12. Test both models. Check the physical paths against the
   references. Record time and peak memory. Close 15 after 4 and this proof.
   Then close 102, 121 and 122 as their tests pass.
5. Test the CSV report (103) after 15. Test the cache (44, PR #54) after 15, 16,
   43 and 45. Compare fresh and cached reports after each edit. Check the one-track
   edit time in `mps-board` before you close 44.
6. The Backplane follow-ups can run independently of each other. Compare saved
   revisions (124) with the CLI of items 107 and 108. Run the KiCad regression
   boards (125) beside the weekly corpus of item 116. Neither blocks Batches 5 to 8.
7. The private seeded-defect check (128) runs independently of Batches 5 to 8.
   Publish only privacy-safe counts and remove temporary board copies after each run.
8. **Post-v0.2.0 horizons (Groups U, V, W and X, items 129 to 160).** Start Group U
   (short-term, 129 to 136) after its core dependencies land on `main`. Group V
   (medium-term, 137 to 144) builds on Group U and the KiCad 10/11 engines; item 137
   needs Lee's decision on 3D air clearance first. Group W (longer-term, 145 to 154)
   adds proof-carrying certificates, cross-EDA equivalence, 3D assembly safety,
   correlated tolerance envelopes, rigid-flex kinematics, 1 pm advanced substrates,
   formal SMT electrical safety, speculative free-space transactions and the unified
   safety assurance dossier (154). Group X (opt-in Local AI DRC companion, 155 to 160)
   runs out-of-process on HyperRoute's shared local worker and `.hrpack` bundles,
   starting with item 155 (ready now) and keeping all deterministic verdicts untouched.

**Lee's actions and external requirements**

- Record the measurements for 4 and 5. Repeat the thread sweep (34) on Lee's idle
  hardware with the item 6 reader. Check each stage above the limit in item 34.
- For 24, verify the saved failures from issue #22. Require three consecutive
  successful scheduled nightly runs. A pull request run does not count.
- On Lee's machine, test unsaved edits, IPC, markers and background checks in the
  live editor (17 and 46 to 49). Verify 47 before you accept the PCM package (50).
- Rebuild the candidate on the selected commit. Check the archive on each platform.
  Lee submits the PCM package. After 24 and 50, Lee can push the `v0.2.0` tag on
  a commit with a successful CI run. Close 111 when the workflow publishes the release.
- Keep KiCad 10.0.9 as the baseline. Wait for the final KiCad 11.0.0 release and
  its packages before 88 to 97. Add the second CI job (88) after 87 and 25.
  Verify the type names (89). Test 90 to 96 against the two versions. Complete
  63 before 95. Compare both Clipper2 versions for 97 with the tests of 18, 20 and 80.

### Dependency graph

An arrow goes from an item to an item that depends on it. A frame holds one group.

| Colour | State | Meaning |
|---|---|---|
| Green | done | The status is `done YYYY-MM-DD`. |
| Amber | in progress | The status is `in progress`. |
| Blue | ready | Not started, and each item that it depends on is done. |
| Grey | waiting | Not started, and an item that it depends on is not done. |

`tools/plan_graph.py` makes the graph from the two tables above. Do not edit the graph. Change
the tables, then run `python3 tools/plan_graph.py --write`.

<!-- plan-graph:begin (made by tools/plan_graph.py --write; do not edit) -->

160 items: 87 done, 16 in progress, 3 ready, 54 waiting. In progress: 4, 5, 7, 8, 9, 10, 15, 24, 26, 27, 34, 63, 113, 121, 122, 128. Ready now: 88, 133, 155.

```mermaid
flowchart LR
  classDef done fill:#d3efdd,stroke:#18794a,color:#10301f
  classDef busy fill:#fbe7b5,stroke:#9a6200,color:#3a2700
  classDef ready fill:#d6e4ff,stroke:#2459c9,color:#0f2350
  classDef waiting fill:#eceff2,stroke:#8a94a0,color:#2b333d
  subgraph gA ["A: Measurement and guardrails"]
    i1["1 Scope ledger, stage timings, loop timing"]:::done
    i2["2 Pin what is only verified by hand; honest..."]:::done
    i3["3 Randomised parity against KiCad"]:::done
  end
  subgraph gB ["B: Speed"]
    i4["4 Per-item broad-phase margin, flat constraint..."]:::busy
    i5["5 Reader: one pass, wide scanning"]:::busy
    i6["6 Reader: build less"]:::done
  end
  subgraph gC ["C: Connectivity"]
    i7["7 Zone islands in connectivity; dangling tracks..."]:::busy
    i8["8 Unconnected items"]:::busy
    i9["9 Isolated copper, starved thermals"]:::busy
  end
  subgraph gD ["D: Copper graphics and text"]
    i10["10 Copper graphics"]:::busy
    i11["11 Text items: sizes and mirroring"]:::done
    i12["12 Copper text geometry"]:::done
  end
  subgraph gE ["E: Courtyards"]
    i13["13 Courtyard checks"]:::done
  end
  subgraph gF ["F: Creepage"]
    i14["14 Creepage engine"]:::done
    i15["15 Creepage as a check"]:::busy
  end
  subgraph gG ["G: Incremental checking and the plugin"]
    i16["16 Incremental re-check"]:::waiting
    i17["17 Plugin on the serve mode; IPC spike"]:::waiting
  end
  subgraph gH ["H: Neck width, silkscreen, solder mask"]
    i18["18 Connection width, intersecting zones"]:::done
    i19["19 Silkscreen"]:::done
    i20["20 Solder mask bridges"]:::done
  end
  subgraph gI ["I: Parity upkeep"]
    i21["21 Nightly parity: the creepage differences"]:::done
    i22["22 Nightly parity: the extra hole_to_hole..."]:::done
    i23["23 Nightly parity: the five single seeds"]:::done
    i24["24 Failed seeds become a permanent list"]:::busy
    i25["25 Move the baseline to KiCad 10.0.9"]:::done
    i26["26 KiCad's integer ties: arc tracks and curved..."]:::busy
    i27["27 KiCad's integer ties: turned polygons"]:::busy
    i28["28 KiCad's integer ties: hole to hole, and..."]:::done
    i123["123 Bare hole and circle inside axis-aligned..."]:::done
  end
  subgraph gJ ["J: Speed, second round"]
    i29["29 A benchmark record for each commit, and a gate"]:::done
    i30["30 Reader: a bit-mask index of the structure"]:::done
    i31["31 Reader: numbers as integers"]:::done
    i32["32 Rule conditions: compile one time"]:::done
    i33["33 Narrow phase: tests in batches"]:::done
    i34["34 Thread scaling on Lee's machines"]:::busy
    i35["35 Peak memory: measured and limited"]:::done
    i36["36 Release builds: link-time and profile-guided..."]:::done
    i37["37 Large reports in limited memory"]:::done
    i38["38 Select the checks; read only what they use"]:::done
    i39["39 GPU broad phase: go or no-go"]:::done
  end
  subgraph gK ["K: The edit loop, second round"]
    i40["40 Read a board from standard input"]:::done
    i41["41 The serve protocol: a specification and..."]:::waiting
    i42["42 Each check declares its reach"]:::waiting
    i43["43 Incremental connectivity"]:::waiting
    i44["44 Incremental creepage"]:::waiting
    i45["45 A zone refill as an edit"]:::waiting
    i46["46 The live board through the IPC API, with no..."]:::waiting
    i47["47 The plugin as an IPC plugin"]:::waiting
    i48["48 Findings as markers in the editor"]:::waiting
    i49["49 Checks in the background"]:::waiting
    i50["50 A PCM package with the binaries"]:::waiting
    i51["51 A benchmark of the edit loop"]:::waiting
  end
  subgraph gL ["L: Board and item checks"]
    i52["52 A scope map of all KiCad finding types"]:::done
    i53["53 track_angle and track_segment_length"]:::done
    i54["54 invalid_outline and text_on_edge_cuts"]:::done
    i55["55 item_on_disabled_layer"]:::done
    i56["56 unresolved_variable, generic_warning and..."]:::done
    i57["57 assertion_failure"]:::done
    i58["58 padstack, padstack_invalid and..."]:::done
    i59["59 footprint and footprint_type_mismatch"]:::done
    i60["60 Schematic parity from a netlist"]:::done
    i61["61 physical_clearance and physical_hole_clearance"]:::done
    i62["62 The microvia sizes of a net class"]:::done
    i63["63 Scaled footprints"]:::busy
  end
  subgraph gM ["M: The rule language"]
    i64["64 fromTo()"]:::done
    i65["65 memberOfGroup(), memberOfSheet() and..."]:::done
    i66["66 getField() and footprint fields"]:::done
    i67["67 Component classes"]:::done
    i68["68 The 'A' and 'B' forms, and the old function..."]:::done
    i69["69 Each property of the rule language"]:::done
    i70["70 Rule files: compare what KiCad accepts"]:::done
    i71["71 disallow for text and graphics"]:::done
  end
  subgraph gN ["N: Length and differential pairs"]
    i72["72 The length of a net as KiCad measures it"]:::done
    i73["73 length_out_of_range"]:::done
    i74["74 skew_out_of_range"]:::done
    i75["75 too_many_vias"]:::done
    i76["76 Differential pairs and..."]:::done
    i77["77 diff_pair_uncoupled_length_too_long"]:::done
    i78["78 Tuning profiles"]:::done
  end
  subgraph gO ["O: Polygon sets"]
    i79["79 A polygon union: the options, measured"]:::done
    i80["80 copper_sliver"]:::done
    i81["81 Solder mask constraints in rules"]:::done
    i82["82 silk_clearance in rules"]:::done
    i83["83 Curves as polygons, as KiCad makes them"]:::done
  end
  subgraph gP ["P: Item kinds of KiCad 9 and 10"]
    i84["84 Backdrills and post-machined layers"]:::done
    i85["85 track_not_centered_on_via"]:::done
    i86["86 Item kinds that are not read give a note"]:::done
  end
  subgraph gQ ["Q: KiCad 11"]
    i87["87 Read the boards that KiCad 11 writes"]:::done
    i88["88 A second baseline in CI: KiCad 11"]:::ready
    i89["89 The finding type names of KiCad 11"]:::waiting
    i90["90 copper_outside_board and hole_aspect_ratio"]:::waiting
    i91["91 Microvia stacks"]:::waiting
    i92["92 Via stitching, thieving zones and guard zones"]:::waiting
    i93["93 Net chains"]:::waiting
    i94["94 customProperty(), hasCustomProperty() and..."]:::waiting
    i95["95 footprint_scaled_with_pads"]:::waiting
    i96["96 The tools without the SWIG module"]:::waiting
    i97["97 Clipper2 3.0.0 for the KiCad 11 baseline"]:::waiting
  end
  subgraph gR ["R: Creepage, second round"]
    i98["98 The minimum groove width in KiCad's model"]:::done
    i99["99 The groove width in the physical model"]:::done
    i100["100 Creepage across a wall: the known limit"]:::done
    i101["101 Pin KiCad's reported slot cases"]:::done
    i102["102 Creepage with copper graphics and text"]:::done
    i103["103 A creepage table for a design review"]:::done
    i121["121 Overlapping cutouts in creepage"]:::busy
    i122["122 Physical creepage speed near rounded edges..."]:::busy
    i126["126 Separate unplated floating-pad copper by face..."]:::done
    i127["127 Preserve material islands nested inside..."]:::done
  end
  subgraph gS ["S: Reports and integration"]
    i104["104 DRC exclusions from the project file"]:::done
    i105["105 A report in KiCad's formats"]:::done
    i106["106 A SARIF report"]:::done
    i107["107 A baseline: only the new findings"]:::done
    i108["108 The options and exit codes of kicad-cli"]:::done
    i109["109 A C interface for callers in one process"]:::waiting
    i110["110 A pre-commit hook and a CI recipe"]:::done
    i111["111 Release v0.2.0"]:::waiting
    i124["124 Findings before and after an edit"]:::done
  end
  subgraph gT ["T: Test depth"]
    i112["112 Tests by transformation"]:::done
    i113["113 Code that no compared board runs"]:::busy
    i114["114 The same report on each platform"]:::done
    i115["115 Boards in the formats of KiCad 6 to 9"]:::done
    i116["116 A second corpus: open-hardware boards"]:::done
    i117["117 Reader fuzzing with structure"]:::done
    i118["118 Unit tests for the fixture scripts"]:::done
    i119["119 MSVC warnings as errors"]:::done
    i120["120 A shrinker for real boards"]:::done
    i125["125 KiCad's own DRC regression boards"]:::done
    i128["128 Seeded defect check on a temporary copy of a..."]:::busy
  end
  subgraph gU ["U: Short-term verification and tooling"]
    i129["129 Rule coverage audit, vacuous-rule gate and..."]:::waiting
    i130["130 Headless zone-fill freshness check..."]:::waiting
    i131["131 Finished-hole fit, SMT stencil paste..."]:::waiting
    i132["132 Assembly variant, BOM, placement and..."]:::waiting
    i133["133 Exported Gerber X2 and Excellon drill..."]:::ready
    i134["134 Net-tie bridge isolation, Kelvin sense taps..."]:::waiting
    i135["135 Spatial queries, clearance-slack witnesses..."]:::waiting
    i136["136 Closest-point and 3D creepage witness SVGs..."]:::waiting
  end
  subgraph gV ["V: Medium-term physical, electrical and manufacturing analysis"]
    i137["137 Certified 3D air clearance and solid..."]:::waiting
    i138["138 Conductive anodic filament (CAF) weave-bias..."]:::waiting
    i139["139 2.5D DC sheet-resistance, electrothermal..."]:::waiting
    i140["140 Reference-plane return-current continuity..."]:::waiting
    i141["141 2D quasi-static cross-section impedance..."]:::waiting
    i142["142 Post-CAM package (IPC-2581C, ODB++, Gerber..."]:::waiting
    i143["143 Multi-board, connector and cable-harness..."]:::waiting
    i144["144 Declarative relational and worst-case..."]:::waiting
  end
  subgraph gW ["W: Longer-term frontier assurance, 3D assemblies and advanced substrates"]
    i145["145 Proof-carrying physical DRC certificates..."]:::waiting
    i146["146 Cross-EDA physical equivalence across KiCad..."]:::waiting
    i147["147 3D multi-board, enclosure, heatsink..."]:::waiting
    i148["148 Bounded-error 3D dielectric field and..."]:::waiting
    i149["149 Correlated manufacturing tolerance-envelope..."]:::waiting
    i150["150 Rigid-flex 3D fold kinematics, neutral-axis..."]:::waiting
    i151["151 Multi-scale (1 pm) embedded-die, cavity, RDL..."]:::waiting
    i152["152 Multi-state SMT electrical safety..."]:::waiting
    i153["153 Copy-on-write speculative transactions..."]:::waiting
    i154["154 Machine-readable safety assurance dossier..."]:::waiting
  end
  subgraph gX ["X: Opt-in Local AI DRC companion"]
    i155["155 Shared offline AI worker client, signed..."]:::ready
    i156["156 Board-first instant facts (< 5 ms) and..."]:::waiting
    i157["157 Host-gated AI answer verifier and..."]:::waiting
    i158["158 Grammar-constrained (GBNF) .kicad_dru rule..."]:::waiting
    i159["159 Pure-C++ offline PDF datasheet extractor and..."]:::waiting
    i160["160 Debounced DRC Watch Mode badge and signed..."]:::waiting
  end
  i1 --> i2
  i2 --> i3
  i1 --> i4
  i1 --> i5
  i5 --> i6
  i7 --> i8
  i8 --> i9
  i10 --> i11
  i79 --> i11
  i11 --> i12
  i4 --> i15
  i14 --> i15
  i4 --> i16
  i5 --> i16
  i6 --> i16
  i9 --> i16
  i1 --> i17
  i16 --> i17
  i41 --> i17
  i79 --> i18
  i12 --> i19
  i12 --> i20
  i79 --> i20
  i21 --> i24
  i22 --> i24
  i23 --> i24
  i24 --> i25
  i24 --> i26
  i26 --> i27
  i22 --> i28
  i27 --> i28
  i5 --> i30
  i5 --> i31
  i4 --> i32
  i4 --> i33
  i5 --> i34
  i6 --> i34
  i6 --> i35
  i29 --> i36
  i4 --> i39
  i33 --> i39
  i16 --> i41
  i16 --> i42
  i8 --> i43
  i16 --> i43
  i15 --> i44
  i16 --> i44
  i43 --> i44
  i45 --> i44
  i16 --> i45
  i17 --> i46
  i40 --> i46
  i46 --> i47
  i47 --> i48
  i16 --> i49
  i47 --> i49
  i47 --> i50
  i16 --> i51
  i11 --> i56
  i58 --> i59
  i10 --> i61
  i88 --> i63
  i8 --> i64
  i10 --> i69
  i11 --> i69
  i69 --> i70
  i10 --> i71
  i11 --> i71
  i8 --> i72
  i72 --> i73
  i73 --> i74
  i76 --> i74
  i8 --> i75
  i8 --> i76
  i72 --> i77
  i76 --> i77
  i72 --> i78
  i79 --> i80
  i20 --> i81
  i19 --> i82
  i20 --> i82
  i18 --> i83
  i20 --> i83
  i79 --> i83
  i80 --> i83
  i86 --> i87
  i25 --> i88
  i87 --> i88
  i52 --> i89
  i88 --> i89
  i88 --> i90
  i88 --> i91
  i87 --> i92
  i88 --> i92
  i72 --> i93
  i88 --> i93
  i69 --> i94
  i88 --> i94
  i63 --> i95
  i88 --> i95
  i88 --> i96
  i18 --> i97
  i20 --> i97
  i79 --> i97
  i80 --> i97
  i88 --> i97
  i98 --> i99
  i10 --> i102
  i12 --> i102
  i15 --> i102
  i15 --> i103
  i16 --> i109
  i106 --> i110
  i108 --> i110
  i24 --> i111
  i50 --> i111
  i24 --> i116
  i116 --> i120
  i15 --> i121
  i15 --> i122
  i107 --> i124
  i108 --> i124
  i116 --> i125
  i15 --> i126
  i15 --> i127
  i2 --> i128
  i4 --> i129
  i7 --> i129
  i32 --> i129
  i69 --> i129
  i104 --> i129
  i7 --> i130
  i9 --> i130
  i18 --> i130
  i25 --> i130
  i79 --> i130
  i83 --> i130
  i10 --> i131
  i20 --> i131
  i58 --> i131
  i79 --> i131
  i81 --> i131
  i83 --> i131
  i84 --> i131
  i7 --> i132
  i13 --> i132
  i20 --> i132
  i59 --> i132
  i60 --> i132
  i66 --> i132
  i79 --> i132
  i86 --> i132
  i106 --> i132
  i25 --> i133
  i58 --> i133
  i60 --> i133
  i79 --> i133
  i84 --> i133
  i106 --> i133
  i7 --> i134
  i10 --> i134
  i18 --> i134
  i58 --> i134
  i79 --> i134
  i4 --> i135
  i16 --> i135
  i41 --> i135
  i109 --> i135
  i15 --> i136
  i99 --> i136
  i103 --> i136
  i114 --> i136
  i124 --> i136
  i4 --> i137
  i14 --> i137
  i15 --> i137
  i61 --> i137
  i79 --> i137
  i84 --> i137
  i102 --> i137
  i121 --> i137
  i126 --> i137
  i127 --> i137
  i4 --> i138
  i15 --> i138
  i28 --> i138
  i79 --> i138
  i80 --> i138
  i84 --> i138
  i137 --> i138
  i7 --> i139
  i8 --> i139
  i9 --> i139
  i10 --> i139
  i18 --> i139
  i58 --> i139
  i60 --> i139
  i72 --> i139
  i79 --> i139
  i84 --> i139
  i91 --> i139
  i134 --> i139
  i7 --> i140
  i8 --> i140
  i60 --> i140
  i66 --> i140
  i67 --> i140
  i72 --> i140
  i79 --> i140
  i84 --> i140
  i93 --> i140
  i4 --> i141
  i72 --> i141
  i74 --> i141
  i76 --> i141
  i77 --> i141
  i78 --> i141
  i79 --> i141
  i84 --> i141
  i140 --> i141
  i10 --> i142
  i54 --> i142
  i58 --> i142
  i60 --> i142
  i79 --> i142
  i83 --> i142
  i84 --> i142
  i131 --> i142
  i133 --> i142
  i134 --> i142
  i7 --> i143
  i60 --> i143
  i66 --> i143
  i67 --> i143
  i132 --> i143
  i16 --> i144
  i20 --> i144
  i32 --> i144
  i60 --> i144
  i66 --> i144
  i67 --> i144
  i79 --> i144
  i84 --> i144
  i91 --> i144
  i92 --> i144
  i106 --> i144
  i129 --> i144
  i131 --> i144
  i14 --> i145
  i15 --> i145
  i28 --> i145
  i79 --> i145
  i114 --> i145
  i136 --> i145
  i114 --> i146
  i142 --> i146
  i145 --> i146
  i136 --> i147
  i137 --> i147
  i143 --> i147
  i145 --> i147
  i39 --> i148
  i138 --> i148
  i147 --> i148
  i114 --> i149
  i131 --> i149
  i137 --> i149
  i144 --> i149
  i145 --> i149
  i13 --> i150
  i20 --> i150
  i54 --> i150
  i79 --> i150
  i84 --> i150
  i87 --> i150
  i137 --> i150
  i143 --> i150
  i4 --> i151
  i33 --> i151
  i58 --> i151
  i79 --> i151
  i84 --> i151
  i91 --> i151
  i149 --> i151
  i60 --> i152
  i139 --> i152
  i140 --> i152
  i143 --> i152
  i144 --> i152
  i16 --> i153
  i41 --> i153
  i43 --> i153
  i44 --> i153
  i109 --> i153
  i135 --> i153
  i145 --> i153
  i106 --> i154
  i136 --> i154
  i145 --> i154
  i146 --> i154
  i147 --> i154
  i149 --> i154
  i152 --> i154
  i153 --> i154
  i106 --> i155
  i114 --> i155
  i47 --> i156
  i105 --> i156
  i136 --> i156
  i155 --> i156
  i106 --> i157
  i114 --> i157
  i155 --> i157
  i156 --> i157
  i69 --> i158
  i70 --> i158
  i129 --> i158
  i155 --> i158
  i157 --> i158
  i59 --> i159
  i60 --> i159
  i66 --> i159
  i157 --> i159
  i16 --> i160
  i124 --> i160
  i136 --> i160
  i154 --> i160
  i157 --> i160
  i159 --> i160
```

<!-- plan-graph:end -->

Every item is also bound by the gates in [AGENTS.md](../AGENTS.md): the parity gate in the
widened scope, fail closed, byte-identical output for any thread count, coverage, and the
Markdown files brought up to date. The sections below do not repeat them. Where they say
reports are *byte-identical*, that is with the fields describing the run itself taken out
(`seconds`, `threads`, and item 1's `timing`).

## 5. Item details

### Group A: measurement and guardrails

#### 1. Scope ledger, stage timings, loop timing (done 2026-11-18)

**Why:** the table in 1.1 was computed by hand from a CI artifact; it should be produced on
every run. Items 4 to 6 need per-stage numbers, and item 17 needs to know what a save costs.

**Do:**
- `tools/bench.py`: per board, count KiCad findings that are outside `TYPES` or name an item
  outside `checked_uuids`, by type and severity, and `unconnected_items`. Into the bench JSON
  (`ledger`) and a table "What KiCad finds that HyperDRC doesn't check" in `BENCHMARKS.md`,
  seeded with the table in 1.1.
- `hyperdrc --timing`: stage times in the JSON report under `timing` (map file, scan, parse,
  build board, read fills, connectivity, area classes, build shapes, broad phase, narrow
  phase, zones, single-item checks, keepouts, sort, write). `-v` prints them. `bench.py`
  carries them into its JSON.
- A script in `tools/` that times `pcbnew.LoadBoard` and `SaveBoard` on the demo boards with
  KiCad's Python module (already used by `tests/kicad/check_pads.py`), run in `kicad-compare`.

**Tests:** Python unit tests for the ledger on canned reports; a CLI test that the `timing`
keys exist and sum to within 10% of `seconds`; unit tests of the timing script with a fake
`pcbnew`.

**Done when:** the ledger and timings are in the `kicad-compare` artifact for all 24 boards,
and save and load times for Jetson and vme-wren are recorded in `BENCHMARKS.md`.

**Done (2026-11-18, pull request #8):** the ledger in `bench.py`, `--timing` and `-v` stage
times (plus a `read_rules` stage the list above lacked, so the stages add up to the run;
`total` is the run's wall time, and the check stages add up to `seconds`), and
`tools/kicad_io_timing.py` in `kicad-compare`. Run 44312242400 has the ledger and timings for
all 24 boards; KiCad's load and save times for Jetson and vme-wren are in `BENCHMARKS.md`.

#### 2. Pin what is only verified by hand; honest gates (done 2026-11-18)

**Why:** sections 1.3, 1.4 and 1.5. Parity claims with no fixture can be broken by a later
"fix" unnoticed, and several gates can pass without having checked anything.

**Do:**
- Fixtures in `tests/kicad` (written by `make_boards.py`, KiCad's answers in `expect.json`):
  - `via_types`: micro, blind and buried vias: diameter, drill, annular ring, hole to hole,
    two microvias. The minimums are applied (`constraints.cpp`, `drc.cpp`) and unit-tested but
    have no KiCad-checked board. Confirm in 10.0.8 whether the board-level "allow microvias /
    blind and buried vias" settings still exist; apply them if so.
  - `codex_pins`: a front footprint with a B.CrtYd rectangle inside a B.Cu footprint keepout
    (KiCad: no finding); a B.Cu-only annular rule on a plain through-hole pad (KiCad: no
    finding) and the same rule on F.Cu (one finding).
  - `cw_arcs`: clockwise and counter-clockwise arcs in a custom pad, a zone outline, a
    courtyard and a footprint polygon, each with a track in the hollow that must not be
    flagged.
- Reply on the three open threads of pull request #3 with links to the fixtures and resolve
  them.
- `mps-board`: split into a `mps-token` job that outputs whether the secret exists and an
  `mps-board` job with `if:` on it, so a missing token shows as *skipped*. A token that is set
  but rejected (expired) must fail the job and the run: `continue-on-error` may cover the
  comparison step only, not the checkout of the board. Correct `README.md`: the MPS board is compared in CI and reported, not gating.
- Fixture drift: a CI step that runs `make_boards.py` and fails if `git status --porcelain`
  is not empty.
- KiCad version: `tests/kicad/expect.json` records the KiCad version its answers came from;
  `check_kicad.py` compares it with `kicad-cli version` and fails with both versions named.
- `release.yml`: before building, query the `ci` workflow's runs for the tagged commit and
  stop unless one completed with success; run the Python tests too.

**Tests:** unit tests for the version comparison and its message (in `tools/` or testable
from `tests/python`); the three fixtures in `expect.json` with a `why` each.

**Done when:** all three fixtures match KiCad in `kicad-compare`; the three threads are
resolved; the `mps-board` job shows *skipped* on a fork or with the secret removed and runs
with it; the drift and version steps are in the workflow and green.

**Done (2026-11-18, pull request #9):** in KiCad 10.0.8 the board-level "allow microvias /
blind and buried vias" settings are read from old files and ignored (`T_uvias_allowed`,
`T_blind_buried_vias_allowed` in the parser; no setting in `board_design_settings.cpp`), so
there was nothing to apply. `via_types`, `codex_pins` and `cw_arcs` match KiCad in
`kicad-compare` (run 44362242046: 16 findings both, none missed or extra); `cw_arcs` flags
all six area hollows when built from before #5 and none now (the custom pad's merged polygon
cancels the doubled chord, so it pins KiCad's answer without showing that bug). Pull request
#3's three threads are answered with links and resolved. `mps-board` ran with the secret and
showed *skipped* without it (run 44365675181, a throwaway branch whose `mps-token` read an
unset secret). The version step (`tools/kicad_version.py`) and the drift step are green; the
drift step first showed that KiCad gives footprint properties new random uuids on every save,
so `make_boards.py` now renumbers those. The release gate is `tools/release_gate.py`. Not
modelled, found while reading KiCad: a netclass's microvia diameter replaces the board's
microvia minimum for microvias of that class (`drc_engine.cpp`); `via_types` sets them equal.

#### 3. Randomised parity against KiCad (done 2026-11-19)

**Why:** the gate only proves what the fixtures contain (1.4).

**Do:**
- `tools/parity_fuzz.py`: from a seed, generate a small valid board (2 to 6 layers; tracks,
  arcs both ways, all via types, every pad shape and rotation, custom pads with arcs, zones
  with fills taken from `kicad-cli`'s refill if 10.0.8 has it, otherwise zones left out;
  keepouts; a rule file drawn from the supported grammar). Run both checkers and compare with
  `bench.compare`.
- Place geometry near thresholds on purpose: gaps at the rule ± 0.4 µm and ± 0.6 µm (the
  epsilon is 0.5 µm), tangent, coincident, zero length.
- A shrinker: on a mismatch, delete items while the mismatch persists, and write the minimal
  board and seed to an artifact.
- CI: 200 fixed seeds on every pull request inside `kicad-compare` (time-boxed to about 3
  minutes); a scheduled nightly workflow with 5,000 seeds that opens an issue on a mismatch,
  one open issue at a time, updated and not duplicated.
- Every mismatch found becomes a fixture and a fix, or a documented KiCad nondeterminism on
  an ignore list with its reason.

**Tests:** the generator is deterministic per seed; the shrinker reduces a planted mismatch
to at most 3 items; the issue step is tested against a fake API (opens one, then updates it).

**Done when:** both jobs are in place and the first 5,000-seed run is triaged to zero
unexplained mismatches. Expect this item to produce bug-fix work of unknown size; that is its
purpose.

**Done (2026-11-19, pull requests #13 and #14):** `tools/parity_fuzz.py`, the 200-seed step in
`kicad-compare`, the `parity-nightly` workflow (also on pull requests that change the fuzzer)
and its issue step (`tests/python/test_parity_fuzz.py`). The first runs, against KiCad 10.0.8,
found seven ways HyperDRC differed from KiCad, each read in KiCad's source at the tag,
confirmed with `kicad-cli`, fixed, and pinned by `tests/kicad/touching`, `fuzz_found` and
`no_hole_to_hole` (and `tests/test_kicad_ties.cpp`): touching copper of other nets is a short
whichever side has no net (a unit test had pinned the opposite); at a required distance of 0
exact touching collides only for shapes KiCad measures from their outline; a gap under 1 nm is
a short; with no hole to hole rule above 0 KiCad skips the hole to hole test, co-located holes
included; a cluster without pads takes its first item's net, not the most common; edge rules
apply on no layer and the outline has net 0 in conditions; a turned pad's annular ring is
measured between rounded turned points. One KiCad nondeterminism is documented in
`tools/parity_fuzz_ignore.json`: KiCad picks a pad-less cluster's net by heap address, so its
answer changes with the board's folder name; the fuzzer reruns KiCad from other folders before
failing a seed. In CI (run 44424503460 on #14): the 13 demos, 17 fixtures and both MPS
snapshots match exactly, and 200 of 200 seeds pass in 52 s. The first 5,000-seed run (run
44424503526, seeds 103,875,000 to 103,879,999, 998 s): 4,998 ok, 2 set aside as KiCad
nondeterminism, none unexplained. Locally, seeds 0 to 4999 matched 53,352 findings across 12
types. PRs #13 and #12 were merged while Actions could not start (2026-11-18, 23:29 to 23:50,
billing); #14 repairs the KiCad pin they left mismatched.

**Ties on turned geometry and free pads (2026-11-19, after a review).**
- *Ties.* Turned points are rounded to whole nm as KiCad's `RotatePoint` rounds them
  (`rotate_board`). Between straight shapes, a tie within a nanometre is decided with KiCad
  10.0.8's own `SEG` and circle collisions (`src/kicad_int.cpp`, read at the tag). Straight
  shapes are tracks, vias, round and oval pads, and holes. The port takes in:
  - the nearest point rounded through `rescale`, exactly, with no 128-bit type needed;
  - the point form of `SquaredDistance`, which goes through a double;
  - `Intersects`.

  The checker uses this for collide, short and the free-pad overlap, and the connectivity pass
  for joining.
  - *Measured.* With ties allowed on all turned geometry, 32 of seeds 0 to 599 mismatched
    before this and 26 after it. None of the 26 is a straight shape: 22 involve arc tracks, one
    a curved board edge, and two are creepage.
  - *Generator.* This change added exact ties for straight shapes at any angle,
    except on boards with creepage rules. Items 26 and 27 extend the tests to arcs,
    curved edges and turned polygons. Item 28 covers hole to hole and creepage.
  - *Stacking.* Rounding put a turned rect pad's corner exactly on another net's pad (seed
    558). Main's KiCad creepage model then linked "inside" copper; #18 removes that link, so
    this change is stacked on #18.
- *Free pads.* A free pad takes a net only from copper that overlaps it. kicad-cli reports
  another track of that net merely touching it (gap 0) as a short, and so it reports one
  0.6 nm off. HyperDRC exempted the touching one (`gap <= 0`). Now only overlap is exempt
  (`pad_rules` P15 and P16, a unit test).
- *Evidence.*
  - `tests/test_kicad_int.cpp` checks each function by hand. The portable division is checked
    against `__int128`, 20,000 cases.
  - The seed-561 tie and the 1 um control are tested, and `fuzz_kicad_int` is in CI.
  - `check_pads.py` now matches `pad_shapes` with no tolerance at all.
  - Bench and fixtures: no missed or extra findings.
  - Parity, with the generator making turned ties: seeds 0 to 3,599 (stacked on #18,
    1,132 s) gave 3,598 `ok`, 0 mismatches, and 2 `kicad_varies` (seeds 226 and 3473, as before).

### Group B: speed

#### 4. Per-item broad-phase margin, flat constraint cache (in progress)

**Why:** `build_shapes` grows every box by half of the largest distance any rule can require
(`drc.cpp`). On the MPS board that is 8 mm, giving 1.6 million pairs and a 557 ms check. On
Jetson, rule evaluation and `Checker::resolved` are 12.7% of all instructions.

**Do:**
- `m(x)` per interned `RuleItem`: half the largest distance any constraint can require
  between `x` and anything. Evaluate each rule's condition one-sidedly with the other operand
  unknown (three-valued logic); a rule widens only items that can match its A or B side. Keep
  the correctness argument in the code: `m(a) + m(b) ≥ d(a,b)`.
- Two grids: shapes with `m` above a threshold go in a coarse grid. Test fine×fine,
  coarse×coarse and coarse×fine. The pair-ownership rule (low corner of the overlap) and the
  output order must survive. The early exit in the narrow phase and `zone_margin()` use the
  pair's own bound.
- Replace the per-thread `unordered_map` in `Checker::resolved` with a flat table indexed by
  (constraint, rule item a, rule item b, layer) when the product is small, falling back to
  the map.

**Tests:** a randomised differential test against a uniform-margin reference build flag
(identical findings over generated boards with mixed clearances, including a pair where only
one side matches a wide rule); thread-count invariance; TSan.

**Done when:** reports are byte-identical on every board, and the MPS pair count and check
time are recorded. *Target:* MPS check at 150 ms or less.

**Review on 2026-12-27.** The code and tests merged in PR #28. The entry in
[BENCHMARKS.md](BENCHMARKS.md) still lacks the pair count and check time.
Keep this item open until both measurements are recorded.

- *Margins.* `item_margins` (`src/margins.cpp`) gives each kind of item a margin. The proof of
  `m(a) + m(b) ≥ d(a,b)` is in `src/margins.hpp`. `may_hold` (`src/dru.cpp`) evaluates a condition
  with one item unknown, and `ConstraintResolver::reaches` finds the items that can be on each
  side of a rule.
- *A difference from the plan.* The plan gave each item half of its largest distance. With that,
  a rule such as "8 mm from the high voltage nets to all other nets" makes every box larger by
  4 mm, because each item can be on one of the two sides. The code can also put the full
  distance on one side only. It uses the alternative with the lower estimated number of pairs.
- *Two grids* (`BroadPhase` in `src/drc.cpp`). The rule for the owner of a pair is unchanged. The
  sort of the findings now has a total order, so that the order of the tests cannot change it.
- *Cache.* `src/resolve_cache.hpp` makes the table row by row, up to 2²¹ cells for each thread. A
  table of the full product is too large for a board with thousands of kinds of item. A layer
  index that is not that of an enabled layer (item 55 gives one to each disabled layer) has no
  row. Its answers go to the hash map, and the key there is the question itself. Before this
  correction, such an index could give the answer of the next constraint, or go past the end of
  the table. `reaches` now also looks at the disabled layers that an item is on.
- *Tests.* `tests/test_margins.cpp`: 300 random boards, each compared with the reference
  (`DrcOptions::uniform_margins`) and with 4 threads; the margins and the one-sided evaluation,
  compared with a full evaluation of all pairs. `fuzz_rules` makes the same comparison.
- *Measurements.* Use only the summary numbers from `mps-board`. Repeat the
  comparison on an idle machine with `tools/compare_builds.py`.

#### 5. Reader: one pass, wide scanning (in progress)

**Why:** 27% of Jetson's instructions are two byte-at-a-time walks of the file, the first of
them serial (1.2).

**Do:**
- A structural scan with SSE2/NEON (portable fallback: 8-byte SWAR) that finds the next of
  `(`, `)`, `"`, newline; used by both the top-level scan and `skip_list`. Quoted strings
  handled exactly as now, including `\"` and `\\`.
- The top-level scan already knows where each top-level item ends: record it, so a worker
  that skips an item jumps without rescanning, and line numbers come from the scan.
- Make the top-level scan parallel: split the file into chunks, scan each speculatively from
  "not in a string", stitch, verify at the joins, and fall back to the serial scan if a chunk
  began inside a string. Measure before keeping it; it only pays above 2 cores.
- Map the file (`mmap` / `MapViewOfFile`) with a read fallback.
- `--threads` governs the reader too.

**Tests:** the wide scan against the scalar one on the fuzz corpus and on random buffers at
every alignment and length 0 to 130; the reader fuzz target unchanged; `check_pads.py` still
matches every pad; a test that `--threads 1` uses one reader thread; the mapping path built
and tested on Windows in CI.

**Done when:** reports are byte-identical on all boards and stage timings before and after
are in `BENCHMARKS.md`. *Target:* Jetson at 0.55 s or less on the benchmark VM.

**Progress (2026-12-24):** The code and its tests are built.
- `src/scan.cpp` finds the structure of the text 64 bytes at a time (SSE2, NEON or 8-byte
  words). `skip_list` uses the same scan.
- The scan records the start, the end and the line of each top-level item. A worker jumps over
  an item that is not kept. The scan runs in one part for each reader thread.
- `src/file_text.cpp` makes a private copy of the file before the parser starts. Linux and macOS
  do not map the file, because a different program can shorten a mapped file and thus stop the
  process. They read it two times and compare the bytes. Windows copies a local file through a
  map while no other program can write to it, and uses the two reads if it cannot map the file. A
  change that the reader finds is an error.
- `--threads` governs the reader. With `--threads 1` one thread reads the file.
- `tools/stage_compare.py` compares the stage times and the reports of two builds.
- The reports of the old and the new build are byte-identical on 19 demo boards and 39 fixture
  boards. With KiCad 10.0.9 there are no missed and no extra findings on 13 demo boards and on
  the 39 fixture boards. `check_pads.py` finds no difference in the pads of `pad_shapes` and of
  the 19 demo boards. This was on macOS. Two fixture boards, `fuzz_found` and `creep_renet`, have
  the net that the correction for KiCad 10.0.9 in group I gives them.

**Review on 2026-12-27.** PR #28 included the reader. The Windows tests and
`fuzz_scan` passed in run 52145053580. The measurements on a busy machine cannot
settle the choice of scan. Follow the commands in [BENCHMARKS.md](BENCHMARKS.md).
Record the stage times before and after on an idle machine. Compare scans in 1 to
16 parts. Use the results to decide whether to keep the parallel scan.

#### 6. Reader: build less (done 2026-12-25)

**Why:** allocation and `SNode` growth are about 15%, `read_zone` 13%, polygon construction
and indexing 11% (1.2).

**Do:**
- Re-profile after item 5 first; drop any part below that the profile no longer supports.
- Pads and footprint headers parsed straight from the text into `Pad` and `Footprint`, as
  fills already are, with no node tree. Keep the tree path for rare constructs (custom pad
  primitives, padstacks) if that is simpler, behind one switch.
- A bump arena per worker for the nodes that remain.
- Zone fills: reserve from a count of `xy` in the block; build `Polygon` indexes lazily, on
  first distance query, or in parallel across fills.

**Tests:** as item 5, plus the mutation tests in `test_board.cpp`.

**Done when:** reports are byte-identical and the benchmark tables are re-measured once for
the whole group. *Target:* Jetson at 0.5 s or less and vme-wren at 0.6 s or less end to end.
If the floor is higher, record the floor and the stage that sets it.

### Group C: connectivity

Confirm every rule below in `connectivity_data.cpp`, `connectivity_algo.cpp`,
`connectivity_items.cpp` and `drc_test_provider_connectivity.cpp` at the 10.0.9 tag before
coding.

#### 7. Zone islands in connectivity; dangling tracks and vias (in progress)

**Why:** `via_dangling` 321 and `track_dangling` 52: the most common findings HyperDRC lacks.

**Do:**
- `compute_connectivity` clusters tracks, vias and pads and leaves zones out. Add each island
  of each fill (an outer ring with its holes, per layer) as a node, connected to same-net
  items whose copper overlaps it on that layer. Expose the graph: clusters per net, and per
  item its neighbours by layer.
- `track_dangling` (`TestTrackEndpointDangling`, with tracks inside pads ignored): a track
  end that touches no pad, via, zone or other track. Reproduce KiCad's anchor rules for ends
  inside pads, for arcs and for zero-length tracks.
- `via_dangling`: a via connected on fewer than two layers, by its span for blind and buried
  vias.
- Default severities from the `.kicad_pro` (both are warnings by default).
- Fixture `dangling`: every end case (in a pad, on a via, on a track end, on a track middle,
  in a zone, in air), blind and buried vias reaching one layer, a via connected only through
  a zone on an inner layer.

**Tests:** unit tests per end case on synthetic boards; the graph against a brute-force
overlap check; thread-count invariance.

**Done when:** 0 missed and 0 extra for both types on all boards, with connectivity time on
Jetson and vme-wren recorded. KiCad's 199 limit goes to the existing "beyond KiCad's limit"
count.

**Review on 2026-12-27.** The KiCad 10.0.9 comparison passed in run 52145053580.
Check the summary counts for the report-only comparison. Confirm zero missed and
zero extra findings. Check the recorded connectivity times for Jetson and vme-wren.

**Review on 2026-12-28.** Both types matched on 222 fixtures and 13 demos.
See the [counts and connectivity times](BENCHMARKS.md#public-board-comparison-on-2026-12-28)
at `e53e08c`. The private comparison step ran on
both [Batch 2](https://github.com/lfarrand/hyperdrc/actions/runs/52145053580)
and [Batch 3](https://github.com/lfarrand/hyperdrc/actions/runs/52282440586).
It can succeed with differences. The job logs omit the counts. Check the
pinned and live rows in the `mps-board` summary for zero missed and zero extra
findings before closing this item.

*Built:*
- `compute_connectivity` has each island of each fill of the board's own zones as a node, and
  gives the graph (`CopperGraph`: the neighbours, the layers and the cluster of each node).
- `find_dangling` (`src/dangling.cpp`) finds both types from the graph. The project gives the
  severities. A `via_dangling` custom rule can change the severity of a via or ignore it.
- Fixture `tests/kicad/dangling` (40 `track_dangling`, 18 `via_dangling`), and unit tests for
  each end case, for the graph against a brute-force check, and for one thread against many.
- `tools/parity_fuzz.py` makes joined copper and dangling severities on each board.

*What KiCad's source and `kicad-cli` showed:*
- A via that touches zones only takes the net of one of them: the first in the board's net list.
- Two islands of one zone never connect directly. A footprint's own zones are not in the graph.
- KiCad knows an SMD pad only on its first copper layer, and a plated pad from front to back. So
  a via with only a plated pad and a front track dangles.
- KiCad's test of an arc against a circle can lose the far end of the arc.
  It can also connect a circle that is up to about 0.3 um past the end of an arc of large
  radius. An arc that is a line to the nanometre is a segment there.
- KiCad connects an arc to a rectangle on the axes only where the centre line of the arc crosses
  the outline. An arc fully in a square pad, or with only its edge on it, is not connected.
  A turned pad is a polygon and does not have this rule. Seed 70 showed it.
- The collision test for two concentric arcs can give a different result when the
  order changes. The connectivity pass checks both orders. A hit in either order
  connects the arcs. The tests for seeds 104060059, 104061006, 104063396, 104063752
  and 104064375 check both file orders.
- The connectivity pass uses `src/kicad_arc_collide.cpp`. The clearance checks use
  the integer tests in `src/kicad_int.cpp` at a tie (item 26).

*Results on 2026-12-24:* 0 missed, 0 extra and no difference of severity on the 13 demo boards
(912 findings both, 100 of them dangling) and on the 65 fixture boards (1,365 both, 753 of them
dangling). `tools/parity_fuzz.py`: 198 of seeds 0 to 199 and all 53 seeds of
`tools/parity_seeds.json` agree. Seeds 125 (`via_diameter`) and 160 (`via_dangling`,
`track_segment_length`) are `kicad_varies`: KiCad's own answer changes between runs.
[BENCHMARKS.md](BENCHMARKS.md) has the times.

Item 10 adds board copper graphics to the graph. The `graphic_routes` fixture
checks a track that ends on a line, a filled rectangle and a line on the other
layer. It also checks net propagation through a line and a via. The line joins
the route for `fromTo`. Only the tracks add length on this board. A curve that
reaches both ends of a track counts for one end only (seed 104063746).
An unsupported board copper graphic keeps the connectivity checks incomplete.

#### 8. Unconnected items (in progress)

**Why:** 257 findings on 9 boards; a board cannot be called routed without this check.

**Do:**
- Per net: (clusters − 1) missing connections.
- KiCad names two items per missing connection from its ratsnest (a minimum spanning tree
  over anchors, `ratsnest_data.cpp`). Reproduce it, ties included.
- Gate on what is certain: every net's partition into clusters is identical, and the count
  per net is identical. Item-pair identity is a gate only if the reproduction is stable over
  item 3's random boards; otherwise `bench.py` gets a comparison mode for this type that
  checks the two named items are in different clusters of the same net.
- KiCad's limit for this type is 499 (already in `bench.py`).
- Fixture `unconnected`: split planes, a zone island bridging two tracks, a via reaching a
  zone only on an inner layer, an unflashed via layer, a net of one pad.

**Tests:** unit tests of the partition and count; Python tests of the new comparison mode if
it is needed; unconnected items added to item 3's generator.

**Done when:** partitions and counts are identical to KiCad's on all boards.

**Implementation in PR #57.** The checker builds a minimum spanning tree on each split
net. It reports one edge per missing connection. The graph, report and fixture include
zone islands. The comparison uses the cluster test above. Equal weights can give
different witnesses on the generated boards. KiCad also adjusts zone witnesses after
it selects the edges. The KiCad Python module checks the net and all member UUIDs
of each reported cluster. The graph includes solid copper rectangles on the board
because two such rectangles connect pads on One-Air-Max. See
[ARCHITECTURE.md](ARCHITECTURE.md). On 2026-12-28, run 52282440586 checked
1,319 clusters on split nets and matched the missing connections per net on
the combined boards. Item 8 remains open until item 7 closes.

#### 9. Isolated copper, starved thermals (in progress)

**Why:** 12 findings; few, but both are real manufacturing faults on a power board.

**Do:**
- `isolated_copper`: a fill island without a path to a non-free pad of its net (KiCad's
  `FillIsolatedIslandsMap`). The stored fill decides; islands KiCad removed are not there to
  report.
- `starved_thermal` (`drc_test_provider_zone_connections.cpp`): for each pad connected to a
  zone by thermal relief, count the spokes that reach the fill against `min_resolved_spokes`
  (parsed in `dru.cpp`, resolved per pad, zone and layer). Needs the pad's connection type,
  thermal gap and minimum spoke count. KiCad 10.0.9 uses the spoke width when it fills
  zones. Its DRC uses the stored fill. A via alone does not prevent an isolated island.
- Fixtures: `isolated` (islands with and without a via, on outer and inner layers) and
  `thermals` (2, 3 and 4 spokes surviving; a pad set solid; a rule raising the minimum).

**Tests:** unit tests of spoke counting and of the thermal-field resolution order.

**Done when:** 0 missed and 0 extra for both types.

**Local result.** KiCad 10.0.9 and HyperDRC agreed on 59 isolated fills and
9 starved thermals on 73 fixtures and 13 demos. The two new fixtures check
a via with and without a path to a pad, one to four spokes, manual spokes,
overrides and rule severity. Custom pads that need a polygon union keep the
check incomplete. The [combined comparison](BENCHMARKS.md#public-board-comparison-on-2026-12-28)
also passed for both types. Item 9 remains open until item 8 closes.

### Group D: copper graphics and text

#### 10. Copper graphics (in progress)

**Why:** closes "footprint graphics on copper layers not checked yet" (`board.cpp:1003`) on
vme-wren, tinytapeout, One-Air-Max and the MPS board. No parity gain is expected (1.1); the
gain is that "clean" becomes true for those boards.

**Do:**
- Read `gr_line/rect/circle/arc/poly/curve` on copper layers at board level and `fp_*` in
  footprints: stroke width, fill, net where the format carries one.
- Shapes: a stroked outline as segment or arc cores with a radius; a filled one as a polygon
  plus the stroke radius. Beziers flattened as KiCad flattens them (confirm the tolerance).
- Checks: clearance, shorts, hole clearance, copper to edge, zone fills against them;
  `RuleItemType::Graphic` in custom rules and `disallow`; graphics in net propagation as
  KiCad's connectivity has them (confirm which shapes are connectivity items).
- Fixture `copper_graphics`; add graphics to item 3's generator.

**Tests:** unit tests per shape and fill; the reader fuzz corpus gains a board with each.

**Acceptance.** With graphics in scope, require 0 missed and 0 extra findings.
The three demo boards must have no note about unchecked copper graphics.
Verify the private board with one of the two methods below.

**Status (2026-12-24):** the code, the unit tests, the fixture and the generator are ready.
The fixture includes two lines with touching or overlapping round ends. It also checks
a graphic on the back that crosses the boundary of a zone on the front.
The board `copper_graphics_parity` checks two filled round rectangles that cross the edge
by 1 nm (seed 104063546). KiCad checks the corner arcs against the edge. Only one
rectangle gives a finding.
The `legacy_arc_copper` fixture checks signed angles beyond one turn. In the
old format KiCad derives the sweep from the placed endpoints. Equal endpoint
angles give a full ring, even for an input angle of zero. On an oblique
radius, rounding can give a sweep of -270 degrees. KiCad keeps the stroke
width for this sweep when it checks a segment.
A separate test checks a footprint zone that connects two pads. KiCad 10.0.9 omits the
zone identifier in its JSON report, so the strict comparison rejects that report.
The check now joins stored zone fills and drawings. A legacy fill that KiCad expands
still gives an incomplete net-tie check. The `graphic_tie_positions` fixture tests
the position of a collision with a line, a ring and an arc.
A filled circle with a stroke in a custom pad is a disc and a ring, as in KiCad (`pad_circles`).
Its stroke counts for the pad's annular width. Each net-tie finding is reported, as KiCad does,
also where the same two items have a short.
Text that is not UTF-8 in a board or a project is an error, from raw bytes or from escapes.
A layer name with escapes (`"F\x2eCu"`) is the layer that KiCad reads, also in zone fills and
footprint text (`escaped_layers`). Rules can ask for the group, the sheet and the footprint of
a copper graphic (`graphic_members`, with item 65).
Locally with KiCad 10.0.9, the 13 demo boards and 68 fixture boards have 0 missed and 0
extra. So do 199 of 200 generated boards (seeds 0 to 199); KiCad's own answer for seed 125
changes from run to run. The note is gone from vme-wren,
tinytapeout and One-Air-Max. One-Air-Max has 213 findings in common with KiCad (211 before):
its two clearance findings against a footprint's segment are now in scope.

On 2026-12-27, `rule_arc_properties` and `rule_arc_legacy` matched all 19
findings from KiCad 10.0.9. A `disallow graphic` rule now sees the endpoint
order that KiCad selects before it places a footprint. In the old format,
the rule still sees an arc when its rounded points lie on a line.

**Review on 2026-12-27.** The combined comparison passed in run 52145053580.
That run's `mps-board` summary did not count unchecked copper graphics.

**Private board verification pending.** The comparison in `tools/private_summary.py`
reports the total from `stats.copper_graphics_not_checked` on success. For an
incomplete run it reports the exit code and nonzero counts of unchecked work.
Only fixed labels and numeric results may leave the job. A missing count by
itself gives no evidence that the comparison was complete.
The creepage note belongs to item 102.

Found in KiCad's code and reproduced: a ring is not measured exactly (`SHAPE_ARC::Collide`), a
footprint's graphic has no net, so its short with a track is `shorting_items` or `clearance` by
the order of the two uuids, and pads that a net-tie footprint's graphics join must be in one
group (`FOOTPRINT::CheckNetTies`). Not part of this item: copper text (items 11 and 12),
`disallow` on layers that are not copper (item 71), and creepage along graphics (item 102).

#### 11. Text items: sizes and mirroring (done 2026-12-31)

**Why:** The original comparison found 83 text findings on five boards.
KiCad 10.0.9 also tests the shapes of characters in outline fonts.

HyperDRC checks height, stroke font thickness and both mirror directions.
It checks visible fields, text boxes, dimensions and board table cells. For an outline
font, HyperDRC uses the polygon operations of item 79 on verified saved glyphs in board
text boxes. The fixture `text_dims` checks a lost stroke, a change in area and a lost hole.
With `-DHD_OUTLINE_FONTS=ON`, HyperDRC also renders outline glyphs with FreeType, HarfBuzz
and Fontconfig using exact font files (`--font`, `--font-file`, `--font-dir`) or system
Fontconfig (`--fontconfig`). The default build (`-DHD_OUTLINE_FONTS=OFF`) links
none of these libraries. Without a resolved font or verified saved glyphs, a positive
minimum keeps the check incomplete. The `glyph_angles` fixture checks a 37-degree
rotation and the difference between 0 and 360 degrees in the saved cache.
On macOS, the local build with exact font files matched all 41 findings in scope
on `tinytapeout-demo`, including both `FreeMono` silkscreen warnings.
On Ubuntu x86-64, the optional build with `--fontconfig` matched 61 findings on
nine fixtures and 40 on the same demo, including one outline font warning.
The default build left four thickness checks incomplete on the demo.
See [the local tests](BENCHMARKS.md#text-and-physical-clearances-on-2026-12-31).
The `outline-fonts` CI job builds and tests the optional configuration.
It runs CTest with four workers and uses the same pip installation of gcovr
as the coverage job. It also runs the font fuzzer. Item 12 covers copper text geometry.
The outline renderer leaves dimensions and leaders unchecked when it needs
the formatted text.

**Do:**
- Read `gr_text`, `fp_text`, `gr_text_box`, footprint `property` text and dimension text on
  every layer: size, thickness, mirror, layer, visibility, uuid.
- `text_height` and `text_thickness` (`drc_test_provider_text_dims.cpp`; constraints from
  board setup and custom rules, including which layers they apply to), and
  `nonmirrored_text_on_back_layer` / `mirrored_text_on_front_layer`
  (`drc_test_provider_text_mirroring.cpp`).
- Item 12 adds the geometry of copper text.
- Fixture `text_dims`.

**Tests:** unit tests per text kind and per constraint source.

**Done when:** 0 missed and 0 extra for the four types.

#### 12. Copper text geometry (done 2026-12-31)

**Implementation on 2026-12-30.** The pair checks use stroke text on the board and in footprints.
The report identifies unsupported layouts, missing outline geometry and
knockout text on enabled copper. The sliver check uses the rotated bounds
of stroke text and the filled outline of a text box.

**Sliver check on 2027-01-01.** We tested the Release build with outline
fonts off. Item 12 let the checker test 18 more copper layers on the
13 KiCad demos. All demo layers and all layers on the five KiCad QA
boards passed through the sliver check. Of the 37 open hardware boards,
only HunterCat-NFC has an incomplete layer. Two aligned dimensions
on `F.Cu` have no copper geometry in HyperDRC. The `silk_dimensions`
fixture tests this limit.

**Why:** the remaining "not checked" note. Lee approved including KiCad's stroke-font glyph
data (2026-11-17).

**Do:**
- Use verified `render_cache` polygons for outline fonts. If the cache is invalid
  or missing, use item 11 only when the exact glyphs are available. Otherwise,
  report the check as incomplete.
- Stroke font: KiCad's glyph table (GPL-3.0-or-later, compatible with AGPL-3.0-or-later),
  added as generated data with attribution in `NOTICE`; layout as KiCad does it (size,
  thickness, bold, italic, mirror, rotation, justification, multi-line, overbar).
- Knockout text: the box is copper and the glyphs are holes.
- Checks: the pair checks of item 10, and text as a `RuleItemType` in rules and `disallow`.
- Fixture: every glyph at two sizes, mirrored, rotated, bold, italic, multi-line, each
  justification, checked by clearance findings against a comb of tracks.
- If exact stroke parity is not reached for some feature, text using that feature stays "not
  checked". Never approximated silently.

**Tests:** unit tests of layout against positions taken from KiCad for a sample of strings; a
test that the generated glyph data matches its source hash.

**Done when:** 0 missed and 0 extra with text in scope, and any feature left unchecked is
named in `ROADMAP.md`.

### Group E: courtyards

#### 13. Courtyard checks (done 2026-12-30)

**Review on 2026-12-27.** PR #57 added the five types. The comparison passed
in run 52145053580. The CI fuzz job omitted `fuzz_courtyard`.

**Review on 2026-12-28.** The [combined comparison](BENCHMARKS.md#public-board-comparison-on-2026-12-28)
includes all five types, the `courtyard_clearance` rules in `courtyards`
and the triangulation cases in `thin_courtyards` and `thin_courtyards_multi`
from PR #58. The workflow now builds and runs `fuzz_courtyard`. The same
command completed 8,380 runs locally in 61 seconds under ASan and UBSan.

**Review on 2026-12-30.** Verified `fuzz_courtyard` in CI job logs on pull
request #61 (run `52487902122`, job `162378424913`, step 12, 61 s) and pull
request #60 (run `52515638958`, job `162472048041`, steps 13 and 20, 62 s and
61 s). All five types match KiCad 10.0.9 with zero missed and zero extra
findings. Item 13 is complete.

**Why:** 51 findings on 6 boards, and `areas.cpp` already builds courtyards from their
graphics.

**Do:**
- `drc_test_provider_courtyard_clearance.cpp`: `courtyards_overlap`, `pth_inside_courtyard`,
  `npth_inside_courtyard`, `malformed_courtyard`, `missing_courtyard`, and the
  `courtyard_clearance` constraint from custom rules.
- Footprint pairs through the existing grid (a courtyard box per footprint and side).
- Confirm in KiCad: the 5 µm shrink already used by the area functions, front against front
  and back against back only, which footprint attributes exempt a footprint, how a hole
  counts as inside.
- Fixture `courtyards`.

**Tests:** unit tests per type, including an open (malformed) courtyard and a footprint with
none.

**Done when:** 0 missed and 0 extra for the five types.

### Group F: creepage

Design constraints are in
[research/mps-switching-cell/README.md](research/mps-switching-cell/README.md). That code is
reference only and is not reused. Read `drc_creepage_utils.cpp` (including
`CREEPAGE_GRAPH::GeneratePaths` and `CREEPAGE_GRAPH::Solve`) and
`drc_test_provider_creepage.cpp` at the 10.0.9 tag before changing the creepage checks.

#### 14. Creepage engine (done 2026-11-19)

**Why:** KiCad's creepage check is the slowest part of its DRC on high-voltage boards and
runs out of memory on the MPS board.

**Do:**
- Physics: outer faces only; paths along a face, over the board edge, and down slot and
  unplated-hole walls through the thickness; floating copper is a free bridge; a conductor on
  both faces joins them.
- Exact, not raster: a visibility graph over the insulating region with copper, outline, slot
  and hole boundaries as obstacles and portals. Arcs exact where the kernel allows, otherwise
  chorded with a stated bound that can only shorten a path, so an error can cause a false
  finding and never a missed one.
- Dijkstra from each source net's copper, cut off at the largest distance required for that
  net; candidates from item 4's per-item margins if it has landed.
- Parallel by net pair, all layers of a pair together; the witness chosen deterministically
  (shortest path, then lowest uuids).

**Tests:** analytic cases (straight gap, slot between pads, round a slot end, over the edge,
through a floating island, a face change at a via); the raster checker's calibration cases
re-derived as unit tests; a fuzz target.

**Done when:** the analytic cases are exact to 1 nm. No KiCad comparison yet.

**Done (2026-11-19, pull request #15):** `creep::shortest` (`src/creepage.cpp`) on both outer
faces joined by the board edge and the walls of cutouts, slots and unplated holes. On a face:
a tangent visibility graph over point atoms (outline and cutout corners) and circle atoms
(holes, slot ends), with arcs along each circle. A wall is a developable band, so crossing it
from arclength s1 to s2 costs exactly sqrt(ds^2 + T^2); where the path meets each wall is found
by a grid then nested golden-section search, which is exact for point and disc ends (the cost
is jointly convex). A conductor on both faces is one node, so a via or plated pad changes
face for free; a path crossing a conductor gets a zero-length step, so it is continuous.
Dijkstra from the source, cut off at the limit; atoms whose lower bound (to source or bridge,
and to target or bridge) is over the limit are not built; ties keep the first-settled
predecessor, so results are deterministic. Tests (`tests/test_creepage.cpp`, 19 cases, all
exact to 1 nm): straight gap, slot between pads, round a slot end, over the edge (square on
and on the slant), round a convex corner of the wall, through a floating island, a face change
at a via, down a slot's and a cutout's wall, through an unplated hole on a helix (against an
independent brute-force minimisation), and the raster checker's calibration cases re-derived.
`fuzz_creepage` (both faces, a thickness) runs in CI; it found two bugs, both fixed with
regression tests: pruning that ignored bridges, and paths that jumped across a conductor.

Moved to item 15, because they need the board's nets: running net pairs in parallel, the cutoff
per source net, and the witness tie-break on uuids. Two things item 15 has to settle:
- Speed: a wall crossing costs a few thousand cost evaluations per pair of ends and wall
  pieces (the fuzzer runs about 130 inputs a second with walls against 3,000 without). The
  candidate ends need a spatial prune before the MPS board.
- Chorded arcs on walls: chords outside a true arc keep the face exact-or-shorter but make the
  wall's band longer than the arc, by a factor tan(a/2) / (a/2) on the distance along the wall
  for chords of angle a. Item 15 must choose a so that this sits inside the stated tolerance,
  or give the engine true arcs for the outline.

#### 15. Creepage as a check (in progress)

**Why:** the engine has to answer the board's own `creepage` rules and agree with KiCad where
KiCad can finish.

**Do:**
- `creepage` constraints from `.kicad_dru` through the constraint cache; each creepage rule
  applied or listed as not applied (exit 3).
- Parity on 12 or more small fixtures checked by stock KiCad. The comparison is tie-aware
  (rule, net pair, distance within a tolerance), because KiCad's witness items vary between
  runs for equal paths.
- Use `--creepage-kicad` for the comparison. Both models include saved zone fills.
  The physical model also follows paths across other copper.
- MPS board: the references are the sharded-KiCad prototype (0 violations at `05f48ec`) and
  the raster checker's lower bounds. Report only.
- `bench.py`: `creepage` joins `TYPES`; `--no-creepage` stays for boards KiCad cannot finish.

**Tests:** Python tests of the tie-aware comparison; unit tests of rule bookkeeping.

**Done when:** the fixtures match KiCad, the MPS pinned snapshot agrees with both references,
and time and peak memory are recorded. *Target:* under 5 s on the 2-core VM.

**Progress (2026-11-19, pull request #15):**
- **Rules.** `creepage` is a checked constraint, with no implicit value, as in KiCad.
  `ConstraintResolver::bound` gives each net pair the most any rule can ask:
  - Conditions that look only at nets (the new `Condition::per_item` is false) are evaluated
    with placeholder tracks, as KiCad does.
  - Any other condition might hold, so its rule counts.

  The value that applies is resolved for the witness items when a rule is conditional, and for
  placeholder tracks otherwise (KiCad's `HasConditionalConstraint` split). A rule with severity
  ignore asks nothing. `--no-creepage` lists the rules as not applied (exit 3).
- **Two models.**
  - KiCad's (`--creepage-kicad`): each copper layer alone, only the two nets' copper, and
    straight track centre lines as barriers a path may not cross, touch or turn round.
  - The physical one, the default: both outer faces joined by the walls, other copper crossed
    for free, inner layers alone. It is never longer than KiCad's.

  Findings carry their path. KiCad's item-pair deduplication is kept, and so are the
  lowest-uuid witnesses. The engine gained barriers, witness pieces, pruning of cores far from
  every other conductor, a grid over cores, and the shortest clear link per conductor pair.
  It also gained `creep::Network`: one graph per sheet and board outline, so both models build
  once, not once per pair (`pic_programmer` with a 1 mm rule on every pair went from over
  600 s to 0.03 s in the physical model; `video` in KiCad's from 9.3 s to 1.3 s, with the same
  findings). KiCad's model asks the network for no bridges. On a panel, a pair is bounded by
  its own board's outline in both models. The reader now keeps `(general (thickness))` for the walls.
- **Parity.** 15 fixtures (`tests/kicad/creep_*`): 26 findings, all matched within 1 um, and
  with the demos and the other fixtures `kicad-compare` gives 0 missed and 0 extra locally.
  `bench.py` matches creepage by rule, net pair and distance, because KiCad's witness items
  for equal paths vary between runs.
- **Wrong premise.** The plan assumed KiCad leaves zone fills out. It doesn't: KiCad 10.0.8
  includes them (`creep_zones`), so there is no stricter-than-KiCad zone handling to mirror.
- **KiCad limitation, since reproduced.** KiCad measures nothing from an arc track to a track
  that crosses the arc's whole circle (an early return in `CU_SHAPE_SEGMENT::Paths(CU_SHAPE_ARC)`).
  Lee decided to match KiCad (section 3): see "Arc tracks in KiCad's model" below.
- **MPS board, first reading** (CI run 44524844534, commit 8016641, summary numbers only):
  - KiCad's model: 0 findings on the pinned snapshot `05f48ec`, as the sharded KiCad
    reference. That covered 6,668 net pairs and 53,000 searches, taking 214 s with a 928 MB
    peak. The live head `50fe71e` also gave 0 findings, in 357 s.
  - Physical model: out of time after 1,200 s on both snapshots.
  - Both are far from the 5 s target.
- **Speed work after it.** All of it is exact. Findings and paths are byte-identical on
  `video` with an 8 mm rule on every pair, in both models, and the old and new engine give
  identical output on 2,690 fuzz inputs.
  - A grid over barriers, outline edges and obstacles for `clear()`.
  - Per wall piece, only the cores of a conductor that can be nearest to it.
  - Wall crossings skipped when a conductor's nearest core is out of reach.
  - One Dijkstra from each net to all its partners, with work space reused between searches.
  - Only the copper a search can use goes into a network:
    - KiCad's model: the nets searched.
    - The physical model: also the nets within the limit of those.
  - Core-to-core links are made a conductor at a time, with only the later conductors' cores
    looked up. The shortest is tried first, and the rest are sorted only when it isn't clear.
  - Networks are freed when done.

  Timings with an 8 mm rule on every pair, on `video`:

  | Model | Before | After |
  |---|---|---|
  | KiCad's | 26.8 s | 2.1 s |
  | Physical | 143 s | 6.5 s |

  `vme-wren` with a 6 mm rule on the `/FP_IO*` nets, against the first version of this item:

  | Model | Before | After |
  |---|---|---|
  | KiCad's | 97 s, 1.8 GB | 5.5 s, 0.4 GB |
  | Physical | 97 s | 40 s, 1.1 GB |

  After the second MPS reading, more exact work:
  - In KiCad's model, straight links are made only between the pairs searched.
  - Core-to-core links: the best per pair is found in any order, so it is a least
    `(length, core, core)` rather than first found.
  - Blocked pairs are re-collected once per conductor.
  - Body tests walk fine cells along the step.

  The fallback through h's side, and a heap in place of the sort, were tried; both were
  slower and rejected.

  `vme-wren` with GND against every net at 10 mm, in KiCad's model: 130 s -> 14.7 s.
  `jetson-agx-thor-baseboard`, the same rule: 138 s -> 11 s. Findings and paths are
  byte-identical to the review's head `2b79961` on every board timed, in both models.

  A looser stop for the golden-section search (1e-4 to 1e-2 nm) was tried and rejected: it lost
  paths touching corners on 49 to 50 of the 2,690 fuzz inputs.
- **MPS, second and third readings** (summary numbers only):
  - f0d9195: KiCad's model gave 0 findings on both snapshots in 36 s, with a 646 MB peak.
    The physical model failed at the 5 GB cap.
  - f8b75f6: KiCad's model gave 0 findings in 49 s (pinned) and 81 s (live) at 178 MB. The
    physical model ran out of time at 900 s.
- **MPS job.** The second run (f0d9195) was lost when the runner shut down during the creepage
  step, probably out of memory. `creepage_summary.py` now prints each row as soon as it is
  known. The Linux job sets a 5,000 MB address space limit and a 900 s timeout for
  each run. On macOS the wrapper cannot enforce the limit. It reports the unsupported
  cap and exits with an error before it starts the checker. To measure a public board
  on macOS without a cap, specify `--max-memory 0`. A wrapper failure and a checker
  exit have separate status messages.
  Both commands check that the report is complete and that its findings agree
  with the counts and the exit code. The comparison checks the times and the
  counts of findings, threads and tested pairs. Each creepage summary checks
  the pair and search counts, times and peak memory. An empty report or a
  missing measurement gives a failure message and exit code 1. A complete
  check can have zero findings.
  Both commands require the counters for unchecked items and text thickness.
  A copper graphic can pass the comparison without creepage. If a creepage
  rule applies, both models omit the graphic and report an incomplete check.
- **Review of pull request #16 (2026-11-19).** Codex raised 14 findings; each was reproduced
  first (KiCad 10.0.8 was installed locally from `lfarrand/kicad-packages`, so KiCad's answers
  below are KiCad's, not arguments).
  - *Missed findings in the physical model, fixed:*
    - Pairs were dropped by the two nets' direct gap, which bounds nothing when other copper
      is crossed for free: two pads 12 mm apart with floating copper between them were never
      searched under a 6 mm rule. Pairs are now dropped only when no chain of conductors,
      each within the largest creepage of the next, joins them; the same chains decide which
      copper a network holds (it had kept only nets near the two ends, which loses a bridge in
      the middle of a chain).
    - A rule for one outer face was hidden by a shorter path on the other. Each outer face is
      now also searched by itself when a rule names layers or looks at the items.
    - Every no-net item was one conductor, joining floating copper across the board and
      through it. Each floating item is now its own conductor.
    - Over a wall, a conductor of several pieces could come out too long (226 of 4,000 random
      cases against the best single pair), because its distance isn't convex along the wall.
      The search is now piece by piece and exact on boards whose copper is all on the board
      (0 of 3,000 and 0 of 4,000 random cases differ).
    - The witness of a path was taken by position alone, so copper at one place on both faces
      could give the item on the wrong face, and with it the wrong layer's rule.
  - *Missed findings in both models, fixed:* on a panel only the board holding the first net's
    first piece was searched (`creep_panel`); a round board drawn as two arcs took its cutout
    for a second board (`creep_round`); a later matching rule with only a maximum hid an
    earlier minimum from the search (`creep_max_only`). A rule for the back layer alone is
    pinned by `creep_back_rule`. KiCad agrees with HyperDRC on all four.
  - *Contradicted by KiCad:* "a path round a hole must not cross a track's centre line".
    KiCad's does (`creep_hole_track`: 5.3365 mm with a track through the hole), so nothing
    changed.
  - *Fail closed:* a creepage rule on a board with graphics or text on copper layers, which
    are not read (items 10 to 12), now gives the note "creepage not fully checked" and exit
    3. Board-level copper graphics and text were not even noted before; they are now.
  - *Tools:* `bench.py --no-creepage` gave the two checkers different rules (a rule with
    creepage and another constraint was dropped whole by hyperdrc, in part by KiCad): both now
    read one stripped copy. `creepage_summary.py`'s timeout stopped the measuring process and
    left hyperdrc running; the measuring process now stops and reaps it. `bench.py` could not
    read KiCad's distances in exponent form ("actual 1.000e-06 mm") and left such findings out
    of the comparison without a word: it reads them now, and a creepage finding it can't read
    is an error. `fuzz_creepage` asserted the straight gap on surfaces with barriers.
    `test_tools.py` ran its tests from the middle of the file, so the summary tool's tests
    never ran under `ctest`.
  - *Randomised parity:* `parity_fuzz.py` now writes creepage rules on about a third of its
    boards and compares in KiCad's model. Its first 200 seeds found nine mismatches of two
    kinds, both KiCad's:
    - Arc tracks (five seeds). KiCad's creepage from an arc track is not the surface distance
      in more cases than the one known: between two facing arcs it gave 0.2244 mm where the
      copper is 0.149 mm apart. **Not matched.** Boards with creepage rules are generated
      without arc tracks until it is (a decision for Lee, section 3).
    - Touching copper (four seeds). Where two nets' copper touches or overlaps, KiCad reports
      1 nm, 5 nm or, between overlapping rounded pads, 0.0315 mm. HyperDRC
      then reported 0. The comparison temporarily paired our zero with any
      distance under the same rule and nets. See the public checks below.

    After that, seeds 0 to 399 all pass (119 of them with creepage rules; 87 creepage
    findings matched on the first 60 of those).
  - *Cost* (this session's 4-core cloud container, one run each; not the benchmark VM). KiCad's
    model is unchanged in time and findings. The physical model searches more and finds more:

    | Board and rule | Before | After |
    |---|---|---|
    | Jetson, 2 mm on one high-voltage net | 3.2 s, 2,408 findings | 4.0 s, 4,992 findings |
    | `video`, 1 mm on every pair | 1.5 s, 64,956 findings, 268 MB | 4.7 s, 250,671 findings, 943 MB |
    | Jetson, also 0.5 mm on every pair | 7.1 s, 200,016 findings, 0.9 GB | 21.8 s, 898,725 findings, 3.4 GB |

    The findings added are ones the direct-gap test had dropped. A rule on every pair of a
    dense board is the worst case: nearly every pair is joined through a pour.
- **Arc tracks in KiCad's model** (Lee's decision, 2026-11-19: match KiCad).
  - *How.* `src/kicad_creep.cpp` ports KiCad 10.0.8's `CU_SHAPE_SEGMENT`, `CU_SHAPE_CIRCLE`
    and `CU_SHAPE_ARC::Paths` functions step for step. That includes integer rounding,
    `Resize` truncating its length, single-precision projections, and the tests KiCad makes
    on the wrong shape. In KiCad's model (`Surface::kicad`):
    - Every copper-to-copper link is one of those candidate connections, after KiCad's
      sifting by position and radius, and kept where clear.
    - An arc track is a `KicadArc` piece, and so is a custom pad's stroked arc primitive
      (KiCad's `SHAPE_ARC`). It reaches other copper and the board edge's points only by those
      connections, with no chords.
    - A round-rect pad is its edges' strokes, plus the inner polygon's edges unless the pad
      is axis-aligned (KiCad's `SHAPE_RECT` against `SHAPE_SIMPLE`), or one circle when it is
      a circle (`pad.cpp` already makes it one). An inner rectangle of no width or height (a
      1 x 0.5 mm round rect of ratio 0.5) also has no edges in KiCad. Its corner chain
      collapses, so a round pad overlapping such a pad gets the overlap depth: 0.1834 mm, not
      0.0666 mm to the inner line (nightly seed 103888923; `creep_kicad_arcs` P8, with P10 for
      the 0.1 mm-high inner rectangle KiCad does use). Only a round-rect pad loses its inner
      rectangle: a custom pad's stroked rectangle is a `SHAPE_SIMPLE` in KiCad. No board
      found tells these apart (the inner rectangle can only be nearest to copper inside it),
      so this follows KiCad's code, not a measured difference.
    - There is no "inside a polygon" link.

    The physical model is unchanged.
  - *What it reproduces.*
    - No path from an arc to a track crossing its circle near its end (seed 119).
    - 0.2244 mm between two facing arcs whose copper is 0.149 mm apart (seed 174).
    - Nothing between overlapping round pads.
    - Crossing tracks blocked (KiCad's candidate runs along a centre line).
    - KiCad's 0.0315 mm between overlapping round-rect pads (seed 29).
  - *Evidence.*
    - `tests/kicad/creep_kicad_arcs` matches KiCad 10.0.8 exactly.
    - `tests/test_kicad_creep.cpp` works every function by hand.
    - `fuzz/fuzz_kicad_creep` (in CI) pairs random segments, circles, arcs and points through
      every function and checks finite, non-negative, repeatable connections. It also runs a
      network in KiCad's model and checks it is repeatable, within the limit, and a path that
      joins up. 300 s locally found only two wrong assertions in the harness (KiCad's angle
      ranges), no fault in the port.
    - `parity_fuzz.py` generates arc tracks under creepage rules again. Before the port,
      seeds 0 to 199 with arcs allowed gave 4 arc mismatches out of 200. With it, seeds 0 to
      3,599 (2026-11-19, on this branch's last commit, `--jobs 2`, 1,102 s) gave 3,598 `ok`,
      0 mismatches, and 2 `kicad_varies` (seeds 226 and 3473, KiCad's own drill and
      annular-ring answers changing between runs). The three last mismatches before that
      (seeds 1744, 2767, 2915) were custom pads' stroked arcs, now `KicadArc`s.
    - The same runs found pre-existing mismatches in touching copper, unplated pads' labels
      and round-rect pads. These are fixed by the port and by `bench.py` reading an
      unplated pad's missing net as `<no net>`.
  - *After Codex's review of #18.*
    - The arc's centre is now KiCad's `CalcArcCenter`, step for step. That is the slopes of
      two chords, the snap to 100 or 10 nm within the propagated error, then clamp and round.
      It replaces a textbook circumcentre, so a whole circle (start equal to end) keeps its
      centre.
    - A custom pad's unfilled circle starts at the circle's end point, as KiCad's
      `SHAPE_ARC(centre, end, 360)` does. Its 0.2 mm finding against a round pad was missed
      before and now matches KiCad (`creep_kicad_arcs` P6, P7).
    - The fuzz invariant now allows KiCad's unnormalised start angle, in [-180, 180].
  - *KiCad 10.0.9.* When a track misses the ring of an arc, KiCad keeps the
    shortest path by value. Both programs select the near end at 5.76 mm on
    `creep_arc_ends` (item 25).
  - With a minimum groove width, HyperDRC follows KiCad's connections
    from a copper arc to a round hole or curved edge. See `creep_groove_arc_wall`.
  - *Not reproduced.*
    - Without a minimum groove width, KiCad's arc track against a board-edge circle or arc. There KiCad compares the arc
      with its own end caps (`CU_SHAPE_ARC::Paths(BE_SHAPE_CIRCLE)` ignores the hole), so
      our model makes no such connection; KiCad's are bogus and rarely join up. Such a search
      is therefore not fully checked. An arc within reach of a curved wall on its face is
      counted (`Network::kicad_unreached`), and the run says so in a note and exits 3 when it
      has no finding (Codex on #18). For a full ring by a round wall,
      HyperDRC tests the outer circle and the shared end cap. Where both
      return no path, this pair is fully checked (seed 103964370).
      - *Example (kicad-cli 10.0.8).* An arc and a track 5 mm apart with a round NPTH hole
        between them. KiCad finds nothing under a 6 mm rule, and the physical model finds
        4.95 mm.
    - KiCad's order for a pair of arc tracks (by heap address); this takes the earlier
      conductor's first.
  - *Search limit (item 21).* The original port used a per-pair limit for
    conditional rules. For KiCad 10.0.9 the graph uses the largest minimum
    across all rules when any creepage rule has a condition (`creep_target`).
    Without conditions, the layer's placeholder constraint supplies the limit.
- **Private board check (2026-12-27).** Item 4 supplies the per-item margins.
  The [job on pull request #30](https://github.com/lfarrand/hyperdrc/actions/runs/51839424098/job/160298909275)
  completed the comparison without creepage. The separate creepage command
  returned 1. That code alone does not identify the cause or the model.
  The job now reports each model separately. If a check fails or is incomplete,
  it gives a fixed status and only the available process measurements.
- **Summary checks (2026-12-27).** Each model has a separate row. If a check
  fails or is incomplete, the row gives a fixed status and the available
  process measurements. We ran both models on 128 public test boards and 13
  demos. In each model, both commands accepted 128 complete reports. They
  rejected six incomplete reports from the test boards and seven from the
  demos. This test did not use the private board.
- **Public checks (2026-12-28).** KiCad 10.0.9 and HyperDRC matched all 109
  creepage findings on the 48 fixtures with creepage rules. The 1 µm tolerance
  includes its endpoints and applies at zero too. The earlier exception for
  touching copper could hide any distance difference after the arc port.
  Both report comparisons now keep the whole displayed net name, including
  the index and suffix in `DATA[0]/EN` and `DATA[0]/CLK` (`creep_gap`).
  In both models, `--only creepage` gave the same creepage findings as a full
  run. See [the measurements](BENCHMARKS.md#creepage-on-public-fixtures).
- **Still to do.**
  - Complete the physical check of `05f48ec` in the report-only `mps-board`
    job and compare it with the sharded KiCad result and raster lower bounds.
    Only summary numbers may leave the job. The pinned row now requires an
    applied rule, a net pair and a search in each model. A missing rules file
    or incomplete check cannot establish agreement.
  - Record elapsed time and peak memory on the two-core benchmark VM in
    [BENCHMARKS.md](BENCHMARKS.md). The 5 s figure is a target. Item 4
    also remains open.
- **Settled from item 14.**
  - Chorded arcs on walls: chords stay within 0.1 um of the arc (`kChordError`), so a wall's
    excess is negligible.
  - Speed: the pruning and the network above.

### Group G: the edit loop

#### 16. Incremental re-check

**Why:** reading is two thirds of a run (1.2), so incremental checking is first incremental
reading.

**Do:**
- `hyperdrc --watch BOARD` and `--serve` (JSON over stdin/stdout): one process keeps the
  board, connectivity, grid and findings.
- On change: hash the text of each top-level item (item 5's scan gives the extents); re-parse
  only changed items; diff by uuid into added, removed, changed.
- Re-check only what the change can reach: pairs in the grid cells the changed shapes touch
  (old and new position), their single-item checks, the connectivity clusters they are or
  were in, fills they lie under. Findings are kept per item pair so removed ones drop out.
- Full re-check, by rule, when the change touches anything global: rule files, stackup, net
  classes, a rule area or courtyard used by an area function, or more than a set fraction of
  the board.

**Tests:** the correctness gate: random edit sequences (move, add, delete, re-net, refill),
each step's report byte-identical to a fresh full run; the same under TSan and as a fuzz
target; protocol tests for `--serve` (malformed request, board deleted, board replaced).

**Done when:** the differential test is green in CI. *Target:* Jetson, one track moved, 50 ms
or less from file change to report.

#### 17. Plugin on the serve mode; IPC spike

**Why:** the plugin starts a new process and forces a save for every check; item 16 removes
the first cost, and item 1 measures the second.

**Do:**
- The action plugin (`kicad_plugin/hyperdrc/action.py`) keeps a `--serve` process per board
  and reuses it between runs.
- Findings shown as a list that selects and zooms to the items; markers if the API allows.
- A spike, time-boxed to a day and decided by item 1's save timings: read the board through
  KiCad 10's IPC API with no save, and measure it against save plus incremental read on
  Jetson. Write the result in `BENCHMARKS.md` and a recommendation in `ROADMAP.md`; build it
  only if it wins.

**Tests:** plugin unit tests with a fake serve process (start, reuse, crash and restart,
board switched).

**Done when:** the unit tests pass, the spike result is recorded, and a second run from
KiCad's editor on an unchanged board answers from cache. The last needs KiCad's editor: say
plainly in the pull request whether it was tried, and ask Lee to try it if not.

### Group H: the long tail, by count

#### 18. Connection width, intersecting zones (done 2026-12-30)

**Why:** 193 `connection_width` findings on vme-wren, and necks in pours matter on a 123 A
board. `zones_intersect` 14.

**Do:**
- `connection_width` (`drc_test_provider_connection_width.cpp`): narrow necks in same-net
  copper, with tracks, pads and fills taken together per net and layer. Read KiCad's
  algorithm first. Use the polygon union from item 79 for merged copper.
- `zones_intersect`: copper zone outlines with the same net and priority that touch
  or overlap on a shared layer. KiCad treats all zones without a net as one net.
- Fixtures for both.

**Tests:** unit tests per neck shape (track to pad, pad to fill, fill to fill).

**Done when:** 0 missed and 0 extra for both types.

On 2026-12-30, both checks matched KiCad 10.0.9 on 13 demo boards and
272 fixtures. The width check joins tracks, vias, pads and saved fills for each net and layer.
It uses the project minimum, the `--min-connection-um` option and custom rules.
The fixtures include track-to-pad, pad-to-fill and fill-to-fill connections,
thermal spokes and a rotated custom pad. The test `connection_odd_pads` checks
how KiCad rounds half the pad height. The test `connection_witnesses` checks
an arc with an odd width and a footprint zone without a reported ID.
The check marks the result incomplete if it cannot convert a shape or if the
selection of items can change a finding. See `connection_silent` for two rules
that both suppress a finding and `connection_polygon_arc` for a custom pad.

The zone check excludes rule areas and teardrops. It reports each shared enabled
layer. The comparison counts the findings for each pair when KiCad omits a layer.
KiCad can omit the identifiers of footprint zones. HyperDRC marks a pair incomplete
if a detail of 50 nm or less or a 1 nm shift at a self-intersection can change
the result. See `zone_tip`. The `zone_detail` board checks a separate square
and a confirmed intersection inside the same bounding box.
The test `zone_arc_rounding` checks a touch and a gap of 1 nm at the top of an arc.

#### 19. Silkscreen (done 2026-12-31)

**Implementation on 2026-12-30.** The checker compares silkscreen items with each other, the board
edge and mask openings. It reports all three types in both report formats.

**Why:** 751 findings on 7 boards, the largest checkable family by count, all warnings.

**Do:**
- Read silkscreen graphics and text (text geometry from item 12).
- `silk_overlap`, `silk_over_copper`, `silk_edge_clearance`
  (`drc_test_provider_silk_clearance.cpp` and the silk part of `edge_clearance`), including
  the solder-mask apertures of pads where KiCad tests silk against them.
- Fixture `silk`.

**Tests:** unit tests per type and per silk item kind.

**Done when:** 0 missed and 0 extra for the three types.

#### 20. Solder mask bridges (done 2026-12-31)

**Implementation on 2026-12-30.** The checker calculates the mask openings from the local margins
and the minimum web width. It checks which nets each opening exposes.
The bridge check compares the original shapes. A positive minimum web
width also requires a union of the openings for the silkscreen check.

**Curve check on 2027-01-01.** We verified that the mask union uses the
item 83 converter for pads, vias, tracks, graphics and text strokes.
The reader now uses `polyset::arc_chain` for arcs in graphic polygons
before it moves or turns the graphic. The check marks the mask face
incomplete if a coordinate exceeds the range of the converter.
See `silk_mask_curves`, `silk_custom_arcs` and `silk_custom_bezier`.

**Why:** 79 findings on 5 boards; errors on three of them (One-Air-Max and two fixtures).

**Do:**
- `drc_test_provider_solder_mask.cpp`: mask apertures of pads, vias and graphics with
  expansion as KiCad resolves it (board, footprint, pad), `solder_mask_min_width`, bridges
  between apertures of different nets, and the board's "allow bridged apertures in
  footprints" setting.
- Fixture `mask`.
- Use the polygon union from item 79 where the check needs it.

**Tests:** unit tests of expansion resolution and of each bridge case.

**Done when:** 0 missed and 0 extra for `solder_mask_bridge`.

### Group I: parity upkeep

The nightly run is the gate that finds what the fixtures do not. It is red. These items make it
green and keep it green. Read KiCad's code at the tag before each correction.

#### 21. Nightly parity: the creepage differences (done 2026-12-24)

**Why:** The nightly run found 34 seeds with a creepage difference from 2026-11-22 to
2026-12-22: 17 missed, 12 extra, and 5 with the two kinds. Issue #22 lists the seeds. A KiCad
behaviour that HyperDRC does not match is a bug ([AGENTS.md](../AGENTS.md)).

**Do:**
- Run each seed again with `tools/parity_fuzz.py run --seeds N`. Record the shrunk board.
- Put the seeds into groups, one group for each cause.
- For each cause, read KiCad's code at the tag and get KiCad's answer from `kicad-cli`.
- Correct HyperDRC. Add an entry to `tools/parity_fuzz_ignore.json` only when KiCad gives
  different answers for one file.
- Add one board for each cause to `tests/kicad`, with a `why` in `expect.json`.

**Tests:** A unit test and a fixture board for each cause.

**Done when:** All 34 seeds give `ok` or `kicad_varies`, and each cause has a fixture.

**Done (2026-12-24, KiCad 10.0.9).** `tools/parity_fuzz.py run` gives `ok` for 33 of the 34 seeds
and `kicad_varies` for one (103947560). Before this item 28 of them did not agree. The causes, each read in
`drc_test_provider_creepage.cpp` and `drc_creepage_utils.cpp` at the tag 10.0.9:

| Cause | Seeds | Fixture |
|---|---|---|
| 1. KiCad's limit is the largest creepage of all the rules when a rule has a condition. HyperDRC used the limit of the net pair. The limit changes which connections KiCad draws, because KiCad leaves the half width of an arc out when it sifts the shapes by distance. | 103919167, 103920521, 103925654, 103926406, 103927936, 103929510, 103931215, 103944290, 103949106, 103961407, 103964370, 103967820, 103968601, 103970095, 103978123, 103983290, 104003849, 104006079, 104024188 | `creep_target`, `creep_target_alone` |
| 2. Copper to the wall of a round hole or cutout, to a slot end and to a corner of the board's edge. HyperDRC used the surface distance. KiCad compares the limit with the distance of the centres, gives copper over a wall the weight 0, and measures from a corner under a track to the side of the track. | 103901753, 103906493, 103929539 | `creep_edge_copper` |
| 3. A round-rect pad with an inner rectangle of no width or no height. KiCad has fewer strokes at its ends. | 103893554, 103948442, 103965768, 103993726, 103999068, 104013489, 104026356 | `creep_round_rects` |
| 4. KiCad 10.0.8 read freed memory for an arc and a track. KiCad 10.0.9 does not. HyperDRC agreed with 10.0.9 before this item. | 103923973, 103947785, 103997166, 104023885, 104037302 | `creep_kicad_arcs` (item 15) |
| 5. KiCad gives different answers for one file (`kicad_varies`). Two paths between the same nets are the shortest: a track to a pad, and a via to a via, each 0.0504 mm. A rule applies only to the pad. KiCad measures one path, and `CREEPAGE_GRAPH::Solve` selects between equal paths by heap address. | 103947560 | none: a unit test in `test_drc_creepage.cpp` keeps the input |

- *Cause 4 is a conclusion, not a measurement.* The five seeds were extra findings with KiCad
  10.0.8. They give `ok` with 10.0.9 and with HyperDRC before this item. Each has a finding
  between an arc and a track. 10.0.8 was not run again.
- *Seed 104013489* also has a `drill_out_of_range` difference, for which KiCad's answers vary.
- *Seed 103893554* is not one of the 34. The edit history of issue #22 has it (2026-11-21, an
  extra creepage finding of 0.1995 mm).
- *Found by probe boards, not by a seed.* 34 boards of 80 cases each put copper at round holes,
  slots, cutouts, corners, round-rect pads and arcs. The boards are not in the repository; their
  causes are fixtures. They showed three more causes, now corrected:
  - KiCad does not test the steps from one point of the board's edge to another against tracks
    (`creep_edge_track`).
  - KiCad tests the middle of each step against a polygon. The polygon is up to 5 µm inside an
    unplated hole, and up to 2.5 µm to each side of a round cutout. KiCad also ignores a crossing
    less than 50 nm from the end of a step (`creep_round_walls`).
  - KiCad holds a track or a stroke of no length as a segment, not as a circle
    (`creep_zero_tracks`). Before the correction 50 of 320 such cases were different.
- *Combined test of items 21 to 23 on macOS, 2026-12-24.* All 57 test boards and 13 demo
  boards agreed on the findings in scope. All 200 fixed seeds agreed on the first run.
  We also ran the 52 seeds of issue #22 and seed 103893554 from its edit history.
  Of these 53 seeds, 50 agreed on the first run. For seeds 103941488, 103946669
  and 104013489, a repeat run of KiCad matched the original HyperDRC report.
  In earlier runs, seeds 125 and 103947560 also needed a repeat.
- *Review corrections.* At the three slot ends, KiCad calculates the centre of the end arc
  from three rounded points. Using the drill centre missed all three findings at limits of
  2.4898, 1.5363 and 0.2906 mm. The board `creep_slot_limits` tests these limits.
  The board `creep_fine_walls` tests a project `max_error` of 0.001 mm. It gives four creepage
  findings where the default gives two. On `creep_coarse_slot`, the project tolerance
  is 0.600001 mm and the slot width is 0.6 mm. KiCad keeps the slot polygon. This blocks
  a false 0.9948 mm path. A unit test checks the weight of the second path
  from a track to a hole. KiCad uses the weight of the first path.
- *Second review (2026-12-24).* The three slot-end limits agree with KiCad to 1 nm: 2,489,743,
  1,536,214 and 290,540 nm. 70 probe boards of 80 cases, at seven values of `max_error`
  from 0.0001 to 1 mm, showed three more defects. They are now corrected:
  - HyperDRC used the tangents of the two end circles as the sides of a slot. KiCad's sides
    go between the ends of the arcs, some nm away. A tangent can cross such a side, and then
    HyperDRC found no path along the slot (`creep_slot_sides`, 1.9760 mm).
  - HyperDRC did not connect copper to the ends of a side when two connections reached the arc.
    KiCad holds these ends as points and always connects to them (`creep_slot_sides`,
    1.0196 mm; HyperDRC gave 1.1209 mm).
  - A round cutout has no polygon in KiCad when its radius is below half of `max_error`. KiCad
    then tests only the crossings of its wall. HyperDRC tested that wall exactly
    (`creep_small_cutouts`).
  With these corrections, 472 findings on the 59 test boards and 812 on the 13 demo boards
  match KiCad 10.0.9. There are no missed or extra findings.
- *Seed 103947560, repeated.* KiCad checked six copies of the same file, in folders with names of
  different lengths. One answer agreed with the one HyperDRC report. Five had one more finding,
  0.0504 mm of rule `c6`. HyperDRC takes the path with the lowest UUID, here the two vias.
- *Nightly seeds 104056804 and 104059010 (2026-12-24).* Each has copper that touches a track, and
  a path of 0 mm in KiCad. HyperDRC gave no finding for the first and 0.1011 mm for the second.
  They have two causes, both within 1 nm of the centre line of a track:
  - KiCad tests each step against the tracks with `SEG::Intersects` on whole nanometres, with no
    tolerance. HyperDRC stopped a step that passed less than 0.5 nm from a track. In seed
    104056804 the step passes 0.145 nm from the end of the track.
  - KiCad truncates the nearest point of two segments (`closestPointOnSegment`). HyperDRC rounded
    it. In seed 104059010 the rounded point is the end of the track, and the step has no length.
    The same error gave 0 mm for two pads that overlap at a round cutout, where KiCad gives
    0.3567 mm.
    The direction of the edge counts too: KiCad starts the edges of an axis-aligned rect pad at
    its lowest corner, and HyperDRC ran them the other way round. KiCad also keeps the position
    along the edge in single precision, and HyperDRC did so for only a part of the calculation.
  A step of no length meets each track that has the step in its bounding box, because KiCad then
  finds the two segments on one line. A via that touches the side of a turned track thus gives
  no finding. HyperDRC now does the same. It also keeps the fractions of a nanometre that KiCad
  keeps in a connection from a segment to a circle, and converts angles in KiCad's order.
  The board `creep_track_ends` has these cases. On 37 probe boards of 80 cases each, with copper
  that touches or overlaps a track, and on the 70 boards of the second review, all distances
  agree with KiCad 10.0.9. On 11 of the 37 boards, each track ends at the edge of a pad or of
  another track with no net: before this correction, 179 of these 880 cases were different.
- *Not corrected: cutouts that overlap.* KiCad does not follow the wall of a cutout inside
  another cutout (`m_hasOverlappingCutouts`). HyperDRC does (`creepage.hpp`). Its paths are
  then too short. On two probe boards of 40 pairs, 79 of the 80 distances differed. HyperDRC gave
  a smaller distance each time, for example 1.4039 mm where KiCad gives 2.0306 mm. This can
  give a false finding. It does not hide one. No seed of issue #22 has this cause.

#### 22. Nightly parity: the extra `hole_to_hole` findings (done 2026-12-23)

**Why:** 13 seeds give a `hole_to_hole` finding that KiCad does not give. Most of them shrink to
3 or 10 items and no rule.

**Do:**
- Run each seed again and compare the two holes. Record the distance in nm.
- A tie in 1 nm is a generator fault, because hole to hole ties are not ported. Correct the
  generator, then do item 28.
- If the cause is not a tie, read `drc_test_provider_hole_to_hole.cpp` at the tag and correct
  HyperDRC.
- Add a fixture board for the cause.

**Tests:** A unit test for the cause. A generator test that no hole pair is nearer than the tie
band, if that was the cause.

**Done when:** All 13 seeds give `ok`, and the cause is written in this section.

**Done (2026-12-23):** The 13 seeds have one cause. It is a tie, and thus a generator fault.

- *The seeds.* 103898415, 103905608, 103915302, 103915440, 103940785, 103974012, 103978434,
  103978455, 103983876, 104002009, 104022306, 104035599 and 104048837. The nightly run of
  2026-12-23 (run 51230681770) had no mismatch, so it adds no seed.
- *The cause.* Each board has two vias at an angle that is not on the axes. The gap between the
  holes is 0.03 to 0.45 nm less than the limit. The limit is the rule less 500 nm. KiCad 10.0.9
  rounds the distance between the centres to a whole nm (`VECTOR2I::EuclideanNorm`, in
  `testHoleAgainstHole` of `drc_test_provider_hole_to_hole.cpp`). The gap is then equal to the
  limit, and KiCad gives no finding. HyperDRC compares the exact distance and gives one.
- *Why the generator made it.* `m_via_via` kept a hole gap off a tie only when it selected the gap
  for the holes. In these boards it selected a copper gap of -500 nm. The two annular rings
  together were as wide as the hole to hole rule, so the hole gap was also at its limit.
- *The correction.* `Gen.off_hole_ties` in `tools/parity_fuzz.py` moves the second via when the
  hole gap is in 4 nm of a limit. The gap is then 6 nm less than the limit, and the two checkers
  give the finding. It uses no random number, so all other boards stay the same.
- *Tests.* `test_hole_seeds_were_ties` shows the tie on each of the 13 boards without the
  correction. `test_turned_holes_keep_off_ties` finds no hole pair in 3 nm of a limit on these
  seeds and on the seeds 0 to 399. `tests/kicad/hole_spacing_limit` and a unit test hold the
  limit: on the axes, at the limit and 1 nm nearer; at an angle, 6 nm on each side.
- *What stays.* HyperDRC still gives a different answer from KiCad at such a tie on a real board.
  Item 28 ports the comparison. It must then remove `off_hole_ties`. The 13 seeds then make
  their first boards again, and those boards test the port.

#### 23. Nightly parity: the five single seeds (done 2026-12-24)

**Why:** Five seeds each show a different fault: 103902843 (missed `clearance`), 103913726
(extra `via_diameter`), 103941488 (extra `microvia_drill_out_of_range`, missed
`drill_out_of_range`), 103946669 (missed `track_width`) and 104042263 (extra `clearance`, missed
`shorting_items`).

**Do:**
- Do the steps of item 21 for each seed.
- For seed 103941488, read how KiCad 10.0.9 decides that a via is a microvia.
- For seed 104042263, read how KiCad decides between a short and a clearance finding.

**Tests:** A unit test and a fixture board for each of the five causes.

**Done when:** The five seeds give `ok`.

**The causes (KiCad 10.0.9).** The five seeds have three causes.

| Seed | Night | Cause | Correction |
|---|---|---|---|
| 103902843 | 2026-11-23 | HyperDRC: an arc was on the exact circle | HyperDRC uses KiCad's circle |
| 104042263 | 2026-12-21 | The comparison: two different boards | KiCad checks the saved file |
| 103913726 | 2026-11-25 | KiCad: the net of a group comes from memory order | More reruns of KiCad |
| 103941488 | 2026-12-01 | The same | The same |
| 103946669 | 2026-12-02 | The same | The same |

- **The circle of an arc.** `CalcArcCenter` (`trigo.cpp`) moves the centre to a multiple of 100 or
  10 nm when that is inside its error estimate. `SHAPE_ARC` measures the radius from the start
  point. In seed 103902843 the centre moved by 29 nm, and the gap went from 149,503 nm to
  149,486 nm. The limit is 149,500 nm. On boards with 180 arcs near the limit, 22% to 28% of the
  answers were different before the correction. After it, all answers were equal for arc
  tracks, custom pads (0, 30 and 137.5 degrees) and arcs of a turned footprint's outline. One
  outline arc was different, at a tie of less than 1 nm (item 26). The code is
  `src/kicad_arc.cpp`; the board is `arc_centres`.
- **An arc with an unusual mid point** (found in the review of the same code). KiCad keeps a graphic
  arc as a centre and two ends. When the mid point in the file is far from the middle of the arc,
  `EDA_SHAPE::SetArcGeometry` exchanges the ends, and KiCad then has the rest of the circle.
  HyperDRC now does the same for outline arcs and custom pads. KiCad itself writes the middle.
- **Two different boards.** The harness used KiCad's report from the run that fills the zones and
  saves the board. That report is for the board in memory. In seed 104042263 a pad of a turned
  footprint is 1 nm away in the saved file: a short in memory, and a clearance finding in the
  file. KiCad on the saved file agrees with HyperDRC. KiCad thus runs two times on a board with
  zones. The board is `turned_pads`.
- **The net of a group.** Two touching items have different nets and no pad. KiCad takes the net of
  the item with the lowest address (`CN_CONNECTIVITY_ALGO::SearchClusters`), and the net selects
  the rule. KiCad gave the two answers for one unchanged file for seeds 103941488 and 103946669,
  and for seed 125, one of the 200 fixed seeds. The three folder names that the harness tried were
  not sufficient. It now tries up to 26 combinations of 23 folder lengths and five glibc allocator settings.
  A seed is set aside only when a full report from KiCad is equal to HyperDRC's report on the
  original file. HyperDRC does not run again: a change in its own answer must stay a mismatch.
  No ignore entry was added. A board without a pad in the group cannot hold a constant answer,
  so `net_of_group` has one pad in each group.
- **Seed 103941488 and microvias.** KiCad uses the type of the via (`PCB_VIA::GetViaType`). HyperDRC
  does the same. Only the net was different.
- **Seed 103913726.** All 16 runs with KiCad 10.0.9 (macOS 10, Linux 6) agreed with HyperDRC. The
  second answer was not seen for this seed. The cause comes from KiCad's code and from seed 125,
  which shows the same difference.

**Incomplete arc checks at item 23.** Of 50 tracks within 80 nm of the limit,
28 gave a different answer for an outline polygon. KiCad measured the chords.
On `polygon_arc`, it measured 0.1992 mm against a minimum of 0.2000 mm.
KiCad also found a short on `large_arc` and an edge violation on `large_circle`.
The checker marked these boards and three-point circles as incomplete. Item 26
adds the missing geometry and puts these boards in the comparison.

**Results on 2026-12-24 with the harness of this item.** Each of the five seeds gave `ok`, but
seeds of the third cause do not give it in each run: KiCad's first answer can be the other one.
Then the result is `kicad_varies`: KiCad gave HyperDRC's full answer for the same file in another
memory layout. No run gave a mismatch.

| System, with the reruns of KiCad only | `ok` | `kicad_varies` |
|---|---|---|
| macOS | the other four seeds, 125 | 103941488 |
| Linux (`kicad/kicad:10.0.9-full`) | the other four seeds, 125 | 103941488 |

Seed 103941488 gave `ok` in a different run on macOS. For seed 125 on macOS, KiCad's first answer
from a folder name of 2 characters had one `via_diameter` finding less than HyperDRC, and a rerun
gave HyperDRC's full answer. With a different finding removed from HyperDRC's report, no rerun
agreed with it.

**Review corrections.** The comparison now fails on a severity difference or a nonzero
KiCad exit code. Both reports must have a valid list of violations. The KiCad report must
also have the DRC header for the same board, all severities, units in mm and all three
lists of findings. The version must agree with `tests/kicad/expect.json`. For each type
in scope, the report must give the correct number of items with valid UUIDs. A report
with only `{"violations":[]}` cannot clear a missed finding.
The severity check exposed a difference on seed 148. KiCad checks the clearance rule,
but uses the board severity for shorts between pads and between tracks and pads.
The board `short_severity` tests both shorts and a clearance warning. On `short_ignored`,
KiCad reports all three as clearance warnings. The boards `crossing_no_shorts` and
`crossing_no_holes` test when KiCad skips track crossings. The CI comparison now uses
`--max-severity-diff 0` for the test boards and demos.
The CLI also reports `complete`. The random test requires this field to be true.
An independent finding can give exit code 2 when a creepage check is incomplete.

KiCad writes UUIDs in lowercase even when the board uses uppercase letters. The comparison
uses lowercase for valid UUIDs in the board and both reports. All three findings on
`short_severity` agree when the board uses uppercase UUIDs.

After 199 shorts, KiCad can report an overlap as a clearance with a gap of zero
(`testPadAgainstItem`). The comparison checks all 199 distinct short pairs first.
To count a clearance as evidence for an additional short, both reports must identify
the same two pads, nets and severity. The pads must have different nets and touch or
overlap. Both tools must give an actual distance of zero and agree on a positive
clearance to KiCad's displayed precision. The layer of each surface-mount pad must
agree. A duplicate or a difference in this evidence leaves the clearance as missed.
The CI test generates 230 overlapping pad pairs and checks for 199 matches and 31 pairs
beyond the limit.

#### 24. Failed seeds become a permanent list (in progress)

The list reached 126 seeds on 2026-12-28, including 15 from the Group L
nightly run. Run 52239740761 added four cases covered by
`graphic_chain_limits` and `npth_via_clearance`.
The first 53 came from issue #22.
The edit history has seed 103893554. The comments have the other 52.
The groups below include later cases from that issue.

The nightly runs of pull requests #25 and #26 on 2026-12-24 gave 14 more.
In 12 of them, KiCad reported one pair as an error on one layer and as a warning
on a different layer. The comparison kept the last severity in KiCad's report.
HyperDRC kept the rule with the largest minimum, also when it was only a warning. Both now keep
the error (`severities` in `tools/bench.py`, `most_severe` in `src/drc.cpp`). The board
`layer_severity` tests this. The other two seeds (104056804 and 104059010) were creepage
mismatches within 1 nm of a track (item 21, `creep_track_ends`). Both are corrected and in the
list.

The [scheduled run on 2026-12-24](https://github.com/lfarrand/hyperdrc/actions/runs/51553883212)
also found three cases outside that list. We used the generator from `7193157` and
KiCad 10.0.9 to check them again. All 46 findings in scope agreed on `d1eaa161`.

- For 104058521 and 104058549, the old checker missed a path from a track to a custom pad.
  KiCad uses the largest creepage limit when a rule has a condition (item 21).
  When we reduced the 1 mm limit to 0.45 mm and 0.1 mm respectively, both tools
  dropped the same paths.
- For 104056793, both versions of HyperDRC agreed with KiCad 10.0.9.
  Both found a 2.2986 mm path from a track to an arc. The earlier extra finding
  could be related to the KiCad defect in item 21, cause 4. We could not confirm this.

Pull request #31 adds six seeds for copper graphics. The combined routing and
graphics checks add seed 104063746 for a track beside a curve.
Pull request #37 adds nine seeds for courtyard offsets, bores and arc connectivity.
Pull request #35 adds five seeds for the track endpoint distance test.
Pull request #30 covers ten more seeds. Two cover the track angle calculation (item 27).
Five test the order of the arcs in the connectivity check. Seed 104061373 tests
the annular width of a turned pad. Seed 104064934 tests a buried via next to a
circular cutout. The `round_edge_via` board keeps the original geometry when
the generator changes. Six more seeds cover the copper graphics and geometry checks
of pull request #31.

Seed 1571 keeps a track 1 nm from a fully rounded pad on B.Cu.
On `55966121`, an extra stroke of zero length at the right end of the pad
gave a short. KiCad 10.0.9 and `a66b7d75` reported a clearance warning.
The generator for pull request #31 keeps the same pad, track and rule.

The [run on 2026-12-27](https://github.com/lfarrand/hyperdrc/actions/runs/52033100414)
found one extra clearance violation on seed 104070890. The inner rectangle of a
rounded pad had zero height. KiCad removes consecutive duplicate corners before it
draws the four strokes. The extra stroke at the right end changed the distance
at the limit. The `roundrect_ties` board tests both orientations at the limit
and 1 nm on each side.

In pull request #49, seed 104063293 tests a zone outline against a rule
area. The generator on this branch omits that zone. The `zone_query_track`
board keeps the query. The Ubuntu package of KiCad 10.0.9 uses the result
of a clearance rule for the keepout check on the same layer. See
[the architecture notes](ARCHITECTURE.md) for the difference between packages.

PR #57 added four more cases in `27501f2a`. Seeds 104070195 and 104071134
check the creepage witness and the parent bounding box. Seeds 104072257 and
104072316 check the bounds of rounded rectangles for clearance and connectivity.

The scheduled run on 2026-12-25 failed (51762982426). The runs on 2026-12-26
and 2026-12-27 passed (51925173787 and 52087655532). That gives two consecutive
passes. The scheduled runs on 2026-12-28 (52274466377, six seeds) and 2026-12-29
(52496140878, three seeds) then reported new failures in issue #22.

On 2026-12-30 we added the last four of those nine seeds to
`tools/parity_seeds.json`. This brought the list to 142 seeds. All four passed with
the current generator and KiCad 10.0.9 on Linux x86-64. We also tested the
reduced boards from both runs with the original revisions and `7e03f3a`.

- On `12908cd`, seed 104075323 gave an extra edge clearance finding.
  The stroke touches the edge, but the disc is 0.075 mm from it. KiCad
  stops at the 0.05 mm search limit. See `graphic_chain_limits`.
- On `12908cd`, seed 104078339 missed a hole clearance finding. KiCad
  checks the unflashed NPTH pad against the blind via drill. See
  `npth_via_clearance`.
- On `e53e08c`, seed 104082728 gave an incomplete creepage check near a
  round cutout. KiCad found no path from the outer circle of the arc or
  either end cap. See `creep_kicad_arcs`.
- For seed 104084936, two concentric arcs collide in only one order.
  KiCad can skip that order when it compares item addresses. On the same
  saved two-arc board, four of 12 KiCad runs reported a missing connection.
  The other eight agreed with the single HyperDRC report. HyperDRC checks
  both orders.

The nightly workflow now has one concurrency group for each pull request, because a
push to one pull request cancelled the run of a different one. The pull request job checks the list
after seeds 0 to 199. Each failed nightly run adds JSON records to the issue.
Confirm the cause before you add a record to the list. Three consecutive scheduled
runs must pass. A run on a pull request does not count.

**Why:** A seed that failed one night is not run again. The same fault can come back and stay
hidden for weeks.

**Do:**
- Add `tools/parity_seeds.json`: each seed that failed, with its date and its cause.
- Run these seeds in `kicad-compare` on each pull request, after the 200 fixed seeds.
- Make the nightly job add each new failed seed to its issue comment in the format of that file.

**Tests:** Python tests for the file format and for the step that runs the list.

**Done when:** The file holds each seed of issue #22, `kicad-compare` runs them, and three
scheduled nightly runs in sequence are green.

**Items 26 and 27 on 2026-12-30.** Seeds 502, 1884 and 2470 brought the
list to 145 seeds. All 145 matched KiCad 10.0.9 on Linux x86-64. Of these,
144 matched on the first run. For seed 104063752, KiCad gave the same result
as HyperDRC when the harness repeated the KiCad check on the same file.
The next 12 entries cover seed 5319 and the 11 failures of the 30 December
nightly run. The list then had 157 seeds. For the original seed 104085100, a repeat in a
folder with a two-character name gave the same connectivity report as HyperDRC.
The choice of net for two touching tracks without a pad depends on heap
order. On Ubuntu 24.04 with glibc 2.39, KiCad gave both answers on copies
of this board. The harness now also varies the thresholds for mapping
allocations and releasing heap space. It accepts a repeat only if the
full KiCad result matches the original HyperDRC report.
That board had two independent groups of touching tracks without pads.
To keep the single group in seed 103941488, `m_joint` keeps the first
joint with two different non-empty nets on each board. At later such
joints it gives the second track no net. The random draws stay the same.

**31 December 2026.** Seed 104093288 brought the list to 168 seeds.
KiCad 10.0.9 crashed in `GetConstituentClass` during the zone fill.
The zones on In1.Cu and In2.Cu each apply a clearance rule that calls
`hasComponentClass('Gamma')`. Two workers can replace the same entry in
the component class cache while one still uses it. The fuzzer now sets
`MaximumThreads=1` in a temporary KiCad configuration for the fill.
Both checkers still read the same saved board.
Item 24 still requires three consecutive successful scheduled runs.

**1 January 2027.** Seeds 2027045308 and 2027046725 brought the list to
215 seeds. The boards `dangling_arc_radius` and `pad_ring_paste` test the
radius that KiCad uses for a track end and the size of a rotated custom
pad. Seeds 104097207, 104099124 and 104099818 brought the list to 218.
The boards `annular_front_ratio`, `thermal_pad_union` and `tie_arc_centre`
test the front layer corner ratio, the outline of a custom pad at half
the thermal gap and the graphic named in a net-tie short.
These local tests do not count as scheduled runs.

#### 25. Move the baseline to KiCad 10.0.9 (done 2026-12-27)

**Baseline selection (2026-12-23).** Lee selected 10.0.9 for all remaining work. CI and the
nightly job use the same packages. On each of `fuzz_found` and `creep_renet`, KiCad selected
two different nets in eight runs from different directories. A pad now sets the net in each
fixture. The tests in `tests/python/test_tools.py` also run the two original boards without
these pads.

**Source review (2026-12-25).** The review covered the subjects and file lists of all
117 commits. Eight changed `pcbnew/drc` or `libs/kimath`. The review also covered the
reader, project settings, rule compiler, connectivity and zone fills.

| KiCad change | Effect in HyperDRC | Test board |
|---|---|---|
| `9d59b8a` | Both programs select the nearer end of the arc at 5.76 mm. | `creep_arc_ends` |
| `491ebde` | The creepage check excludes copper that a bore removes completely on a layer. | `creep_backdrill` |
| `f22013e` | The reader tests for a straight arc before rotation. | `track_shape`, `straight_graphics` |
| `37f7dd4` | Class names set the order for equal priorities. | `literal_classes` |
| `8d1aa23` | The reader accepts an unquoted numeric net name on a legacy pad. | `numeric_pad_net` |
| `80bcc39` | A call with more than 100 arguments invalidates the rule file. | `rule_stack` |
| `e93f59d` | The checker tests each saved island of a zone without a net. | `zone_islands` |

Item 84 extends these checks to backdrills, tertiary drills, counterbores and
countersinks. The report is incomplete if KiCad omits a pair that breaks a
rule near a bore. In KiCad's creepage model, the report is also incomplete
if the checker cannot tell whether the bore removes the full pad. In the
physical model, a path down a bore to the remaining plating can be outside
the search. The checker marks the report incomplete for nearby copper.

Items 20 and 81 cover mask rules. Item 64 covers the `fromTo()` cache.
Item 54 covers outline markers. Items 11 and 12 cover text checks.

**Comparison.** The [local test](BENCHMARKS.md#kicad-1009-comparison-for-item-25)
matched 1,472 findings on 76 fixtures and 13 demos. On pull request #30 at `d1eaa161`,
`kicad-compare` and `parity-nightly` passed with KiCad 10.0.9. Of 5,000 seeds,
4,993 matched directly. For the other seven, a second or later KiCad run matched
the original HyperDRC report. This pull request run does not count as one of the
three scheduled runs in item 24.

**Why:** KiCad 10.0.9 has the tag date 2026-12-11. It has 117 commits after 10.0.8. Some of them
change DRC. The creepage path from a segment to an arc is stored by value. Backdrilled copper is
not in the creepage graph. Collinear arcs are loaded as segments. A net class pattern can be
plain text.

**Do:**
- Store the 10.0.9 packages in `lfarrand/kicad-packages` (section 6).
- Change the version in `ci.yml` and in `expect.json`. Run `kicad-compare`.
- Read each DRC commit between the two tags. Correct HyperDRC for each change of behaviour.
- Check the path between a track and the end of an arc (item 15).
- Change the version in [AGENTS.md](../AGENTS.md), `README.md` and the documents.

**Tests:** A fixture board for each change of behaviour.

**Done when:** `kicad-compare` and one nightly run of 5,000 seeds are green with KiCad 10.0.9,
and no document names 10.0.8 as the baseline.

#### 26. KiCad's integer ties: arc tracks and curved board edges (in progress)

**Why:** With ties permitted on all turned geometry, 26 of the seeds 0 to 599 gave a difference
(item 3, measured on 2026-11-19). 22 of them had arc tracks and one had a curved board edge. The
generator used to keep these shapes a few nm from a tie.

**Do:**
- Port the arc collisions of `libs/kimath/src/geometry/shape_collisions.cpp` and `shape_arc.cpp`
  at the tag, step for step.
- Read Bezier curves on Edge.Cuts. Item 23 marked those checks incomplete
  (`outline_curve()` in `tests/kicad/make_boards.py`).
- Reproduce the polygon chords in the edge clearance check and the two chords used
  by `SHAPE_ARC::Collide` at a radius of `INT_MAX / 2.0` nm or more. Do this for circles
  also (`large_circle()` in `tests/kicad/make_boards.py`). Check three-point
  arcs with equal ends and a different midpoint. Run all the reduced cases from
  item 23 before removing the incomplete status.
- Use them where a distance is in 1 nm of the limit.
- Let the generator make exact ties for arc tracks and curved edges.

**Tests:** Each ported function with values calculated by hand. `fuzz_kicad_int` includes the
new functions.

**Done when:** The seeds 0 to 3,599 give no difference with arc ties permitted.

**Implementation.** The checker uses KiCad 10.0.9's integer tests for arcs
against segments, circles and other arcs. The generator now selects contact, the effective
limit and distances 1 nm on each side. The `arc_ties` board tests the different answers
at equality. It also tests chords of 299499, 299500 and 299501 nm in both directions.
For a 0.2 mm segment or drill, only the first chord permits the disc test.
The routed arc must also have a positive sweep. KiCad orders the ends of the
board and footprint drawings before it builds the copper.
The other boards in `ARC_BOARDS` test circular cutouts, polygon chords,
Bezier edges, large radii and full circles.

**Verification on 2026-12-30.** All 3,600 seeds from 0 to 3,599 matched
KiCad 10.0.9 on Ubuntu x86-64 with exact arc and polygon ties enabled.
Of these, 3,571 matched on the first run. For the other 29, KiCad gave
the same result as HyperDRC on a repeat check of the same file.
There were no unresolved differences. Item 26 stays open until item 24
meets its requirement for three consecutive successful scheduled runs.

For seed 1884, KiCad uses the midpoint of the adjusted arc and rectangle
points for the net-tie check. This point is outside the pad. Both checkers
now report a clearance of 41,849 nm. For seed 2470, the search box includes
the corners of the rounded rectangle. The arc is 299,499 nm from the edge.
The chords are 300,009 nm away. See `graphic_tie_edges`.

The `ring_pad_search` board tests the integer ring collision in the net-tie
cache, the net-zero pad exclusion and the separate search entries for
a drill, a rounded pad's inner rectangle and its strokes. It also keeps
the filled circle from seed 104085100. At T132 the gap to pad 1 is
0.467852 mm, below the 0.5 mm clearance. The `pad_chords`
board tests the search limit for a large graphic arc, including a drill
whose pad reaches the search box.

**Regression tests for items 26 and 27.** On Ubuntu, KiCad 10.0.9 and
`0ad9d2df` agreed on 3,555 of the first 3,600 seeds. KiCad gave different
answers on repeated runs for 74 of these seeds. Of the remaining 45 seeds,
37 showed errors in the checker. One more seed (335) gave different KiCad
answers. Seven checks stayed incomplete because an arc was near a curved
edge or a hole (item 15).

The `seed_gate_shapes` board tests the rounded corner of an outline, the
bounds of arcs in custom pads and the bounds of rounded rectangles on
copper. It also tests a turned rectangle that has no height. The
`net_tie_collisions` board tests the order of parts at equal distances and
the collision points for arcs and rings. It also tests a polygon that
crosses itself. The generator still selects exact limits. On 2026-12-30,
seed 4975 matched KiCad 10.0.9 with the disabled-layer fixes. Keep item 26
open until item 24 is complete. Item 27 depends on item 26. Both items
still need the full test of seeds 0 to 3,599 on the combined branch.

#### 27. KiCad's integer ties: turned polygons (in progress)

**Why:** At a limit, rounding the squared distance can give a different answer from
rounding the nearest point. KiCad uses both methods for polygons.

**Do:**
- Port the `SHAPE_LINE_CHAIN`, `SHAPE_SIMPLE` and `SHAPE_RECT` collisions at the tag.
- Use them where a distance is in 1 nm of the limit.
- Let the generator make exact ties for these shapes at each angle.

**Tests:** Each ported function with values calculated by hand.

**Done when:** The seeds 0 to 3,599 give no difference with polygon ties permitted.

**Implementation.** The checker and connectivity pass use integer collisions
for turned pads. The generator places tracks and pads at contact and at the effective
limit, and 1 nm on each side. The `polygon_ties` and `zone_ties` boards test the
rounding for pad edges, arc tracks, triangular fills and pairs of pours. The first
board also tests the difference between a missing corner radius ratio and zero.

**Verification on 2026-12-30.** All 3,600 seeds from 0 to 3,599 matched
KiCad 10.0.9 with exact polygon ties enabled in the run for item 26.
For seed 502, KiCad keeps only positive winding when it expands a filled
polygon. This removes the loop that joined two pads. The `graphic_tie_edges`
board tests both loops. The `pad_chords` board tests two more cases.
KiCad rounds the half sizes of an odd slot before subtraction. It uses
the project tolerance at a track end on a chamfered pad.
Item 27 depends on item 26 and stays open with it.

**Track angles.** Seed 27000401 exposed a difference between KiCad 10.0.9 builds.
On two coincident tracks, ARM64 used a fused multiply-add and reported two angles
of zero degrees. On x86-64 the arc cosine gave no valid angle. HyperDRC follows
the x86-64 result on all platforms. The generator now puts these collinear tracks
on an axis. The `track_collinear` board tests cases where both builds agree.
The regression list includes seeds 312 and 1506. All three seeds passed a
separate test on `d1eaa161`.

#### 28. KiCad's integer ties: hole to hole, and creepage (done 2026-12-27)

**Why:** These are the last two shapes that the generator keeps from a tie. Two of the 26
differences of item 26 were creepage.

**Do:**
- Port KiCad's hole to hole comparison at the tag.
- Find where KiCad's creepage code rounds a length. Use the same rounding at a tie.
- Remove the tie band from the generator. Remove the sentence about ties from
  [AGENTS.md](../AGENTS.md).

**Tests:** Tests at the limit, and 1 nm each side of it, for each shape pair.

**Done when:** The generator makes ties for all shapes, and 5,000 seeds give no difference.

**Result.** The generator now permits ties for all shapes. The `hole_ties` and
`creep_ties` boards test both sides of each limit and equality. The 5,000 seeds
on `d1eaa161` passed (item 25). Items 26 and 27 specify a separate seed range.

### Group J: speed, second round

Use the reader and margins from Group B. Start each item with a measurement.
Keep each report byte-identical unless the item specifies a change.

#### 29. A benchmark record for each commit, and a gate (done 2026-12-25)

**Why:** The tables in `BENCHMARKS.md` were measured by hand on 2026-11-17. A slower commit is
found only if a person runs the benchmark.

**Do:**
- Count instructions with Callgrind for three demo boards in `kicad-compare`. An instruction
  count is almost the same on each machine.
- Write the stage times and the counts to a JSON record in the job's artifact.
- Fail the job when a count is more than 2% above `tools/perf_budget.json`.
- A pull request that increases a budget must give the measured cause in its description. Do not
  increase a budget to make the job green.

**Tests:** Python tests for the record and for the comparison. A test with a 5% slowdown put in
on purpose.

**Done when:** The job fails on the slowdown put in on purpose and is green on `main`.

**Implementation on 2026-12-24**

- `tools/bench_history.py` makes the record (`perf.json`), compares it with
  `tools/perf_budget.json`, and updates the budget. An increase needs `--cause`.
- The boards are `video`, `vme-wren` and Jetson. Two runs of each agree to 0.07% or better.
- `self-test` puts a real 5% slowdown into the process (`tools/perf_slowdown.c`). The
  `kicad-compare` job runs it each time, and fails when the gate does not find it.

**CI on 2026-12-27.** Run 52145053580 on `main` recorded the benchmark and
passed the instruction budgets. The test detected the 5% slowdown.

#### 30. Reader: a bit-mask index of the structure (done 2026-12-25)

**Decision:** Stop at the measurement. On Jetson with eight threads, the scan
stage took 4.34% of read time (median of 15 runs at `c616a647`, 3.62% on the
best run). At two, four and eight threads, all median and best-run shares
were below the 10% limit. Two separate NEON bit-mask prototypes with
`vmull_p64` cut scan-only time on Jetson, but saved less than 1 ms (< 1%) in
the full reader and did not beat the item 5 scanner across the three demos.
Keep the item 5 scanner. See
[the measurements](BENCHMARKS.md#item-30-keep-the-item-5-scanner).

**Why:** *Hypothesis.* The method of simdjson stage 1 finds all special bytes of 64 bytes at one
time. Its source measured 1.2 to 5.3 GB/s for JSON (Langdale and Lemire, arXiv 1902.08318; the
simdjson 5.0 release notes). This was not measured on KiCad files. It can fail because KiCad
tokens are short, and the work for each token can be the larger part.

**Do:**
- Measure first: after item 5, record the share of the scan stage on Jetson. Stop if it is less
  than 10% of the read time, and write that here.
- Make masks for `(`, `)`, `"`, the backslash and the newline. Find the bytes in strings with
  the prefix XOR of the quote mask. Use a carry-less multiply where the processor has one.
- Select the SSE2, AVX2, AVX-512 or NEON path when the program starts. Keep the scalar path.

**Tests:** Each path against the scalar path on the fuzz corpus and on random buffers, at each
alignment and at lengths 0 to 130.

**Done when:** The reports are byte-identical, and the scan times before and after are in
`BENCHMARKS.md`.

#### 31. Reader: numbers as integers (done 2026-12-25)

**Why:** *Hypothesis.* A KiCad coordinate is a decimal number in mm with 6 decimals or fewer. It
can become nm with integer arithmetic only. The reader uses `from_chars` and `strtod` now. It
can fail if number parsing is a small share.

**Do:**
- Measure first: record the share of number parsing in the read profile. Stop below 5%.
- Add an integer path for numbers with 6 decimals or fewer. Keep the present path for all other
  numbers.
- Make sure that each number of each board in the corpus gives the same nm value.

**Tests:** The two paths compared on 10 million random numbers and on each number of the fixture
boards.

**Done when:** The reports are byte-identical, and the times before and after are in
`BENCHMARKS.md`.

#### 32. Rule conditions: compile one time (done 2026-12-25)

**Why:** Rule evaluation and `Checker::resolved` are 12.7% of the instructions on Jetson
(section 1.2).

**Do:**
- Compile each condition to a flat program when the rule file is read.
- Calculate a condition that uses only nets one time for each pair of nets, not for each pair of
  items.
- Keep the result for each interned rule item.

**Tests:** A differential test: the compiled program against the present evaluator on generated
rules and items.

**Done when:** The reports are byte-identical on each board, and the share on Jetson before and
after is recorded.

#### 33. Narrow phase: tests in batches (done 2026-12-25)

**Why:** *Hypothesis.* A structure of arrays, with a quick lower limit of the distance for 8
pairs at one time, removes most exact tests. The exact integer test stays the decision. It can
fail if the narrow phase is a small share after item 4.

**Do:**
- Measure first: record the `narrow_phase` share from `--timing` on Jetson, vme-wren and the MPS
  board. Stop below 20%.
- Put segment pairs into arrays. Reject a pair only when the lower limit proves that there is no
  finding.
- Keep the order of the findings.

**Tests:** A differential test against the present narrow phase on generated boards.
Thread-count invariance. TSan.

**Done when:** The reports are byte-identical, and the times before and after are recorded.

#### 34. Thread scaling on Lee's machines (in progress)

The sweep on `6771b35` was before item 6. At eight threads, board construction took
27.9% of the time on Jetson. Connectivity took 22.5% on vme-wren. The host was busy.
The [idle Intel sweep](BENCHMARKS.md#intel-core-i7-10710u-thread-sweep-on-2026-12-29)
with item 6 found one stage over 15% that did not scale. Make board construction
parallel. At eight threads it took 16.4% on Jetson and 19.8% on vme-wren.

**Why:** The first speed figures came from a 2-core machine. Measure which
stages limit the speedup on machines with more cores.

**Do:**
- Add `tools/thread_sweep.py`: it runs 1 to N threads and records each stage time.
- Run it on Jetson and vme-wren on one of Lee's machines. Record the processor and the commit.
- Name each stage that does not get faster, with its cause.
- If one such stage is more than 15% of the run at 8 threads, make it parallel.

**Tests:** Python tests for the tool with a false binary.

**Done when:** The sweep table is in `BENCHMARKS.md`, and each stage that does not scale has a
named cause.

#### 35. Peak memory: measured and limited (done 2026-12-25)

**Why:** `BENCHMARKS.md` has no memory figures for a usual run. Creepage used 3.4 GB on Jetson
with a rule on each pair (item 15).

**Do:**
- Record the peak memory of each board in `tools/bench.py`. Add a column to `BENCHMARKS.md`.
- Release the node trees when the board is built.
- Name the three largest structures on Jetson.

**Tests:** A Python test for the memory column.

**Done when:** The column is in `BENCHMARKS.md`. *Target:* the peak on Jetson is 4 times the
file size or less.

#### 36. Release builds: link-time and profile-guided optimisation (done 2026-12-25)

**Why:** The release build uses `-O3` only. MSVC 19.52 compiled `closest_polygons` incorrectly
at `/O2`, so a new optimisation needs a proof.

**Do:**
- Measure a build with link-time optimisation, then one with a profile. Use only the fixture
  boards and generated boards for the profile.
- Keep an optimisation only if it is 5% faster or more on Jetson.
- Compare the reports of the usual build and the optimised build on each board in CI.

**Tests:** The comparison step is the test.

**Done when:** The decision and its numbers are in `BENCHMARKS.md`, and the reports of the two
builds are byte-identical.

#### 37. Large reports in limited memory (done 2026-12-25)

**Why:** Jetson with a creepage rule on each pair gave 898,725 findings and used 3.4 GB (item
15). KiCad stops at 199 findings of a type (499 for two types).

**Do:**
- Add `--max-per-type N`. The default is no limit.
- Write the findings to the file as they are sorted. Do not keep a second copy.
- When a limit removes findings, the report gives the number removed for each type. The exit
  code does not change.

**Tests:** CLI tests: the limit, the number removed, and the same first N findings as a run with
no limit.

**Done when:** The peak memory of the Jetson run with and without the limit is recorded, and
`--help` and `README.md` describe the option.

#### 38. Select the checks; read only what they use (done 2026-12-25)

**Why:** Each new check makes the reader do more work. A user who wants only copper checks after
an edit must not get slower runs. One user report says that KiCad's DRC on one board went from
more than 10 minutes to 8.5 s without the silkscreen check. This was not measured here.

**Do:**
- Add `--only TYPES` and `--skip TYPES`.
- The reader skips an item kind that no selected check reads.
- The report lists each check that was not selected as not checked. The exit code is then 3 when
  there are no findings.

**Tests:** CLI tests: each type alone gives the same findings of that type as a full run.

**Done when:** A run with `--only clearance` on Jetson is not slower than the run before item
10, and the number is recorded.

**Result (2026-12-24):** 5,564 million instructions and 423 ms of CPU time, against 5,817 million
and 465 ms before (`BENCHMARKS.md`, "One check alone"). The steps to add a check are in
`ARCHITECTURE.md`, "Add a check". Item 10 was not merged at that time: measure again after it.

#### 39. GPU broad phase: go or no-go (done 2026-12-25)

**Why:** *Hypothesis.* A GPU sweep can find candidate pairs faster. Its source measured 55 ms
for 1,097,664 segments, against 12,821 ms for its own R-tree checker (PDRC, DAC 2024; a copied
layout, spacing only). The full check of Jetson is 219 ms on 2 cores, so the transfer to the GPU
can cost more than it saves. This item starts only if item 33 shows that the pair search is the
largest stage.

**Do:**
- Measure the pairs for each second of the CPU path after items 4 and 33.
- Write an estimate of the end-to-end time with a GPU for vme-wren.
- Build a prototype only if the estimate is 2 times faster or more.

**Tests:** None if the answer is no-go. A differential test against the CPU path if a prototype
is built.

**Done when:** The decision and its numbers are in `BENCHMARKS.md` and `ROADMAP.md`.

### Group K: the edit loop, second round

Item 40 supplies standard input. The serve protocol (41) follows the engine (16).
Use that protocol for the plugin (17) before the live editor tests (46 to 49).

#### 40. Read a board from standard input (done 2026-12-25)

**Why:** KiCad's IPC API can give the board of the editor as text. The plugin writes a temporary
file now.

**Do:**
- `--input -` reads the board from standard input.
- The project file and the rule file then come from `--project` and a new `--rules` option. No
  file is found by name.
- A run with `--input -` and no `--project` or `--no-project` is an error with exit code 64.

**Tests:** CLI tests: the report from a file and from standard input is byte-identical. Empty
input and cut input give an error.

**Done when:** The tests pass on Linux, Windows and macOS, and `--help` and `README.md` describe
the option.

**CI on 2026-12-27.** The tests passed on Linux, Windows and macOS in run 52145053580.

- `source` in the report is `-`, because standard input has no file name. The tests compare all
  the other bytes, except `seconds`.
- The reader (`src/sexpr.cpp`) did not change. Standard input gives its text to `read_board`, as a
  file does. Thus the work of item 5 on the reader also applies to standard input.

#### 41. The serve protocol: a specification and schemas

**Why:** A second client (the plugin, a CI tool, HyperRoute) needs a protocol that does not
change without notice.

**Do:**
- Write `docs/PROTOCOL.md`: each request, each reply, each error, and a version number.
- The first message gives the version. The server refuses a version that it does not know.
- Write a JSON Schema for the report and for each message.
- Make sure in CI that the report of each fixture board agrees with the schema.

**Tests:** Python tests that send each request and each malformed request.

**Done when:** The schema step is green in CI, and the plugin uses only messages that are in the
specification.

#### 42. Each check declares its reach

**Why:** Items 7 to 20 and 52 to 103 add checks after the incremental engine exists. A new check
with an incorrect reach gives old findings after an edit.

**Do:**
- Give each finding type one reach in the code: a pair in a distance, a net, or the full board.
- The incremental engine uses only this table to decide what to do again.
- A test fails when a finding type has no reach. It also fails when the edit sequences of item
  16 do not make that type.

**Tests:** The differential test of item 16, for each finding type.

**Done when:** The test covers each finding type in `TYPES`, and [AGENTS.md](../AGENTS.md) says
that a new check adds its reach.

#### 43. Incremental connectivity

**Why:** After item 8, an edit to one track changes the clusters of one or two nets. A full
connectivity pass on Jetson costs more than the 50 ms target of item 16.

**Do:**
- Keep the clusters of each net.
- After an edit, build again only the nets of the items that changed. Include the nets that
  those items touched before the edit or touch now.
- Do the full pass when a zone fill or a pad with no net changes.

**Tests:** Random edit sequences: the clusters are the same as those of a fresh run after each
step.

**Done when:** The differential test is green, and the connectivity time for one moved track on
Jetson is recorded.

#### 44. Incremental creepage

**Why:** Creepage is the slowest check: 49 s on the MPS board in KiCad's model (item 15). An
edit far from the high-voltage nets changes no path.

**Do:**
- Keep each network and the result of each net pair.
- After an edit, search again only the pairs that have copper near the change. "Near" is the
  largest creepage distance, from the old position and from the new position.
- Do the full check when the outline, a slot, a hole or a rule changes.

**Tests:** Random edit sequences on boards with creepage rules: each report is byte-identical to
a fresh run, in the two models.

**Done when:** The differential test is green, and the time for one moved track on the MPS board
is recorded (summary numbers only).

#### 45. A zone refill as an edit

**Why:** A refill in KiCad writes each fill again. Most islands do not change, but all their
text moves.

**Do:**
- Compare the fills island by island, with a hash of the points of each island.
- Check again only the islands that changed, and the items in their boxes.

**Tests:** Random refills in the edit sequences of item 16: each report is byte-identical to a
fresh run.

**Done when:** The differential test is green. *Target:* a Jetson refill with one changed island
gives a report in 100 ms or less.

#### 46. The live board through the IPC API, with no save

**Why:** *Hypothesis.* `Board.get_as_string()` of KiCad 10's IPC API gives the board as it is in
the editor, with the edits that are not saved. A review of the protocol by a third party says
so; KiCad's source was not read. It can fail if the call is slower than a save.

**Do:**
- Measure first: call it in KiCad 10 on Jetson. Compare the text with a saved file. Record its
  time against the save time of item 1.
- If it is correct and not slower, send the text to the serve process (item 40).
- Keep the temporary file path for KiCad 9.

**Tests:** Plugin tests with a false API object.

**Done when:** The two times are in `BENCHMARKS.md`, and the plugin uses the faster path.

#### 47. The plugin as an IPC plugin

**Why:** KiCad 11 removes the SWIG `pcbnew` module (KiCad's `kicad-python` repository says so).
The plugin is a SWIG action plugin.

**Do:**
- Add `plugin.json` and an entry point that uses the `kicad-python` package.
- Keep the SWIG plugin for KiCad 9. The two use the same code for the serve process and for the
  list of findings.
- Say plainly in the pull request if the plugin was tried in KiCad's editor. If it was not, ask
  Lee.

**Tests:** Plugin tests with a false `kipy` module: start, check, an editor that does not
answer.

**Done when:** The plugin runs a check in KiCad 10 and in KiCad 11.0.0-rc1 with no SWIG module.

#### 48. Findings as markers in the editor

**Why:** *Hypothesis.* KiCad 10's API call `InjectDrcError` makes a marker with a message, a
position and item ids. KiCad's own DRC run removes such a marker. The same third-party review
says so; KiCad's source was not read. The list of the plugin cannot show a position on the
board.

**Do:**
- Try the call in KiCad 10 and KiCad 11.0.0-rc1. Write what it does.
- Add an option that makes one marker for each finding. Each marker text starts with "HyperDRC".
- When the user selects a finding in the list, select its items in the editor.

**Tests:** Plugin tests with a false API object.

**Done when:** A finding selected in the list selects its items in the editor, and the result of
the trial is in `ROADMAP.md`.

#### 49. Checks in the background

**Why:** The IPC API sends no message when the board changes (stated by the same review). The
user must start each check.

**Do:**
- The plugin gets the board text at an interval and compares a hash.
- It waits until the board does not change for a set time, then starts a check.
- It discards a result if the board changed while the check ran.

**Tests:** Plugin tests with a false clock: no check while the board changes, one check after,
an old result discarded.

**Done when:** With the option on, an edit in KiCad's editor updates the list with no action
from the user.

#### 50. A PCM package with the binaries

**Why:** The user copies the plugin and the binary by hand now. KiCad's Plugin and Content
Manager (PCM) installs a ZIP file with `metadata.json`, `plugins/` and `resources/icon.png`.

**Do:**
- Build one ZIP file with the binaries for Windows, Linux, and macOS (arm64 and x86-64) in
  `plugins/bin`.
- The plugin selects the binary for the machine.
- `tools/check_pcm.py` compares the archive with KiCad's PCM schema and runs the binary for the
  machine it is on.

**Tests:** Python tests of the check tool on a correct archive and on three incorrect archives.

**Done when:** The release workflow builds the archive and its SHA-256, and the check tool
passes on the three systems.

#### 51. A benchmark of the edit loop

**Why:** Item 16 has one target for one edit. A user makes many types of edit.

**Do:**
- Add `tools/edit_bench.py`. It plays a fixed sequence of edits through the serve mode: move a
  track, add a via, delete a footprint, refill.
- Record the median time and the 95th percentile for each type of edit, on Jetson and vme-wren.

**Tests:** Python tests with a false serve process.

**Done when:** The table is in `BENCHMARKS.md`, and item 29's record includes these times.

### Group L: board and item checks

At `271cac2c`, [the scope map](../tools/kicad_types.json) lists all 67 KiCad 10.0.9
types. HyperDRC checks 38. The plan covers 26 more. Three are outside the scope.
For each item, read the named provider at the tag first.

#### 52. A scope map of all KiCad finding types (done 2026-12-27)

**Why:** The plan had no full list of KiCad's finding types. A type that KiCad adds is not seen.

**Do:**
- Add `tools/kicad_types.json`: each of the 67 types, with one status: checked, the plan item
  that adds it, or out of scope with the cause.
- A test compares the checked types with `TYPES` in `tools/bench.py`.
- In `kicad-compare`, compare the file with the keys of `rule_severities` in a project file that
  the installed KiCad wrote. Fail when KiCad has a type that the file does not have.
- Make the table of types in `ROADMAP.md` from the file.

**Tests:** Python tests for the file and for the two comparisons.

**Done when:** The CI step is green, and `ROADMAP.md` shows a status for each of the 67 types.

**Result (2026-12-27).** Both map checks passed in
[CI on `d1eaa161`](https://github.com/lfarrand/hyperdrc/actions/runs/51839424098/job/160266488192).
The table in `ROADMAP.md` agrees with the map for all 67 finding types.
KiCad 10.0.9 writes 62 of the 67 types to a new project. It omits
`via_diameter`, `assertion_failure`, `padstack_invalid`, `generic_error` and `generic_warning`.
The map marks each of these types with `"in_project": false`. The second CI step checks the
reports for types that the project file does not list.

#### 53. `track_angle` and `track_segment_length` (done 2026-12-27)

**Why:** A rule can limit the angle at a joint or the length of a track. Check each limit.

**Do:**
- Read `drc_test_provider_track_angle.cpp` and `drc_test_provider_track_segment_length.cpp` at
  the tag.
- Add the two checks. Find how KiCad measures the angle between two tracks that connect.
- Add the fixture `track_shape`. Add the two constraints to the generator.

**Tests:** Unit tests for each angle case and each length case.

**Done when:** 0 missed and 0 extra for the two types.

**Result (2026-12-27).** On `d1eaa161`, HyperDRC and KiCad 10.0.9 agreed on all 110
findings in scope on the five `track_*` boards. No finding was missing or extra.
All severities agreed. The checks use `src/track_checks.cpp`, `src/kicad_arc.cpp` and
`Checker::track_angle_checks`. The arc centre calculation moved from `src/kicad_creep.cpp`
to `src/kicad_arc.cpp`.

- *Angle.* KiCad takes two straight tracks on one layer whose copper meets and whose centre lines
  meet. When the joint is an end of both tracks, 180 degrees is straight on. Else the angle is
  that between the directions as drawn, less 90 degrees when it is more than 90. Each direction can give a different
  angle. The comparison checks the track order, angle, count and severity.
- *Pads.* KiCad does not test a joint in a pad on the layer of the track. It uses the polygon that
  it draws for the pad, so a joint in a circle but past its chord is tested. HyperDRC makes the
  same polygon, with the project's `max_error`. For a custom pad, a joint too near the edge is
  listed as not checked. The exit code is 3 without findings or 2 with findings.
- *Length.* The length is cut to whole nm. For an arc, KiCad adds the turn from the start to the
  mid and that from the mid to the end, each at most half a turn. The length is thus too short
  when the mid is more than half a turn from an end. HyperDRC gives the same length.
  When the mid is opposite an end, the last bit of the two directions decides which way that half
  turn goes. HyperDRC thus divides by `pi / 180`, as KiCad does. `track_half_turn` has 24 such
  arcs. Before this change, 9 of its 11 findings were missed and 8 were extra.
- *Straight arcs.* KiCad 10.0.9 reads an `(arc ...)` with its points in a line, or nearly so, as
  a straight track. HyperDRC now does the same for all checks.
- *Units.* An angle has no unit. KiCad rejects the full rule file for `90deg`.
- *Evidence.*
  - The first comparison counted each track pair once. The directed comparison matched all 53
    findings on `track_shape` and all 4 on `track_directed`. Lengths above the signed 32-bit range are incomplete.
  - Keep the angle at full precision until comparison. KiCad uses four decimal places near
    a limit and exponent form for very small angles. If both limits fail, it records the maximum.
  - `track_precision` checks two rounding boundaries, a small angle in exponent form
    and two angles near 45 degrees. Both limits fail on the last pair.
  - `tests/test_track_checks.cpp` has each angle and length case. `fuzz_track_checks` compares the
    pad polygons with the exact copper.
- *Limit.* On an ARM computer, KiCad's compiler contracts the dot product in `VECTOR2D::Dot` to a
  fused multiply-add. An angle that is exactly on a limit and is not a multiple of 45 degrees, or
  two off-axis collinear tracks whose dot product sits within 1 ULP of 1 (unclamped `acos` flips
  between `NaN` and 0, 90 or 180 degrees), can then differ between ARM64 and x86-64 builds of
  KiCad. HyperDRC keeps `-ffp-contract=off` and matches x86-64 KiCad 10.0.9 deterministically on
  every platform. The generator (`m_joint`, `m_cross`, `m_end_to_end`, `m_parallel`) does not make
  such a joint (`tools/parity_seeds.json` seeds 312 and 1506; `tests/kicad/track_collinear`).
- *Found, not changed.* `chamfered_rect` in `src/pad.cpp` keeps the full circle of each round
  corner. When the corner radius is large (0.5) and the chamfer of the adjacent corner is also
  large (0.5), the circle goes past the chamfer. HyperDRC then has copper there that KiCad does
  not have. This is in the clearance checks. The angle check uses KiCad's polygon.

#### 54. `invalid_outline` and `text_on_edge_cuts` (done 2026-12-30)

**Why:** HyperDRC writes a note when it skips an outline graphic. KiCad gives a finding when the
outline is not closed. All edge checks are in doubt on such a board.

**Do:**
- Read `drc_test_provider_misc.cpp` at the tag for `invalid_outline`.
- Give `invalid_outline` for an outline that is open or that crosses itself, at KiCad's
  position.
- Find which code at the tag gives `text_on_edge_cuts` (search for `DRCE_TEXT_ON_EDGECUTS`). If
  no code gives it, record that in the scope map of item 52.
- Add the fixture `outline_faults`.

**Tests:** Unit tests: an open outline, a gap smaller than KiCad's chaining distance, a
self-crossing outline.

**Done when:** 0 missed and 0 extra for the two types.

**Legacy arcs on Edge.Cuts.** HyperDRC reads board and footprint
arcs that specify a centre, a start point and a signed angle. The outline, edge
clearance and custom rule checks use these arcs. The `legacy_edge_arc_probe`
fixture checks the four outline errors and eight assertion failures that the
earlier reader missed. The `legacy_edge_chords` fixture checks the two short
arcs for self-intersections. The `outline_old` fixture has three closed contours
and four copper clearance errors. The `legacy_edge_arcs` fixture also tests angles
of more than two turns, a zero radius and the clearance rule for a small ring.
An arc with zero radius cannot enclose a board surface.
The `legacy_edge_off_axis` board tests a diagonal arc. If the rounded
midpoint is on the chord, the marker search uses the chord.

#### 55. `item_on_disabled_layer` (done 2026-12-25)

**Why:** An item on a layer that the board does not use is a fault of the board file. KiCad
reports it.

**Do:**
- Read the enabled layers of the board.
- Give the finding for each item on a layer that is not enabled, as `drc_test_provider_misc.cpp`
  does.
- Add the fixture `disabled_layer`.

**Tests:** Unit tests for each item kind.

**Done when:** 0 missed and 0 extra for the type.

#### 56. `unresolved_variable`, `generic_warning` and `generic_error` (done 2026-12-31)

The checker expands board, project, sheet and field variables. It reports
markers and unresolved variables. An existing custom drawing sheet or an
indeterminate path makes the check incomplete. A file missing after project
and environment variable expansion leaves the default sheet in use (`text_sheet`).
The `text_legacy` fixture checks the conversion of `%V` and `%R` before rule
selection and the board file name in the report.

**Why:** A text item can hold `${DRC_ERROR ...}` or `${DRC_WARNING ...}`. KiCad makes a finding
from it. Text that holds a variable with no value is also a finding.

**Do:**
- Use the text items that item 11 reads.
- Find in KiCad's code which variables have a value, and where.
- Add the fixture `text_variables`.

**Tests:** Unit tests for each variable source: the board, the project, a footprint field.

**Done when:** 0 missed and 0 extra for the three types.

#### 57. `assertion_failure` (done 2026-12-25)

**Why:** The `assertion` constraint is parsed and not checked.

**Do:**
- Calculate the expression of each assertion for each item that the rule selects.
- A property that HyperDRC does not know makes the rule not applied.
- Add the fixture `assertions`. Add assertions to the generator.

**Tests:** Unit tests for an assertion that is true, one that is false, and one with an unknown
property.

**Done when:** 0 missed and 0 extra for the type.

#### 58. `padstack`, `padstack_invalid` and `through_hole_pad_without_hole` (done 2026-12-25)

**Why:** 37 findings (section 1.1). The pads are read already.

**Do:**
- Read `drc_test_provider_footprint_checks.cpp` and the pad checks that it calls at the tag.
- Add each pad check that KiCad does. The provider also gives `shorting_items` for a net-tie
  footprint: add that case.
- Add the fixture `padstacks`, with one pad for each message.

**Tests:** Unit tests for each message.

**Done when:** 0 missed and 0 extra for the three types.

#### 59. `footprint` and `footprint_type_mismatch` (done 2026-12-25)

**Why:** A footprint with the attribute "SMD" and through-hole pads is a fault for assembly.
KiCad reports it.

**Do:**
- Add the footprint checks of the same provider.
- Add the fixture `footprint_faults`.

**Tests:** Unit tests for each attribute and pad mix.

**Done when:** 0 missed and 0 extra for the two types.

#### 60. Schematic parity from a netlist (done 2026-12-25)

**Why:** Lee's fast CI tier runs KiCad's DRC with schematic parity. Seven finding types come
from it. A schematic reader is not necessary: `kicad-cli sch export netlist` writes a netlist.

**Do:**
- Read `drc_test_provider_schematic_parity.cpp` at the tag.
- Add `--netlist FILE`. Read the netlist in KiCad's S-expression format.
- Add the seven types: `duplicate_footprints`, `missing_footprint`, `extra_footprint`,
  `net_conflict`, `footprint_symbol_mismatch`, `footprint_filters_mismatch` and
  `footprint_symbol_field_mismatch`.
- `tools/bench.py` exports the netlist and gives `--schematic-parity` to KiCad. Add the netlist
  reader to a fuzz target.

**Tests:** Unit tests for each type. A fixture project with a schematic.

**Done when:** 0 missed and 0 extra for the seven types on the demo boards that have a
schematic.

#### 61. `physical_clearance` and `physical_hole_clearance` (done 2026-12-31)

The physical provider checks a pair on each applicable layer. It reports
`clearance` and `hole_clearance`. Unsupported selectors and unread shapes keep
the check incomplete. The fixtures check both orders of saved islands, a
drill on an explicit fabrication layer and each project severity set to
ignore separately. On `zone_query_holes`, the named areas are on inner
copper. The silk references do not make those physical checks incomplete.

**Why:** The two constraints apply between
items on all layers, and to items that are not copper.

**Do:**
- Read `drc_test_provider_physical_clearance.cpp` at the tag.
- Add the checks for the item kinds that are read. A rule that selects a kind that is not read
  stays not applied.
- Add the fixture `physical`.

**Tests:** Unit tests for each item pair, on one layer and on two layers.

**Done when:** 0 missed and 0 extra for the findings that the two constraints make.

#### 62. The microvia sizes of a net class (done 2026-12-25)

**Why:** A net class's microvia diameter replaces the board minimum for the microvias of that
class (`drc_engine.cpp`; found in item 2 and not modelled). The fixture `via_types` sets the two
equal.

**Do:**
- Read the microvia diameter and drill of each net class.
- Apply them as KiCad's implicit rules do.
- Add microvias of a second net class to `via_types`, with other values.

**Tests:** Unit tests of the constraint that applies to a microvia of each class.

**Done when:** The new `via_types` board has 0 missed and 0 extra.

#### 63. Scaled footprints (in progress)

**KiCad 10.0.9 baseline note:** KiCad 10.0.9 does not support scaled footprints and does not
load a footprint `(transform ...)` or `(scale ...)`. HyperDRC accepts one `(scale 1 1)` inside
one `(transform ...)` and fails closed (exit 3, `complete: false`, pads and graphics skipped)
on any non-identity, repeated, or misplaced footprint scale. Full scaled-footprint geometry
follows the KiCad 11 baseline (items 87 and 88).

**Dependency.** Test the KiCad 10.0.9 behaviour for unit scale in Batch 4.
Verify scaled pads and graphics against the final KiCad 11 baseline of item 88.

**Why:** A scaled footprint is not read: its pads and graphics are not checked, and the report
says so.

**Do:**
- Find in KiCad's code how a scale changes each pad and each graphic.
- Read scaled footprints. Remove the note.
- Add the fixture `scaled`. Compare each pad with `check_pads.py`.

**Tests:** Unit tests for a scale on each pad shape.

**Done when:** `check_pads.py` agrees on each pad of the fixture, and the note is gone.

### Group M: the rule language

A rule that uses an unknown function is reported as not applied, and the exit code is 3. These
items remove each cause of that note. Read `pcbnew/pcbexpr_functions.cpp` and
`pcbnew/drc/drc_rule_condition.cpp` at the tag first.

#### 64. `fromTo()` (done 2026-12-31)

**Why:** KiCad answers `fromTo()` from a cache of the paths between pads
(`pcbnew/connectivity/from_to_cache.cpp`). HyperDRC now uses the copper graph.
Unread board copper graphics keep these rules from being applied. When there
are several paths, the selected items can differ. HyperDRC marks the check
incomplete if changing the order of the neighbours changes the answer
to a call that the rule evaluates. Pad pairs in each connected component
share one order. Disconnected components are checked independently.
A search that reaches its limit also marks evaluated calls on uncertain
items incomplete. The report keeps the findings and gives exit code 3.
See item 73.

**Do:**
- Read that file at the tag.
- Find the items on the path between the two pads in the graph of item 7.
- Add the fixture `from_to`. Add the function to the generator.

**Tests:** Unit tests: a path of tracks, a path through a via, a net with a branch.

**Done when:** The fixture matches KiCad, and no rule with `fromTo()` is reported as not
applied.

#### 65. `memberOfGroup()`, `memberOfSheet()` and `memberOfSheetOrChildren()` (done 2026-12-27)

**Why:** Rules with these functions are not applied.

**Do:**
- Read the groups of the board and the sheet path of each footprint.
- Add the three functions, with KiCad's pattern rules.
- Add the fixture `rule_members`.

**Tests:** Unit tests for a group in a group, a sheet in a sheet, and a pattern.

**Done when:** The fixture matches KiCad.

**Result (2026-12-27).** On `d1eaa161`, HyperDRC and KiCad 10.0.9 agreed on all 76
findings in scope on `rule_members` and both findings on the three `group_*` boards.
No finding was missing or extra. All severities agreed.
The tests for F1 and F2 check the difference between a footprint and its pads.
At y = 17 mm, KiCad reads all member lists and uses the last group identifier.
The first four tracks give width findings. The fifth uses an old identifier.
The boards `group_number` and `group_property` give no width findings. The valid
control `group_literal` gives two. Validate nested calls before deciding whether
HyperDRC can evaluate the outer call.

- *Groups.* The reader puts each item in its group after it reads the board, as `resolveGroups`
  does in `pcb_io_kicad_sexpr_parser.cpp`. If two groups name an item, the last one has it. A group
  has only items with its own owner: the board, or one footprint. A `generated` item (a tuning
  pattern) is a group with the name `Tuning Pattern`.
- *Footprints.* A pad with no group of its own is in the group of its footprint. A pad that is in a
  group inside its footprint is in that group only.
- *Sheets.* The path is that of the footprint. One `/` at the end does not count. A track, a via or
  a zone of the board is in no sheet.
- *Patterns.* KiCad uses `wxString::Matches`, which is not a usual wildcard match. `kicad_matches`
  is now a port of it. This also applies to the names of nets, areas and footprints in rules.
- KiCad rejects the rule file if a membership call uses a property as its name. It also
  rejects a condition with one number and no unit. Other rules in the file then have no effect.
- *No name.* `memberOfGroup('')` or `memberOfGroup()` is an error in KiCad, and KiCad then uses no
  rule of the file. HyperDRC does the same. `kicad-cli` confirmed this for each function.
- *Edges.* To a rule, an outline graphic is now in its footprint, and an NPTH slot is a pad. Before
  this, no function or property could find their footprint.
- *Randomised parity.* About a third of the generated boards have groups, sheets and rules that ask
  for them (`Gen.membership` in `tools/parity_fuzz.py`). The other boards did not change.
- *A fault that this found.* `disallow via` in a rule is for each kind of via in KiCad
  (`drc_rule_parser.cpp`). HyperDRC applied it to through vias only, as for a keepout. The generated
  board of seed 60 showed it. It is corrected, and `rule_members` has one via of each kind for it.

#### 66. `getField()` and footprint fields (done 2026-12-25)

**Why:** A rule with `getField()` is not applied.

**Do:**
- Read the fields of each footprint.
- Add the function for a footprint and for an item in a footprint, as KiCad does.
- Add the case to the fixture `rule_members`.

**Tests:** Unit tests for a field that exists, one that does not, and an empty one.

**Done when:** The fixture matches KiCad.

**Done (2026-12-25).** `rule_fields` has 27 findings in the two checkers and
`rule_fields_old` has 25, none missed and none extra.

- *Only a footprint has fields.* For a pad, a track or an absent `B`, `getFieldFunc`
  (`pcbexpr_functions.cpp`) gives an empty text, also if the item is part of a footprint. It does not
  give the field of that footprint. The text is a value, so `!=` can be true.
- *Fixtures.* The cases are in two boards of their own and not in `rule_members`. One board has the
  file version of KiCad 7, in which some properties are not fields. `rule_members` cannot show this.
- *Names.* The name must agree exactly. If a name occurs again, the last text counts. `Footprint` and
  `ki_fp_filters` are not fields. A field with no name gets the name `Field42`, `Field43`, and so on.
  Hidden `fp_text user` becomes a field.
- *Letters that are not ASCII.* Values contain letters such as `µ` and `Ω`. In `==`, KiCad compares
  such letters in any case, and `?` is one character, not one byte. HyperDRC now does the same for
  Latin-1, Greek and Cyrillic letters. This also applies to the names of nets and classes.
  Letters of other alphabets must have the same case.
- *Randomised parity.* About a third of the generated boards have fields and rules that ask for
  them (`Gen.fields` in `tools/parity_fuzz.py`). The other boards did not change.
- *Speed.* The reader needs 1% to 2% more instructions on the two largest demo boards.

#### 67. Component classes (done 2026-12-25)

**Why:** A rule with `hasComponentClass()` or `A.ComponentClass` is not applied.

**Do:**
- Find in KiCad's code where the classes of a footprint come from: the board file, the project
  file, or both.
- Add the function and the property.
- Add the fixture `component_classes`.

**Tests:** Unit tests for a footprint with no class, one class and two classes.

**Done when:** The fixture matches KiCad.

**Done (2026-12-25, KiCad 10.0.9).** The classes come from both files. The board file gives
the classes of each footprint. The project file gives assignments, and KiCad makes one rule
condition from each of them.

- *Names.* `hasComponentClass()` takes the exact name of one class. `A.ComponentClass` is equal to
  one class, or to all of them in name order. It ignores case and accepts wildcards.
- *Selector.* `'${Class:name}'` selects footprints in `memberOfFootprint()` and in the courtyard
  functions.
- *Assignments.* HyperDRC evaluates the reference, footprint, footprint field, side, rotation,
  sheet name and custom conditions. KiCad compiles the assignments together. If one is not valid, KiCad applies none.
- *Not evaluated.* HyperDRC cannot assign a class to each sheet. If the project uses this
  option, HyperDRC skips rules that use component classes. Without findings, the exit code is 3.
- *Randomised parity.* About a third of the generated boards have component classes
  (`Gen.component_class_rules` in `tools/parity_fuzz.py`).

#### 68. The `'A'` and `'B'` forms, and the old function names (done 2026-12-25)

**Why:** The area functions accept `'A'` and `'B'` as their argument in KiCad. KiCad also
accepts names that it marks as deprecated: `memberOf`, `insideCourtyard`, `insideFrontCourtyard`
and `insideBackCourtyard`.

**Do:**
- Add the two forms to each area function.
- Add each deprecated name with the behaviour of KiCad 10.0.9.
- Add the cases to the fixture `area_rules`.

**Tests:** Unit tests for each form and each name.

**Done when:** The fixture matches KiCad, and the list of unknown functions in `USER_GUIDE.md`
is empty.

**Done (2026-12-25).** Added the `'A'` and `'B'` forms and the four old function names
(`memberOf`, `insideCourtyard`, `insideFrontCourtyard`, `insideBackCourtyard`), with unit tests,
cases in `area_rules`, and generator support in `tools/parity_fuzz.py`. `USER_GUIDE.md`
still lists `fromTo()` (item 64).

- *The area of `'B'`.* It is the outline of the zone, also when the zone is a pour.
- *Front courtyard.* The front courtyard is the front of the footprint (`B.CrtYd` for a
  footprint on the back).
- *Footprint courtyard test.* The courtyard lines of a footprint count when KiCad tests the
  footprint against a courtyard.
- *Missing name argument.* KiCad rejects the rule file if an area or courtyard function or
  `memberOfFootprint()` has no name, an empty name, or a property as its name. HyperDRC does
  the same.
- *`memberOf`.* Runs the code of `memberOfGroup` (item 65), matching KiCad.

#### 69. Each property of the rule language (done 2026-12-31)

The KiCad 10.0.9 source check covers all 263 entries.
The evaluator answers 145 entries with 119 distinct names. Each of the other
118 entries gives the cause.
The `rule_arc_properties` fixture checks the endpoint order, centre and radius
of graphic arcs on the board and in rotated footprints. `rule_arc_legacy`
checks both signs of the angle in the old file format. The board
`rule_rect_properties` checks the positions of turned rectangles and
polygons that close with an arc. The `thermal_properties` board checks
when a zone property read stops a condition and when the condition can
still match after exchanging the pad and zone.

**Why:** A condition can use each property that KiCad registers for a board item. HyperDRC knows
the ones that its tests found. A property that it does not know makes the rule not applied.

**Do:**
- Make `tools/kicad_properties.json` from KiCad's property registrations at the tag: the class,
  the name and the type of each property.
- Give each property one status: answered, or not answered with the cause.
- Add each property whose item kind is read.
- Add the fixture `rule_properties`, with one rule for each property.

**Tests:** A test that each property in the file has a parser test.

**Done when:** The fixture matches KiCad, and the file shows no property without a status.

#### 70. Rule files: compare what KiCad accepts (done 2026-12-31)

`tools/rule_parity.py` checks file acceptance, rule selection, severity,
exclusions and the board limits after rejection. CI uses 200 fixed seeds.
On 2026-12-31, the native run on Ubuntu x86-64 covered seeds 0 to 4,999.
KiCad 10.0.9 and HyperDRC accepted the same 2,500 files and rejected the same
2,500 files. All rule selections matched.
The `rule_nested_name` and `rule_nonfootprint` fixtures check rejection of a
rule name that still contains a variable after one expansion.

**Why:** HyperDRC must refuse a rule file when KiCad refuses it, and only then. The fixtures
test a few errors.

**Do:**
- Let the generator write rules from the full grammar, with errors put in on purpose.
- Compare: KiCad refuses the file or not, and which rules each program applies.
- A difference is a mismatch of the seed.

**Tests:** Generator tests: each error kind is made, and the comparison finds a difference put
in on purpose.

**Done when:** 5,000 seeds give no difference in which files and rules are accepted.

#### 71. `disallow` for text and graphics (done 2026-12-31)

The checker applies layer patterns and area conditions to text and graphics.
If the check needs a shape that it cannot read, it reports the limitation.
The fixtures check hidden default fields and the stroke of an escaped slash.

**Why:** A rule can prohibit text and graphics on copper and technical layers.

**Do:**
- Add text and graphics to the `disallow` check, in rule areas and in rules.
- Add the cases to the fixture `keepouts`.

**Tests:** Unit tests for each item kind in a keepout and out of it.

**Done when:** 0 missed and 0 extra for `items_not_allowed` with text and graphics in scope.

### Group N: length and differential pairs

The 68 findings in the original comparison were all on vme-wren (section 1.1). Read
`drc_test_provider_matched_length.cpp` and `drc_test_provider_diff_pair_coupling.cpp` at the tag
first.

**Car 4b.** The dates for 64 and 72 to 78 cover the public routing tests.
Item 8 stays open for the separate connectivity checks. Item 73 describes
the effect of path selection on the result.
The `from_to_cap` fixture checks that an uncertain path does not hide a finding
on a separate route. The `via_count_limits` and `tuning` fixtures check large
limits and division by zero. The tuning profile still sets the gap severity.

#### 72. The length of a net as KiCad measures it (done 2026-12-31)

**Why:** The length checks, the skew check and the uncoupled length all use KiCad's length
calculation. It counts the height of a via from the stackup, the pad-to-die length, and the part
of a track that is in a pad.

**Do:**
- Read `pcbnew/length_delay_calculation` at the tag.
- Port the calculation. Read the stackup heights and the pad-to-die lengths.
- Compare with the lengths in KiCad's findings on vme-wren.

**Tests:** Unit tests: tracks, arcs, a via between two layers, a track that ends in a pad, a
pad-to-die length.

**Done when:** Each length in KiCad's `length_out_of_range` findings on vme-wren agrees to
the last digit that KiCad prints. This includes the additional finding in item 73
when KiCad reports it.

#### 73. `length_out_of_range` (done 2026-12-31)

**Why:** KiCad 10.0.9 reported 34 and 35 length findings on successive runs on the
same vme-wren file. The strict comparison missed one finding when KiCad reported
32.0021 mm for `/DDR4-PS.DM1` against the 32 mm maximum in `length_DDR_Byte1`.

KiCad visits connected items in memory address order. HyperDRC uses graph order.
[The length test](../tests/length/check.py) fixes the items on three paths in a
temporary copy of that net. The path in graph order measures 31.904442 mm.
Two other paths measure 32.002112 mm and 32.002059 mm. Each rounds to the
length in KiCad's finding. Both programs check the demo limits, the exact
length and limits 1 nm above and below it. The probe reproduces 34 printed
lengths in graph order and 35 in reverse order. It checks each live printed
length separately. On A13, two independent choices also give 17.6196 and
17.6197 mm. The test checks the warning and exit 3 on A13 and DM1. The
live comparison still requires zero missed findings.

**Do:**
- Add the `length` constraint with its minimum and its maximum.
- Find which items KiCad names in the finding.
- Add the fixture `lengths`. Add the constraint to the generator.

**Tests:** Unit tests for a net below, in and above the range.

**Done when:** 0 missed and 0 extra for the type.

#### 74. `skew_out_of_range` (done 2026-12-31)

**Why:** The `skew` constraint compares the lengths of the nets that one rule selects, and the
two nets of a differential pair.

**Do:**
- Add the constraint for a group of nets and for a pair.
- Add the case to the fixture `lengths`.

**Tests:** Unit tests for a group and for a pair.

**Done when:** 0 missed and 0 extra for the type.

#### 75. `too_many_vias` (done 2026-12-31)

**Why:** The `via_count` constraint sets limits on the number of vias on a net.
HyperDRC now checks those limits. The `via_count_limits` fixture also checks
that division by zero in a count, length or skew limit does not suppress
the other rules.

**Do:**
- Count the vias of each net that a rule selects.
- Add the case to the fixture `lengths`.

**Tests:** Unit tests for a net at the limit and one above it.

**Done when:** 0 missed and 0 extra for the type.

#### 76. Differential pairs and `diff_pair_gap_out_of_range` (done 2026-12-31)

**Why:** 28 findings on vme-wren. KiCad finds the two nets of a pair by their names, and then
the segments that are coupled.

**Do:**
- Read `drc_test_provider_diff_pair_coupling.cpp` at the tag.
- Find the pairs and the coupled segments as KiCad does.
- Add the gap check. Add the fixture `diff_pairs`. Add pairs to the generator.

**Tests:** Unit tests: each name pattern, parallel segments, segments at an angle, arcs.

**Done when:** 0 missed and 0 extra for the type.

#### 77. `diff_pair_uncoupled_length_too_long` (done 2026-12-31)

**Why:** 6 findings on vme-wren.

**Do:**
- Add the length of the parts of a pair that are not coupled.
- Add the case to the fixture `diff_pairs`.

**Tests:** Unit tests for a pair with one uncoupled part and with two.

**Done when:** 0 missed and 0 extra for the type.

#### 78. Tuning profiles (done 2026-12-31)

**Why:** A KiCad 10 tuning profile can specify a delay. KiCad can report a
`missing_tuning_profile` finding. The `tuning_profile_track_geometries` setting gives the
severity of the rules that KiCad makes from a profile.

**Do:**
- Read the tuning profiles of the project file.
- Check for a missing profile. Apply the rules for track width, differential pair gap and
  clearance that KiCad 10.0.9 makes in `drc_engine.cpp`.
- Find how KiCad changes a time to a length, and use it in items 73 and 74.
- Add the fixture `tuning`.

**Tests:** Check a net with a profile, a net without a profile and a net that names a missing
profile. Test each geometry rule with the severity set to ignore, warning and error.

**Done when:** The fixture has no missed or extra findings for missing profiles or for the
rules that profiles generate. The severity of each finding agrees with KiCad.

### Group O: polygon sets

Some KiCad checks use the union of all copper of a net. Item 79 supplies the
union through `hd::polyset`. See the [options and measurements](research/polygon-union/README.md).

#### 79. A polygon union: the options, measured (done 2026-12-25)

**Why:** KiCad 10.0.9 uses its own copy of Clipper2 2.0.1 under the Boost Software
License 1.0. The upstream tag has different code. A fused multiply-add can change
a point before rounding.

**Do:**
- Write the options in the pull request: Clipper2 at KiCad's version, a union written for this
  kernel, or no union.
- Measure the first option: build the union of the copper of each net on one layer of vme-wren.
  Compare the area and the number of points with KiCad's result, from the `pcbnew` module in CI.
- Put the library behind one module, so that items 18, 20, 80 and 97 use one interface.
- Use the copy that Lee approved (section 3).

**Tests:** Unit tests of the module on squares, holes, shapes that touch, and shapes with no
area. A fuzz target.

**Done when:** The pull request shows the options and the measured comparison with KiCad.

#### 80. `copper_sliver` (done 2026-12-30)

**Why:** KiCad reports thin points of copper. Its check uses the union of the copper of a layer.

**Do:**
- Read `drc_test_provider_sliver_checker.cpp` at the tag.
- Port the check on the union of item 79.
- Add the fixture `slivers`.

**Tests:** Unit tests for an angle below, at and above KiCad's limit.

**Done when:** 0 missed and 0 extra for the type.

On 2026-12-30, the check matched the KiCad findings on 13 demo boards and
272 fixtures. The check uses the copper union on each layer and the limits in KiCad 10.0.9.
The `slivers` and `sliver_limits` fixtures test the tip angle and chord length.
KiCad gives only the layer and severity. Compare the count for each combination.
The C++ tests also check the tip positions. Missing copper geometry on a layer
makes the check incomplete. The `sliver_drawings` fixture checks rounded
rectangles and hatched fills. The `copper_alias` fixture checks project
exclusions on a renamed layer. The test `sliver_scanline` checks that a distant
triangle can add a corner to a sliver. The fixtures `sliver_pad_arcs` and
`sliver_pad_holes` check arc direction and the cuts from holes in a custom
pad before rotation. See the [layer union tests](research/polygon-union/README.md#scan-lines).

#### 81. Solder mask constraints in rules (done 2026-12-31)

**Implementation on 2026-12-30.** The checker applies `solder_mask_expansion` and `bridged_mask`.
An area condition on a mask constraint makes the check incomplete.
KiCad 10.0.9 accepts `solder_mask_sliver` but has no provider for it.
HyperDRC checks the value and gives no finding for this constraint.

**Why:** KiCad 10.0.9 applies a mask expansion rule to vias.

**Do:**
- Add the three constraints to the mask check of item 20.
- Add the cases to the fixture `mask`.

**Tests:** Unit tests of which expansion applies: the board, the footprint, the pad, the rule.

**Done when:** The fixture matches KiCad, and no rule with these constraints is reported as not
applied.

#### 82. `silk_clearance` in rules (done 2026-12-31)

**Implementation on 2026-12-30.** The checker applies `silk_clearance` on the target layer.
It joins adjacent openings when the minimum web width requires this.
An unsupported target makes the check incomplete.

**Why:** With a mask web minimum
above 0, KiCad tests silk against the mask shape after it is healed.

**Do:**
- Add the constraint to the silk check of item 19.
- Use the mask shape of item 20 when KiCad uses it.
- Add the cases to the fixture `silk`.

**Tests:** Unit tests with the mask web minimum at 0 and above 0.

**Done when:** The fixture matches KiCad.

#### 83. Curves as polygons, as KiCad makes them (done 2026-12-31)

**Why:** KiCad selects a tolerance and an error side for each check. A check on a union agrees with KiCad only when the polygon has the same
points.

**Do:**
- Read `libs/kimath/src/geometry/geometry_utils.cpp` and the callers in the union checks at the
  tag.
- Port the number of segments, the start angle and the side of the error.
- Use these polygons only where KiCad uses them. The pair checks keep their exact arcs.

**Tests:** Unit tests against the points that KiCad's `pcbnew` module gives for circles and arcs
of ten sizes.

**Done when:** The points agree for each test shape, and items 18, 20 and 80 use the function.

Items 18, 20 and 80 use the [curve conversions](ARCHITECTURE.md#curves-for-polygon-sets).
The tests compare the vertices of 100 cases with KiCad 10.0.9 on x86-64.
On 2027-01-01 we traced the calls from item 20 in `src/drc.cpp` and
`src/mask_curves.cpp` to the shared functions in `src/polyset.cpp`.
The mask union uses the project tolerance and the outside error bound
for circles, ovals, rounded rectangles, arcs and Bézier strokes.
For polygon outlines, `src/graphic.cpp` and `src/mask_curves.cpp` use
`arc_chain` in `src/polygon.cpp` with zero width and a 1,000 nm tolerance.
KiCad 10.0.9 and HyperDRC each found five clipped silkscreen lines
on `silk_mask_curves`.

### Group P: item kinds of KiCad 9 and 10

KiCad 9 and KiCad 10 added item kinds that HyperDRC does not read. An item kind that is not read
must give a note.

#### 84. Backdrills and post-machined layers (done 2026-12-28)

**Why:** KiCad 10 has backdrills and post-machining. A bore removes copper from layers. KiCad
gives `track_on_post_machined_layer`, and KiCad 10.0.9 leaves backdrilled copper out of the
creepage graph.

**Do:**
- Read the backdrill and post-machining fields of vias and pads.
- Until the checks are done, a board that has them gets a note, and the exit code is 3.
- Find which code at the tag gives the finding type (search for
  `DRCE_TRACK_ON_POST_MACHINED_LAYER`). Add the check.
- Remove copper that a bore removes from each pair check and from creepage.
- Add the fixture `backdrill`.

**Tests:** Unit tests for each layer of a backdrilled via.

**Done when:** 0 missed and 0 extra for the type, and the fixture matches KiCad in creepage.

**Result.** The [combined comparison](BENCHMARKS.md#public-board-comparison-on-2026-12-28)
matched the machined-layer findings and all 15 creepage paths on `backdrill`.
The layer tests in `tests/test_machining.cpp` cover both sides of the stop
layer. The `npth_via_clearance` regression from `3be9c226` matches the two
pairs at 0.1 and 0.2 mm. HyperDRC still marks the report incomplete when
nearby copper falls outside KiCad's bore checks.

#### 85. `track_not_centered_on_via` (done 2026-12-28)

**Why:** This finding type is new in KiCad 10.

**Do:**
- Find which code at the tag gives the type (search for `DRCE_TRACK_NOT_CENTERED_ON_VIA`). Find
  the tolerance.
- If no code gives it, record that in the scope map of item 52 and close this item.
- Add the check. Add the fixture `via_centre`.

**Tests:** Unit tests for a track end on the centre, 1 nm off, and far off.

**Done when:** 0 missed and 0 extra for the type, or the scope map says that KiCad does not give
it.

**Result.** KiCad 10.0.9 checks for exact equality in
`drc_test_provider_connectivity.cpp`. One centred track clears the via on
that layer. The `via_centre` project enables the check and both tools report
12 errors. The [combined comparison](BENCHMARKS.md#public-board-comparison-on-2026-12-28)
matches by track because KiCad can name a different connected via.

#### 86. Item kinds that are not read give a note (done 2026-12-25)

**Why.** KiCad 10.0.9 reads tables, barcodes, images, points and generated items.
The reader must identify each item that it cannot check on a copper layer.

**Do:**
- Make a list of each top-level and footprint item kind that KiCad 10.0.9 writes.
- Give each kind one status: read, not copper, or noted.
- An item kind that is not in the list gives the note "unknown item kind" with its name. The
  exit code is then 3.
- Read barcodes, tables and dimensions as copper where they can be on a copper layer, or note
  them.

**Tests:** A test with an item kind that does not exist. A test for each kind in the list.

**Done when:** A board with an unknown kind on `F.Cu` gives the note and exit code 3.

**Result on 2026-12-27.** PR #57 included the reader and its tests. The build
and test jobs passed in run 52145053580.

- At `271cac2c`, `src/item_kinds.cpp` lists 38 board kinds and 55 footprint
  kinds. The footprint list includes `transform` for files newer than KiCad 10.
  See [ARCHITECTURE.md](ARCHITECTURE.md).
- The reader reports unknown item kinds regardless of layer. It groups repeated
  notes for the same kind and gives the count and the first line number.
- The reader identifies copper that it cannot check in barcodes, tables,
  dimensions, targets and text.
  The text checks of item 11 do not supply the copper shapes of item 12.
- The report counts unchecked copper in `items_not_checked`. An incomplete
  check gives exit code 3 if there is no violation.

### Group Q: KiCad 11

KiCad 11.0.0-rc1 has the tag date 2026-12-15. KiCad's project says that the release comes in the
first months of 2027 (not a commitment). KiCad 11 removes the SWIG `pcbnew` module.
`drc_item.cpp` at the rc1 tag has 78 finding types: 13 are new, `text_thickness` has the new
name `line_width`, and `zones_intersect` is not there. This group is dated. Do item 87 early,
because it is cheap.

#### 87. Read the boards that KiCad 11 writes (done 2026-12-31)

**Why:** KiCad 11 has net chains, microvia stacks, copper thieving zones, guard zones and via
stitching. A board that KiCad 11 saves has tokens that HyperDRC does not know.

**Do:**
- Store the 11.0.0-rc1 packages in `lfarrand/kicad-packages` (section 6).
- Save each demo board and each fixture with KiCad 11. Make a list of each new token.
- Give each token one status: read, not copper, or noted.
- Write the list in `ARCHITECTURE.md`.

**Tests:** A reader test for each new token. The KiCad 11 boards go into the reader fuzz corpus.

**Done when:** Each board that KiCad 11 saved is read with no error, and each token that is not
read gives a note.

**Local inventory, 2026-12-27.** The macOS RC1 `kicad-cli pcb upgrade --force` saved
copies of the 253 boards in `tests/kicad`, the 19 demo boards at tag `10.0.9` and
the 19 demos in the RC1 disk image. The reader loaded all 291 copies in format
`20261031` with no parse error or unknown item kind. The two demo sets overlap.

| Source | Boards | Footprint transforms | Stackup layers with `dielectric_model` and `spec_frequency` |
|---|---:|---:|---:|
| Test boards | 253 | 1,364 | 3 |
| 10.0.9 demos | 19 | 4,223 | 56 |
| RC1 demos | 19 | 4,223 | 56 |

Each demo set gained the same seven list names compared with its input files.
These are `transform`, `translate`, `dielectric_model`, `spec_frequency`,
`last_tuning_length`, `pngantialias` and `pngdpi`. The test boards also gained
many KiCad 10 defaults. See [the field inventory](ARCHITECTURE.md#kicad-11-board-fields)
for the RC1 parser changes. The reader tests and `fuzz/corpus/kicad11.kicad_pcb`
cover features that a file upgrade does not add, such as net chains and via stacks.
RC1 accepted and saved a copy of that board too.

**Reader complete, 2026-12-31.** The reader tests and the two KiCad 11 fuzz
boards cover all 43 list names from the upgrade and the unsupported features.
The checks still use KiCad 10.0.9. The local inventory does not verify the
external RC1 package archive. Item 88 covers the second CI baseline.

#### 88. A second baseline in CI: KiCad 11

**Why:** KiCad's behaviour at one tag is the specification. With KiCad 11 there are two tags.

**Do:**
- Run `kicad-compare` for KiCad 10 and for KiCad 11, with one `expect` file for each.
- `tools/bench.py` selects the finding types by the KiCad version.
- Start when KiCad 11.0.0 is released. Before that, run the KiCad 11 job on request only.
- Change the gate text in [AGENTS.md](../AGENTS.md) to name the two tags.

**Tests:** Python tests of the version selection.

**Done when:** The two jobs are green on `main`.

#### 89. The finding type names of KiCad 11

**Why:** At the rc1 tag, `text_thickness` has the name `line_width`, and `zones_intersect` is
not in `drc_item.cpp`.

**Do:**
- Find what replaced `zones_intersect`, and if `line_width` covers more than text.
- Write the type names of the board's KiCad version in the report. Add an option that selects
  the version.
- Add the KiCad 11 names to `tools/kicad_types.json`.

**Tests:** CLI tests for the two versions.

**Done when:** The KiCad 11 job matches these types with the new names.

#### 90. `copper_outside_board` and `hole_aspect_ratio`

**Why:** The two types are new in KiCad 11.

**Do:**
- Read their providers at the KiCad 11 tag.
- Add the two checks, and each new constraint that they use.
- Add the fixture `v11_basic`.

**Tests:** Unit tests for each type.

**Done when:** 0 missed and 0 extra for the two types in the KiCad 11 job.

#### 91. Microvia stacks

**Why:** KiCad 11 has five finding types for stacks of microvias:
`malformed_microvia_stack_span`, `microvia_stack_not_filled`, `microvia_stack_depth`,
`microvia_crosses_core` and `microvia_spans_dielectrics`. It also has the function
`isStackedVia()`.

**Do:**
- Read their provider at the KiCad 11 tag. Read the stackup fields that it uses.
- Add the five checks and the function.
- Add the fixture `v11_microvias`.

**Tests:** Unit tests for each type.

**Done when:** 0 missed and 0 extra for the five types in the KiCad 11 job.

#### 92. Via stitching, thieving zones and guard zones

**Why:** KiCad 11 can make these items. `via_stitch_overlap` is a new finding type.

**Do:**
- Find how KiCad 11 stores each of them, and which are copper.
- Read them as copper. Add the finding type.
- Add the fixture `v11_zones`.

**Tests:** Unit tests for each new zone kind in the pair checks.

**Done when:** 0 missed and 0 extra for the type, and the fixture matches KiCad for the present
types.

#### 93. Net chains

**Why:** KiCad 11 has net chains, with three finding types (`net_chain_stub_length`,
`net_chain_return_path` and `net_chain_tuning_profiles`) and three functions (`hasNetChain()`,
`inNetChain()` and `inNetChainClass()`).

**Do:**
- Read how a chain is stored and how each check works at the KiCad 11 tag.
- Add the three functions, then the three checks.
- Add the fixture `v11_chains`.

**Tests:** Unit tests for each function and each type.

**Done when:** 0 missed and 0 extra for the three types in the KiCad 11 job.

#### 94. `customProperty()`, `hasCustomProperty()` and `Parent`

**Why:** The two functions are in `pcbexpr_functions.cpp` at the rc1 tag.
KiCad 10.0.9 already registers `Parent` in `board_item.cpp`. It returns the footprint
reference or the UUID of the parent item. HyperDRC cannot obtain the UUID that
KiCad generates for the board.

**Do:**
- Read the two functions and the `Parent` property at the KiCad 11 tag.
- Add them.
- Add the cases to the fixture `rule_properties` for KiCad 11.

**Tests:** Unit tests for each function, and for `Parent` of a pad and of a footprint.

**Done when:** The fixture matches KiCad 11.

#### 95. `footprint_scaled_with_pads`

**Why:** The type is new in KiCad 11.

**Do:**
- Read its provider at the KiCad 11 tag.
- Add the check. Add the case to the fixture `scaled`.

**Tests:** Unit tests for a scaled footprint with pads and with none.

**Done when:** 0 missed and 0 extra for the type in the KiCad 11 job.

#### 96. The tools without the SWIG module

**Why:** `check_pads.py` and `tools/kicad_io_timing.py` use the `pcbnew` module. KiCad 11 does
not have it. KiCad 11 has `kicad-cli api-server`.

**Do:**
- Add a second path to the two tools that uses the `kicad-python` package and the API server.
- Keep the `pcbnew` path for KiCad 10.
- Compare the two paths on KiCad 10: each pad must agree.

**Tests:** Python tests with a false API object.

**Done when:** `check_pads.py` agrees on each pad in the KiCad 11 job.

#### 97. Clipper2 3.0.0 for the KiCad 11 baseline

**Why:** KiCad 10.0.8 has Clipper2 2.0.1 and KiCad 11.0.0-rc1 has 3.0.0 (the two tags, read on
2026-12-22). The union checks can give other points with the other version.

**Do:**
- Measure first: run the fixtures of items 18, 20 and 80 with the two library versions. Record
  each difference.
- If there is a difference, build the two versions and select one by the KiCad version.
- If there is none, use 3.0.0 and write that here.

**Tests:** The fixtures of the union checks in the two CI jobs.

**Done when:** The two jobs are green for the union checks.

### Group R: creepage, second round

Item 15 stays open for the MPS board in the physical model. These items add what the
reassessment of 2026-12-22 found.

#### 98. The minimum groove width in KiCad's model (done 2026-12-30)

**Why.** KiCad 10.0.9 can use the minimum groove width from the project.
The default width is zero. A path can cross a groove that is narrower than the limit.

**Do:**
- First: read the setting. If it is not 0, write the note "creepage not fully checked" and give
  exit code 3.
- Port the groove code of `drc_creepage_utils.cpp`, step for step.
- Add the fixture `creep_groove`. Let the generator set the value on some boards.
- Keep the standard comparison in `--creepage-kicad` mode. Test the groove
  option separately with the matching KiCad setting (`EnableCreepageSlot`).
  Record both results. Exclude the physical runs of item 113 from parity.
- Remove the note.

**Tests:** Each ported function with values calculated by hand, in `tests/test_kicad_creep.cpp`.

**Done when:** The fixture matches KiCad, and 5,000 seeds give no creepage difference.

**Result.** The standard KiCad model ignores the width. The groove model uses
a separate graph. The comparison enables `EnableCreepageSlot` in a temporary
KiCad configuration for a project with a positive width.
The 5,000-seed test for PR #34 used KiCad 10.0.9. Of these boards, 1,265
had a groove width. No creepage difference repeated. KiCad gave different
answers on 12 boards. Another 12 had clearance severity differences.
That test preceded the integer geometry changes in PR #30. See item 24
for the severity fix. The generator now includes the groove cases.

On 2026-12-30, all 12 fixtures with a positive groove width matched
KiCad 10.0.9 in two tests. The first test used the groove option in both
programs. The second test used the default KiCad setting and
`--creepage-kicad`. The 200 fixed seeds and all 138 saved seeds matched.
KiCad gave more than one answer for seeds 89, 119 and 145.

Seed 5053 exposed an extra creepage finding. Both KiCad models now use
the whole padstack to decide whether an unplated pad extends its net's
box. The pad can still supply a path endpoint. The fixture
`creep_groove_padstack` tests a circle 1 nm below, at and 1 nm above the
drill width. All 138 findings on seed 5053 matched KiCad 10.0.9.

#### 99. The groove width in the physical model (done 2026-12-30)

**Why.** A path along a narrow groove can exceed the length that IEC 60664-1
permits. Lee confirmed the three widths and the V-groove rule on 2026-12-24.

**Do**
- Use the project width from item 98 by default.
- Let the user set the width with `--creepage-groove-um N` or select a pollution
  degree with `--pollution-degree`. Use the widths in section 3.
- Cross a slot or cutout in a straight line if it is narrower than the selected
  width. Count the length of the crossing.
- At a V-groove, put an insulating link across the tip where it replaces the
  longest section of the contour. Count the length of the link.
- Add cases to `tests/test_creepage.cpp`, calculated by hand.

**Tests:** Analytic cases: a slot narrower than N, equal to N and wider than N.

**Done when:** The cases are exact to 1 nm, and `USER_GUIDE.md` gives the rule and its source.

**Result.** The physical model uses the project width unless the user sets
a width or a pollution degree. Tests check the path length to 1 nm at the
three widths. They include the link across the tip of a V-groove and
angles on each side of 80 degrees. The user guide gives the source and
the limits of the model.

#### 100. Creepage across a wall: the known limit (done 2026-12-25)

**Why:** A piece of a conductor is left out when it is not the conductor's nearest copper to a
wall piece. It is left out also when a slot cuts off all nearer copper (`Graph::Local`; found in
item 15, not corrected). The distance can then be too long, and a finding can be missed.

**Do:**
- Make a board that shows the fault. Calculate the correct distance by hand.
- Correct the selection: leave out a piece only if a nearer piece can get to the wall.
- Do the same for copper that is fully in a hole.
- Compare with a slow search of all pieces on random boards.

**Tests:** The board that shows the fault. A random comparison of 4,000 cases.

**Done when:** 0 of the 4,000 cases differ, and the limit is removed from item 15's text.

**Done (2026-12-25).** This changes the physical model only. KiCad's model has no walls.

- *The boards that show the fault* are in `tests/test_creepage.cpp`, with the distance calculated
  by hand. HyperDRC now gives each distance to 1 nm:

  | Board | By hand | Before |
  |---|---:|---:|
  | Nearer copper behind a slot; the way goes over a short piece of the board edge | 12.5 mm | 12.500918 mm |
  | Copper fully in a round hole, and other copper of the same net on the board | 10 mm | 26 mm |
  | A track with no width that crosses the board edge | 10.570330 mm | no path |

- *Selection.* The search first uses the copper that can be nearest to the wall piece. If each
  crossing it needs is clear, the answer is exact and the search stops. If something is in the
  way, a second search uses all copper within the limit. A piece is left out of that search only
  on proof: at the two ends of a part of the wall, the same hole or edge is in the way.
- *Copper in a hole or over an edge.* From a point on the wall, the way to copper behind the
  wall goes through the air. These parts of the wall are now left out for that copper. Before,
  they hid the other copper, and also the place where the copper itself meets the wall.
- *More faults found in the same search:*
  - The search stopped after 32 blocked crossings. It now continues.
  - The two points on the edges of the wall were searched from the best point of a coarse grid.
    One disc to one disc over the edge was 645 nm too long. The search now uses the full range.
  - When a path went over a wall from copper at the rim, directly to the other net or to other
    copper at the rim, the result named no piece for that end. It now names one.
- *Random boards.* The test makes boards with copper anywhere, and compares the answer with each
  pair of single pieces and with a sampled search of the walls that does not use the engine.
  0 of 4,000 cases differ; before, 66 did. The unit test runs the first 600.
  `HD_CREEPAGE_CASES=4000` runs them all. `fuzz_creepage` now also compares with the pairs of
  pieces.
- *Not in this item:* where two holes overlap, or a hole cuts the board edge, a wall is searched
  as if it were complete.

#### 101. Pin KiCad's reported slot cases (done 2026-12-25)

**Why:** KiCad's issues #23578 and #24523 report creepage paths round slots that KiCad's
development builds missed. A generated research report gives the issues; they were not read. It
is not known what KiCad 10.0.x answers.

**Do:**
- Read the two issues. Make one fixture board for each.
- Record KiCad's answer in `expect.json`, with the cause in `why`.
- KiCad's model must give KiCad's answer. The physical model must give the true distance,
  calculated by hand.

**Tests:** The two fixtures, and a unit test of the physical distance for each.

**Done when:** The two boards are in `kicad-compare`.

**Done (2026-12-25, KiCad 10.0.9).** KiCad corrected both cases in 10.0.4, so 10.0.9 finds both
paths. HyperDRC already had the correct answer for #24523. It had a wrong one for #23578.

- *Issue #23578, `creep_rounded_slot`.* The slot is a rectangle with rounded corners on
  `Edge.Cuts`. The reader ignored the corner radius and gave no note. The path round a slot was
  then too long (13.0416 mm, not 12.8583 mm), in both models, and a finding could be missed.
  Copper near a rounded corner of the outline was measured to the square corner, which also
  missed findings.
- *Issue #24523, `creep_two_slots`.* The path goes between the ends of two parallel NPTH slots:
  4.3478 mm.
- *The correction.* `add_round_rect` in `src/board.cpp` divides the rectangle as KiCad does:
  sides and quarter circles, or two half circles, with the radius cut to half of the shorter
  side. KiCad measures a filled rectangle, or one in a footprint turned by an angle that is not
  a multiple of 90 degrees, as a polygon. HyperDRC then keeps the arcs and sets `complete` to
  false.
- *A second fault, `creep_joined_slots`.* KiCad's own test for issue #24875 has two rounded
  slots that overlap, with an arc end of each at one point. `creep_body` joined the pieces of the
  two slots into one loop, and the path went through the joint (1.87 mm; KiCad: 3.90 mm). A
  piece of the same graphic now goes first.
- *Tests.* The three fixtures (`creep_rounded_slot`, `creep_two_slots`, `creep_joined_slots`).
  Unit tests compare both models with distances calculated by hand, and test the division of the
  rectangle.
- *Generator.* `parity_fuzz.py` writes half of its rounded outlines as one rectangle with a
  corner radius.

#### 102. Creepage with copper graphics and text (done 2026-12-31)

**Implementation on 2026-12-30.** Both models use copper drawings on the board. The physical model
also uses footprint drawings and stroke text. The tests include
`creep_graphics` and board text boxes with saved glyphs. The local tests exclude the private
board. The MPS job must still confirm the result for that board.

**Why:** A creepage rule on a board with unread copper can give the note
"creepage not fully checked". The MPS board has 6 such graphics.

**Do:**
- Add the shapes of items 10 and 12 to the two creepage models.
- Find how KiCad's creepage code reads a graphic and a text item, and port it for KiCad's model.
- Remove the note. Add the fixture `creep_graphics`.

**Tests:** Unit tests for a path that a graphic makes shorter.

**Done when:** The fixture matches KiCad, and the MPS job shows no such note (summary numbers
only).

#### 103. A creepage table for a design review (done 2026-12-31)

**Implementation on 2026-12-30.** Use `--creepage-table FILE` to write a CSV file with the distance
and margin for each rule and net pair. The tests compare the rows with
the report and compare the files for different thread counts. Item 15
remains open.

**Why:** The list of findings gives only the pairs that fail. A review of a high-voltage board needs the
margin of each pair.

**Do:**
- Add `--creepage-table FILE`: one row for each rule and net pair that was searched.
- Each row has the rule, the two nets, the necessary distance, the shortest path found, the
  margin and the layer.
- A pair with no path in the search limit has the text "more than" and the limit.

**Tests:** CLI tests: the rows are in a fixed sequence, and they agree with the findings of the
report.

**Done when:** The table for a fixture board is byte-identical for each thread count, and
`README.md` describes the option.

### Group S: reports and integration

Lee's KiCad projects call HyperDRC from continuous integration (CI). These items let other tools
read its results.

#### 104. DRC exclusions from the project file (done 2026-12-29)

**Why:** A user can exclude a finding in KiCad. The project file keeps the exclusions in
`drc_exclusions`. HyperDRC reports each excluded finding as a new one.

**Do:**
- Read `drc_exclusions`, in the old form and the present form.
- Find in KiCad's code how a finding is compared with an exclusion.
- Mark such a finding as excluded, with its comment. It does not count for the exit code.
- `tools/bench.py` compares with `--severity-exclusions`. Add the fixture `exclusions`.

**Tests:** Unit tests for an exclusion that matches, one for a finding that moved, and one with
a comment.

**Done when:** The fixture matches KiCad's excluded and not excluded findings.

**Done.** `src/exclusions.cpp` reads the list.
`src/kicad_marker.cpp` and `src/kicad_collide.cpp` find the position of KiCad's marker.
`ExclusionPass` in `src/drc.cpp` compares each finding with the list. The `exclusions` fixture
matches KiCad 10.0.9 on the 15 excluded and 42 active findings in scope. The three new fixtures
`exclusion_anchors`, `exclusion_shapes` and `courtyard_markers` have 35 excluded
and five active findings. With the stored X coordinates increased by 1 nm,
`kicad-cli --severity-exclusions` and HyperDRC accepted none of the markers
on those three boards. See the [measurements](BENCHMARKS.md#project-exclusions-on-2026-12-29)
and [remaining limits](USER_GUIDE.md#4a-findings-that-you-excluded-in-kicad).

- *Comparison.* KiCad writes a text for each excluded finding: the type, the position of the marker
  in nm, and the uuids of the two items. A finding is excluded only when its own text is the same
  (`BOARD::ResolveDRCExclusions`). A marker that moved 1 nm is a new finding. The same two items in
  the opposite order are also a new finding, except for missing connections.
- *Missing connections.* For `unconnected_items`, KiCad uses only the type and position.
  Each stored exclusion applies to one connection. A different tree of connections can
  change which end supplies the marker. For a unique source on a two-anchor net,
  the smaller X, then Y, supplies the marker. HyperDRC checks for competing sources
  and duplicate exclusions before accepting it.
- *Routes.* The marker for a length, skew or via count is at the selected item.
  For an arc, this is the centre. For uncoupled length, KiCad uses the negative side
  of the pair if available. When KiCad can select different items in memory order,
  HyperDRC keeps a finding active if an exclusion names a candidate.
- *Fills.* An isolated fill uses the first vertex. A thermal marker needs the zone,
  pad, position and copper layer. A marker from before KiCad 7 uses `F.Cu`.
- *Position.* KiCad's marker is not at the position in HyperDRC's report. HyperDRC thus calculates
  the marker again, with KiCad's integer collision functions and in KiCad's order of the items. It
  checks the marker position only for a finding whose items are in an exclusion. For a hole
  clearance between two drilled items, the report also needs the order of the first collision.
- *Creepage.* In `exclusions`, KiCad puts the marker on the pad whose net comes later in the
  net table. Its path goes directly between two round pads. HyperDRC checks that these pads are
  the only copper on their nets and that the path and its endpoints agree with KiCad's calculation.
  On 2026-12-27 the comparison with KiCad 10.0.9 matched 15 excluded and six active findings.
  In both models, moving the marker 1 nm or changing the order of its items made the finding active.
  Changing the order of the pads in the file had no effect. Changing the order of the nets
  moved the marker to the other pad.
- *Equal paths.* In `exclusion_creepage_tie`, either HV pad gives a 3 mm path to the LV pad.
  KiCad 10.0.9 can select either pair. The project excludes both markers. KiCad excludes its
  one finding. HyperDRC keeps the finding active and marks the exclusion as unconfirmed.
  The same applies if only the other pair has an exclusion at its exact marker position
  and in KiCad's item order.
- *Text and graphics.* KiCad 10.0.9 puts a size or mirror marker at the anchor of
  the text, field or text box. This includes the three saved glyph findings on
  `text_dims`. A custom disallow rule marks a footprint line at its start and a
  polygon at its first vertex. For a three-point footprint arc the marker is
  at the placed centre. In `rule_arc_properties` two exclusions match. A third
  marker is 1 nm away and the finding stays active.
  `exclusion_anchors` adds footprint circles, rectangles, Bezier curves and a dimension.
  A table cell uses its own ID. KiCad omits the cell from the JSON list of items,
  so a unit test pins the result of the CLI probe.
- *Courtyards.* Missing courtyards and holes use the footprint and pad positions
  respectively. Open lines use the width-adjusted midpoint of the gap. At zero
  clearance, a simple overlap uses the first triangle collision after the shrink.
- *Track ends.* The via or machined item must be unambiguous. KiCad tests the start
  and end against the original machined item, then falls back to the chord midpoint.
- *Copper and holes.* Graphics and custom pads keep the order of their parts.
  Chamfered pads use the project tolerance. A rectangular fill can give both a
  copper and a hole marker for the same via. A rectangular keepout uses its first
  colliding triangle for a surface-mount pad.
- *Arc clearance.* For a straight track that ends near a routed or drawn arc,
  HyperDRC can confirm a marker at the near end of the track or on the arc.
  In `arc_ties`, the two rotated footprints put one marker on each. Four
  exclusions match. A marker 1 nm away leaves the finding active.
  On `large_arc` both stale markers stay active. KiCad accepts the corrected
  positions on the shallow arc and on the track next to the nearly closed arc.
- *Not confirmed.* Selection by memory order, uncertain rotations, tied paths
  and unsupported collision geometry can still leave a named finding active.
  HyperDRC gives it `"exclusion_unconfirmed": true` and a note. It can thus
  count a finding that KiCad excludes.
- *Rotated lines.* In `straight_graphics` the first point of a line has an
  X offset of 7,796 nm after rotation. A marker at 7,795 nm must leave
  the finding active. At a [rotation tie](BENCHMARKS.md#zone-queries-and-selection)
  that can move the marker, HyperDRC keeps the finding active and
  marks the exclusion as unconfirmed.
- *Closing arcs.* If an arc closes a polygon, KiCad can change its first vertex.
  The old vertex caused four incorrect exclusions on two rotated rectangles
  and two polygons. The tests check the corrected vertex, the old vertex,
  a marker 1 nm away and the two item IDs in the opposite order.
- *Board edge.* KiCad stops at the first outline graphic that it finds near an item. The order of
  its search tree sets which one. The finding is excluded only when there is an exclusion for each
  outline graphic that is too near.
- *Types.* KiCad drops an exclusion for `via_diameter` when it loads the project, because the type
  is not in `DRC_ITEM::allItemTypes`. HyperDRC does the same and writes a note.
- *Severity.* An excluded finding has the severity of its type on the board, not the severity of its
  custom rule. Generated seed 17 showed this. The exit code and the counts do not include the
  finding. A custom rule with `(severity exclusion)` also excludes its findings.
- *Summary commands.* Both commands require all 20 checks and all findings, without a
  severity filter, a limit or a baseline. They require zero for each count of items or
  measurements not checked, including text thickness. They check the excluded and
  unconfirmed totals against the findings. Confirmed exclusions remain in the report.
  Only active findings contribute to the type counts and the exit code. An unconfirmed
  finding is active. A complete report with only exclusions has exit code 0.
- *Comparison tool.* `kicad-cli --severity-all` includes the excluded findings, so
  `tools/bench.py` does not need `--severity-exclusions`. A difference in an exclusion or its
  comment is a severity difference. The table gives the number that HyperDRC cannot confirm.
  For creepage, the comparison keeps that status with the path when it sorts by distance.
- *Randomised parity.* Each generated project has exclusions for its tracks and vias. A third of
  them are 1 nm from the marker. The generated boards did not change.
- *Fixtures.* `exclusions` has the cases that match and the cases that do not. `exclusion_pads` has
  five pad shapes and each type of hole. On 100 generated boards,
  HyperDRC made an exclusion for each finding whose marker it can calculate. KiCad agreed on all
  1,204 findings that HyperDRC then excluded. When each second
  marker moved 1 nm, there was also no difference.
- *Cost.* Two runs on three demo boards with no matching exclusion changed the number of
  instructions by between -0.03% and +0.86%. On a synthetic board with 30,000 findings and an
  exclusion for each, it increased by 60%, and the memory by 6% and 14%. The size of a finding in
  memory did not change.

#### 105. A report in KiCad's formats (done 2026-12-25)

**Why:** Tools that read KiCad's DRC report (KiBot is one) cannot read HyperDRC's report.

**Do:**
- Add `--format kicad-json`: the JSON format of `resources/schemas/drc.v1.json` at the tag.
- Add `--format kicad-report`: KiCad's text report.
- Make sure in CI that the JSON agrees with KiCad's schema file.

**Tests:** CLI tests for the two formats. A test against the schema.

**Done when:** `tools/bench.py` can read HyperDRC's `kicad-json` report with the function that
reads KiCad's.

**Done (2026-12-25).** `--format kicad-json` and `--format kicad-report`
(`src/kicad_report.cpp`). The texts come from `drc_report.cpp`, `drc_item.cpp`, the
`GetItemDescription` functions of the board items and the test providers at the tag.

- *The reader.* `read_report` and `kicad_findings` of `tools/bench.py` read the report and give the
  same findings as HyperDRC's own format (`tests/python/test_kicad_report.py`). With `kicad_board`
  the reader needs all three severities. The default report has errors and warnings only, as in
  KiCad. The comparison uses `--severity-all`.
- *The schema.* `tests/schemas/drc.v1.json` is a copy from the tag. KiCad's packages do not contain
  the file. The reports of all the boards in `tests/kicad` agree with it.
- *Compared with KiCad's reports.* `tests/kicad/check_report.py` compares the severity, the
  description and the text, position and order of the items of each finding that both have. It
  runs in `kicad-compare`. The local comparison on macOS with KiCad 10.0.9 found no differences
  in these fields for 701 findings on 73 test boards and 812 findings on 13 demo boards.
- *Not the same as KiCad.* The user guide, section 6b, lists the limits. The one that a later item
  can remove: the text report names the board setup, not the net class, for a via's diameter and
  hole, because HyperDRC does not read those net class values.
- *Exclusions.* Both formats use the project comment and the selected severities. If HyperDRC
  cannot confirm an exclusion, it sends a warning to stderr and keeps the original severity.

#### 106. A SARIF report (done 2026-12-25)

**Why:** GitHub's code scanning shows a SARIF 2.1.0 file on a pull request. KiCad writes no
SARIF.

**Do:**
- Add `--format sarif`.
- Each finding type is one rule. The fingerprint of a result comes from the type and the item
  ids.
- Give a line of the board file only when the reader knows the line of the item.

**Tests:** A test against the SARIF 2.1.0 schema. A test that the fingerprint does not change
when an item that is not related moves.

**Done when:** The SARIF file of a fixture board agrees with the schema.

**Done (2026-12-25).** `--format sarif` writes the report as SARIF 2.1.0. The files of all the
boards in `tests/kicad` agree with the schema of OASIS, and their results are the findings of the
JSON report (`tests/python/test_sarif.py`, in the coverage job of CI).
- *Fingerprint:* a hash of the type and the sorted item ids, then a number for findings with the
  same type and items. Its name is `primaryLocationLineHash`, because GitHub reads no other name.
- *Not complete:* a check that is not complete gives `executionSuccessful: false` and an
  `error` notification. SARIF then does not let a reader assume that the results are complete.
- *Schema:* `tests/sarif` has an exact copy, with the notice that OASIS asks for.
- *Not tested:* an upload to GitHub. See the [CI example](CI.md).
- *With items 104 and 107:* an excluded finding has its comment as the `justification` of the entry
  in `suppressions`. With `--baseline`, each result has the `baselineState` `new` or `unchanged`.

#### 107. A baseline: only the new findings (done 2026-12-25)

**Why:** A board with known findings fails CI on each run. A user wants to know only what a
change added.

**Do:**
- Add `--baseline REPORT`.
- A finding with the same type and items as one in the baseline is marked as known.
- The exit code counts only the new findings. The report gives the two numbers.

**Tests:** CLI tests: no new finding, one new finding, one finding that was corrected.

**Done when:** The tests pass, and `README.md` describes the option.

**As built:**
- *The comparison.* `read_baseline` and `mark_known` in `src/report.cpp`. The key is the type and the
  UUIDs of the items, in any order and in either letter case.
- *One for one.* Each finding in the baseline makes one finding known. Item 53 can give two
  `track_angle` findings for the same two items, so a new second joint must not be hidden.
- *Fail closed.* A finding with an item that has no UUID is new. A baseline that can't be read, or that
  is not a HyperDRC report, is an error. `--report` can't replace the baseline.
- *With item 104.* `Violation::known` is separate from an exclusion. An excluded finding is not in the
  numbers of new and known findings. A finding whose exclusion was removed is new.
- *With item 108.* The baseline is compared with all the findings, then the severities are selected.
  In the other order, a finding that is left out could make a new one with the same items known. Of
  two findings at one place, the one with the severity of the baseline is known. The exit code counts
  the findings that are selected and not known.
- *KiCad reports.* KiCad has no field for known findings. With either KiCad output format,
  `--baseline` gives exit code 64. Only a HyperDRC JSON report can be a baseline.

#### 108. The options and exit codes of `kicad-cli` (done 2026-12-25)

**Why:** A CI script that calls `kicad-cli pcb drc` cannot call HyperDRC with the same options.

**Do:**
- Add `--severity-all`, `--severity-error`, `--severity-warning` and `--severity-exclusions`.
- Add `--exit-code-violations`: the exit code is then 5 when there are findings, as in
  `kicad-cli`.
- Keep the present exit codes as the default.

**Tests:** CLI tests for each option.

**Done when:** The tests pass, and `--help` and `README.md` describe the options.

**Done (2026-12-25).** The five options work as in KiCad 10.0.9. HyperDRC counts the findings by
severity, then removes the severities that are not selected. The exit code comes from these
counts, not from the list. A run without the options gives the same report as before.
- *KiCad's rule:* without a `--severity` option, `kicad-cli` selects errors and warnings. It
  counts an exclusion only with `--severity-exclusions` or `--severity-all`. A finding of a rule
  with `(severity exclusion)` is an exclusion. In KiCad's JSON its severity is `error` and
  `excluded` is true.
- *CI:* `tests/kicad/check_severity.py` compares the exit codes, the severities and the findings
  with `kicad-cli` in 14 runs on two new boards, `severities` and `severity_exclusion`.
- *Kept different:* a check that is not complete still gives exit code 3 when it has no selected
  finding.
- *With item 104:* an excluded finding of the project is an exclusion too. It counts only when
  exclusions are asked for. If a run asks for exclusions and leaves out a finding whose exclusion is
  not confirmed, the run is not complete.

#### 109. A C interface for callers in one process

**Why:** HyperRoute does a DRC of each board that it routes. It starts a process now. The serve
mode of item 16 keeps a board in memory, but a caller in the same process needs no pipe.

**Do:**
- Add `include/hd/capi.h`: open a board from text, apply an edit, get the report as JSON, close.
- No global state. Two boards can be open in two threads.
- Build a static library and a shared library.

**Tests:** A C test program. ASan and TSan with two boards in two threads.

**Done when:** The test program gives the same report as the CLI for each fixture board.

#### 110. A `pre-commit` hook and a CI recipe (done 2026-12-25)

**Why:** Each user writes the CI call again.

**Do:**
- Add `.pre-commit-hooks.yaml`: the hook checks each board file of the commit.
- Write `docs/CI.md`: a GitHub Actions example that uploads the SARIF file, and the three-tier
  method of Lee's projects.
- `README.md` names the two files as plain text.

**Tests:** A test that runs the hook command on a fixture board.

**Done when:** The documents test of `tests/python/test_docs.py` covers `docs/CI.md`.

**Done (2026-12-25).** The [hook](../.pre-commit-hooks.yaml) checks each staged board.
The [CI guide](CI.md) gives the three tiers and a GitHub Actions workflow.
The tests run the hook and the example commands on fixture boards. CI must still pass.

#### 111. Release v0.2.0

**Why:** The last release is v0.1. Lee pushes the release tags.

**Do:**
- Add `tools/check_release_zip.py`: it opens each ZIP file and runs the binary on a fixture
  board.
- Write the release notes from this plan: what is checked, what is not.
- Build a candidate with the workflow, with no publication.
- Lee: push the tag when the candidate is good.

**Tests:** Python tests of the check tool.

**Done when:** The workflow publishes v0.2.0 from a commit with a green `ci` run.

#### 124. Findings before and after an edit (done 2026-12-30)

**Why:** A fix can remove one finding and add another elsewhere without changing the
total. A warning can become an error on the same items. Item 107 can mark it known.

**Do:**
- Add a read-only Python tool for two saved revisions of a board. Run the same
  HyperDRC binary with identical options on both, each with its own project and rule
  files. Take full JSON reports, with no severity filter, limit or baseline.
- Use item 107's identities and pair findings one for one, even across a change of
  exclusion. Show added and disappeared findings and the before and after values
  for changes of severity, exclusion, rule, measured value or limit.
  Pair exact matches first. Keep unmatched duplicates. Include the whole board.
  Say "disappeared" even if the item was deleted or the rule changed.
- Give a stable JSON order and refer back to each report by finding index. If an
  identity is missing or a pairing is ambiguous, list the affected findings as
  unpaired. Fail the comparison on uncertainty, a failed run, an incomplete or
  truncated report, or a difference in checked types. Never report a fix from a
  missing result. Keep both reports and their exit codes. A successful comparison
  means the reports could be compared. It says nothing about whether the board passes.

**Tests:** Compare identical revisions, a move, a deletion with a new finding elsewhere,
two joints on the same items, reversed UUID order, a missing UUID, a missing tuning
profile, a smaller gap and a warning promoted to an error. Add and remove an exclusion. Test a
failed process, malformed JSON, unequal scope and `complete: false` even with
violations. Repeat at one and eight threads.

**Done when:** Every finding on either side is accounted for exactly once, including
unchanged pairs. The tests give byte-identical comparisons across thread counts.
`docs/CI.md` shows an edit with equal counts and different findings and keeps the
ordinary DRC run as the gate.

**Result on 2026-12-30.** [The comparison tool](../tools/edit_diff.py) keeps both
reports and their exit codes. It lists changes in [a separate JSON file](../schemas/edit_diff.v1.json).
It uses the physical creepage model unless you specify `--creepage-kicad`.
See [the CI example](CI.md#compare-two-saved-boards).

### Group T: test depth

Items 112 and 114 to 120 are complete on `271cac2c`. Check item 113 after each
change to the set of boards or the code that they run.

#### 112. Tests by transformation (done 2026-12-25)

**Why:** A board that is moved, turned by 90 degrees or mirrored must give the same findings,
moved in the same way. This test needs no KiCad.

**Do:**
- Add `tools/metamorphic.py`. It uses the boards of the parity generator.
- Transformations: move by a whole number of nm, turn by 90 degrees, mirror, put the items in a
  different sequence, cut one track into two.
- Compare the findings after the transformation is applied to them.

**Tests:** Python tests of each transformation. A test with a fault put in on purpose.

**Done when:** 200 seeds pass in `ctest`, and the test finds the fault put in on purpose.

**Done (2026-12-24):** `tools/metamorphic.py` and `tests/python/test_metamorphic.py`. `ctest` runs
seeds 0 to 199 in four parts (`python_metamorphic_seeds_*`).

- *Transformations.* There are seven: move, turn, mirror, two that change the sequence of the items
  (one keeps the sequence of the tracks and vias), and two that cut a track (one only at a point
  where the track touches nothing). The head of the tool says which findings stay in each one, and
  why some do not. The tool prints how many findings it set aside for such a reason. All other
  differences fail.
- *What stays.* All rules give the same finding at the same place after a move, a turn, a mirror
  and a new sequence. There are three exceptions: the place of a creepage finding, of a finding
  between parallel edges or arcs with one centre, and small changes for arcs.
- *Arcs.* KiCad 10.0.9 calculates the centre of an arc from its board coordinates and rounds it.
  Its own findings for arcs change when the board moves: on 6 generated boards `kicad-cli` gave one
  clearance finding more or less after a move, and HyperDRC with the arc circle of pull request #25
  agreed with KiCad before and after. The tool sets aside a change of not more than 0.0005 mm for arcs.
- *Limits for arcs.* On 2026-12-27 we checked both boards of 43 reduced cases with
  KiCad 10.0.9. KiCad changed its findings in 36 cases. Moving seed 7 added a
  clearance finding at 0.0285 mm. Cutting a track in seed 9 changed one clearance
  finding at 0.1003 mm into two at 0.1003 and 0.0115 mm. The transformation test
  now sets the generated gap for an arc pair, an arc and a track or a round corner
  at least 2 µm from contact and the nominal limit. This keeps the gap away from
  the 0.5 µm reduction in the limit and the rounding of the centre. The KiCad
  comparison still uses exact ties. No seed or finding type is excluded.
- *Seven checker differences.* In seeds 12, 18, 46 and 49 the distance to a
  segment comes from the last candidate that hits the arc. For seed 66, the
  physical creepage search uses net names to order the graph and the search.
  In both transformations of seed 122, the choice between a keepout and a rule
  is independent of the position of the finding.
- *A cut.* It changes the length of a track and the angle between two tracks. Each piece can also
  have its own copper or edge finding, but the finding of the whole track must stay.
- *Sequence.* In a group of touching items with no pad, KiCad gives each item the net of the first
  track or via in the file. Thus a full change of the sequence is tested with `--keep-nets`.
- *Planted faults.* Each transformation has a planted fault, and the test fails if it does not find
  it. The real checker runs behind a runner that damages the board. Two faults put into the C++ code (a pad at 90
  degrees read as at 0, an arc read in one direction only) are also found.
- *Compared with KiCad 10.0.9.* `metamorphic.py parity` on seeds 0 to 3: 20 of 26 changed boards
  agree. The 6 changes of seed 3 have the same two extra findings as the board before the change: a
  via in the fill of a different net. KiCad gives the via the net of the zone. That is item 7
  (zones in connectivity). The fills of this tool cause it, because they do not keep away from
  other copper.
- *A real fault.* Two vias that overlap have two hole findings with an actual value of 0. The
  reported `gap` depended on the sequence of the file (33 of the 200 seeds). `run_drc` now
  compares all the values of a finding before it keeps one.

#### 113. Code that no compared board runs (in progress)

**Local result on 2026-12-29.** On Ubuntu 26.04 x86-64 with GCC 13.4.0 and
KiCad 10.0.9, the 235 boards on `e53e08c` left 2,165 of 21,273 lines unrun.
The previous limit was 2,219. Five more boards bring the count and the limit
to 1,830 (8.6%). `creep_wall_paths` and `creep_round_board` cover 178 more
lines in the creepage engine and board reader. `glyph_triangle` covers 86 in
polygon handling, `arc_chord_shorts` covers 42 in the shape tests and
`netclass_braces` covers 29 in net class patterns. Of the 227 fixtures, 50
also run in physical mode for coverage only. The comparison with KiCad keeps
`--creepage-kicad`. Use `--jobs 4` to run four boards at once locally.
The default remains two.

**Result on 2026-12-27.** The [coverage job on main](https://github.com/lfarrand/hyperdrc/actions/runs/52145053580/job/161242618292)
ran 196 boards. They did not execute 1,860 of 18,223 lines of `src` (10.2%).
The limit in `tools/compared_coverage.json` was 1,930 lines. PR #57 included
the default physical run. At `271cac2c`, `physical_creepage_options` selects
42 of the 183 fixtures for that run.

**Batch 4 on 2026-12-28.** GCC 13.3.0 on Ubuntu 24.04 x86-64 in Docker
measured 3,290 lines of `src` that 250 boards did not run. Exporting the
15 schematic netlists for both report formats and adding `drawn_net_ties`
covered 327 more lines. The 251 boards left 2,963 of 25,281 lines (11.7%)
uncovered. This is the new limit, up from 2,219. Of the 2,963 lines, 392
handle net-tie groups added through the C++ API after loading a board and
93 belong to the reference rule evaluator used by unit tests. KiCad expands
stacked pin ranges before writing its netlists. Those exports therefore
leave the reader's support for compact ranges to unit tests.

**Batch 4 after PR #58 on 2026-12-29.** GCC 13.3.0 measured 2,963 of
25,327 lines (11.7%) unrun on 253 boards, including `graphic_chain_limits`
and `npth_via_clearance`. The limit stayed at 2,963. Compared with the
251-board baseline, `board.cpp` and `graphic.cpp` each had one more unrun
line, and `drc.cpp` and `kicad_marker.cpp` each had one fewer.

**Batch 5 on 2026-12-30.** On Ubuntu 26.04 x86-64 with GCC 13.4.0, the
291 fixtures and 13 demos left 2,740 of 28,174 source lines untested.
The limit from `5f07aab` stays at 2,742. The physical tests use a width
of 250 µm on `creep_slot` and `creep_notch`. They also use pollution
degree 2 on `creep_slot`. These tests count only for coverage.

**Car 3 on 2026-12-31.** With GCC 13.4.0, the 369 fixtures and 13 demos left
2,679 of 33,926 source lines untested. The limit stays at 2,742.

**Remaining work.** Keep the report, severity and schematic comparisons.
Keep the physical tests in Batch 6. Exclude the counters from unit tests of the APIs.
Verify the job summary and the measured limit after each batch.

- *The number.* On `ba539fc`, the 13 demo boards and 57 test boards did not run 1,406 of 8,026
  lines of `src` (17.5%); with three more boards the number was 1,298 of 8,020 (16.2%). Rebased
  onto `5593b38` (PRs #26, #28, #32) with item 40 (`src/input.cpp`), the 13 demo boards and 72
  test boards do not run 1,460 of 9,583 lines (15.2%). GCC 13.3.0 on Ubuntu 24.04 x86-64 (a
  container on macOS) gave these numbers, not the GitHub runner. With items 34, 40, 112
  and the integer geometry changes, 13 demos and 100 test boards leave 1,930 of 10,896
  lines untested (17.7%). Combining PRs #36, #38 and #44 onto `153d9355` (99 test boards)
  with the `class_priorities` fixture gives 13 demos and 108 test boards that leave 1,902
  of 11,103 lines untested (17.1%), below the 1,930 baseline in `tools/compared_coverage.json`.
- *The gate.* `tools/compared_coverage.py` runs the boards and reads the counters with `gcov`.
  It fails when the number is above `tools/compared_coverage.json`. It also fails when a demo
  board, a test board, a source file or a counter is missing. It does not use the counters of
  the unit tests, and it measures no time.
- *Earlier fixture selection.* Seven of the ten largest functions were in the
  physical creepage model. KiCad has no equivalent model. Two functions handled
  the command line. The `rule_operators` and `rule_functions` fixtures exercise
  `CodeGen::gen`, `eval` and `call` in `src/dru.cpp`.
- *Three faults found.* Unit tests pinned the first two. (1) `hasNetclass()` accepted the joined name
  of the classes and no wildcard. Also, KiCad adds Default to the classes of a net when they
  leave a parameter unset (`NET_SETTINGS::makeEffectiveNetclass`). HyperDRC did not, so
  `hasNetclass('Default')` and `hasExactNetclass()` gave different answers. (2) HyperDRC used
  the diff pair gap of a class only when a net had one class with a clearance and a gap. KiCad
  takes each from the class with the highest priority that sets it, or from Default. (3) Of two
  classes with the same priority, HyperDRC used the first assigned one. KiCad uses the first by
  name. The board for (2) and (3) is `class_pairs`.
- *Not in the number.* The random boards of `tools/parity_fuzz.py` also run code. They need
  KiCad, and the `coverage` job does not install it.

**Why.** Count the source lines that the compared boards do not execute.
A unit test can agree with an incorrect implementation.

**Tests.** Check the tool with a small coverage file. Verify that missing inputs
and invalid reports fail the job.

**Acceptance.** Include the physical runs in coverage only. Show the count and
the ten largest functions in the job summary. Add fixtures for the three largest
functions that the boards can exercise. Fail the job above the accepted limit.

#### 114. The same report on each platform (done 2026-12-25)

**Result on 2026-12-27.** In run 52145053580, `platform-reports` compared
the reports from Linux x86-64, Windows x86-64 and macOS arm64. The reports
agreed byte for byte after removal of the run fields.

**Earlier test on 2026-12-24.** Eight of 528 files differed between Linux
and macOS. Four generated boards had differences at most 3e-14 degrees in
`track_angle`. The local test with 12 digits gave identical files.

**Why.** Each platform must give the same report for each thread count.

**Do:**
- Each build job writes the reports of the fixture boards and of 200 generated boards.
- A last job compares the files of all platforms byte for byte.

**Tests:** The comparison job is the test.

**Done when:** The comparison job is green on `main` for Linux x86-64, Windows x86-64 and macOS
arm64.

#### 115. Boards in the formats of KiCad 6 to 9 (done 2026-12-25)

**Why.** The original fixtures used KiCad 10. The reader must also support
the formats of KiCad 6 to 9.

**Do:**
- Get the demo boards at KiCad's tags 6.0, 7.0, 8.0 and 9.0 in the job. Do not commit them.
- Read each board with HyperDRC.
- Upgrade each board with `kicad-cli pcb upgrade` and compare: the two reports must have the
  same findings.

**Tests:** Python tests of the tool with small boards in each format.

**Done when:** Each old board gives the same findings as its upgraded copy, or the difference
has a fixture and a correction.

**Local result on 2026-12-24.** The 63 demo boards of KiCad 6.0.11, 7.0.11,
8.0.9 and 9.0.9 gave the same findings as their upgraded copies with KiCad
10.0.9 on macOS. The CI comparison passed in run 52145053580 on 2026-12-27.

| Format | Boards | Findings, own rules | Findings, strict rules | Boards not fully checked |
| --- | ---: | ---: | ---: | ---: |
| 20171130 (KiCad 5) | 1 | 0 | 0 | 1 |
| 20210424 | 1 | 0 | 4 | 0 |
| 20210722 | 1 | 0 | 1379 | 0 |
| 20211014 (KiCad 6) | 11 | 3 | 37329 | 0 |
| 20221018 (KiCad 7) | 14 | 1 | 38816 | 0 |
| 20231007 | 2 | 0 | 22 | 0 |
| 20240108 (KiCad 8) | 13 | 14 | 48395 | 0 |
| 20241030 | 1 | 1 | 313 | 0 |
| 20241229 (KiCad 9) | 19 | 270 | 214781 | 0 |

- *The tool.* `tools/old_formats.py` gets the demos from KiCad's repository. The commit of each
  release is fixed in the tool. It uses the last release of each version, not the first. Most
  boards have no findings with their own rules, so the tool also uses strict rules.
- *The one board that failed.* `RoyalBlue54L-Feather` of 9.0.9 gave a read error. KiCad 9 wrote
  teardrop values without their `(`, and KiCad 10.0.9 accepts that. The reader and
  `tools/bench.py` now accept it too. The board gives 227 findings, the same as KiCad's DRC.
- *Read as KiCad does now.* The times that KiCad 5 used as ids, the old overbars in net names, a
  zone's net name that is not the name of its net number, and a fill without a layer. An upgrade
  of a KiCad 5 test board with KiCad 10.0.9 confirms each. KiCad does not convert an old overbar
  in a zone's net name, so such a zone has a net of its own. `test_zone_overbar_with_kicad` holds
  this.
- *CI.* A cache keeps the demo boards, with the four commits as its key. Thus only the first run
  needs KiCad's server.
- *Not read, and now not proven clean (exit 3).* Arcs given by an angle, fills that KiCad makes
  larger, fills made of segments, copper layers with only a user name, and the rules in a KiCad 5
  board file. The first three gave only a note before. The one board that is not fully checked
  has rules in its file.
- *A result that changed from run to run.* When a via was at the same distance from a zone on
  several layers, the sort left the layer to chance, and with it the number of
  `copper_edge_clearance` findings. The sort now includes the layer.
- *Tests.* `tests/python/test_old_formats.py` has a small board in the format of each version,
  the `[formats]` tests in `tests/test_board.cpp` have each case above, and
  `fuzz/corpus/unbalanced_old_format` is a new seed. It has no `.kicad_pcb` extension, because only
  `read_board` accepts it and not the plain reader.

#### 116. A second corpus: open-hardware boards (done 2026-12-25)

**Why:** The 13 demo boards are KiCad's own. Boards from other designers use the file format in
other ways.

**Do:**
- Add `tools/corpus.json`: 30 boards or more, each with its repository, its commit and its
  licence.
- A weekly workflow gets the boards and compares them with KiCad. The boards are not committed.
- A difference opens one issue, as the nightly run does.

**Tests:** Python tests of the corpus file and of the issue step.

**Done when:** The first run is triaged to no difference without a cause.

**Done (2026-12-25, KiCad 10.0.9).** `tools/corpus.json` lists 37 open-hardware boards from 37
public GitHub repositories (KiCad 6: 10, KiCad 7: 7, KiCad 8: 8, KiCad 9: 7, KiCad 10: 5), each
pinned to a verified 40-character commit SHA and open-hardware licence. `tools/corpus.py` fetches
each board and its optional sibling `.kicad_pro` and `.kicad_dru` files into a cache, compares
HyperDRC against KiCad 10.0.9 through `tools/bench.py`, and opens or updates one `corpus-weekly`
issue on differences. `.github/workflows/corpus-weekly.yml` runs weekly, on pull requests that
change `tools/corpus.*`, and on manual dispatch. `tests/python/test_corpus.py` tests the manifest,
fetcher, runner and issue reporter offline.

All eight triaged parity root causes across the 10 initially differing boards are fixed and pinned
by fixtures (`tests/kicad/corpus_parity_1`, `edge_npth_and_multi`, `no_project_defaults`,
`noncopper_keepout`):
1. `bus-pirate-5-plank`: single-sided PTH pads (`F.Cu` only) expand onto all copper layers when
   the footprint has no custom `(stackup ...)` (`FOOTPRINT::FixUpPadsForBoard`).
2. `moteus-x1`: net-tie exemption uses KiCad's UUID order and `SHAPE::Collide` point.
3. `olimex-rp2350-pico2-xxl`: pad and footprint clearance overrides apply only when the other item
   is on a copper layer (`PAD::IsOnCopperLayer`).
4. `crkbd-corne-chocolate`, `inkplate-10`: non-copper NPTH pads without an annular ring skip
   `copper_edge_clearance`.
5. `sensor-watch`, `inkplate-6`: copperless NPTH pads (any drill shape) skip
   `copper_edge_clearance`, and `bench.py` normalizes multi-segment `Edge.Cuts` hits per pad.
6. `ulx3s`: boards without a sibling `.kicad_pro` use KiCad's `BOARD_DESIGN_SETTINGS` defaults.
7. `openesc-20x20`: filled non-copper zones (including wildcard layer keepouts) are checked for
   `items_not_allowed`.
8. `zynq-som`: straight-track crossing runs KiCad integer `SEG::intersects` in UUID order after
   `QueryColliding` against `m_DRCMaxClearance` (including KiCad 10.0.9's 1.0 mm floor).

All 37 of 37 corpus boards match KiCad 10.0.9 with 0 missed, 0 extra and 0 severity differences.

#### 117. Reader fuzzing with structure (done 2026-12-25)

**Why:** The reader fuzz target starts from three boards. Random bytes seldom get past the first
token.

**Do:**
- Add boards of the parity generator to the corpus, one for each item kind.
- Add a mutator that changes a full S-expression: delete it, copy it, exchange two.
- Keep the corpus between CI runs.

**Tests:** The mutator on small inputs.

**Done when:** The fuzz job runs with the new corpus, and its line coverage of `src/board.cpp`
before and after is recorded.

**CI on 2026-12-27.** The fuzz job in run 52145053580 restored the reader
corpus from run 52119747541. It ran the reader tests, removed redundant inputs
and saved the new corpus.

- *Corpus.* `python3 tools/parity_fuzz.py corpus --out fuzz/corpus` writes 20 boards
  (`generated-*`), one for each item kind of the generator: tracks, arcs, vias, pads, a zone, a rule
  area and outlines. Each board has its outline, the item and at most one other item. KiCad 10.0.9
  filled and saved the board with the zone.
- *Mutator.* `fuzz/sexpr_mutator.hpp` deletes, copies or exchanges full lists. It makes half of the
  new inputs. libFuzzer makes the others with its own mutations, because numbers and words must
  change too. The outermost list is not changed: a file without it is empty.
- *Between CI runs.* The fuzz job gets the newest corpus from the cache of GitHub Actions. After the
  fuzz run, it keeps only the inputs that add coverage and saves them. If a target fails, the job
  keeps the input as an artifact. Put that input into `fuzz/corpus` with the correction.
- *Line coverage of `src/board.cpp`* (1,012 lines at `ba539fc`, clang source coverage, macOS,
  20,000 runs for each of the libFuzzer seeds 1, 2 and 3):

| Target | Corpus files only | Seed 1 | Seed 2 | Seed 3 | Mean |
|---|---:|---:|---:|---:|---:|
| Before | 76.4% | 83.0% | 83.2% | 81.5% | 82.6% |
| New corpus, no mutator | 79.2% | 85.5% | 84.9% | 86.1% | 85.5% |
| New corpus and mutator | 79.2% | 87.5% | 86.0% | 87.1% | 86.8% |

#### 118. Unit tests for the fixture scripts (done 2026-12-25)

The three test files are in `tests/python`. They do not run KiCad, and `ctest` runs them. The
Python coverage gate includes `tests/kicad`, with a limit of 90% for each script. Measured on
macOS on 2026-12-24, with branches: `make_boards.py` 99.8%, `check_kicad.py` 97.0% and
`check_pads.py` 99.0%. The coverage job passed the 90% check for each script
in run 52145053580 on 2026-12-27.

This work found two faults in `check_pads.py`. It returned 0 when KiCad could not load a board,
and it gave no message when HyperDRC had no copper entry for a layer that it compares. Each of
the two is now a failure.

**Why.** The original Python coverage check omitted these three scripts (section 1.5).

**Do:**
- Add unit tests for the three scripts, with no KiCad.
- Add `tests/kicad/*.py` to the Python coverage gate.

**Tests:** The unit tests.

**Done when:** The coverage gate includes the three scripts at 90% or more.

#### 119. MSVC warnings as errors (done 2026-12-25)

**Why.** The original Windows build disabled `HD_WERROR` (section 1.5).

**Do:**
- Correct each MSVC warning at `/W4`.
- Set `HD_WERROR=ON` for the Windows job.

**Tests:** The Windows build is the test.

**Done when:** The Windows job is green with warnings as errors.

**CI on 2026-12-27.** The Windows build and tests passed with `HD_WERROR=ON`
in run 52145053580. MSVC treats warnings in `hd_core` as errors.

- *What MSVC reported.* The log of the Windows job for commit `ba539fc` (MSVC 19.52, `/W4`) has
  warnings from five expressions in three files. It has no other warnings.
- *C4244, possible loss of data.* In `src/board.cpp`, a vector of `int` went into a vector of
  `std::uint8_t`. In `src/creepage.cpp`, `std::fill` put an `int` in a vector of `char`. The types
  are now explicit. The values do not change.
- *C4146, minus on an unsigned value.* `src/drc.cpp` used `r & -r` in three places. It now uses
  the function `lowest_bit()`.
- *The limits.* `HD_WERROR` applies to the library `hd_core` only, with each compiler. The tests,
  `src/main.cpp` and `tools/dump_pads.cpp` do not use `/W4`. A new MSVC on the Windows image can
  give new warnings, and the job then fails.

#### 120. A shrinker for real boards (done 2026-12-25)

**Why:** The shrinker of `tools/parity_fuzz.py` works only on boards that it made. A difference
on a real board has thousands of items.

**Do:**
- Add `tools/shrink_board.py`: it removes top-level items, then the children of footprints,
  while the difference or the crash stays.
- A shrunk copy of a private board is private. The tool prints that warning for each board that
  is not in `tools/corpus.json`.

**Tests:** Python tests: a difference put in on purpose shrinks to 3 items or fewer.

**Done (2026-12-25).** Added `tools/shrink_board.py` and `tests/python/test_shrink_board.py` for
real `.kicad_pcb` boards (plus sidecar `.kicad_pro` and `.kicad_dru`). It shrinks top-level
items, `Edge.Cuts` pieces, footprint children, custom rules, and unused net declarations in
parity or crash mode, ignores `"incomplete"`/`"error"` signature entries when isolating real
mismatches, verifies pinned git checkouts (board and sidecar blobs) against `tools/corpus.json`,
and prints a privacy warning for unverified or non-corpus boards. Corpus parity differences from item
116 were shrunk into `tests/kicad/corpus_parity_1`, `edge_npth_and_multi`, `no_project_defaults`
and `noncopper_keepout`.

**Done when:** The tool shrinks one difference from item 116 to a fixture board.

#### 125. KiCad's own DRC regression boards (done 2026-12-30)

**Done (2026-12-30).** The weekly job compares five boards from `tools/kicad_qa.json`.
On Linux and macOS, both checkers found one arc clearance error, three keepout violations and
two assertion failures. The reduced case `class_assertions` tests the full component
class name and class membership in assertions. The skew rule gave no findings.
Check the solder mask again after item 20.

**Why:** KiCad keeps small boards for bugs that a demo or an open-hardware design
may never exercise. Some tests change the board after loading it. Their expected
counts alone cannot tell us what the CLI reports on the file.

**Do:**
- Give item 116's runner a separate manifest pinned to the source commit of KiCad
  10.0.9. Start with the five [reviewed boards](research/backplane/README.md).
  Record each path, licence, reason, relevant check and expected project and rule
  files. Fetch them at run time. Keep the 37 open-hardware boards separate.
- Run both checkers on the same saved input with `tools/bench.py`. Record the
  in-scope findings by type, the types outside scope and counts at KiCad's limits.
  A board with no finding of its intended type gives no positive evidence for that
  type. Item 57 landed in pull request #60 (`5f07aab`), so check the assertion case
  now and revisit the mask case when item 20 lands.
- Run weekly and on changes to this manifest or runner. Include the results in the
  existing weekly issue without letting a clean run of one set close the other's
  failures. Shrink differences and add regression fixtures under `tests/kicad`.

**Tests:** Offline tests reject an unpinned revision, duplicate board, missing
required file, failed download, empty selection and incomplete report. Test a board
with no project, a capped type and a mismatch in only one set. Compare the arc
clearance and keepout findings with live KiCad in CI.

**Done when:** All five boards run, the arc and keepout cases each exercise their
intended type, and the weekly run has zero missed, extra or wrong-severity findings
in scope. The summary distinguishes an unchecked type from a checked type with zero
findings and identifies every count that is a lower bound.

#### 128. Seeded defect check on a temporary copy of a private board (in progress)

**Progress.** The `seeded` command compares changes from a clean copy for each tool.
The public test uses two added vias and one narrower track. The live
`mps-board` step needs the [private defect table](CI.md#private-defect-table).
Keep this item open until that step runs on the private board.

**Why:** Issue #55 notes that zero findings on a clean private board cannot prove
that HyperDRC and KiCad catch real defects on that design. A seeded test on a
temporary copy confirms defect detection without exposing private data.

**Do:**
- Run HyperDRC and KiCad 10.0.9 on a clean copy of the private board with the same
  fast rules. Keep each clean report as the baseline for that tool.
- Use the board project's defect table to build a temporary copy for each test case.
  Run the preparation step with no access to repository credentials. Start with two
  clearance violations between nets and one track below minimum width. Record each
  defect position, expected rule and expected finding type for each tool.
- Run both tools on each temporary copy and compare each report with that tool's
  clean baseline. Require each tool to report at least one new finding within 1 mm
  of each seeded defect with the expected rule and finding type.
- Compare all other in-scope deltas between the two tools (rule, type, position and
  count). Exclude expected KiCad connectivity findings from added vias (dangling via
  and unconnected item). Keep open-connection and schematic-field cases KiCad-only.
- Fail the check on any missed defect, tool error, missing report or timeout.
  Publish only summary counts, keep all board data and reports private, and remove
  temporary copies after the run. Keep the clean comparison as a separate check.

**Tests:** Unit tests in `tests/python/test_tools.py` for defect injection parsing,
baseline delta matching within 1 mm, missed-defect failure, side-effect filtering,
temporary-copy cleanup and privacy-safe summary output.

**Done when:** The seeded test runs in CI on the private board, fails when either
tool misses a seeded defect, publishes counts only and cleans up all temporary copies.

#### 121. Overlapping cutouts in creepage (in progress)

**Why:** Cutouts and NPTH slots that overlap each other or intersect the board outline are not
merged into a single barrier polygon before building the creepage surface.

**Do:**
- Union overlapping cutouts and slots (and clip against the outer board contour) before building
  the creepage barrier walls.
- Pin overlapping-cutout behaviour against KiCad 10.0.9 in `tests/kicad`.

**Tests:** Unit tests in `tests/test_creepage.cpp` and a KiCad parity fixture.

**Done when:** Overlapping cutouts agree with KiCad in `--creepage-kicad` and produce valid
shortest surface paths in the physical model.

**Progress.** The physical model joins overlapping polygon cutouts. It
keeps islands separate and limits wall crossings to continuous sections.
It tests the sweeps of curved walls. Two arcs on opposite sides of the
same circle do not touch. Each island in a union has its own drills.
The KiCad models keep the original cutouts. The `creep_overlap_cutouts`
fixture tests the result. If a cutout touches the outer edge, the check
is incomplete. Item 15 is open.

#### 122. Physical creepage speed near rounded edges and filled `Edge.Cuts` shapes (in progress)

**Why:** Physical creepage expands rounded board edges and filled `Edge.Cuts` shapes into many
short chord vertices, which increases visibility-graph construction cost on boards with curved
edges.

**Do:**
- Profile physical creepage on boards with rounded edges and filled `Edge.Cuts` shapes.
- Reduce visibility-graph edge work (for example, tangent pruning or chord-vertex culling) while
  preserving exact path lengths and determinism.

**Tests:** Unit tests comparing pruned and unpruned physical creepage distances, plus benchmarks.

**Done when:** Physical creepage is faster on rounded-edge boards with identical findings.

**Progress.** The physical model uses circular arcs for rounded edges.
Tests compare the shortest paths with a search that keeps all boundary
vertices and tangents. The `filled_edge_cuts` board tests the clearance
to filled rectangles, circles and polygons. See `BENCHMARKS.md` for the
measurements. Item 15 is open.

#### 126. Separate unplated floating-pad copper by face in physical creepage (done 2026-12-30)

On `5f07aab`, the physical model joined both faces of a floating pad across
an unplated hole. The checker now uses the item and the board layer to group
the copper of a floating `NPTH` pad. A plated through-hole pad still connects
the two faces.

The test in `tests/test_drc_creepage.cpp` uses a 3 mm pad with a 1 mm drill.
Each surface-mount pad is 0.25 mm from the floating pad. The path across
the unplated hole includes the 1.6 mm wall and measures 2.1 mm. The plated
control and the path on one face each measure 0.5 mm. KiCad 10.0.9 measures
0.25 mm from the front pad to the floating copper on `creep_floating_npth`.

#### 127. Preserve material islands nested inside cutouts in creepage (done 2026-12-30)

On `5f07aab`, the cutout of a panel blocked paths on the board inside it.
The physical model and the standard KiCad model now assign copper and
unplated drills to the innermost board. Each cutout belongs to the
enclosing outline one level above it. With a positive groove width,
the KiCad groove model subtracts unplated drills from the whole panel.

The `creep_nested_panel` fixture has three nested squares with corners at
(0, 0) and (100, 100), (10, 10) and (90, 90), and (20, 20) and (80, 80) mm.
Both models and KiCad 10.0.9 report a 4 mm path between the pads on the
inner board. The unit tests also cover both loop orders, holes on separate
boards and a 50 nm gap between a round cutout and a circular board.

See the [measurements and comparison](BENCHMARKS.md#physical-creepage-on-panels-and-unplated-pads-2026-12-30)
for both items.

#### 123. Bare hole and circle inside axis-aligned rectangular pad (done 2026-12-25)

**Why:** In KiCad 10.0.9 (`libs/kimath/src/geometry/shape_collisions.cpp`),
`Collide(SHAPE_RECT, SHAPE_CIRCLE)` returns `actual = max(0, dist_to_nearest_side - r_circle)`
instead of `0` when the circle centre lies strictly inside an axis-aligned `SHAPE_RECT`. KiCad
reports `clearance` rather than `shorting_items`, even when `actual` exceeds the required
clearance.

**Do:**
- Mark `PadPart::circle` and `PadPart::axis_rect` matching KiCad 10.0.9
  `PAD::BuildEffectiveShapes`.
- Add `Checker::kicad_rect_circle_actual` in `src/drc.cpp` (including round-rect border-segment
  tangency when `lim == 0`) and track `Violation::layer_mask` so `shorting_items` supersedes
  `clearance` only on overlapping layers.
- Pin KiCad 10.0.9 behaviour in `tests/kicad/circle_in_rect` and `tests/test_drc_pads.cpp`.

**Tests:** Unit tests in `tests/test_drc_pads.cpp` and parity fixture `tests/kicad/circle_in_rect`.

**Done when:** `circle_in_rect` matches KiCad 10.0.9 with 0 missed, 0 extra and 0 severity
differences.

### Group U — Short-term verification and tooling

#### 129. Rule coverage audit, vacuous-rule gate and monotonic floor-rule decks

**Why:** A syntactically valid `.kicad_dru` rule can match zero items because of a typo,
renamed net pattern or shadowing by a later rule. Designers also need to apply a
fabrication-house floor rule deck in CI without loosening project rules or editing board
files.

**Do:**
- Record deterministic per-rule match counts and effective-rule provenance on items and
  pairs during evaluation, without changing default DRC results.
- Add `--fail-vacuous-rules` to exit `3` (`complete: false`) when any custom rule matches
  zero items or pairs (with explicit opt-out annotations for intentionally conditional
  rules).
- Add `--floor-rules <file>` to overlay a read-only monotonic fabrication-capability deck
  that tightens minimum clearances, widths, drills and annular rings without ever
  loosening project or board rules.

**Tests:** Unit tests in `tests/test_dru.cpp` and `tests/test_drc.cpp` covering vacuous
rules, shadowed minimums, monotonic floor-rule clamping, determinism across threads and
zero impact when flags are off.

**Done when:** Match counts are deterministic across platforms, `--fail-vacuous-rules`
catches zero-match rules with exit `3`, and `--floor-rules` enforces monotonic bounds
without mutating inputs or changing default Callgrind budgets.

**HyperRoute reuse:** `lfarrand/hyperroute` (`781b00cf`) already implements read-only
`rule_coverage.hpp`, `dual_limit_drc.hpp` and `fab_profile_audit.hpp` under the same
`AGPL-3.0-or-later` licence; lift and adapt their coverage and monotonic floor logic.

#### 130. Headless zone-fill freshness check (`--check-zone-freshness`)

**Why:** HyperDRC checks stored zone fills as saved. Manual edits, scripts or automated
agents can move tracks, add vias or change rules without refilling zones, causing stale
copper to pass DRC and reach fabrication.

**Do:**
- Implement a headless check (`--check-zone-freshness`) that compares stored zone fill
  polygons against current copper obstacles, outlines, keepouts, clearance rules, thermal
  settings and zone priorities using `hd::polyset`.
- Report stale or unrefilled zones with deterministic witness coordinates and fail closed
  (exit `3`) on unread zone options or unmodelled fill settings.

**Tests:** Unit tests with planted stale-fill mutations (moved track, added via, changed
clearance, shrunk outline, changed thermal/priority) and a CI check against freshly filled
KiCad 10.0.9 demo boards.

**Done when:** Freshly filled demo boards pass with zero findings, every planted stale
mutation is detected, and unmodelled zone options fail closed.

**HyperRoute reuse:** Adapt `zone_fill_check.hpp` and `zone_signature.hpp` from
`lfarrand/hyperroute` (`781b00cf`) onto HyperDRC's `hd::polyset` and board representation.

#### 131. Finished-hole fit, SMT stencil paste, via-in-pad wicking and passive tombstoning (`--dfa`)

**Why:** Standard KiCad DRC checks nominal copper and mask clearances but misses assembly
yield failures: connector lead-to-hole interference under fab tolerances, stencil
apertures below release area/aspect ratios, QFN exposed-pad paste over-coverage, open
via-in-pad solder wicking and 0201/0402 pad thermal asymmetry.

**Do:**
- Add an opt-in `--dfa` pass reading explicit user-supplied assembly/foil limits (no
  hardcoded vendor tables).
- Check permitted finished-hole range against component lead dimensions and fab drill
  tolerances.
- Compute IPC-7525C stencil aperture area and aspect ratios, usable foil thickness range
  and QFN exposed-pad paste window coverage from effective paste polygons.
- Detect uncovered vias inside solderable pads (solder wicking) and asymmetric copper
  connection mass on small two-terminal chip passives (tombstoning risk).

**Tests:** Analytic unit tests in `tests/test_dfa.cpp` matching hand-calculated area
ratios, hole-fit bounds, coverage percentages and asymmetry ratios to `1e-4`, plus
fail-closed tests on scaled or unread footprints.

**Done when:** All analytic DFA tests pass, unread geometry exits `3`, and default runs
show zero instruction regression.

**HyperRoute reuse:** Lift and adapt `dfa_solder_audit.hpp` (including its `Sourced<T>`
explicit-limit pattern with zero hardcoded vendor tables) and `aperture_check.hpp` from
`lfarrand/hyperroute` (`781b00cf`).

#### 132. Assembly variant, BOM, placement and test-fixture reuse checks (`--verify-assembly`)

**Why:** Item 60 checks schematic netlist parity against `.kicad_pcb`, not the exported
BOM CSV, pick-and-place (`.pos` / CPL) files or assembly variants uploaded to an
assembler. Board revisions can also shift fiducials, tooling holes or testpoints and break
an existing bed-of-nails production test fixture.

**Do:**
- Parse KiCad design variants, exported BOM CSV and pick-and-place files in
  `src/assembly_parity.cpp` with a libFuzzer target (`fuzz/fuzz_assembly.cpp`).
- Cross-check reference designators, DNP/DNI exclusions, `unspecified` footprint
  attributes omitted from CPL, part values, rotations and board sides.
- Add an opt-in test-fixture reuse check comparing fiducials, tooling holes, probe
  testpoints and probe keepouts against a saved fixture manifest.

**Tests:** Unit tests with 15 planted assembly and fixture faults, malformed-file
fail-closed tests (exit `3`) and `fuzz_assembly` under ASan/UBSan.

**Done when:** All planted assembly and test-fixture faults are detected deterministically
and `fuzz_assembly` passes in CI.

**HyperRoute reuse:** Adapt `assembly_placement_audit.hpp`, `pick_and_place_audit.hpp`,
`test_access_audit.hpp` and `plm_bom_reconcile.hpp` from `lfarrand/hyperroute` (`781b00cf`).

#### 133. Exported Gerber X2 and Excellon drill verification against board netlist (`--verify-fab`)

**Why:** A clean board DRC does not guarantee that exported fabrication files match the
design: plot settings can omit layers, invert polarity, drop drills or break intentional
net-tie bridges.

**Do:**
- Implement deterministic Gerber X2 and Excellon drill readers (`src/gerber_reader.cpp`,
  `src/excellon_reader.cpp`) with a libFuzzer target (`fuzz/fuzz_fab_verify.cpp`).
- Reconstruct fabricated copper and drill connectivity (including slots and backdrills)
  and compare against `.kicad_pcb` and the netlist, failing closed on unsupported Gerber
  or Excellon constructs.

**Tests:** Unit tests with planted shorts, opens, missing drills, wrong polarity and
unplotted net-tie bridges, plus CI verification on `kicad-cli` exports of public demo
boards.

**Done when:** Clean demo exports pass with zero false positives, all planted CAM faults
are caught with exact witnesses, unsupported syntax exits `3`, and `fuzz_fab_verify`
passes in CI.

**HyperRoute reuse:** Reference `tools/verify_gerber_netlist.py` and
`non_pad_aperture_verify.hpp` in `lfarrand/hyperroute` (`781b00cf`) for fault mutants and
net-tie verification logic.

#### 134. Net-tie bridge isolation, Kelvin sense taps and power-corridor necks (`--power-audit`)

**Why:** KiCad's net-tie check verifies only copper inside a single net-tie footprint and
misses external copper paths that bypass the bridge, shared force/sense copper that ruins
four-wire Kelvin current sensing, and narrow power-pour bottlenecks between source and
load.

**Do:**
- Add `--power-audit` (`src/power_audit.cpp`) on top of the connectivity graph and
  `hd::polyset`.
- Detect copper paths that connect net-tie nets outside the net-tie footprint
  (`net_tie_bypass`).
- Verify four-wire Kelvin sense connections against user-annotated shunt resistors so
  sense traces tap only the designated sense pads without shared high-current copper.
- Identify minimum-width copper corridors and via choke points between declared power
  sources and loads.

**Tests:** Unit tests and KiCad fixtures for bypassed net ties, shared force/sense shunts
and narrow power corridors, plus runtime check on demo boards.

**Done when:** All three power-topology fault classes are detected deterministically with
exact witness coordinates and zero effect on default DRC runs.

**HyperRoute reuse:** Adapt `ground_join_audit.hpp` and `antipad_sliver_audit.hpp` from
`lfarrand/hyperroute` (`781b00cf`).

#### 135. Spatial queries, clearance-slack witnesses and read-only `probe` ops in `--serve`, `capi.h` and MCP

**Why:** `--serve` (item 41) and `capi.h` (item 109) return only full violation lists.
Interactive routers (such as HyperRoute) and layout review agents need fast read-only
what-if probes (`probe_via`, `probe_track`) and nearest-obstacle clearance-slack queries
without mutating board state.

**Do:**
- Extend `--serve` (`docs/PROTOCOL.md` and JSON Schemas) and `include/hd/capi.h` with
  read-only `probe_via`, `probe_track` and `clearance_slack` operations that reuse the
  in-memory spatial index and constraint cache.
- Add a thin local MCP stdio server (`tools/hyperdrc_mcp.py`) exposing only read-only
  check, diff and probe operations over `--serve`.

**Tests:** Differential tests confirming `probe_via` and `probe_track` agree 100% with
full `run_drc` insertion verdicts across 100 random boards, schema validation tests and
Python tests for `tools/hyperdrc_mcp.py`.

**Done when:** Probes match full `run_drc` on 100 random boards, 100 candidate via probes
on `vme-wren` complete in under 5 ms (*target*), and all schemas pass validation.

**HyperRoute reuse:** Lift the progressive `< 3,000` `o200k_base`-token `tools/list` +
`describe_tool` stdio MCP pattern and read-only path sandboxing from
`tools/hyperroute_mcp_server.py` and `tools/design_query_mcp.py` in `lfarrand/hyperroute`
(`781b00cf`).

#### 136. Closest-point and 3D creepage witness SVGs and offline HTML review dossier

**Why:** Text and JSON reports list a single marker point, which can lie on a polygon
corner rather than the narrowest gap. Engineers reviewing pull requests and high-voltage
safety clearances need visual overlays showing exact closest-point pairs and multi-face
creepage paths that cross board edges or slots.

**Do:**
- Add opt-in exact closest-point pairs (`closest_points`) and ordered 3D creepage path
  steps (`path_steps`) to the report schema without changing default KiCad parity output.
- Add `tools/render_witness.py` to generate deterministic, zero-network SVG overlays and
  a self-contained offline HTML review dossier (combining findings, `edit_diff.py` deltas
  and creepage tables).

**Tests:** Unit tests validating emitted closest-point and path-step distances against
reported values on fixture boards, plus byte-identical SVG/HTML output tests across
threads and platforms.

**Done when:** Emitted witnesses match measured distances on all fixture boards and
`tools/render_witness.py` produces deterministic, offline-only SVG and HTML outputs.

### Group V — Medium-term physical, electrical and manufacturing analysis

#### 137. Certified 3D air clearance and solid insulation (DTI) under manufacturing tolerances

**Why:** Insulation standards (IEC 60664-1, IEC 62368-1) treat surface creepage, 3D air
clearance and solid Distance Through Insulation (DTI) as separate barriers. A milled slot
lengthens surface creepage while leaving a shorter straight-line air path across the slot,
and lamination thickness tolerances reduce internal DTI between layers.

**Do:**
- Confirm Lee's decision in Section 3 before starting implementation.
- Add an opt-in 3D air-clearance and solid-DTI engine (`src/insulation3d.cpp`,
  `src/step_mesh.cpp`) reading stackup dielectric thicknesses, manufacturing tolerances
  and optional 3D component bounding envelopes.
- Compute certified lower/upper distance bounds through slots, over board edges and
  through solid dielectric layers, failing closed on missing stackup or 3D envelope data.

**Tests:** Analytic 3D air-clearance and DTI benchmarks accurate to `1 um`, fuzz target
`fuzz_insulation3d` under ASan/UBSan/TSan and zero regression on default KiCad runs.

**Done when:** Analytic benchmarks match within `1 um`, missing inputs fail closed with
exit `3`, and `fuzz_insulation3d` passes in CI.

#### 138. Conductive anodic filament (CAF) weave-bias and partial-discharge field-crowding screening

**Why:** High-voltage SiC and GaN power boards can fail in service from Conductive Anodic
Filament (CAF) growth along glass-fibre bundles between drilled holes and from local
electric-field crowding at sharp copper features, even when isotropic clearance passes.

**Do:**
- Add an opt-in high-voltage reliability pass (`src/hv_reliability.cpp`) reading a
  user-supplied HV net-domain profile (DC/peak voltage, glass-weave orientation, drill
  wander margin and operating altitude/pressure).
- Check anisotropic wall-to-wall CAF spacing along weave axes and screen sharp copper
  corners and narrow gaps for altitude-scaled peak field crowding.

**Tests:** Analytic CAF and pressure-scaled crowding tests, rotation-invariance tests
across 200 seeds and `fuzz_hv_reliability` under sanitizers.

**Done when:** All analytic and rotation-invariance tests pass, missing profile data fails
closed, and `fuzz_hv_reliability` passes in CI.

#### 139. 2.5D DC sheet-resistance, electrothermal ampacity, Kelvin error and single-via survival solver

**Why:** Geometric trace-width and thermal-spoke checks do not compute real voltage drop,
current sharing across via arrays, conductor temperature rise, Kelvin tap resistance error
or whether a power rail survives a single failed via.

**Do:**
- Build a deterministic 2.5D finite-volume sheet-resistance and via-barrel DC solver
  (`src/dc_drop.cpp`, `src/kelvin_sense.cpp`) driven by an explicit user stimulus profile
  (sources, sinks, currents, copper weights and shunt parameters).
- Compute rail IR drop, peak current density, conservative electrothermal ampacity bounds,
  quantitative four-wire Kelvin shunt error and N-1 single-via-failure survival checks.

**Tests:** Analytic resistance, parallel via-sharing, Kelvin-shunt and N-1 fault
benchmarks, cross-platform byte-identical report checks and `fuzz_dc_drop`.

**Done when:** Analytic benchmarks agree within documented error tolerances, reports match
across threads and platforms, and `fuzz_dc_drop` passes in CI.

#### 140. Reference-plane return-current continuity, stitching-via and decoupling loop-inductance checks

**Why:** High-speed traces crossing split reference planes or changing layers without a
nearby return stitching via cause EMI and signal-integrity failures that geometric DRC
cannot see. Long decoupling-capacitor mounting paths similarly raise power-delivery loop
inductance.

**Do:**
- Implement `src/return_path.cpp` and `src/decap_loop.cpp` using the board stackup,
  connectivity graph and `hd::polyset`.
- Flag traces crossing reference-plane voids or edges, measure conductive return-via
  distance at signal layer transitions, and check 1-to-1 pin-to-capacitor decoupling loop
  length and estimated mounting inductance.

**Tests:** Synthetic split-plane, stitching-via and decoupling-loop fixtures, plus
`fuzz_return_path` under sanitizers.

**Done when:** All synthetic and analytic return-path and decoupling-loop tests pass,
missing stackup/netlist context fails closed, and `fuzz_return_path` passes in CI.

**HyperRoute reuse:** Adapt `antipad_sliver_audit.hpp` (`merged_plane_antipad_slot`),
`signal_boundary_audit.hpp` and the return-via check rules in `docs/RETURN_VIA_AUDIT.md`
from `lfarrand/hyperroute` (`781b00cf`).

#### 141. 2D quasi-static cross-section impedance, crosstalk window and dynamic phase-skew engine

**Why:** KiCad length and differential-pair checks verify geometry without solving the
dielectric stackup. Closed-form impedance formulas can err substantially on coupled
striplines, and equal geometric length can still carry dynamic phase skew across bends,
vias and asymmetric reference couplings.

**Do:**
- Build a deterministic 2D transverse electrostatic solver (`src/impedance.cpp`) reading
  stackup dielectric constants, loss tangents and copper/mask thicknesses.
- Compute single-ended and differential impedance along routed traces, flag parallel-run
  crosstalk exposure windows (`src/crosstalk.cpp`) and evaluate dynamic intra-pair phase
  skew.

**Tests:** Conformal-mapping and reference cross-section benchmarks (within 1.0%),
segment-split invariance across 200 seeds and `fuzz_impedance`.

**Done when:** Reference cross-sections agree within 1.0%, split invariance holds, missing
stackup properties fail closed, and `fuzz_impedance` passes in CI.

#### 142. Post-CAM package (IPC-2581C, ODB++, Gerber X2/X3) netlist and lifted net-tie equivalence

**Why:** Item 133 checks basic Gerber X2 and Excellon exports. Full manufacturing sign-off
requires verifying complete IPC-2581C, ODB++Design and Gerber X2/X3 + IPC-D-356 packages,
including dark/clear polarity streams, backdrill depths, mask/paste openings and lifted
net-tie sneak paths.

**Do:**
- Add deterministic readers for IPC-2581C, ODB++Design and IPC-D-356 (`src/cam_ipc2581.cpp`,
  `src/cam_odb.cpp`, `src/cam_equiv.cpp`) with `fuzz/fuzz_cam.cpp`.
- Verify fabricated copper/drill/mask/paste geometry and extracted netlists (with lifted
  net ties) against the source design, failing closed on unsupported CAM records.

**Tests:** Clean multi-format exports of KiCad 10.0.9 demo boards, planted CAM fault
mutants (shorts, opens, backdrill errors, polarity flips, lifted net-tie sneaks) and
`fuzz_cam` under sanitizers.

**Done when:** Clean demo exports verify with zero false positives, all planted CAM faults
are caught, and `fuzz_cam` passes in CI.

**HyperRoute reuse:** Reference `tools/verify_mfg_package.py`,
`tools/verify_gerber_netlist.py` and `non_pad_aperture_verify.hpp` from
`lfarrand/hyperroute` (`781b00cf`).

#### 143. Multi-board, connector and cable-harness electrical verification

**Why:** Individual boards can each pass DRC while the assembled system swaps power and
ground across a cable, reverses a differential pair across a mezzanine connector or ties
two conflicting outputs together.

**Do:**
- Add a multi-board system manifest reader and net composer (`src/system_net.cpp`,
  `fuzz/fuzz_system_net.cpp`) joining multiple `.kicad_pcb` / netlist pairs through
  connector pin maps and cable-harness tables.
- Verify end-to-end continuity, mating keying/polarity, power-rail short detection and
  cross-board voltage-domain consistency.

**Tests:** Multi-board fixtures with planted pin swaps, reversed differential pairs,
supply shorts and missing mating definitions (exit `3`), plus `fuzz_system_net`.

**Done when:** All planted cross-board faults are detected deterministically and
`fuzz_system_net` passes in CI.

#### 144. Declarative relational and worst-case tolerance rule engine (stratified Datalog and exact rational simplex)

**Why:** KiCad's `.kicad_dru` language evaluates predicates on at most two items `(A, B)`.
It cannot express multi-hop topological rules (such as isolation-barrier reachability,
connector-to-protection placement or multi-feature DFM checks) or exact linear tolerance
stack-ups.

**Do:**
- Build a deterministic stratified Datalog engine (`src/rel_rules.cpp`) and an exact
  rational linear-inequality solver (`src/rational_simplex.cpp`) with `fuzz/fuzz_rel_rules.cpp`.
- Ship an opt-in open DFM/DFA and isolation rule pack (`rules/dfm_assembly.hdrc`) built on
  facts exported from existing HyperDRC geometry and connectivity engines.

**Tests:** Stratified Datalog semantics tests, exact rational-simplex tests, five-category
rule-pack fixtures, cross-platform byte-identical counterexample tests and `fuzz_rel_rules`.

**Done when:** All Datalog, simplex and rule-pack tests pass, reports are byte-identical
across Linux, Windows and macOS, and `fuzz_rel_rules` passes in CI.

### Group W — Longer-term frontier assurance, 3D assemblies and advanced substrates

#### 145. Proof-carrying physical DRC certificates (`.hdcert`) and independent small-kernel verifier

**Why:** Safety-critical domains (DO-254, ISO 26262 TCL2/TCL3, high-voltage power
conversion) require high confidence without qualifying a large multithreaded engine. A
proof-carrying checker emits compact mathematical pass/fail witnesses checked by a tiny
independent verifier.

**Do:**
- Define a deterministic certificate schema (`schemas/hdcert.v1.json`) and emit dual
  pass/fail geometric witnesses (`src/cert.cpp`) for clearance, hole and creepage checks
  (separating lines/corridors for pass; closest points/paths for fail).
- Implement an independent, minimal single-threaded verifier (`tools/hd_cert_check.cpp`)
  with zero shared solver code.

**Tests:** Certificate generation and independent verification on all complete
`tests/kicad` fixtures and 200 `parity_fuzz` seeds, plus mutation tests confirming
`hd_cert_check` rejects every forged or tampered witness.

**Done when:** `.hdcert` files are byte-identical across platforms, verify all fixture and
fuzz boards, and reject 100% of tampered certificates.

#### 146. Cross-EDA physical equivalence across KiCad, Altium, Allegro and CAM exports

**Why:** Teams migrating boards across EDA tools or verifying supplier-compensated CAM
data need an EDA-independent proof that two representations define the same physical
copper, drills, solder mask and electrical connectivity.

**Do:**
- Build canonical physical-equivalence comparison (`src/eda_equiv.cpp`) over the item 142
  CAM readers (IPC-2581C, ODB++, Gerber X2/X3) and KiCad boards, supporting explicit
  tolerance bands for documented fabrication compensation (etch factor, tear-drops,
  mask swell).
- Emit machine-checkable equivalence certificates via item 145.

**Tests:** Differential equivalence tests across multi-EDA/CAM reference exports with
planted copper/drill/connectivity deltas and compensation-tolerance boundary cases.

**Done when:** Equivalent packages verify cleanly with certificates and all planted
non-equivalent deltas are caught with exact witnesses.

#### 147. 3D multi-board, enclosure, heatsink, conformal-coating and potting safety solver

**Why:** High-voltage systems (1.5 kV to 2 kV power stages) fail along 3D paths between
stacked boards, metal enclosures, heatsinks and coated or potted boundaries that single-board
2.5D creepage cannot model.

**Do:**
- Confirm Lee's decision in Section 3 and build on items 137 and 143.
- Compute certified `[d_lo, d_hi]` 3D air-clearance and geodesic surface-creepage paths
  across multi-board assemblies, enclosures, heatsinks, Type 1 conformal coatings and
  Type 2 potting regions (`src/clearance3d.cpp`, `src/creepage3d.cpp`).
- Emit visual 3D witnesses (item 136) and certificates (item 145).

**Tests:** Analytic multi-body 3D air and geodesic creepage benchmarks, single-board
regression parity with item 14 and fail-closed tests on unmodelled meshes or coating gaps.

**Done when:** All analytic benchmarks fall inside certified `[d_lo, d_hi]` bounds,
single-board runs match item 14, and missing 3D data exits `3`.

#### 148. Bounded-error 3D dielectric field and partial-discharge solver with optional GPU acceleration

**Why:** High-voltage insulation coordination above 1 kV depends on peak 3D electric field
intensity around sharp conductors, voids and triple junctions, not geometry alone.

**Do:**
- Implement a local 3D electrostatic field and partial-discharge inception solver
  (`src/field3d.cpp`) around candidate high-stress regions selected by items 138 and 147,
  computing explicit dual discretization error bounds.
- Run a go/no-go benchmark (following item 39's discipline) before enabling any optional
  deterministic GPU backend; keep CPU deterministic and default.

**Tests:** Analytic sphere/cylinder/triple-junction electrostatic benchmarks verifying
true fields lie inside reported dual bounds, plus CPU/GPU bitwise-tolerance equivalence if
GPU is enabled.

**Done when:** Dual error bounds bracket all analytic benchmarks deterministically and
any GPU backend passes the documented speed gate without breaking determinism.

#### 149. Correlated manufacturing tolerance-envelope DRC and deterministic yield bounds

**Why:** High-reliability (IPC-6012F Class 3, ECSS-Q-ST-70-12C) boards fail from correlated
fabrication tolerances: sequential lamination scaling/shift, drill wander, trapezoidal
etch, solder-mask shift and two-sided backdrill Z-depth windows.

**Do:**
- Implement worst-case tolerance-envelope checking and deterministic quasi-Monte-Carlo
  yield estimation (`src/fab_envelope.cpp`, `schemas/fab_envelope.v1.json`) driven by
  explicit user fabrication capability files.
- Emit worst-case boundary witnesses compatible with item 145 certificates.

**Tests:** Exact agreement between worst-case envelopes and brute-force boundary
enumeration on 500 random boards, plus byte-identical yield confidence intervals across
Linux, Windows and macOS.

**Done when:** Worst-case checks match brute-force enumeration 100% and yield mode is
byte-identical across platforms and thread counts.

#### 150. Rigid-flex 3D fold kinematics, neutral-axis bend strain and swept-collision verification

**Why:** Rigid-flex boards (IPC-2223F, IPC-6013F) fail when traces cross bend zones at
acute angles, stack directly over each other (I-beam stiffness), exceed copper neutral-axis
strain limits, or collide with stiffeners, components or enclosures during or after folding.

**Do:**
- Read per-zone sub-stackups and an explicit fold-tree manifest (`src/rigid_flex.cpp`,
  `src/fold_kinematics.cpp`, `fuzz/fuzz_rigid_flex.cpp`).
- Verify planar bend-zone rules (trace entry angle, I-beam overlap, via/pad keepouts,
  neutral-axis bend strain) and continuous 3D fold-trajectory collisions and folded
  clearances.

**Tests:** Analytic planar bend-strain benchmarks (to `1e-6` strain), static and swept 3D
fold collision benchmarks (to `1 um`), fail-closed tests on missing component heights and
`fuzz_rigid_flex` under sanitizers.

**Done when:** All planar and 3D fold benchmarks pass within tolerance, incomplete models
exit `3`, and `fuzz_rigid_flex` passes in CI.

#### 151. Multi-scale (1 pm) embedded-die, cavity, RDL and glass-core TGV substrate verification

**Why:** Embedded GaN/SiC power stages and glass-core chiplet substrates combine sub-micron
redistribution layers (RDL), embedded die cavities and through-glass vias (TGVs) at scales
and item counts where 1 nm grids and flat broad phases lose precision or memory headroom.

**Do:**
- Add an opt-in `1 pm` (`int64_t`) multi-scale coordinate kernel and hierarchical cell
  broad phase (`src/hier_grid.cpp`, `src/substrate.cpp`, `src/tgv.cpp`).
- Support embedded-die cavity capture, multi-scale RDL rules and glass-core TGV 3D taper
  and edge-fracture checks, failing closed on overflow or unmodelled substrate layers.

**Tests:** Byte-identical equivalence between hierarchical and flattened runs on 200
multi-die substrates, 1 pm precision tests and a 250,000-bump / 50,000-TGV glass-core
scale benchmark (< 2 s and < 512 MB RSS *target* on 8 threads).

**Done when:** Hierarchical and flattened results match byte-for-byte, 1 pm geometry tests
pass, and the scale benchmark meets its memory and runtime targets.

#### 152. Multi-state SMT electrical safety, galvanic-isolation cut-sets and power-sequencing verification

**Why:** Boards that pass geometric DRC and schematic netlist parity can still suffer
voltage-domain back-feeding, broken galvanic-isolation barriers or power-up/shutdown
sequencing damage across active operating states.

**Do:**
- Define an explicit electrical-contract schema (`schemas/electrical_contracts.v1.json`)
  describing component electrical roles, voltage ratings, isolation barriers and power
  states.
- Build an opt-in multi-state SMT checker (`src/smt_contracts.cpp`) and galvanic-isolation
  cut-set prover (`src/isolation_cut.cpp`) over the board and multi-board net graphs,
  failing closed when required component contracts are missing.

**Tests:** Synthetic schematic-plus-layout boards with planted voltage-domain conflicts,
isolation-barrier sneak paths and power-sequencing faults, plus fail-closed contract tests.

**Done when:** All planted multi-state electrical and isolation faults are caught with
minimal counterexample traces and missing contracts exit `3`.

#### 153. Copy-on-write speculative transactions, lawful free-space oracle and verified fix certificates

**Why:** Autonomous routers and automated DRC repair tools waste iterations guessing
coordinates blindly and can silently introduce regressions (such as hijacking a return
via) when fixing a violation.

**Do:**
- Add copy-on-write speculative edit transactions (`src/txn.cpp`) to incremental `--serve`
  and `capi.h` so callers can branch, evaluate and roll back candidate edits in memory.
- Add an exact lawful free-space query (`src/free_space.cpp`) returning feasible `PolySet`
  envelopes for candidate placements/routes.
- Add a hard repair-policy gate (`schemas/repair_policy.v1.json`) that emits a
  machine-checkable fix certificate (item 145) proving a proposed repair removes target
  violations with zero non-regression breaches.

**Tests:** Byte-identical equivalence between CoW transaction trees and fresh full runs
across 1,000 random edit trees under TSan, 100% interior/exterior agreement between
free-space envelopes and `run_drc` to 1 nm, and repair-policy rejection tests.

**Done when:** Transaction equivalence passes under TSan, free-space envelopes match
`run_drc` to 1 nm, and fix certificates verify independently under `hd_cert_check`.

#### 154. Machine-readable safety assurance dossier bundling certificates and evidence

**Why:** Safety assessors and hardware release gates need one reproducible, auditable
evidence bundle linking board revision hashes, tool versions, DRC/SARIF reports, witness
visuals, CAM equivalence, 3D insulation bounds, tolerance results and independent
verification certificates.

**Do:**
- Define `schemas/dossier.v1.json` and build `tools/dossier.py` to assemble a
  deterministic, content-addressed safety assurance dossier from HyperDRC reports,
  `hd_cert_check` verdicts, witness SVGs and electrical/CAM/tolerance evidence.
- Verify completeness fail-closed: any `complete: false` sub-report, unverified
  certificate or missing hash marks the dossier incomplete and exits non-zero.

**Tests:** Unit tests in `tests/python/test_dossier.py` covering complete dossier assembly,
independent hash/signature verification, missing or incomplete evidence rejection and
byte-identical output across platforms.

**Done when:** `tools/dossier.py` builds and validates complete dossiers deterministically,
fails closed on any incomplete or tampered artifact, and is documented in `docs/CI.md`.

**HyperRoute reuse:** Reuse the SHA-256 hash-drift refusal and signed approval manifest
pattern from `gui_order_check_panel.hpp` (Item 789) in `lfarrand/hyperroute` (`781b00cf`).

### Group X — Opt-in Local AI DRC companion

#### 155. Shared offline AI worker client, signed `.hrpack` loader and hardware backend selector

**Why:** Local LLM/ONNX inference should never bloat `hyperdrc`, slow default DRC runs or
duplicate gigabytes of model weights on machines that already run HyperRoute. An
out-of-process worker client lets HyperDRC share HyperRoute's existing OS-sandboxed local
worker and Ed25519-signed `.hrpack` model packs with zero network egress.

**Do:**
- Lift and adapt HyperRoute's worker wire protocol (`ai_native_worker_protocol.hpp`),
  Ed25519-signed `.hrpack` chunk verifier (`ai_hrpack_bundle.hpp`), hardware roofline
  selector (`ai_kv_quant_planner.cpp`, `ai_moe_offload_planner.cpp`, optional loopback-only
  AMD XDNA2 `flm` NPU provider) and `board_sha256`-keyed KV prefix caching (`--chat-user`
  trusted framing, `n_ubatch=512`).
- Keep `hyperdrc` itself free of LLM weights and heavy runtimes: launch or connect to the
  shared local worker only when an opt-in AI flag or plugin action is invoked.
- Add `fuzz/fuzz_ai_proto.cpp` to fuzz worker framing and `.hrpack` manifest parsing.

**Tests:** Wire-protocol framing tests, corrupted/unsigned `.hrpack` rejection tests,
non-loopback refusal tests, zero-impact Callgrind verification when AI flags are off and
`fuzz_ai_proto` under ASan/UBSan.

**Done when:** HyperDRC communicates deterministically with the shared offline worker,
rejects unsigned or tampered `.hrpack` bundles, refuses any non-loopback host and adds
zero overhead to default `hyperdrc` runs.

#### 156. Board-first instant facts (`< 5 ms`) and contextual DRC violation explainer (`--explain`, plugin `?`)

**Why:** Dense DRC findings (custom `.kicad_dru` rule chains, multi-class priorities,
creepage paths and unconfirmed exclusions) take time to decode manually. Showing exact
deterministic facts first (`< 5 ms`) followed by an optional local-AI plain-English
explanation speeds up root-cause triage without delaying the engineer.

**Do:**
- Adapt HyperRoute's `< 5 ms` Board-First Instant Facts pattern (`ai_fastpath_prefix_delta.cpp`)
  and contextual violation explainer (`ai_ambient_coach.hpp`, `kicad_plugin/hyperroute_ipc/ai_copilot.py`).
- Add `--explain` in CLI and a `?` violation explainer action in the KiCad plugin that
  prints deterministic board/rule/witness facts immediately (even with no AI pack installed),
  then streams an optional local explanation and manual fix checklist with `Esc` cancel.
- Never modify `.kicad_pcb`, `.kicad_pro`, `.kicad_dru` or DRC pass/fail exit codes.

**Tests:** Deterministic instant-fact output tests across all finding families, live
cancellation and missing-worker fallback tests, and plugin unit tests in
`tests/python/test_plugin.py`.

**Done when:** Deterministic facts print in under 5 ms (*target*) with or without a model
installed, streaming explanations cancel cleanly, and DRC verdicts and exit codes remain
unchanged.

#### 157. Host-gated AI answer verifier and hash-chained per-claim provenance ledger

**Why:** A local language model can misread a distance, confuse two nets or invent a
clearance rule. HyperDRC's fail-closed contract requires every model claim to be checked by
the host against deterministic solver and datasheet evidence before display.

**Do:**
- Lift and adapt HyperRoute's host-gated answer verifier (`ai_answer_verifier.hpp`) and
  per-claim provenance ledger (`ai_provenance_ledger.hpp`, `schemas/ai_provenance.v1.json`).
- Verify every numeric value, item UUID, net name, rule name and limit emitted by the
  worker against HyperDRC's own JSON report (`board_sha256` + `rules_sha256` bound).
- Tag each claim as `VerifiedBySolver`, `CitedDatasheet`, `UnverifiedEstimate` or
  `Unknown`, enforce fail-closed abstention on missing facts and record an auditable
  hash-chained review ledger.

**Tests:** Adversarial hallucination-injection tests (wrong gap, swapped net, fabricated
rule, stale `board_sha256`, missing datasheet fact) confirming every ungrounded claim is
downgraded or refused deterministically.

**Done when:** Zero ungrounded numeric or rule claims can receive a `VerifiedBySolver`
badge, stale board digests invalidate prior explanations, and ledger hashes are
byte-identical across platforms.

#### 158. Grammar-constrained (GBNF) `.kicad_dru` rule author and debugger verified by HyperDRC

**Why:** Writing complex KiCad 10 `.kicad_dru` expressions (`component classes`,
`fromTo()`, `intersectsArea()`, creepage layers and priorities) is error-prone, and a
single typo can silently create a vacuous rule that matches nothing.

**Do:**
- Adapt HyperRoute's GBNF grammar-constrained decoding (`ai_native_runtime.cpp`,
  `tools/prompt_ai_translator.py`) to translate plain-English DRC intent into a candidate
  `.kicad_dru` rule block.
- Immediately pass every candidate rule through HyperDRC's real `.kicad_dru` parser and
  item 129's vacuous-rule and match-count audit on the target board before showing it,
  reporting exact matched item/pair counts and any shadowed rules.
- Emit candidate rules to stdout or a preview file only; never edit `.kicad_dru` in place.

**Tests:** Synthetic natural-language rule prompts covering clearance, creepage,
keepouts, assertions and component classes, verifying GBNF syntax validity, parser
acceptance and accurate match-count feedback.

**Done when:** Every emitted `.kicad_dru` draft parses cleanly in HyperDRC and KiCad 10.0.9,
vacuous drafts are flagged before display, and no user rule file is modified.

#### 159. Pure-C++ offline PDF datasheet extractor and BOM citation bridge for DRC

**Why:** Verifying pin voltage limits, isolation barriers, thermal-pad paste windows and
connector drill fits often requires checking component PDF datasheets alongside the board.

**Do:**
- Lift and adapt HyperRoute's pure-C++ PDF 1.5+ datasheet extractor
  (`native_pdf_datasheet.hpp` supporting `/XRef`, `/ObjStm` and `/ToUnicode` CMap with zero
  Python dependency) and BOM datasheet indexer (`ai_bom_datasheet_indexer.cpp`).
- Bind extracted datasheet facts to exact `pdf_sha256`, MPN and page numbers so item 156's
  explainer and item 157's provenance ledger can emit verifiable `CitedDatasheet` badges
  and feed item 152's electrical-contract inputs.
- Add `fuzz/fuzz_pdf_datasheet.cpp` under ASan/UBSan.

**Tests:** Pure-C++ extraction tests on PDF 1.4/1.5+ fixtures with compressed object
streams, SHA-256 citation verification, corrupted-PDF fail-closed tests and
`fuzz_pdf_datasheet` in CI.

**Done when:** Datasheets extract deterministically with zero external network or Python
dependencies, page citations match SHA-256 digests, and `fuzz_pdf_datasheet` passes in CI.

#### 160. Debounced DRC Watch Mode badge and signed Hardware Design Review Pack exporter

**Why:** During active layout and pre-release review, engineers want a quiet, debounced
status badge that tracks critical findings, advisories and stale revisions, plus a single
signed review pack combining deterministic DRC evidence, `edit_diff.py` deltas, witness
SVGs and verified AI/datasheet citations.

**Do:**
- Adapt HyperRoute's debounced Watch Mode controller and review pack exporter
  (`ai_watch_review_pack.hpp`) onto HyperDRC's incremental engine (`--serve`, item 16) and
  revision diffing (`tools/edit_diff.py`, item 124).
- Track `critical_count`, `advisory_count`, `suppressed_count` and `stale_revision` on
  saved/live edits without blocking the editor thread.
- Export a deterministic, content-addressed Hardware Design Review Pack linking item 154's
  assurance dossier, item 157's hash-chained provenance ledger and item 159's datasheet
  citations, failing closed on any incomplete check or hash drift.

**Tests:** Debounce and stale-revision state-machine tests, deterministic review-pack
export and tamper-detection tests, and documentation in `docs/CI.md`.

**Done when:** Watch Mode never publishes stale-revision badges as current, exported review
packs are byte-identical across platforms and tampered or incomplete evidence fails closed.


## 6. Left out, and findings for elsewhere

- The list "after these 20" that stood here is now items 39, 58, 59, 64 to 68 and 72 to 77
  (section 1.7). Library parity stays out of scope.
- For `lfarrand/mps-switching-cell`: the board has footprint graphics on copper layers that
  no HyperDRC run checks until item 10 lands, so KiCad's DRC stays its sign-off; and
  `MPS_REPO_TOKEN` (a secret of this repository that reads that one) expires.
- The two lines "not planned" of section 1.5 are now items 118 and 119.

Added on 2026-12-22:

- Not planned: the tables of IEC 60664-1 as rule presets (copyright); an exact geometry
  library as a test oracle; speculative parsing of chunks. Section 1.10 gives the reason
  for each one and what brings it forward. Air clearance through a slot in three dimensions
  moved to opt-in items 137 and 147 on 2026-12-31 (still awaiting Lee's decision).
- For `lfarrand/kicad-packages`: store KiCad 10.0.9 before item 25, and KiCad 11.0.0 before
  item 88.
- For `lfarrand/shared-github-actions`: items 104, 105 and 108 let the fast tier read KiCad's
  exclusions and write KiCad's report formats. The workflow can then drop its own conversion.
- For `lfarrand/hyperroute`: item 109 gives a C interface, so the router can call the checker
  in one process.
- For `lfarrand/mps-switching-cell`: look at the minimum groove width in the board setup.
  The physical model and `--creepage-kicad-groove` use that setting (items 98 and 99).

Added on 2026-12-30 (from the historic pull-request audit):

- Odd-nanometre `SHAPE_SEGMENT` half-width rounding (pull request #19, `src/core_shape.hpp`):
  `kicad-cli` matched HyperDRC's truncated half-width on the tested 0.200001 mm track case.
  Revisit only if a parity seed shows a deterministic mismatch.
- MSVC 19.52 `/O2` miscompilation workarounds (pull request #10, `src/polygon.cpp`, and pull
  request #49): keep the `_MSC_VER >= 1952` guards until a newer MSVC toolset passes without
  them, and submit a minimal reproducer to Microsoft if a newer toolset still fails.

## 7. What this plan rests on, and what was not checked

- Checked on 2026-11-18 from a fresh clone of `main` at `d1eb284`: a Release build with GCC;
  159 of 159 tests pass (the C++ suite and both Python suites, no KiCad needed);
  `make_boards.py` reproduces the committed boards; pull requests #1 to #5 are merged, none
  are open and there are no open issues; run 44250996838 on `d1eb284` is green.
- Not run here: anything needing KiCad (`kicad-compare`, `check_pads.py`, the MPS job), the
  sanitizer, coverage and fuzz jobs, and the Windows and macOS builds. Their state is taken
  from that CI run.
- The figures in 1.1 to 1.3 are carried from the measurements of earlier on 2026-11-18 and
  were not re-measured for this revision.
- KiCad's source was not read for this plan. Every item says which file to read first, and
  creepage semantics (items 14, 15) in particular rest on research notes.
- Ratsnest reproduction (item 8) may not be exact; the fallback comparison is defined there.
- A polygon union may be needed by items 18 and 20, and by item 7's islands if stored fills
  overlap. Item 79 now supplies this operation.
- Speed targets are estimates. The profile in 1.2 is instruction counts under Callgrind on a
  different machine from the benchmark VM, and its demo files came from KiCad's `master`
  mirror (`3f3d8fb`), the same sizes as the 10.0.8 package but not verified identical.
- Item 3 will find bugs. Its cost is the fixes, not the harness.

Added on 2026-12-22, for items 21 to 120:

- Checked on 2026-12-22 on `main` at `e46b1e7`: a Release build on macOS, and 244 of 244 tests
  pass (the C++ suite and the Python suites, no KiCad). The pull requests, the issues and the
  workflow runs were read from GitHub (section 1.7).
- Not run here: all that needs KiCad (`kicad-compare`, `check_pads.py`, the MPS job, the
  parity seeds), the sanitizer, coverage and fuzz jobs, and the Linux and Windows builds.
- No seed of section 1.8 was run again. The counts are from issue #22. The causes are not
  known.
- KiCad's source was read at the tags `10.0.8` and `11.0.0-rc1` for these files only:
  `drc_item.cpp`, `drc_rule.h`, `pcbexpr_functions.cpp`, the board parser, and the providers
  for annular width, edge clearance, footprint checks, hole size, text dimensions, track
  width, via diameter, schematic parity and `drc_test_provider_misc.cpp`. Each item names the
  file to read first.
- The commit list from 10.0.8 to 10.0.9 was read by title only.
- The five research reports of section 1.10 are generated text. A figure with the label
  "reported" is not a fact until its source is read. No item rests on such a figure: each one
  starts with a measurement on this project.
- The figures of sections 1.1 to 1.3 and of `BENCHMARKS.md` are from 2026-11-17 and 2026-11-18.
  They were not measured again.
- The Markdown files of the repository were read: 12 files. The four files below
  `docs/research` are an archive of 2026-11-17 and hold no open item. The repository has no
  status page and no literature page, so there was nothing to trace in them. The history of
  this file was read (20 commits), and section 1.7 lists what it left for later.
- The dates in group Q come from KiCad's tags. The release date of KiCad 11.0.0 is not known.
- The 100 new items are a plan, not a promise. An item that a measurement shows to be useless
  is closed with that measurement, and its row says so.

Added on 2026-12-30, for the historic pull-request audit and items 13 and 124 to 128:

- Checked on 2026-12-30 on `origin/main` (`5f07aab`): all 52 pull requests (#1 to #61) and
  all 3 issues (#20, #22 and #55) via GitHub API, CI job step logs for PR #60 (`162472048041`)
  and PR #61 (`162378424913`), full file/test/fixture parity between PR #42 and `origin/main`,
  a macOS arm64 Release build and `ctest`, and Python tests for the plan graph, docs, KiCad
  types and fuzz workflow checks.
- Not run locally: live KiCad 10.0.9 comparisons (`kicad-compare`), `mps-board`, cross-platform
  Windows and Linux builds, sanitizers, libFuzzer and line-coverage jobs. CI runs them on this
  pull request.

Added on 2026-12-31, for items 129 to 160 (Groups U, V, W and X):

- Synthesized from six read-only Parallel CLI deep-research studies (short-term,
  medium-term and longer-term, two independent models per horizon) run against `main`
  (`91b89f4`, items 1 to 128), plus a read-only source audit of `lfarrand/hyperroute`
  (`781b00cf`) and its active Local AI roadmap for strictly DRC-oriented reuse.
- Checked locally: `python3 tools/plan_graph.py --write`, `tests/python/test_plan_graph.py`,
  `tests/python/test_docs.py` and `tests/python/test_kicad_types.py`.
- Not run locally: C++ builds and live KiCad comparisons (this revision edits documentation
  and the plan-count check in `tests/python/test_docs.py` only; CI runs all jobs on the
  pull request).
- As with items 21 to 120, items 129 to 160 are a structured plan, not a commitment. Each
  item starts with a measurement or a minimal prototype, stays opt-in to protect KiCad
  parity and instruction budgets, and fails closed on unread inputs.
