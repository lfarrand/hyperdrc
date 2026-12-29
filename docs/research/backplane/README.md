# What HyperDRC can use from Backplane

Reviewed on 2026-12-29 against [Backplane at 08:07 UTC][bp] (`ee9a9dc1`) and
HyperDRC `e53e08c`. The two useful additions are a way to see which findings an edit
removed or changed, and a comparison on KiCad's own regression boards. They are
items 124 and 125 in [the plan](../../PLAN.md). Neither adds a finding type.

Parallel search, extraction and deep research located the sources. I compared them
with the 27 December assessment in Parallel memory and checked the release records,
merged changes and source directly. There was no earlier Backplane note in this
archive. The dates below are UTC. A merge date says when code reached the repository.
It does not establish which binary contains it.

## What changed in December

| Date | Evidence | Why it matters |
|---|---|---|
| 11 and 16 Dec | [0.17.0] added schematic capture to `kicad_edit`. [0.17.2] added net colours through history playback and the option to send a position to chat. | A finding needs an item and a place so a reviewer can locate it after an edit. |
| 21 Dec | [0.17.3] was the latest stable release at the review. It offered a Linux beta for previewing KiCad edits, separate from the read-only Code Mode pilot. The [26 December build][nightly] was a prerelease. | Preview and final checks have different inputs. |
| 22 Dec | The [router change][drill] kept drill clearance separate from offset pad copper and per-layer via copper. | The hole and the copper can have different centres. HyperDRC already models both. |
| 26 Dec | Order review [requires checks on the saved design][saved] and [retries a missing check][retry]. The [second DRC][reuse] can reuse its result while its inputs stay the same. | A live editor result cannot establish what a saved file contains. |

### Since the 27 December assessment

- On 28 December [PR #3264][export] added a KiCad 10 export to a separate folder,
  with a report before writing and a warning that ERC and DRC can differ. It also
  added GerbView access from the built-in editor. A downgraded copy cannot stand
  in for the original in a parity test.
- On 29 December [PR #3287][pin] moved the embedded KiCad Blood editor to 18.2.
  The [desktop manifest][cargo] pins its source to `e668ecac`. A separate
  [net class edit fix][priority] preserves priority when an edit omits it.
- [Issue #3259][issue] reported false passes in fabrication checks. On 29 December
  [PR #3295][fix] added a search for a second copper path with the intended net tie
  lifted, accounted for non-plated drill and slot cuts, and pooled stock demand
  across BOM lines. The reporter says stock KiCad 10.0.9 gave no DRC findings on
  either net-tie example. That is a reason to keep the [Gerber audit][gerber]
  separate. A short in exported copper and a KiCad board finding answer different
  questions.

## Which program checks what

- **Workspace and edits.** A [Rust hub][bp] owns the agents, file watchers, worktrees
  and event log. Desktop, web and mobile clients share it. The hub offers [MCP
  tools][mcp] and a higher-level [edit operation][edit] that locks the document,
  groups changes for undo, refills affected pours and can save and check the result.
  [IPC][ipc] uses the project's headless `kicad-cli api-server` or [the open
  editor][editor]. This depends on Backplane's KiCad integration. A command there
  is no evidence that a stock KiCad plugin can call it.
- **Reading and geometry.** The [Rust reader][reader] splits top-level S-expressions
  into byte slices and detects unfinished input. The [grid router][router] uses
  layer and net geometry to search for a path. KiCad checks the result, including
  rules beyond the router's model. [Fab profiles][fab] can write a marked section
  before the user's custom rules and flag conflicts. HyperDRC reads the project
  and custom rules without editing them.
- **Results.** [Saved checks][runs] use the CLI. The fork's [editor checks][live]
  can include unsaved edits and convert markers into the same [finding model][rows].
  Item IDs and positions support selection and zoom. [Design review][review] records
  the revision, failed or missing checks and separate sources for agent judgements.
  Its [stock KiCad second opinion][stock] can match by rounded location when IDs
  change during export. That fallback would hide differences in our parity gate.
- **Independent engine.** The experimental KiCad Blood editor has a [separate
  DRC implementation][matrix]. Its authors report agreement on 374 comparable
  QA reports, subject to KiCad's caps, and differences on random boards. They
  label DRC partial. Those results concern their build and corpus.
- **Measurements.** The [IPC benchmark][tokens] measures agent turns for eight
  tasks, including a DRC fix. It discloses three interrupted runs. The [routing
  benchmark][routebench] scores rerouted copies with KiCad DRC. Neither measures
  HyperDRC's check time. Keep the instruction budgets and the edit benchmark
  (items 29 and 51). I did not run Backplane or reproduce its benchmarks.

## What is missing here

**What changed after an edit?** Backplane's [check_delta][delta] counts repeated
findings and reports new, remaining and vanished findings. It ignores positions
and track lengths when matching display text and separates findings elsewhere on the board.
HyperDRC's [baseline matcher](../../../src/report.cpp) already pairs findings one
for one by type and item identity. It can mark an error as known even if the
baseline had a warning. It emits no list of unmatched old findings. Item 124 keeps the identity
rules, shows both sides of a change and includes findings away from the edit.
A disappeared finding can mean a deleted item or a changed rule. It proves no repair.

**Which regressions do we exercise?** Item 116 samples 37 open-hardware designs.
KiCad's [10.0.9 PCB QA tree][qa] contains 249 files ending in `.kicad_pcb`,
including inputs for [specific DRC tests][qatests]. That is a file count. Some
tests change severities or refill zones in memory. Their expected counts cannot
be copied into a comparison of saved boards.

I ran the macOS arm64 Release build at `e53e08c` with `--creepage-kicad` on five
of those boards with their adjacent project and rule files where present. These
are HyperDRC observations only. No local `kicad-cli` was available for comparison.

| Board | HyperDRC findings | What to check in item 125 |
|---|---|---|
| `drc_arc_arc_edge_clearance` | 1 copper edge clearance | Track arc against a curved cutout |
| `keepout_disallow` | 3 items not allowed, 1 dangling track | Count the keepout hits apart from the dangling track |
| `component_classes_drc` | 4 dangling tracks | All five assertion rules were outside scope. Revisit after item 57. |
| `drc_skew` | None | The skew rule loaded. A clean result alone cannot demonstrate a violation. |
| `net_tie_drc` | None | No project file. The upstream test concerns a solder mask bridge (item 20). |

I also tried item 107 on `drc_arc_arc_edge_clearance`. In a copy of the project
file I changed only the `copper_edge_clearance` severity to `warning`. I used the
resulting JSON as the baseline for a run with the original project. The error was
still in the report, with `known: true`, zero new findings and exit code 0. This
agrees with item 107. Item 124 would show the change from warning to error.

## Overlap with work in progress

I checked the plan, Batches 4 to 8 and worker branches W01 to W12. Branch work
below is separate from what has landed on `main`.

| Backplane idea | HyperDRC disposition |
|---|---|
| Read changed forms and check local geometry | Items 4 to 6, 16, 30 to 33 and 42 to 45 cover the reader, broad phase and incremental work. Batch 6 and W11 include caches. |
| Live checks, stale replies, markers, client API | Batch 6 already includes the serve protocol, plugin and C interface. Its background checker compares board, project and rule bytes again before displaying queued results. Items 17, 41, 46 to 49 and 109 cover this. Batch 8 covers packaging and release preparation. |
| Rule loading and board coverage | Batch 4 covers assertions and netlist parity. Batches 5 and 7 cover creepage and polygon checks. W01 to W10 include geometry, fonts, mask, rules, lengths, KiCad 11 reading and creepage work. W06 already uses a control rule in item 70, like Backplane's [sentinel test][sentinel]. W12 covers counters, edit measurements and exclusions. |
| Visual history, agent fixes, routing and ordering | Keep those with callers. Items 17 and 48 cover locating findings in KiCad. A checker that writes designs, imports vendor limits or counts agent opinions as violations would change the contract. |

[bp]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/README.md
[0.17.0]: https://github.com/BackplaneWorks/Backplane/releases/tag/v0.17.0
[0.17.2]: https://github.com/BackplaneWorks/Backplane/releases/tag/v0.17.2
[0.17.3]: https://github.com/BackplaneWorks/Backplane/releases/tag/v0.17.3
[nightly]: https://github.com/BackplaneWorks/Backplane/releases/tag/v0.17.4-nightly.20261226.1
[drill]: https://github.com/BackplaneWorks/Backplane/commit/07dfe3f9603d717dbd9b06fa108fb9245a7d1a2d
[saved]: https://github.com/BackplaneWorks/Backplane/commit/24a747aba80f70528b2c4588ff3a1da0fcada172
[retry]: https://github.com/BackplaneWorks/Backplane/commit/f2e14237507c117106ca0be22a52689f8b068276
[reuse]: https://github.com/BackplaneWorks/Backplane/commit/aca6c2f00456ee3d0c5ac954dbe624544b5c9864
[export]: https://github.com/BackplaneWorks/Backplane/pull/3264
[pin]: https://github.com/BackplaneWorks/Backplane/pull/3287
[cargo]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/native/gpui/Cargo.toml
[priority]: https://github.com/BackplaneWorks/Backplane/commit/d9e1e3d8c3870f043f494a164c2ed9684f02f1d9
[issue]: https://github.com/BackplaneWorks/Backplane/issues/3259
[fix]: https://github.com/BackplaneWorks/Backplane/pull/3295
[gerber]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/docs/CERTIFIED_GERBER_NETLIST_BENCHMARK.md
[mcp]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/docs/MCP.md
[edit]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/docs/kicad-edit.md
[ipc]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/docs/kicad-ipc.md
[editor]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/docs/embedded-editors.md
[reader]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/native/host/crates/bp-kicad-core/src/sexpr.rs
[router]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/native/host/src/kicad/kroute.rs
[fab]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/native/host/src/fab/drc.rs
[runs]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/native/host/src/kicad/checkrun.rs
[live]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/native/host/src/kicad/edchecks.rs
[rows]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/native/host/src/kicad/findings.rs
[review]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/docs/design-review.md
[stock]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/native/host/src/review/stockdrc.rs
[matrix]: https://github.com/BackplaneWorks/kicad-blood/blob/e668ecac7a4797d290696c4b49f0efb694c9aef5/PARITY_MATRIX.md
[tokens]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/docs/kicad-ipc-bench.md
[routebench]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/docs/kicad-route-bench.md
[delta]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/native/host/src/kicad/kedit.rs#L628-L669
[qa]: https://github.com/KiCad/kicad-source-mirror/tree/dbb37d93a26b6d60541c95be4c5ef2bf992c1ab3/qa/data/pcbnew
[qatests]: https://github.com/KiCad/kicad-source-mirror/tree/dbb37d93a26b6d60541c95be4c5ef2bf992c1ab3/qa/tests/pcbnew/drc
[sentinel]: https://github.com/BackplaneWorks/Backplane/blob/ee9a9dc1bccce29025bd403da48dc972d6e38e70/test/fab/stock_drc.sh
