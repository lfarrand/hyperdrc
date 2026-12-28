# HyperDRC Machine Transfer Handover

**Generated:** 2026-12-28 UTC  
**Repository:** `https://github.com/lfarrand/hyperdrc`  
**`origin/main`:** `271cac2c11575dfa237287f312099f77fbcdbff1`  
**Reference KiCad version:** `10.0.9`  
**SSH signing key:** `lee@leefarrand.com` (`ED25519 SHA256:Jer5/it7XkSQIdl9XLYjx1DhpHCqTvyDqhZw3SaR+4c`)

All local-only work from this machine is committed, signed with ED25519, and pushed to `origin`. No unpushed source work remains on this Mac.

---

## 1. Current Repository and Pull Request State

### Merged into `main`
- **Batch 1 — PR #56** (`#36, #38, #44`): Merged (`97c02c69`). Superseded PRs `#36, #38, #44` are closed.
- **Batch 2 — PR #57** (`#35, #47, #31, #37`): Merged (`271cac2c`). Superseded PRs `#31, #35, #37, #47` are closed.

### Open PRs Created by This Merge Train

| PR | Branch | Head SHA | Status | Next Action |
|---|---|---|---|---|
| **#59** | `t3/reconcile-plan-20261227` | `26b9683d` | **Ready to merge.** All 12 PR checks (`52157760290`) and 12 push checks (`52157752133`) passed and were audited clean by PR steward v5. Reconciles all 123 items and 120 dependencies in `docs/PLAN.md` and `docs/ROADMAP.md` (35 done, 25 in progress, 20 ready, 43 waiting; items 4 and 5 reopened for missing measurements). | Lee merges PR #59. |
| **#58** | `t3/batch3-prs-29-41-43` | `8ca0e31e` | **CI running.** Steward-cleared locally at `f8221b66`. On `f8221b66`, `pull_request` CI (`52173392918`) and `parity-nightly` (`52173392994`) passed, but the same-commit `push` workflow (`52173388258`) failed in `fuzz_board` (`crash-a05b4bb3`). Fixed in `8ca0e31e` (owned `std::string` in the net-tie `allowed` map key in `src/drc.cpp` across `std::erase_if`, plus regression test in `tests/test_checks.cpp`; 930/930 CTests + ASan/UBSan + KiCad 10.0.9 verified). | Wait for `8ca0e31e` CI. Audit every job log in `pull_request`, same-commit `push`, and `parity-nightly`. When green, Lee merges PR #58 and closes `#29, #41, #43`. |

### Remaining Original Open PRs (12)
`#29, #34, #39, #40, #41, #42, #43, #45, #49, #51, #52, #54`. Each is mapped to its batch below.

---

## 2. All Branches Pushed to GitHub (`origin`)

Every branch tip below is signed with a verified ED25519 signature and pushed to `origin`.

### A. Pre-rebased Merge-Train Stack (Batches 4 to 8)

| Batch | Branch on `origin` | Head SHA | Base Commit | Supersedes | Review / Verification State |
|---|---|---|---|---|---|
| **Batch 4** | `t3/batch4-on-batch3` | `55d7375c` | `f8221b66` (PR #58 prior commit) | `#42` | 1,057/1,057 CTests, 13/13 fuzz targets, 249/249 Ubuntu KiCad 10.0.9 boards (`0/0/0`), 200 fixed + 122 regression seeds (`0` mismatch). Rebase onto merged PR #58 (`8ca0e31e`), fold `t3/codex-w03-seeds-32-112-fix`, and add `--netlist` support in `tools/compared_coverage.py` plus a drawn-copper net-tie fixture to recover ~500 uncovered lines before updating `tools/compared_coverage.json`. |
| **Batch 5** | `t3/batch5-on-batch4` | `d1b274fe` | `0a1777e3` (older Batch 4) | `#34, #52` | 1,121/1,121 CTests, 259/259 Ubuntu KiCad 10.0.9 boards (`7,563/0/0`). Rebase onto merged Batch 4 and fold `t3/codex-w01-batch5-121-122` (`0efc26cb`) and `t3/codex-w03-seeds-32-112-fix` (`d3b7a151`). |
| **Batch 6** | `t3/batch6-on-batch5` | `5d76f0a1` | `d1b274fe` | `#40, #51, #45` (keep `#54` separate) | **Steward-cleared.** 1,159/1,159 CTests, 225/225 Python tests (`jsonschema`, `kicad-python`), Linux Coverage `53/53` single `capi.cpp.gcno`, 768 real server reports verified for capped/exclusion/IPC invariants. Rebase onto merged Batch 5. |
| **Batch 7** | `t3/batch7-on-batch6` | `8cc2bb4b` | `5d76f0a1` | `#49` | **Steward-cleared by PR steward v5.** 1,218/1,218 CTests, 266/266 Ubuntu KiCad 10.0.9 boards (`0/0/0`), 6,501/0 `check_report.py`, Callgrind `-14.74% / -0.51% / +0.98%` against unchanged `tools/perf_budget.json`. Rebase onto merged Batch 6 and recheck Callgrind. |
| **Batch 8** | `t3/batch8-on-batch7` | `ab217363` | `8cc2bb4b` | `#39` | **Steward-cleared by PR steward v5.** 1,220/1,220 CTests, 94% Python coverage, 240 candidate-label release ZIP checks, ELF64 validation, KiCad 10.0.9 PCM schema. Rebase onto merged Batch 7. |

### B. Completed and Signed Follow-on Worker Branches (12 Branches)

| Worker | Branch on `origin` | Head SHA | Base | Scope and Verified Results |
|---|---|---|---|---|
| **W1** | `t3/codex-w01-batch5-121-122` | `0efc26cb` | `d1b274fe` | Batch 5 items 98, 99, 121, 122 + `fuzz_kicad_groove` CI wiring. 1,128 CTests, 995/0/0 KiCad 10.0.9, 24,967 groove + 250 physical sanitizer fuzz runs, 0 warnings. Fold into Batch 5 PR. |
| **W2 (Step 7)** | `t3/codex-w02-legacy-edge-arcs-54` | `edea66f4` | `d1b274fe` | Combines item 54 (legacy `Edge.Cuts` arcs and `Old54`) with items 26–27 (integer ties). 1,132 CTests, 612/0/0 KiCad, 475/475 `check_report.py`. |
| **W2 (item 54 only)** | `t3/codex-w02-item54-only` | `0105230f` | `d1b274fe` | Standalone item 54 (all 12 Batch 4 probe findings matched, 98.8% changed-line coverage), if you prefer to land item 54 separately from items 26–27. |
| **W3 (items 26–27)** | `t3/codex-w03-items26-27-ties` | `41f87106` | `d1b274fe` | Standalone items 26–27 (KiCad integer ties for turned polygons, arcs, curved edges, hole-to-hole). 1,129 CTests, 829/0/0 KiCad. |
| **W3 (seeds 32, 112)** | `t3/codex-w03-seeds-32-112-fix` | `d3b7a151` | `d1b274fe` | Includes disabled copper in KiCad net bounding boxes before creepage search (matches KiCad `drc_test_provider_creepage.cpp:144-154`). 413/0/0 on seeds 32 & 112, 416/0/0 on 58 creepage fixtures, adds `creep_disabled`. Fold into Batch 4 / Batch 5. |
| **W4** | `t3/codex-w04-item11-outline-fonts` | `7bab21b4` | `8cc2bb4b` | Item 11 optional outline font rendering (`-DHD_OUTLINE_FONTS=ON` FreeType/HarfBuzz/Fontconfig; default `OFF` keeps 0 font libs). 1,222 OFF + 1,223 ON CTests, 83/103/54 KiCad 0/0/0, 94.14% renderer coverage, 2,653 sanitizer fuzz runs. |
| **W7** | `t3/codex-w07-fromto-length-skew` | `b701d32e` | `8cc2bb4b` | Items 64 and 72–78 (`fromTo()` + fail-closed ambiguity `exit 3`). 1,220 CTests, 267/267 Ubuntu KiCad 10.0.9 boards (`7,835/0/0`), 6,506/0 `check_report.py`, 34/34 + 35/35 VME-WREN exact lengths. |
| **W8** | `t3/codex-w08-item87-kicad11-reader` | `a6e5b9ce` | `8cc2bb4b` | Item 87 KiCad 11 board format reader. 1,231 CTests, 291/291 KiCad 11 RC1 resaved boards read, 43 new list names inventoried, 6,323/0/0 on 253 Ubuntu KiCad 10.0.9 boards, 224/225 changed lines covered. |
| **W9** | `t3/codex-w09-item102-creepage-surface` | `0d7bc35a` | `8cc2bb4b` | Item 102 creepage on copper graphics and recovered text-box cases. 1,222 CTests, 66 creepage boards (`1,011/0/0`), 0/5,067 report diffs. |
| **W10** | `t3/codex-w10-item103-creepage-table` | `d897b563` | `8cc2bb4b` | Item 103 CSV creepage distance table export. 1,224 CTests, 554 CSV assertions, 96/96 path protections, 171/171 determinism, 412/0/0 KiCad. |
| **W11** | `t3/codex-w11-item44-incr-creepage` | `c8525437` | `8cc2bb4b` | Item 44 incremental creepage cache + private CI one-track timing helper (supersedes PR `#54`). 1,225 CTests, 345/345 differential cold/warm, 906/906 determinism, 21/21 private helper tests, +0.67% median process CPU. |
| **W12** | `t3/codex-w12-ci-counters-exclusions-hygiene` | `bb8244a7` | `8cc2bb4b` | `private_summary.py` aggregate counters (99% cov), item 51 edit-bench CI history (80 samples), item 104 courtyard exclusions (346/346 markers accepted; 6 remaining unconfirmed documented), docs hygiene. 1,221 CTests, 676/0/0 Ubuntu KiCad 10.0.9. |

### C. In-Progress WIP Branches Pushed to `origin` (4 Branches)

| Branch on `origin` | Head SHA | Base | Remaining Work Before PR |
|---|---|---|---|
| `t3/codex-w05-items-12-19-20-81-82-83-wip` | `da7aeb03` | `8cc2bb4b` | **Items 12, 19, 20, 81, 82, 83** (167 files). Stopped near the end when Codex quota was reached. Finish verifying the open-outline fixture against KiCad 10.0.9, rerun any failing seeds, run full CTest + Ubuntu KiCad 10.0.9 parity, and get an independent review. |
| `t3/codex-w06-rules-vars-physical-70` | `dcc3c1fb` | `8cc2bb4b` | **Items 56, 61, 69, 70, 71** (110 files). Stopped right at the final comparison step; all 263 rule properties and 5,000 KiCad rule files were already checked. Run final CTest, `tools/bench.py`, and fixed + regression seeds on Ubuntu KiCad 10.0.9, then get an independent review. |
| `t3/ag3-item20-v4` | `2fc5b62e` | `ba0ba88e` | Pre-Batch-7 v4 draft for item 20 (12 files). Cross-check against `t3/codex-w05-items-12-19-20-81-82-83-wip` to confirm every v4 edge case is preserved, then discard. |
| `t3/ag3-item82-v4` | `29f48954` | `d7682cc6` | Pre-Batch-7 v4 draft for item 82 (30 files). Cross-check against `t3/codex-w05-items-12-19-20-81-82-83-wip` to confirm every v4 edge case is preserved, then discard. |

---

## 3. Exact Resume Order on the New Machine

1. **Merge PR #59** (`26b9683d`) into `main`. It is already CI-audited and ready.
2. **Finish PR #58** (`8ca0e31e`):
   - Inspect every job log in the `pull_request` workflow, the same-commit `push` workflow (especially `fuzz`), and `parity-nightly`.
   - When all jobs pass cleanly, Lee merges PR #58 and closes `#29, #41, #43`.
3. **Land the Merge Train sequentially (one PR at a time, rebase each onto the newly merged `main`, audit both `pull_request` and `push` CI logs, Lee merges and closes superseded PRs):**
   1. **Batch 4** (`t3/batch4-on-batch3` + `t3/codex-w03-seeds-32-112-fix` + `--netlist` in `compared_coverage.py` + net-tie drawn-copper fixture) -> supersedes `#42`.
   2. **Batch 5** (`t3/batch5-on-batch4` + `t3/codex-w01-batch5-121-122` + `t3/codex-w03-seeds-32-112-fix`) -> supersedes `#34, #52`.
   3. **Batch 6** (`t3/batch6-on-batch5`, optionally folding `t3/codex-w12-ci-counters-exclusions-hygiene` hygiene pieces or landing W12 separately) -> supersedes `#40, #51, #45`.
   4. **Batch 7** (`t3/batch7-on-batch6`) -> supersedes `#49`. Re-verify Linux Callgrind budgets against unchanged `tools/perf_budget.json`.
   5. **Batch 8** (`t3/batch8-on-batch7`) -> supersedes `#39`.
4. **Land Completed Follow-on Branches (rebase onto merged Batch 8, review, CI audit, Lee merges):**
   1. **Step 7 (`t3/codex-w02-legacy-edge-arcs-54`):** Items 26, 27, 54.
   2. **W4 (`t3/codex-w04-item11-outline-fonts`):** Item 11.
   3. **W7 (`t3/codex-w07-fromto-length-skew`):** Items 64, 72–78.
   4. **W8 (`t3/codex-w08-item87-kicad11-reader`):** Item 87.
   5. **W9 (`t3/codex-w09-item102-creepage-surface`):** Item 102 (after W5 if combining with item 12 text, or independently).
   6. **W10 (`t3/codex-w10-item103-creepage-table`):** Item 103.
   7. **W11 (`t3/codex-w11-item44-incr-creepage`):** Item 44 -> supersedes `#54`.
   8. **W12 (`t3/codex-w12-ci-counters-exclusions-hygiene`):** `private_summary.py` counters, item 51 edit-bench CI, item 104 courtyard exclusions.
5. **Finish the Two WIP Branches:**
   1. **W6 (`t3/codex-w06-rules-vars-physical-70`):** Finish final parity/CTest run and review -> PR for items 56, 61, 69, 70, 71.
   2. **W5 (`t3/codex-w05-items-12-19-20-81-82-83-wip`):** Finish open-outline fixture + failing seed reruns + full parity/CTest + review -> PR for items 12, 19, 20, 81, 82, 83.
6. **Remaining Plan Items / External Gates:**
   - **Item 24 (Issue #22 audit):** All 59/59 seeds from Issue #22 are already present in `tools/parity_seeds.json` across `main` and all batch branches; `tools/parity_fuzz_ignore.json` stays unchanged (`994eebf1`). Scheduled `parity-nightly` passed on Dec 26 and Dec 27 (streak **2 of 3**). Keep item 24 in progress until a 3rd consecutive scheduled run passes.
   - **Items 4 and 5:** Reopened in PR #59 for missing idle / private-board measurements.
   - **Items 88–97:** Blocked on KiCad 11.0.0 release.

---

## 4. Key Findings and Settled Decisions

- **Batch 5 seed triage:** Out of 6 mismatches seen on `d1b274fe`, 4 courtyard cases (`69, 170, 174, 104003849`) are fixed by PR #58's per-outline triangulation + Kleene three-valued logic, and 2 creepage cases (`32, 112`) are fixed by `t3/codex-w03-seeds-32-112-fix` (KiCad includes disabled copper in net bounding boxes before layer creepage search). Twelve incomplete seeds (`41, 51, 71, 74, 76, 95, 114, 120, 127, 150, 159, 185`) remain intentionally fail-closed.
- **PR #58 `fuzz_board` fix (`8ca0e31e`):** `type_group(v.type)` previously returned a `std::string_view` into `v.type` for `"clearance"`, which became a dangling key in the net-tie `allowed` map when `std::erase_if(res.violations, ...)` shifted later violations into erased slots. Fixed in `src/drc.cpp` on PR #58; ensure Batches 4–8 inherit `8ca0e31e` when rebasing.
- **Settled design decisions:**
  - **Item 11 (outline fonts):** Optional `-DHD_OUTLINE_FONTS=ON` (FreeType/HarfBuzz/Fontconfig). Default `OFF` build links zero font libraries.
  - **Item 113 (physical creepage coverage):** Physical creepage fixture runs in `tools/compared_coverage.py`; KiCad comparison stays in `--creepage-kicad`.
  - **Long net-class regexes (>256 Unicode chars):** Bounded iterative `O(P+N)` matcher + fail-closed `exit 3`; no third-party regex library.
  - **IEC 60664-1 pollution degrees:** Opt-in (`0.25 / 1.0 / 1.5 mm`) with project width default.
- **Standing rules (`AGENTS.md`):**
  - **Do not merge, tag, or release.** Lee merges PRs and pushes release tags.
  - **KiCad 10.0.9 is the specification** (not `master`, not docs).
  - **Zero-tolerance parity:** `--max-missed 0 --max-extra 0 --max-severity-diff 0`, fail closed (`exit 3`, `complete: false`), thread/platform deterministic, >=90% C++/Python coverage, `tools/perf_budget.json` and `tools/parity_fuzz_ignore.json` unchanged.
  - **Always audit both `pull_request` and same-commit `push` CI logs.** The `mps-board` comparison step is report-only (`continue-on-error`), and private MPS board details must never be committed or published.
  - **Communication style:** ASD-STE100 Simplified Technical English; end final reports with `result:`, `needs input:`, or `failed:` on its own line.

---

## 5. Setup Checklist for the New Machine

```bash
# 1. Clone and fetch all pushed branches
git clone git@github.com:lfarrand/hyperdrc.git
cd hyperdrc
git fetch origin --prune

# 2. Configure ED25519 SSH signing (matching key SHA256:Jer5/it7XkSQIdl9XLYjx1DhpHCqTvyDqhZw3SaR+4c)
git config user.name "Lee Farrand"
git config user.email "lee@leefarrand.com"
git config gpg.format ssh
git config commit.gpgsign true

# 3. Verify build and tests (no KiCad required)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DHD_WERROR=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure

# 4. Install KiCad 10.0.9 for local parity checks (Ubuntu 24.04)
#    python3 kicad_cache.py get --version 10.0.9 --packages "kicad kicad-demos" --dest debs
#    sudo apt-get install ./debs/*.deb
#    Also keep a local checkout of KiCad tag 10.0.9 for source reference.
```

> [!TIP]
> When running parallel workers on the new machine, cap per-worker build parallelism (`--parallel 2` / `--jobs 2`) and stagger heavy Docker/KiCad runs to avoid CPU/OOM contention.
