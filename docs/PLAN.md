# HyperDRC: the next 20 items

Planned 2026-11-18 against `main` at `d1eb284` (pull requests #1 to #5 merged, CI green).
Written to be handed to an implementing agent (Opus 5.5) that has only this repository.

**Keeping this file current:** the pull request that completes an item changes its row in the
table in section 4 to `done YYYY-MM-DD` and adds `(done YYYY-MM-DD)` to the item's heading in
section 5. `tests/python/test_docs.py` fails when the two disagree.

## 1. Reassessment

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
| The Python coverage gate covers `tools/` and `kicad_plugin/` only; `tests/kicad/*.py` (`make_boards.py`, `check_kicad.py`, `check_pads.py`) have no unit tests. | Read `ci.yml` | Not planned; new tools go in `tools/` |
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

## 2. Rules for the implementer

The standing rules (gates, how work is done, the report format, traps) are in
[AGENTS.md](../AGENTS.md) and are not repeated here. Speed figures below marked *target* are
estimates, not measurements.

## 3. Decisions that are Lee's

Settled: KiCad's stroke-font glyph data may be included, with attribution in `NOTICE`
(2026-11-17); creepage second, straight after the guardrails and ahead of speed and connectivity (2026-11-18,
replacing "connectivity before creepage" decided earlier that day); the nightly parity workflow that
opens an issue is wanted (2026-11-18); `MPS_REPO_TOKEN` is set (2026-11-18).

Open. None blocks work: build on the working assumption.

| Decision | Working assumption | What reverses it |
|---|---|---|
| Protect `main` (require the `ci` checks before merge)? | Not protected; the implementer waits for a completed green run and Lee merges. | Lee enables protection. Nothing in the plan changes. |
| What happens when the PPA moves past KiCad 10.0.8? | Nothing, since 2026-11-18: CI installs the version `ci.yml` names from the package store (`lfarrand/kicad-packages`), which keeps every KiCad version it has stored, and item 2's check still fails with a message naming the installed and expected versions if the two ever differ. Moving the baseline is its own pull request that updates `expect.json`, the `version` in `ci.yml` and the docs. | Lee prefers following the latest release automatically. |
| Should a release tag need a green `ci` run on its commit? | Yes: item 2 makes `release.yml` refuse otherwise. | Lee wants to be able to release from any commit. |
| The two open Codex threads on #3 where HyperDRC matches KiCad but Codex suggested otherwise. | KiCad's behaviour wins; item 2 pins it with fixtures and resolves the threads. | Lee wants HyperDRC to differ from KiCad there (it would then need an allowed-difference list in the gate). |
| `connection_width`, `solder_mask_bridge` if exact parity needs KiCad's polygon union (items 18, 20). | Stop and report the options before building a union. | Lee approves a polygon union in the kernel, or a dependency. |
| Creepage from arc tracks in KiCad's model (item 15): KiCad 10.0.8 gives no distance, or another distance than the surface one, in several cases. | **Decided by Lee, 2026-11-19: match KiCad.** `--creepage-kicad` joins copper by KiCad's own candidate connections (`src/kicad_creep.cpp`, a port of `CU_SHAPE_*::Paths`), arc tracks and touching copper included; generated boards with creepage rules have arc tracks again. | — |
| Creepage where two nets' copper touches (a short): KiCad's distance is a small number of its own, HyperDRC's is 0. | The comparison pairs the two by rule and nets when ours is exactly 0 (`bench.creepage_keys`). | Lee wants KiCad's number reproduced. |
| The physical model when the rules ask different amounts on the two outer faces. | Each face is also searched by itself and judged by its own rules; a path from one face to the other is asked the larger amount. | Lee wants a rule for one face to apply only to paths wholly on that face, or to every path between the nets. |

## 4. The items

*Where*: **agent** means buildable and testable with CMake and Python alone; **CI** means the
proof needs KiCad, which the `kicad-compare` job provides; **Lee's machine** means it needs
KiCad's editor.

| # | Item | Where | Touches | Depends on | Status |
|---:|---|---|---|---|---|
| 1 | Scope ledger, stage timings, loop timing | agent, CI | `tools/bench.py`, `src/cli.cpp`, `src/report.cpp`, `docs/BENCHMARKS.md` | none | done 2026-11-18 |
| 2 | Pin what is only verified by hand; honest gates | agent, CI | `tests/kicad`, `.github/workflows`, `README.md` | 1 | done 2026-11-18 |
| 3 | Randomised parity against KiCad | agent, CI | `tools/parity_fuzz.py`, `.github/workflows` | 2 | done 2026-11-19 |
| 4 | Per-item broad-phase margin, flat constraint cache | agent | `src/drc.cpp`, `src/constraints.cpp` | 1 | not started |
| 5 | Reader: one pass, wide scanning | agent | `src/sexpr.cpp`, `src/board.cpp`, `src/cli.cpp` | 1 | not started |
| 6 | Reader: build less | agent | `src/board.cpp`, `src/sexpr.cpp`, `src/polygon.cpp` | 5 | not started |
| 7 | Zone islands in connectivity; dangling tracks and vias | agent, CI | `src/connectivity.cpp`, `src/drc.cpp`, `tests/kicad` | none | not started |
| 8 | Unconnected items | agent, CI | `src/connectivity.cpp`, `tools/bench.py`, `tests/kicad` | 7 | not started |
| 9 | Isolated copper, starved thermals | agent, CI | `src/connectivity.cpp`, `src/board.cpp`, `src/dru.cpp` | 8 | not started |
| 10 | Copper graphics | agent, CI | `src/board.cpp`, `src/drc.cpp`, `src/rules.cpp` | none | not started |
| 11 | Text items: sizes and mirroring | agent, CI | `src/board.cpp`, `src/drc.cpp` | 10 | not started |
| 12 | Copper text geometry | agent, CI | new text module, `NOTICE` | 11 | not started |
| 13 | Courtyard checks | agent, CI | `src/areas.cpp`, `src/drc.cpp` | none | not started |
| 14 | Creepage engine | agent | new creepage module, `fuzz/` | none (4 helps) | done 2026-11-19 |
| 15 | Creepage as a check | agent, CI | `src/dru.cpp`, `src/constraints.cpp`, `tools/bench.py` | 14 | in progress |
| 16 | Incremental re-check | agent | `src/cli.cpp`, `src/sexpr.cpp`, `src/drc.cpp` | 4, 5, 6, 9 | not started |
| 17 | Plugin on the serve mode; IPC spike | agent, Lee's machine | `kicad_plugin/hyperdrc/action.py` | 16, 1 | not started |
| 18 | Connection width, intersecting zones | agent, CI | `src/drc.cpp`, `src/polygon.cpp` | none | not started |
| 19 | Silkscreen | agent, CI | `src/board.cpp`, `src/drc.cpp` | 12 | not started |
| 20 | Solder mask bridges | agent, CI | `src/board.cpp`, `src/drc.cpp` | 12 | not started |

One branch and pull request per group:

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

**Can start at once:** items 1, 7, 10, 13, 14 and 18 depend on nothing unbuilt. Start with
item 1. The groups are worked in the order A, F, B, C, D, E, G, H (section 1.6): the letters
and item numbers are kept as they were so that references to them stay valid.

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
  - *Generator.* `parity_fuzz.py` now makes exact ties for straight shapes at any angle,
    except on boards with creepage rules. Turned polygons, arcs, curved edges, hole to hole
    and creepage still keep a few nm away; those are next if Lee wants them.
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

#### 4. Per-item broad-phase margin, flat constraint cache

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

#### 5. Reader: one pass, wide scanning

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

#### 6. Reader: build less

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
`connectivity_items.cpp` and `drc_test_provider_connectivity.cpp` at the 10.0.8 tag before
coding.

#### 7. Zone islands in connectivity; dangling tracks and vias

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

#### 8. Unconnected items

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

#### 9. Isolated copper, starved thermals

**Why:** 12 findings; few, but both are real manufacturing faults on a power board.

**Do:**
- `isolated_copper`: a fill island with no pad or via of its net connected (KiCad's
  `FillIsolatedIslandsMap`). The stored fill decides; islands KiCad removed are not there to
  report.
- `starved_thermal` (`drc_test_provider_zone_connections.cpp`): for each pad connected to a
  zone by thermal relief, count the spokes that reach the fill against `min_resolved_spokes`
  (parsed in `dru.cpp`, resolved per pad, zone and layer). Needs the pad's connection type,
  thermal gap and spoke width as KiCad resolves them through pad, footprint, zone and rule.
  `Pad::zone_connect` and `Footprint::zone_connect` are read already; the thermal fields are
  not.
- Fixtures: `isolated` (islands with and without a via, on outer and inner layers) and
  `thermals` (2, 3 and 4 spokes surviving; a pad set solid; a rule raising the minimum).

**Tests:** unit tests of spoke counting and of the thermal-field resolution order.

**Done when:** 0 missed and 0 extra for both types.

### Group D: copper graphics and text

#### 10. Copper graphics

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

**Done when:** 0 missed and 0 extra with graphics in scope, and the note is gone from the
three demo boards and from the MPS job's summary.

#### 11. Text items: sizes and mirroring

**Why:** 83 findings on 5 boards, none of which need glyph outlines.

**Do:**
- Read `gr_text`, `fp_text`, `gr_text_box`, footprint `property` text and dimension text on
  every layer: size, thickness, mirror, layer, visibility, uuid.
- `text_height` and `text_thickness` (`drc_test_provider_text_dims.cpp`; constraints from
  board setup and custom rules, including which layers they apply to), and
  `nonmirrored_text_on_back_layer` / `mirrored_text_on_front_layer`
  (`drc_test_provider_text_mirroring.cpp`).
- Copper text is still reported as not checked until item 12 (a new note replacing the old
  one; exit 3 only when such text exists).
- Fixture `text_dims`.

**Tests:** unit tests per text kind and per constraint source.

**Done when:** 0 missed and 0 extra for the four types.

#### 12. Copper text geometry

**Why:** the remaining "not checked" note. Lee approved including KiCad's stroke-font glyph
data (2026-11-17).

**Do:**
- Outline (TrueType) fonts: use the `render_cache` polygons stored in the file. No cache: not
  checked, exit 3.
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

#### 13. Courtyard checks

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
reference only and is not reused. Read `drc_creepage_engine.cpp`, `drc_creepage_utils.cpp`
and `drc_test_provider_creepage.cpp` at 10.0.8 before starting: KiCad's creepage semantics
have so far been taken from the research notes, not from its source.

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

#### 15. Creepage as a check

**Why:** the engine has to answer the board's own `creepage` rules and agree with KiCad where
KiCad can finish.

**Do:**
- `creepage` constraints from `.kicad_dru` through the constraint cache; each creepage rule
  applied or listed as not applied (exit 3).
- Parity on 12 or more small fixtures checked by stock KiCad. The comparison is tie-aware
  (rule, net pair, distance within a tolerance), because KiCad's witness items vary between
  runs for equal paths.
- Where HyperDRC is deliberately stricter (zone fills included), `--creepage-kicad`
  reproduces KiCad for the comparison and the default stays strict.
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
  known, caps each run's memory (`--max-memory`, 5,000 MB by default) and is given 900 s per
  run in CI.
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
      1 nm, 5 nm or, between overlapping rounded pads, 0.0315 mm; HyperDRC reports 0. The
      comparison pairs our finding at exactly 0 with KiCad's of the same rule and nets.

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
  - *Known limit, not fixed:* over a wall, a piece of a conductor that is never its nearest
    copper to a wall piece is left out even where everything nearer is cut off from that wall
    by a slot or cutout (see `Graph::Local` in `creepage.cpp`). Copper lying wholly inside a
    hole does the same. The distance can then come out too long.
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
  - *Not reproduced.*
    - KiCad's arc track against a board-edge circle or arc. There KiCad compares the arc
      with its own end caps (`CU_SHAPE_ARC::Paths(BE_SHAPE_CIRCLE)` ignores the hole), so
      our model makes no such connection; KiCad's are bogus and rarely join up. Such a search
      is therefore not fully checked. An arc within reach of a curved wall on its face is
      counted (`Network::kicad_unreached`), and the run says so in a note and exits 3 when it
      has no finding (Codex on #18).
      - *Example (kicad-cli 10.0.8).* An arc and a track 5 mm apart with a round NPTH hole
        between them. KiCad finds nothing under a 6 mm rule, and the physical model finds
        4.95 mm.
    - KiCad's arc against a track where the track misses the arc's ring. In that case
      `CU_SHAPE_SEGMENT::Paths(CU_SHAPE_ARC)` keeps `bestPath`, a pointer into the vectors
      that each `Paths()` call returns as a temporary. Each vector is freed as its loop ends
      and its memory is reused by the next loop's, so KiCad's answer depends on the heap.
      - *Example.* An arc and a track whose ends are 5.76 mm apart: KiCad finds nothing alone,
        and 9.75 mm (the arc's far end) with more copper on the board.
      - This takes the defined reading, the shortest of those candidates. It can find a path
        KiCad misses, never miss one KiCad finds by that route. `circle_arc` keeps its vectors
        and is ported as it is.
    - KiCad's order for a pair of arc tracks (by heap address); this takes the earlier
      conductor's first.
    - KiCad's per-pair limit. A network uses the largest limit it serves, which can only add
      candidates over a pair's own limit.
- **Still to do.**
  - The MPS board again: the physical model ran out of time there before this review, and it
    now searches more pairs, not fewer. A pruning bound tighter than "in one chain" needs the
    per-item margins of item 4.
  - Recording the times in BENCHMARKS, on the benchmark VM.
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

#### 18. Connection width, intersecting zones

**Why:** 193 `connection_width` findings on vme-wren, and necks in pours matter on a 123 A
board. `zones_intersect` 14.

**Do:**
- `connection_width` (`drc_test_provider_connection_width.cpp`): narrow necks in same-net
  copper, with tracks, pads and fills taken together per net and layer. Read KiCad's
  algorithm first; it works on merged polygons and may need a polygon union the kernel lacks.
  If it does, stop and report the options (section 3).
- `zones_intersect`: copper zone outlines of different nets that intersect on a shared layer
  (confirm the priority and same-net rules).
- Fixtures for both.

**Tests:** unit tests per neck shape (track to pad, pad to fill, fill to fill).

**Done when:** 0 missed and 0 extra for both types, or the options are reported and
`zones_intersect` alone is done.

#### 19. Silkscreen

**Why:** 751 findings on 7 boards, the largest checkable family by count, all warnings.

**Do:**
- Read silkscreen graphics and text (text geometry from item 12).
- `silk_overlap`, `silk_over_copper`, `silk_edge_clearance`
  (`drc_test_provider_silk_clearance.cpp` and the silk part of `edge_clearance`), including
  the solder-mask apertures of pads where KiCad tests silk against them.
- Fixture `silk`.

**Tests:** unit tests per type and per silk item kind.

**Done when:** 0 missed and 0 extra for the three types.

#### 20. Solder mask bridges

**Why:** 79 findings on 5 boards; errors on three of them (One-Air-Max and two fixtures).

**Do:**
- `drc_test_provider_solder_mask.cpp`: mask apertures of pads, vias and graphics with
  expansion as KiCad resolves it (board, footprint, pad), `solder_mask_min_width`, bridges
  between apertures of different nets, and the board's "allow bridged apertures in
  footprints" setting.
- Fixture `mask`.
- The same stop-and-report rule as item 18 if it needs a polygon union.

**Tests:** unit tests of expansion resolution and of each bridge case.

**Done when:** 0 missed and 0 extra for `solder_mask_bridge`, or the options are reported.

## 6. Left out, and findings for elsewhere

- After these 20: length, skew, via count and diff-pair coupling (68 findings on vme-wren);
  padstack and footprint checks (38); the remaining condition functions (`fromTo`,
  `memberOfGroup`, `memberOfSheet`, `getField`, component classes) and the `A`/`B` forms of
  the area functions; GPU broad phase. Library parity stays out of scope.
- For `lfarrand/mps-switching-cell`: the board has footprint graphics on copper layers that
  no HyperDRC run checks until item 10 lands, so KiCad's DRC stays its sign-off; and
  `MPS_REPO_TOKEN` (a secret of this repository that reads that one) expires.
- Not planned, noted in 1.5: unit tests for `tests/kicad/*.py`; MSVC warnings as errors.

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
  overlap. The kernel has none.
- Speed targets are estimates. The profile in 1.2 is instruction counts under Callgrind on a
  different machine from the benchmark VM, and its demo files came from KiCad's `master`
  mirror (`3f3d8fb`), the same sizes as the 10.0.8 package but not verified identical.
- Item 3 will find bugs. Its cost is the fixes, not the harness.
