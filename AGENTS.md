# Brief for agents working on HyperDRC

HyperDRC is a fast design rule checker for KiCad boards. Its promise is KiCad's own DRC
results, in its scope, with no missed and no extra findings, fast enough to run after every
edit. This file holds the standing rules. What to build next is in
[docs/PLAN.md](docs/PLAN.md); this file does not repeat it.

## Read in this order

1. This file.
2. [docs/PLAN.md](docs/PLAN.md): the numbered items, their order, and the decisions that are
   Lee's. The order is its "Order of work" in section 4, not the item numbers. Continue with
   the first item in that order that is not marked done and whose dependencies are done.
3. [README.md](README.md) and [docs/ROADMAP.md](docs/ROADMAP.md): what is checked today.
4. [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) before changing the reader, the broad phase
   or the checker.
5. [docs/BENCHMARKS.md](docs/BENCHMARKS.md) before and after anything that can change speed.
6. [docs/research/mps-switching-cell/README.md](docs/research/mps-switching-cell/README.md)
   before creepage work. That code is reference only and is not built or reused.

## Gates

- **Parity.** The `kicad-compare` CI job runs `tools/bench.py` with
  `--max-missed 0 --max-extra 0 --max-severity-diff 0` against KiCad on the demo boards and on `tests/kicad`. A
  check is done when that holds in the widened scope, not before. When a check is added,
  `TYPES` and `checked_uuids` in `tools/bench.py` are widened in the same pull request, and
  `tests/kicad/expect.json` gains the new board with a `why`. Set the type to `checked` in
  `tools/kicad_types.json` and run `python3 tools/kicad_types.py --write` in the same change.
  The same job runs 200 fixed seeds
  of `tools/parity_fuzz.py` (randomly generated boards, geometry at the rules' thresholds) with
  the same zero tolerance. It then checks every seed in `tools/parity_seeds.json`.
  `parity-nightly` runs 5,000 new seeds a night and keeps one issue
  open while any differ. A new check also extends the generator in the same pull request, so
  the fuzzer produces what the check reads.
- **The table of checks.** Each finding type has one row in `src/checks.cpp`, with every item kind
  that can change its findings. The steps are in
  [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md#add-a-check). A type alone (`--only`) must give the
  findings of a full run.
- **Declared reach for incremental checks.** Every checked finding type must declare its
  reach (`CheckReach::PairDistance`, `CheckReach::Net`, or `CheckReach::FullBoard`) in
  `finding_reaches()` (`src/drc.cpp`) in the same pull request. The incremental engine uses
  only this table to decide which cached findings to reuse and which checks to run again, and
  treats any unknown type as `FullBoard`. Add local edit-sequence steps in
  `tests/test_incremental.cpp` that create and clear the new finding type and verify
  byte-identical incremental and fresh reports (`tests/python/test_kicad_types.py` and
  `tests/test_incremental.cpp` fail if a checked type has no reach or no edit-sequence coverage).
- **KiCad's behaviour is the specification.** Read it from KiCad's source at the tag CI
  compares against (10.0.9), not from `master` and not from the
  documentation. A review finding that KiCad's behaviour contradicts is closed by a fixture
  showing KiCad's answer, not by a comment.
- **Fail closed.** Anything not evaluated is listed as not checked and keeps the exit code
  from 0. Never approximate silently.
- **Deterministic.** The report is byte-identical for any thread count and from run to run,
  once the fields that describe the run itself are taken out (`seconds`, `threads` and
  `timing`, and any timing added later). Findings, notes, statistics and their order may not
  vary. The `platform-reports` job makes sure of the same between Linux x86-64, Windows x86-64 and
  macOS arm64 (`tools/platform_reports.py`). Correct the cause of a difference; do not remove or
  round a field to hide it.
- **Coverage.** CI fails under 90% line coverage (C++ and Python). New code is tested to 90%
  or more, and the totals on `main` must not drop. New parsers and geometry get a fuzz target
  or join an existing one. The ASan/UBSan, TSan and fuzz jobs stay green. The coverage job also
  counts the lines of `src` that no board compared with KiCad runs
  (`tools/compared_coverage.py`), and fails when the number increases. Add a board to
  `tests/kicad` that runs the new code. Use `--update --cause` only when no compared board can.
- **Speed.** The `kicad-compare` job counts hyperdrc's instructions on three demo boards. It
  fails when a count is more than 2% above `tools/perf_budget.json` (`tools/bench_history.py`,
  [docs/BENCHMARKS.md](docs/BENCHMARKS.md)). Do not increase a budget to make the job green. A
  pull request that increases a budget gives the measured cause in its description.
- **A run that did nothing is not a pass.** Wait for the Actions run on the pull request's
  head commit to complete, and read what each job did. `startup_failure`, a skipped job and a
  job that printed a notice and stopped do not count.
- **Do not merge, tag or release.** Lee merges pull requests and pushes release tags. `main`
  has no branch protection, so this rule is the only thing enforcing it.
- **The MPS Switching Cell board is private.** Its nets, positions and item ids must not
  leave the `mps-board` job (summary numbers only) and must not be committed here.

## How Lee wants work done

- Take a reasonable guess, write down the assumption, and keep working. Ask only when one
  action of his unblocks you and guessing costs more than the round trip.
- One branch and one pull request per group in the plan. The pull request that completes an
  item updates `docs/PLAN.md` (the table row and the item's heading) in the same change, and
  runs `python3 tools/plan_graph.py --write` so the plan's dependency graph follows the table
  (`tests/python/test_plan_graph.py` fails when it does not).
- Tests are written with the code, exhaustively: 80% coverage of the change at the very
  least, 90% or more expected.
- Keep every Markdown file true to the code in the same pull request: `README.md`, everything
  in `docs/`, this file if a standing rule changed, and the CLI `--help` text.
- Re-run `tools/bench.py` after anything that can change speed, and state any slowdown with
  its number. Mark estimates as targets; never write a target as a measurement.
- Before calling work done:
  1. Sanity check: build, run the tests, re-read the item's text. Say what you checked and
     what you could not run.
  2. Review your own work and flag anything you would fix before it ships.
  3. One more pass as a fresh reviewer. Read every hunk of the diff line by line, then the
     whole enclosing function of each hunk (bugs in unchanged lines of a touched function
     are in scope). For every line ask what input, state, timing or platform makes it wrong:
     inverted or wrong condition, off by one, null or empty input, zero treated as missing,
     wrong variable from copy and paste, error swallowed in a catch, missing await,
     unescaped regex metacharacter. Report only defects not already listed.
- Final report: lead with what now exists. End with one of these on its own line:
  - `result:` a self-contained one-line headline, when the work is complete.
  - `needs input:` exactly what is needed, only when one action of Lee's unblocks you.
  - `failed:` the reason, when the task is impossible as framed.
- Write plainly. No effort estimates unless asked.

## Environment

- Build and test (CMake 3.20+, a C++20 compiler; Catch2 is fetched if missing):
  `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release`,
  `cmake --build build --config Release --parallel`,
  `ctest --test-dir build -C Release --output-on-failure`. The `--config Release` and
  `-C Release` matter with Visual Studio, which ignores `CMAKE_BUILD_TYPE`. This needs no KiCad.
- KiCad comparisons run in CI (`kicad-compare`, `mps-board`), which installs the KiCad
  release `ci.yml` names (the one in `tests/kicad/expect.json`) with the
  `lfarrand/kicad-packages` action: KiCad's Ubuntu packages stored as GitHub release assets,
  one release per KiCad version, because the KiCad PPA's download server fails for minutes at
  a time and serves only the newest release. Do not go back to `add-apt-repository`. To
  install the same KiCad on Ubuntu 24.04 yourself:
  `python3 kicad_cache.py get --version 10.0.9 --packages "kicad kicad-demos" --dest debs`
  (`tools/kicad_cache.py` of that repository), then `sudo apt-get install ./debs/*.deb`. Do
  not assume `kicad-cli` exists where you are working; check.
- All text files are LF (`.gitattributes`). On Lee's Windows clone (normally
  `D:\github\hyperdrc`, remote over SSH) compare with
  `git -c core.autocrlf=true -c core.fileMode=false`, or every file shows as modified from a
  Linux shell. Check how far behind `origin/main` a local clone is before trusting it.
- In Claude cloud sessions GitHub's GraphQL API is refused, so `gh pr list` and
  `gh issue list` fail. Use REST: `gh api repos/lfarrand/hyperdrc/pulls`, and
  `gh api repos/lfarrand/hyperdrc/pulls/N/ccr/review_threads` for review threads; resolve one
  with `gh api -X POST repos/lfarrand/hyperdrc/pulls/N/ccr/comments/COMMENT_ID/resolve`
  (any comment id of the thread).
- Pull requests are reviewed by Codex. Wait for its review, and verify each finding before
  acting on it.

## Traps learned so far

- The parity gate proves the fixtures, not the code. A clockwise arc in a polygon outline was
  sampled backwards and reached `main` because no compared board had one.
- "Verified by hand with kicad-cli" is not a test. Pin it with a board in `tests/kicad`.
- KiCad stops at 199 findings of a type per board, and at 499 for `clearance` and
  `unconnected_items` (`KICAD_LIMITS` in `tools/bench.py`). A count that reaches its type's
  limit is a floor. `tools/bench.py` reports the rest as *beyond KiCad's limit*.
- KiCad's `master` is ahead of the release CI installs. "Confirm in KiCad's source" means the
  release tag.
- Fixtures written to test a reading of KiCad pin that reading, not KiCad. Randomised parity
  (item 3) overturned three unit-tested beliefs on its first run: a track touching a no-net
  pad is a short in either uuid order, co-located holes are not reported without a hole to
  hole rule above 0, and a cluster without pads takes its first item's net, not the most
  common. When a finding differs, shrink it (`parity_fuzz.py run --seeds N`), read KiCad's
  code at the tag, and confirm with `kicad-cli` on a board before changing either side.
- At exact ties KiCad's integer arithmetic decides. For straight shapes, `Collide` tests
  `D == 0 || D < T`. Segments, circles and holes add their radius to `T`. KiCad rounds
  rotations and arc midpoints. HyperDRC rounds turned points as KiCad does
  and decides ties between straight shapes, polygons, arc tracks and curved edges with KiCad's
  integer collisions (`src/kicad_int.cpp`). An arc against a segment can collide at the
  effective limit. The last candidate that collides can decide the reported distance.
  A circle or a second arc uses a strict squared-distance test. For polygon edges, use
  KiCad's chords. For Bezier edges, use the project tolerance. Two simple polygons use
  `SEG::Collide`, which rounds the squared point distances. A track or an axis-aligned
  rectangle against a turned polygon uses `SEG::SquaredDistance(SEG)`, which rounds
  the projected points. Two pours round the distance between these points before
  comparison with the full clearance. See `polygon_ties` and `zone_ties`.
  For round drills, test co-location with the squared distance. Then round the
  centre distance to whole nm and subtract each truncated radius. Skip slots.
  In KiCad's creepage model, round the result of `VECTOR2I::EuclideanNorm`.
  Keep the square root of a squared distance and the path sum in double precision.
  See `hole_ties` and `creep_ties` (item 28).
  A gap selected for one rule can also be a tie for a different rule. The copper gap
  of two vias put their holes at the hole to hole limit (item 22). When porting KiCad's
  arithmetic, read its code at the tag (`libs/kimath`): the point and the segment forms of
  `SEG::SquaredDistance` differ (one rounds a nearest point, one a double).
- KiCad's patterns are `wxString::Matches`, not a usual wildcard match: `?` after `*` matches
  nothing too, and only text left at the end makes the last `*` take more. `kicad_matches` in
  `src/dru.cpp` is a port of it. Do not replace it with a usual one (item 65).
- A free pad (pin type free, an unconnected-(...) net) takes a net only from copper that
  overlaps it: another track of that net merely touching it, or within a nanometre, is a short
  in KiCad (kicad-cli; `pad_rules` P15, P16).
- `parity_fuzz_ignore.json` is for KiCad nondeterminism only (a result the file doesn't
  decide), each entry with its reason. A deterministic KiCad behaviour HyperDRC doesn't match
  yet is a bug, never an ignore entry. The one entry so far: KiCad picks the net of a group of
  touching copper of different nets with no pad by heap address, so its answer changes with the
  board's folder name (seed 3473). The fuzzer reruns KiCad on the same file before failing a
  seed, from folder names of other lengths and with other allocator settings (`VARIANTS`), and
  sets the seed aside only when one of KiCad's own answers is exactly HyperDRC's one report on
  the original file. HyperDRC is not run again there: a change in its own answer could look
  like KiCad's. On Linux the folder names of 1 to 15 characters all gave one answer for seed
  103941488, and the allocator setting gave the other. A fixture board must have a pad in each
  such group, or its answer changes from run to run (`net_of_group`).
- KiCad holds the items connected to a track in the order of their heap addresses. A check that
  stops at the first one gives answers that vary: for a track off the centre of two vias,
  `track_not_centered_on_via` names either via (probed with KiCad 10.0.9, 60 tracks). `bench.py`
  matches that type by the track and counts the other names as `other_via`.
- KiCad ignores some types by default (`track_not_centered_on_via`). A board that does not set the
  severity proves nothing about such a type, and no demo board sets this one.
- Compare the two checkers on one file. `kicad-cli --refill-zones --save-board` checks the board
  in memory and then saves it, and the file can be 1 nm different (a pad of a turned footprint:
  seed 104042263, a short in memory and a clearance finding in the file). Let KiCad check the
  saved file again, and use that report.
- KiCad does not measure an arc on the circle through its three points. `CalcArcCenter` moves the
  centre to a multiple of 100 or 10 nm inside its error estimate, and the radius is taken from
  the start point, so a gap can change by about 40 nm (seed 103902843). Use `make_kicad_arc`
  (`src/kicad_arc.hpp`) for copper and outline arcs, not `make_arc`. The generator's arcs have
  almost round centres and rarely show this: `tests/kicad/arc_centres` does.
- KiCad's test of an arc against another shape is not the exact distance. It connects an arc to a
  rectangle on the axes (most pads) only where the arc's centre line crosses the outline: an arc
  fully in the pad is not connected (seed 70). Against a circle (a via, a round pad) it loses, by
  rounding, the far end of about one arc in six. It can also connect a circle a fraction of a
  micrometre past the end of an arc of large radius. `src/kicad_arc_collide.cpp` is a port, and
  the connectivity pass uses it. The clearance checks use the integer tests of item 26.
- For two concentric arcs, KiCad's collision test can depend on the order. Check both
  orders in the connectivity pass. A hit in either order connects the arcs.
- KiCad names items in its findings by their net after propagation, and creepage findings are
  compared by those names. The report therefore names each item's net as checked
  (`Violation::nets`), not as in the file: a via re-netted by propagation once showed as a
  missed and an extra creepage finding with the same distance (`tests/kicad/creep_renet`).
- KiCad gives a new random uuid to each item of a board file that has none (files from KiCad 5),
  and pads a short `tstamp` to a full uuid. Findings on such a file cannot be matched by uuid. For
  a fixture of an old format, use a version that writes full uuids (20210108: `schematic_parity_old`).
- KiCad's schematic parity messages are part of the comparison. One has the wrong arguments in
  KiCad (`Value (R5) doesn't match symbol value (2k2)`: the reference and the footprint's value).
  HyperDRC keeps the text as KiCad writes it. Do not correct it.
- KiCad's creepage check runs out of memory on the MPS board; `bench.py --no-creepage` takes
  those constraints out for the comparison (hyperdrc's creepage findings are then counted
  apart, not compared).
- `--format kicad-json` and `kicad-report` give KiCad's own texts (`src/kicad_report.cpp`).
  `tests/kicad/check_report.py` compares them with KiCad's reports in `kicad-compare`. When you
  add a check, add its type to `kTypes` there and give its description, or the report still
  lists it as "not checked by HyperDRC".
- Creepage parity is in KiCad's model (`--creepage-kicad`, which `bench.py` and
  `parity_fuzz.py` pass) and tie-aware: for equal paths KiCad's witness items vary between
  runs, so findings are matched by rule, net pair and distance. KiCad 10.0.9 includes zone
  fills; in its model other nets' tracks block paths (their centre lines may not be crossed
  or touched, except by the way round a hole they run through: `tests/kicad/creep_hole_track`)
  while other copper is ignored; a later matching rule with only a maximum leaves an earlier
  minimum standing. The physical model (the default) crosses other copper for free. At the
  minimum groove width, KiCad can cross a straight slot and the physical path goes around it.
- `--creepage-kicad` joins copper the way KiCad 10.0.9 does, not by the surface distance:
  through KiCad's own candidate connections between its shapes, and from them to round holes
  and corners of the board's edge (`src/kicad_creep.cpp`, a step-for-step port of the
  `CU_SHAPE_*::Paths` functions in `drc_creepage_utils.cpp`). KiCad's limit is an input to
  those connections, not only a cut-off: where a creepage rule has a condition, it is the
  largest creepage of all the rules, for every pair and layer (`tests/kicad/creep_target`).
  Steps between two points of the board's edge are not blocked by tracks
  (`creep_edge_track`). A step at a round wall is tested with KiCad's own polygon and rounding
  (`creep_round_walls`), and a track of no length is a segment, not a circle
  (`creep_zero_tracks`). KiCad's connections also decide how arc tracks and custom pads'
  stroked arcs are measured (KiCad tests an arc's ring and its end caps apart, so it can
  find no path, or a longer one), how touching copper gets KiCad's small numbers or nothing
  (overlapping circles have no path; crossing tracks are compared only by their ends'
  projections), and why a round-rect pad's inner rectangle counts only when the pad isn't
  axis-aligned (KiCad's SHAPE_SIMPLE against SHAPE_RECT). Keep the port literal, quirks
  included: `tests/test_kicad_creep.cpp` works each function by hand, and
  `tests/kicad/creep_kicad_arcs` pins KiCad's answers. Lee's decision (PLAN section 3).
  An arc against a curved wall makes the report incomplete (PLAN item 15).
  For a full ring by a round wall, check KiCad's outer circle and end cap.
  If neither gives a path, there is no missing connection for that pair.
  For an arc against a track, KiCad 10.0.9 keeps the shortest path by value
  (`creep_arc_ends`). Item 25 lists the limits for backdrilled copper.
- A minimum groove width has its own graph (`src/kicad_groove.cpp`, `--creepage-kicad-groove`).
  KiCad uses the width only with `EnableCreepageSlot=1` in its `kicad_advanced` file. For a project
  with a width above 0, `bench.run_kicad` gives KiCad a temporary configuration folder with that
  line. Do not write to the user's KiCad configuration. In a fixture or the generator, use only a
  width for which the Linux and macOS programs of KiCad agree (`GROOVE_NM` in
  `tools/parity_fuzz.py`).
- In the physical creepage model the gap between two nets bounds nothing, because a path
  crosses other copper for free: never drop a pair, or leave copper out of a network, by how
  far the two ends are from each other. What bounds a path is the chain of conductors it can
  step along (`creepage_checks` in `drc.cpp`).
- KiCad's `track_angle` check calls `std::acos` without clamping on `VECTOR2D::Dot`
  (`drc_test_provider_track_angle.cpp`). On ARM64 (macOS Apple Silicon), KiCad contracts
  `VECTOR2D::Dot` to FMA (`fmadd`), while on x86-64 (Linux CI) it does not. On off-axis
  collinear tracks where `|dot|` is within 1 ULP of 1, the two KiCad builds disagree in both
  directions (for example `(12, 5)` and `(3812566, -1210102)` give `0 deg` on ARM64 and `NaN` on
  x86-64; `(2, 3)` and `parity_fuzz` seeds 312 and 1506 give `NaN` on ARM64 and `0 deg` on
  x86-64). HyperDRC compiles with `-ffp-contract=off` to stay deterministic across platforms and
  match x86-64 KiCad 10.0.9; do not clamp the dot product (both builds give `NaN` on 45 deg and
  `(1, 5)`) and do not switch `track_checks.cpp` to `std::fma`. `tools/parity_fuzz.py` snaps
  collinear overlapping tracks in `m_cross`, `m_end_to_end` and `m_parallel` to the nearest axis.
- KiCad writes small distances in exponent form ("actual 1.000e-06 mm"). A parser that expects
  digits and a point drops the finding from the comparison without a word, which looks like
  an extra finding of ours. Read what KiCad can write, and make what can't be read an error.
- A board that KiCad opens can have brackets that do not balance: KiCad 9 wrote some teardrop
  values without their `(`. A program that reads boards must accept that (`repair_teardrops` in
  `src/board.cpp`, `tokens` in `tools/bench.py`). To see how KiCad reads an older file, upgrade a
  copy with `kicad-cli pcb upgrade` and read the result (`tools/old_formats.py`).
- Do not let the sort decide between equal findings. The sort is not stable and the sequence of
  its input depends on the threads. Compare each field that the report or a later step uses.
- The parallel reader only reads files of 4 MiB and more, so no fixture board and no input of
  `fuzz_board` gets to it. Test it through `parse_in_parallel` (`src/sexpr_parallel.hpp`), which
  takes a text of any size, as `tests/test_scan.cpp` and `fuzz/fuzz_scan.cpp` do.
- A Python test file run by `ctest` is run as a script: `unittest.main()` must be the last
  thing in it, or the tests after it never run there (they did in `test_tools.py`).
- The `mps-board` job once ended green for a day without a token, having checked nothing.
  Since item 2 of the plan it runs only when `mps-token` finds `MPS_REPO_TOKEN` (otherwise it
  shows as skipped). A rejected token fails the job. Its comparison, creepage and
  one-track edit steps use `continue-on-error`. Check all three results. A skipped or incomplete check
  does not count as a pass.
- On 2026-11-17 Actions failed to start for an hour (`startup_failure`) and commits were
  merged without a verdict. If runs do not start, stop and say so.
- MSVC 19.52 (GitHub's windows-2025-vs2026 image from 2026-11-16) miscompiles
  `closest_polygons` in `src/polygon.cpp` and `edges_touch` / `outlines_meet` in
  `src/zone_outline.cpp` at /O2; the optimiser is off for those functions on
  19.52 and later (see the comments there). GitHub rolls images out gradually, so one Windows
  job can pass on 19.51 while the next fails on 19.52: read the compiler version in the log.
- Profiles in the docs are Callgrind instruction counts from a different machine than the
  benchmark VM. They show where the work is, not milliseconds.

## Every pull request

- The title names the plan group and items. The description carries the line
  `Plan: item N` (or `Plan: items N to M`), then what was checked, what was not run, and what
  Lee should look at before merging.
- End commits and the description with the attribution lines your own session specifies.
