# Prototype validation — 16 November 2026

**Result: the new targeted suite passed (8 test methods, 115.574 seconds).**
This is evidence for an opt-in prototype, not production-board qualification or
permission to reduce native DRC cadence. Existing checks remain unchanged.

## Reference and build

- Unmodified stock KiCad **10.0.8**, source commit
  `e432beac2668303194ba2040274f9e5efe773fc0`, built in Ubuntu 24.04 under WSL.
- Stock source was checked clean before preserving its runtime. The prototype
  then changed only `pcbnew/drc/drc_test_provider_creepage.cpp`; rebuilding also
  updated native build-version metadata to `10.0.8-dirty`.
- Stock and prototype have independent copies of the executable, PCB module,
  shared build libraries and schema resources. Their hashes are in
  [validation.json](validation.json). The CLI reports base version `10.0.8` for both.
- Release build; `KICAD_SCRIPTING_WXPYTHON=OFF`, `KICAD_IPC_API=ON`,
  `KICAD_BUILD_QA_TESTS=OFF`, `KICAD_SPICE=OFF`, `KICAD_USE_EGL=OFF`.
  No upstream KiCad QA suite was run. IPC must remain enabled: disabling it hit
  an upstream compile error in plugin settings, so the stock source was not edited
  to work around that build configuration.

Run from this directory after building/snapshotting the two runtimes as described
in [README.md](README.md):

```sh
python3 test_targeted.py \
  --stock /home/lee/codex-creepage-prototype/stock/kicad-cli \
  --prototype /home/lee/codex-creepage-prototype/prototype/kicad-cli \
  --output /home/lee/codex-creepage-prototype/targeted-results-2
```

The output directory must not already exist. The runner uses copied inputs,
two internal KiCad threads per worker, and per-worker timeouts.

## Differential coverage

All 12 cases matched **complete** native creepage records against stock at one,
two and three workers (36 comparisons). The clear case additionally matched with
seven workers, including an empty assignment (37 comparisons total).

| Fixture | Stock creepage findings |
|---|---:|
| 1 mm short gap | 1 |
| Clear gap | 0 |
| Just below 2 mm threshold | 1 |
| Just above 2 mm threshold | 0 |
| Conditional net-pair override | 1 |
| Rule-area override | 1 |
| Later-rule exemption | 0 |
| Both copper faces | 2 |
| Slot detour | 0 |
| Arc present | 1 |
| Via as unique conductor, NPTH present | 2 |
| Saved filled zone present | 1 |

Comparisons retain descriptions (including rule and measured distance), severity,
item UUIDs and coordinates. Each fixture asserts its intended stock pass/fail
outcome. Presence of an arc, NPTH or zone is not exhaustive qualification of that
feature's geometry. The production MPS board was not used as a benchmark.

Failure coverage rejects missing/wrong/partial receipts, missing native violation
arrays, unpatched executables, unexpected source code, worker crashes and worker
timeouts. Source board/project/rule hashes stayed unchanged. Stock KiCad creates
preferences sidecars beside synthetic fixtures; these are not CAD input changes.

## Native equal-distance witness ambiguity

An overlapping via/track fixture initially failed strict UUID comparison. Four
additional runs of **unmodified stock** on that unchanged fixture produced three
different witness sets, all reporting a 1 mm gap on both faces. Thus strict record
identity is not stable even between stock runs for this geometry.

The ambiguity was retained as a separate test, not removed from the evidence or
silently normalized by the runner. It enumerates the analytically valid, complete
records for the equal-distance track/via witnesses and checks exactly one finding
on each face. Three stock runs and prototype runs at one/two/three workers passed
those checks. In the final run stock produced three distinct witness sets.

**Exact UUID equivalence is not claimed for ties.** This uniform-rule example does
not resolve the more difficult case where equal-distance endpoints select
different conditional rules. That remains a qualification blocker for replacing
the stock gate or changing its cadence. Native JSON also does not expose the full
internal path graph.

## Indicative timing, not a production benchmark

Median single-observation wall times across the 12 strict fixtures:

| Run | Seconds |
|---|---:|
| Stock native CLI | 2.196 |
| Prototype, one worker | 2.345 |
| Prototype, two workers | 1.323 |
| Prototype, three workers | 2.152 |

Prototype timings include snapshot/version/startup overhead; stock timings measure
the CLI invocation. Two workers were faster on these small fixtures, but more
workers were not monotonically better. These are not controlled repeated
benchmarks, and no MPS speedup or peak-memory bound is established.

## Preserved evidence and scope

Machine-readable summary and binary hashes are committed in `validation.json`.
Raw reports, receipts, fixture snapshots and logs are retained locally under:

`C:/Users/lee/.codex/visualizations/2026/11/15/01a1e0a9-7ae5-7313-b807-f24206c29d7f/creepage-acceleration/validated-run/`

The initial failed harness log and stock tie investigation are retained in its
parent directory. The initial preferences-file assertion was corrected to compare
the actual board/project/rule inputs; the ambiguous via case was separated from
the unique-via exact comparison. The final suite then passed.

Claude's other tests were not rerun. The pre-existing full native MPS DRC process
was left running, and no source CAD, project rule, existing test, CI workflow or
release cadence was changed.
