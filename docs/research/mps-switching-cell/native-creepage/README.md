# Experimental multicore native creepage

This is an **opt-in research prototype**, not a replacement for the repository's
checks or a fabrication gate. It partitions work inside KiCad **10.0.8**, using
independent native processes. It does not replace KiCad geometry with a raster
approximation. No workflow, existing checker, project rule, or CAD file is changed.

## Design

`patch_provider.py` accepts only the SHA-256-pinned pristine native creepage
provider. Without the prototype environment variables, the patched provider
executes the normal traversal. With them, net-pair ordinal modulo worker count
selects ownership. **Every layer of one net pair belongs to the same worker**,
preserving native cross-layer item-pair deduplication. Each process has its own
graph, rule engine and caches. All board geometry, nets and rules remain present;
the patch neither clips the board nor filters/reorders rules.

`run.py` snapshots the board, `.kicad_pro`, `.kicad_dru` and explicit configuration
directory, then creates private worker copies. It defaults to two processes and
two KiCad internal threads per process. The only configuration override is
`MaximumThreads` in each copied `10.0/kicad_advanced` file. All other advanced
settings, including slot behavior, are retained. The supplied config path is the
**parent of `10.0`**, as expected by `KICAD_CONFIG_HOME`.

Each worker executes the native CLI and writes a protocol receipt only after
processing its complete assignment. Missing receipts/reports, invalid identities,
inconsistent pair counts, native error-limit exhaustion, non-success exit codes,
timeouts, duplicate records or changed inputs cause **INCOMPLETE**, not PASS.
An ordinary unpatched KiCad executable cannot supply receipts and is rejected.
Output directories must be new, preventing stale evidence from being reused.

Native JSON reports and stdout/stderr are retained per worker. The combined
`creepage.json` includes only creepage records, sorted by their complete native
content. Sorting fixes output order, not native equal-distance witness selection
(see the qualification limits below). It is deliberately not a full DRC report.
Other native providers run in each process but their findings are not aggregated;
the existing normal native checks remain responsible for those results.

## Building and validating

The tested development path is Linux/WSL with a C++ compiler, CMake, Ninja and the
normal KiCad development dependencies. Windows native compilation is unqualified.
Use a separate source/build directory; do not modify an installed KiCad or a
running executable. The pin is tag `10.0.8`, commit
`e432beac2668303194ba2040274f9e5efe773fc0` in the
[KiCad source mirror](https://github.com/KiCad/kicad-source-mirror/tree/10.0.8).

1. Clone the pinned source and configure a Release build with
   `KICAD_SCRIPTING_WXPYTHON=OFF`, `KICAD_IPC_API=ON`,
   `KICAD_BUILD_QA_TESTS=OFF`, `KICAD_SPICE=OFF`, `KICAD_USE_EGL=OFF`.
2. Build targets `kicad-cli` and `pcbnew_kiface` with bounded parallelism.
3. Preserve a stock runtime containing the CLI, native PCB module and its build
   libraries before applying any patch. Avoid symlinks to the module being rebuilt.
   `python3 snapshot_runtime.py BUILD STOCK` performs this on Linux (requires
   `patchelf`) and records hashes before and after adjusting runtime library paths.
4. Apply `python3 patch_provider.py /absolute/path/to/source`, rebuild those
   targets, and preserve a separate prototype runtime.
   Use `python3 snapshot_runtime.py BUILD PROTOTYPE` after the rebuild.
5. Run only the new targeted tests:

```sh
python3 test_targeted.py \
  --stock /absolute/stock/kicad-cli \
  --prototype /absolute/prototype/kicad-cli \
  --output /absolute/new-test-evidence-directory
```

The suite generates tiny synthetic boards and compares complete native creepage
records at one, two and three workers against **unmodified** stock KiCad. It checks
intended pass/fail outcomes so agreement on empty or ineffective fixtures is not
accepted. It also checks rejection of an unpatched worker and malformed receipts.
It does not invoke Claude's suites or the production board.

Twelve cases require exact native-record matches. A separate overlapping
via/track fixture has analytically equal 1 mm paths: repeated stock runs were
observed to choose different track/via UUIDs. That case checks each complete record
against explicitly enumerated valid witnesses on each face, retains the raw
reports, and explicitly does **not** claim exact UUID parity. It is not normalized
away in the runner's output. The seven-worker clear-board case exercises an empty
assignment; crash and timeout test doubles exercise incomplete-result handling.

For an explicitly authorized experimental board run:

```sh
python3 run.py /absolute/project/board.kicad_pcb \
  --cli /absolute/prototype/kicad-cli \
  --config /absolute/kicad-config-root \
  --output /absolute/new-evidence-directory \
  --workers 2 --threads-per-worker 2 --timeout 600
```

The exit code is 0 for a completed creepage-only result without findings, 5 for
completed findings, and nonzero for errors. Always check the explicit COMPLETE
status and provenance; 0 is not a full-board qualification. A timeout kills only
the subprocess launched by that worker. The wrapper never finds or stops existing
KiCad processes and does not refill or save source boards.

## Qualification limits

- Process startup, duplicate base-graph construction and ordinary DRC work may
  dominate small boards. Multicore execution is implemented; speedup on the MPS
  board is not established. No production-board benchmark is launched here while
  the original native DRC is running.
- The prototype assumes independence between native net pairs after graph cleanup.
  Targeted differential tests exercise this assumption; they do not prove it for
  every KiCad board, rule expression or tie case. It retains stock algorithm bugs.
- Stock KiCad itself can select different equal-distance witnesses on repeated
  runs. The prototype does not fix that nondeterminism. Wider qualification must
  define acceptable witness equivalence, especially where tied endpoints could
  resolve different conditional rules. The tie fixture here uses one uniform rule
  and is not proof of safety for conflicting conditional rules on tied paths.
- Receipts deliberately reject runs without a nonempty pair universe or a positive
  effective creepage constraint. Disabled/ignored native creepage is not a pass.
- Configuration and board/rule snapshots are recorded. External libraries used by
  unrelated native checks are not snapshotted; this is a creepage-only experiment.
- Error-limit truncation cannot be accepted. Full result parity includes rule,
  severity, description (including native distance), item UUIDs and positions, but
  KiCad JSON does not expose the entire internal path graph. Internal path equality
  is therefore not established by these comparisons.
- Keep all existing checks and cadence. Any future reduction in native cadence
  requires broader qualification; fabrication still needs an unmodified native
  pass for the exact released board, fill, rules and settings.

See `VALIDATION.md` for the actual observed results, binaries and limitations.
