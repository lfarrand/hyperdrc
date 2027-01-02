# Check a KiCad board before a commit and in CI

Keep the board, project and rule files together. Save the zone fills in KiCad.
HyperDRC reads the saved fills. See the [user guide](USER_GUIDE.md) for the limits of each check.

## Check each staged board

1. Install [pre-commit](https://pre-commit.com/), Python 3 and [HyperDRC](../README.md#build).
2. Put `python3` and `hyperdrc` on the Git user's `PATH`.
3. Add this entry to `.pre-commit-config.yaml` in the board repository.
   Replace `HYPERDRC_COMMIT` with the full commit ID of the HyperDRC version that you installed.
   Select a version that contains the [hook](../.pre-commit-hooks.yaml).

```yaml
repos:
  - repo: https://github.com/lfarrand/hyperdrc
    rev: HYPERDRC_COMMIT
    hooks:
      - id: hyperdrc
```

4. Install the hook. Then check all tracked boards once.

```sh
pre-commit install
pre-commit run hyperdrc --all-files
```

On each commit, the hook runs `hyperdrc --input` for each staged `.kicad_pcb` file.
It prints the file name before each check. It continues after a finding and returns the
first nonzero exit code. A change to a project or rule file alone does not select a board.
After such a change, run the command with `--all-files` again.

## Use three levels of checks

Lee's projects use these three levels with KiCad 10.0.9.

| When | Tool | Check |
|---|---|---|
| On each push | HyperDRC | Check the saved boards. Include creepage. |
| On each push | KiCad | Check a temporary copy without creepage constraints. Keep all other rules. |
| Each night | KiCad | Check the original project with all rules, including creepage. |

The first two checks give early results. Use the full KiCad check before release.
For the second check, remove only the creepage constraints from the copy of the rule file.
Keep other constraints in the same rule. See `without_creepage` in [bench.py](../tools/bench.py).
Run this command in each KiCad job with the applicable copy of the board.

```sh
kicad-cli pcb drc --refill-zones --all-track-errors --exit-code-violations --output drc.rpt hardware/board.kicad_pcb
```

## Upload SARIF with GitHub Actions

Enable code scanning for the board repository. Set the Actions variable `HYPERDRC_COMMIT`
to a reviewed HyperDRC commit ID that includes SARIF support. Save this workflow in
`.github/workflows/board.yml`. Change the relative board path to match your repository.
The example implements the first level. It keeps the check failure when it uploads findings.

```yaml
name: Board checks
on: [push, pull_request]
concurrency:
  group: board-checks-${{ github.event_name == 'pull_request' && github.event.pull_request.number || github.ref }}
  cancel-in-progress: ${{ github.event_name == 'pull_request' }}
permissions:
  contents: read
  security-events: write
  actions: read
jobs:
  drc:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v5
        with:
          persist-credentials: false
      - uses: actions/checkout@v5
        with:
          repository: lfarrand/hyperdrc
          ref: ${{ vars.HYPERDRC_COMMIT }}
          path: checker
          persist-credentials: false
      - name: Build HyperDRC
        run: |
          cmake -S checker -B build -DCMAKE_BUILD_TYPE=Release -DHD_BUILD_TESTS=OFF
          cmake --build build --parallel 4 --target hyperdrc
      - name: Check the board
        id: check
        run: |
          status=0
          build/hyperdrc --input hardware/board.kicad_pcb --format sarif --report "$RUNNER_TEMP/board.sarif" || status=$?
          if test -f "$RUNNER_TEMP/board.sarif"; then
            echo "report=ready" >> "$GITHUB_OUTPUT"
          fi
          exit "$status"
      - name: Upload the report
        if: ${{ !cancelled() && steps.check.outputs.report == 'ready' }}
        uses: github/codeql-action/upload-sarif@v4
        with:
          sarif_file: ${{ runner.temp }}/board.sarif
          category: hyperdrc-board
```

Use a separate file and category for each board. GitHub needs permission to write security events.
Check the job log if the repository restricts uploads from forks.

## Count only new findings

Make a baseline from a reviewed revision. Use the default HyperDRC JSON format.
Check that `complete` is true. Review each finding before you accept the file.

```sh
hyperdrc --input hardware/board.kicad_pcb --report baseline.json
```

Keep the approved file under version control. Use the same checks on the new revision.
For GitHub Actions, add `--baseline baseline.json` to the board check step.

```sh
hyperdrc --input hardware/board.kicad_pcb --baseline baseline.json --format sarif --report board.sarif
```

The type and item IDs identify a finding. A smaller gap on the same items can remain known.
The JSON report gives the new and known counts. SARIF sets `baselineState` to `new` or
`unchanged`. Only new findings count for the exit code. Keep the baseline separate from the output.
Both `--format kicad-json` and `--format kicad-report` reject `--baseline` with exit code 64.

## Compare two saved boards

Keep the ordinary DRC run as the CI gate. Use this second check to review an
edit. Save each board with its project and custom rules. Use a new output
directory for each comparison.

```sh
python3 tools/edit_diff.py before/board.kicad_pcb after/board.kicad_pcb --out review
```

For example, the first board has one clearance warning on tracks A and B.
An edit removes track B. The second board has one clearance warning on tracks
C and D elsewhere. Both counts are one. In `review/diff.json`, `disappeared`
is `[0]` for the first report and `added` is `[0]` for the second report.
If only the severity changes on A and B, `changed` gives the old and new
severity. The baseline can still count that finding as known.

Keep `before.json`, `after.json` and `diff.json` together. The comparison
can succeed when both DRC runs return 2. If the comparison fails, check
`errors` and `unpaired` before you use the results.
See [the field descriptions](USER_GUIDE.md#compare-two-saved-boards).

## Read the HyperDRC exit code

| Code | Meaning |
|---|---|
| 0 | The requested checks finished. No selected finding counts. |
| 1 | An input, output or processing error occurred. |
| 2 | There are findings that count. |
| 3 | No finding counts, but a check is incomplete. Read the notes with `-v`. |
| 5 | There are findings that count and you used `--exit-code-violations`. |
| 64 | The command line is incorrect. |

Fail the job on any nonzero code. A finding can take priority over an incomplete check.
Read `complete` in JSON or `executionSuccessful` in SARIF to check for both conditions.
By default, errors and warnings count. Use `--severity-error` to select only errors.
Use `--severity-exclusions` to count exclusions alone or `--severity-all` to count all three.
If HyperDRC cannot confirm an exclusion, the finding keeps its original severity.
Both KiCad formats send a warning to stderr in this case.

## Private board comparison

The `mps-board` job uses `tools/private_summary.py compare` for the pinned
and live boards. It checks each board without creepage. Both comparisons
must finish with complete reports for the command to return 0.
If a report is incomplete, the summary gives the exit code and the nonzero
counts of unchecked work, including text variables, text thickness, disallow
conditions, physical clearance and the outline. Both private summaries use
the same fixed labels. A comparison error or an invalid report gives a
fixed message. Do not copy board data or exception text into the summary.
The creepage step also writes its summary table to the job log so a failed
model can be identified from the downloaded log. Bash runs the pipeline
with `pipefail` so a successful `tee` cannot hide a failed check.
When the full report is incomplete, a fixed label can identify a silkscreen
or mask problem. A creepage-specific reason takes precedence. Neither case
counts as a complete run.

## Private defect table

Put `hyperdrc-defects.json` at the root of the private board repository.
Keep this file in that repository. The file is a JSON array. Use a separate
object for each defect. Give at least two clearance cases at different
positions and one track width case.

| Key | Value |
| --- | --- |
| `kind` | `clearance`, `track_width`, `open_connection` or `schematic_field` |
| `at` | `[x, y]` in mm, with up to six decimal places |
| `before`, `after` | Strings that specify one board edit. See below. |
| `kicad`, `hyperdrc` | Each object has a `type` and a `rule`. Omit `hyperdrc` for the two KiCad-only cases. |

Use these edits and finding types.

- For `clearance`, use an empty `before` and a complete `(via ...)` in
  `after`. Give the via a new UUID. Put it at `at`, near copper on a different net.
- For `track_width`, give the exact `(segment ...)` and a copy with a smaller
  width. Use the start of the track for `at`.
- For `open_connection`, remove a segment. Set `after` to the empty string.
  Expect `unconnected_items` near an item that remains.
- For `schematic_field`, change only the value in one complete footprint
  `(property ...)`. Expect `footprint_symbol_field_mismatch` at the footprint.
  The project must include the schematic.

For the first two cases, `type` is the same as `kind`. Both tools use KiCad
JSON. For `rule`, copy the finding description. Remove the final `; actual ...`
and keep the closing parenthesis. For example, use
`"Track width (board setup constraints min width 0.2000 mm)"`.
Each tool must add a matching finding within 1 mm. The check compares the
other additions and removals by type, rule, item positions and count. It counts
KiCad connectivity findings for the added via separately. Both tools use the
same copy without creepage constraints. Each command has a limit of 300 seconds.
