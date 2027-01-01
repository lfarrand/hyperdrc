# HyperDRC

**High-performance design rule checking for KiCad.**

A fast, multithreaded design rule checker for KiCad boards, for iterating on complex PCBs
without waiting for a full DRC each time. The binary is `hyperdrc`. It reads the
`.kicad_pcb` file and the rules in its `.kicad_pro` directly, follows KiCad's own DRC
semantics, and reports violations with KiCad's names in a JSON report. A KiCad action plugin
runs it on the open board in one click.

[Illustrated user guide](docs/USER_GUIDE.md) · [Offline PDF](docs/HyperDRC-User-Guide.pdf)

**Status: in development (after v0.1).** It checks the copper of tracks, arcs, vias, pads,
graphics and zone fills against each other, the board outline and rule areas: copper clearance (net
classes, diff pair gaps, tuning profiles, pad and footprint overrides, net ties), shorts,
crossing tracks, hole clearance, hole to hole, co-located holes, copper to edge, track width,
via diameter, drill size (vias and pads), annular ring (vias and pads), copper slivers
(`copper_sliver`), zones of one net and one priority that overlap or touch on each shared
enabled layer (`zones_intersect`), narrow copper connections (`connection_width`), dangling tracks and
vias, missing connections, isolated copper, starved thermal reliefs, pad definitions
and net-tie copper (`padstack`, `padstack_invalid`, `through_hole_pad_without_hole`),
footprint definitions (`footprint`, `footprint_type_mismatch`), board outline validity
(`invalid_outline`), text on Edge.Cuts, disabled layers, schematic parity from a netlist
(`--netlist`, all seven KiCad types), assertions (`assertion_failure`), keepouts
(`items_not_allowed`), track angles, track segment lengths, net and path lengths
(`length_out_of_range`), group and differential-pair skew (`skew_out_of_range`), via counts
(`too_many_vias`), differential pair gaps (`diff_pair_gap_out_of_range`), differential pair
uncoupled lengths (`diff_pair_uncoupled_length_too_long`), missing tuning profiles
(`missing_tuning_profile`), custom rules (`.kicad_dru`, including `fromTo()`, groups, sheets,
area and courtyard conditions, footprint fields and component classes), courtyard overlaps,
malformed and missing courtyards, holes inside courtyards, tracks on machined layers and
track ends off a via centre (when enabled), and creepage
(exact shortest paths over the board's surface: the physical one by default, KiCad's with
`--creepage-kicad`). It also reports each item on a copper layer that the board does not use
(`item_on_disabled_layer`), text and graphics included. Assertions still check copper
drawings on disabled layers when that finding is ignored. Like KiCad, it
first gives tracks, vias and board graphics the net of the pads they touch. It determines where vias and pads
have copper. For a net with separate copper clusters, it reports one missing
connection for each link needed to join the clusters. Board graphics connect
tracks, vias, pads and zone fills on the same copper layer.
A `fromTo()` rule can select different paths in KiCad. When the order of
connected items can change an evaluated call, or the search limit prevents
a decision, HyperDRC marks the check incomplete and returns 3. It keeps
the findings from graph order. When two tracks near a pour can query the same area
with `intersectsArea()` and `intersectsKeepout()` and a different track
order changes a reported finding, HyperDRC reports board order and marks
the check incomplete. See `docs/USER_GUIDE.md` for these limits.
For each stored zone fill, HyperDRC looks for a path to
a pad and counts thermal spokes. It marks the check incomplete if a custom pad
needs a polygon union that it cannot calculate.

The reader accepts KiCad 11.0.0-rc1 boards. It reports unsupported features such
as net chains, stacked microvias, via stitching, guard zones, copper thieving
and custom properties. Such a check is incomplete. KiCad 10.0.9 remains the
reference for DRC results. See [the field list](docs/ARCHITECTURE.md#kicad-11-board-fields).

HyperDRC checks the copper strokes of board and footprint text. On disabled
copper layers, the edge check includes turned stroke text boxes. HyperDRC checks silkscreen
overlap, clearance to the board edge and clipping by mask openings. It also checks
for solder mask bridges between different nets. Custom rules can set the silk
clearance and mask expansion or allow a bridge.

HyperDRC checks text height, stroke thickness and mirroring. Project limits apply to
silkscreen text. Custom rules can specify limits on other layers. For outline fonts,
the default build checks the saved glyphs of board text boxes when it can verify the
text and angle. Build with `-DHD_OUTLINE_FONTS=ON` (FreeType, HarfBuzz and Fontconfig)
to render outline glyphs from exact font files (`--font`, `--font-file`, `--font-dir`)
or system Fontconfig (`--fontconfig`). A positive minimum with unresolved glyphs makes
the check incomplete. HyperDRC never loads system fonts unless you pass `--fontconfig`.

HyperDRC reports unresolved text variables and messages from `${DRC_WARNING ...}`
and `${DRC_ERROR ...}`. A custom rule can prohibit text and graphics on selected
layers. Physical rules check the gap between items, including items on the same
net. They give `clearance` and `hole_clearance` findings. If a rule needs geometry
that HyperDRC cannot read, the report shows that the check is incomplete.

CI uses KiCad 10.0.9. See [the comparison results](docs/BENCHMARKS.md).
The comparison used Ubuntu reports for five zone keepout boards. The
[macOS package](docs/BENCHMARKS.md#zone-queries-and-selection) gives different results.
The default comparison omits outline font thickness findings on `tinytapeout-demo`
when it cannot verify the glyphs. The number depends on the fonts that KiCad selects.

On `vme-wren`, KiCad reported 34 or 35 length findings on the same file.
HyperDRC selects a 31.904442 mm path for `/DDR4-PS.DM1`. When KiCad selects a
path that measures 32.0021 mm at its display precision, HyperDRC misses one
finding against the 32 mm limit. This still fails the [strict comparison](docs/BENCHMARKS.md#path-selection-on-vme-wren).

At a clearance limit, HyperDRC uses KiCad's integer tests for turned pads and zone fills.
For round drills it checks co-location first. It then rounds the centre distance to
whole nm and subtracts each truncated radius. In KiCad's creepage model it rounds
the distance between circle centres and keeps the fractional gap between track ends.
HyperDRC checks three-point circles, pre-KiCad-6 `Edge.Cuts` arcs, and the chords that
KiCad uses for large arcs, outline polygons and Bezier curves. For a single circular
board outline, HyperDRC checks the radius and coordinate bounds. Outlines that
need intersection tests beyond 0.5 m are marked incomplete. HyperDRC checks
rounded rectangles on Edge.Cuts.
A fill or a footprint angle other than a multiple of 90 degrees makes this check incomplete.
The annular width check marks a report incomplete if it cannot combine the outlines
of pads with the same number.

HyperDRC reads backdrills, counterbores and countersinks on vias and pads. It uses the bore
shape to test track ends on each layer the bore reaches. A zone cannot connect
to a pad or via on that layer. KiCad can miss copper that remains around a
narrow bore. HyperDRC marks the check incomplete if other copper is too close.

CI checks the demo boards, the test boards, 200 fixed seeds and all previous failed seeds in
[the regression list](tools/parity_seeds.json). A missed or extra
finding fails the comparison. CI reports the results for the private MPS Switching Cell
board separately. The job publishes only fixed labels and summary numbers.
The comparison reports how many copper graphics the reader skipped on each
snapshot, even when other items make the check incomplete.
Each creepage model has its own row. If a run fails, times out or is incomplete, the
row gives its status instead of a finding count. For the pinned snapshot,
each model must show at least one applied rule, net pair and creepage search
before CI reports a count. Both the CI job and
[`creepage_summary.py`](tools/creepage_summary.py) reject missing or invalid
reports and measurements. The summary counts active findings, including those
with an unconfirmed exclusion. A complete check with only confirmed exclusions
has zero active findings. These results do not affect the comparison gate.

If the live board project has the defect table described in `docs/CI.md`,
a separate step checks each defect on a temporary copy. The step fails if a tool
misses a defect or if other changes differ. The job reports only counts.

The [original speed measurements](docs/BENCHMARKS.md) used KiCad 10.0.8 before the connection width check. On the same machine,
HyperDRC was 25 to 170 times faster than `kicad-cli pcb drc`. The 85 MB Jetson board took
0.66 s in HyperDRC and 48 s in KiCad. The 70 MB vme-wren board took 0.80 s and 114 s.

Silkscreen checks include the cutouts of axis-aligned stroke-font knockout labels.
Use KiCad for knockout text on enabled copper, unsupported layouts and outline text without
usable glyphs. Area conditions on mask rules and unsupported mask pad geometry
make the check incomplete.
Both creepage models use board copper graphics. The physical model also uses
footprint drawings and stroke text. Unread copper makes the check incomplete.
The copper sliver check joins all copper on each layer using KiCad 10.0.9's default
limits of 20 degrees and 80 µm. It includes rounded rectangles and treats hatched graphics as
solid. Unread copper makes that layer incomplete.
Use HyperDRC after each edit and KiCad's DRC for the final check. See the
[roadmap](docs/ROADMAP.md) for the next steps.

The physical creepage model uses the minimum groove width from the project.
Use `--creepage-groove-um N` to set it in micrometres for one run. Alternatively,
use `--pollution-degree 1`, `2` or `3` for 0.25 mm, 1.0 mm or 1.5 mm.
For KiCad's model, use `--creepage-kicad` with the default KiCad settings.
Use `--creepage-kicad-groove` when KiCad has `EnableCreepageSlot=1`.
See the [user guide](docs/USER_GUIDE.md) for the width limits and the V-groove rule.

For checks before a commit, use `.pre-commit-hooks.yaml` in the repository.
See `docs/CI.md` for setup instructions and a GitHub Actions example.

## Build

Needs CMake 3.20+ and a C++20 compiler (GCC 11+, Clang 14+, MSVC 2022). Tests use Catch2,
fetched automatically if it isn't installed. The source tree includes Clipper2 2.0.1
from KiCad 10.0.9 with [changes to the edge sort and containment tests](docs/research/polygon-union/README.md#edge-order).
The build needs no separate installation of Clipper2.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

The binary is `build/hyperdrc` (`build\Release\hyperdrc.exe` with Visual Studio). Pass
`-DHD_LTO=ON` to enable link-time optimisation (off by default; see
[docs/BENCHMARKS.md](docs/BENCHMARKS.md)).

The default build (`-DHD_OUTLINE_FONTS=OFF`) has no font library dependencies. Pass
`-DHD_OUTLINE_FONTS=ON` to enable optional outline font rendering with FreeType,
HarfBuzz and Fontconfig.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DHD_OUTLINE_FONTS=ON
cmake --build build --config Release --parallel
```

## Use

```bash
hyperdrc --input board.kicad_pcb                       # summary on stdout
hyperdrc --input board.kicad_pcb --report drc.json     # plus the JSON report
hyperdrc --input - --project board.kicad_pro --rules board.kicad_dru < board.kicad_pcb   # from standard input
hyperdrc --input board.kicad_pcb --report drc.sarif --format sarif   # a SARIF report
hyperdrc --input board.kicad_pcb --baseline drc.json   # only the findings that are new since then

# with schematic parity checks
kicad-cli sch export netlist -o board.net board.kicad_sch
hyperdrc --input board.kicad_pcb --netlist board.net
```

A known warning can become an error. To see severity changes, new findings and
findings that disappeared, run this command from the source directory. Use a new
output directory. Keep the ordinary DRC check in CI. A successful comparison
only tells you that the two reports are comparable.

```bash
python3 tools/edit_diff.py before/board.kicad_pcb after/board.kicad_pcb --out review
```

The rules come from `board.kicad_pro` next to the board, as in KiCad: the board-wide
constraints, net classes (explicit assignments and patterns, KiCad 6 to 10 formats, with
KiCad 9's multiple classes per net and priorities), diff pair gaps, and rule severities
(`ignore` drops a type, `warning` labels it); and the custom rules in `board.kicad_dru`.
Conditions can use item properties such as `A.Pin_Type`, `A.Layer_Top` and `A.Start_X`.
The [property list](tools/kicad_properties.json) gives the status for each class and name.
Any option overrides the project. The table gives the defaults for `--no-project`.
When a board has no project file and you omit `--no-project`, HyperDRC uses KiCad's
[board setup defaults](docs/USER_GUIDE.md), including the minimum sizes.

A finding that you excluded in KiCad stays in the default JSON report,
marked `excluded` with your comment, and counts only if you select exclusions
([user guide](docs/USER_GUIDE.md), section 4a).
With `--input -`, HyperDRC reads the board from standard input. It then finds no file by name:

- `--project FILE` or `--no-project` is necessary. Without one of them, the exit code is 64.
- Custom rules come only from `--rules FILE`. Without it, no custom rule is applied, and
  `custom_rules` in the report is `null`.
- `source` in the report is `-`. With the same project and rules, the other contents are the same
  as for the board in a file.

| Option | Default | Meaning |
|---|---|---|
| `--input FILE` | | The board (`.kicad_pcb`). Never modified. `-` = standard input (for a file with the name `-`, use `./-`). |
| `--report FILE` | | Report (`-` = stdout). Written to an exclusive temporary file next to `FILE` and renamed into place. May not name the board, its adjacent project or rules, any input font, or files given with `--project`, `--rules`, `--netlist` or `--baseline`. |
| `--format FORMAT` | `json` | Select `json`, `sarif` (SARIF 2.1.0), `kicad-json` or `kicad-report` (KiCad text). Use with `--report`. See [the user guide](docs/USER_GUIDE.md), sections 6 to 6b. |
| `--netlist FILE` | | Schematic netlist from `kicad-cli sch export netlist`. Checks footprints, fields and pad nets against it. Never modified. |
| `--baseline FILE` | | Compare with a previous HyperDRC JSON report. Only new findings count. JSON gives the new and known counts. SARIF marks each result as `new` or `unchanged`. Both KiCad formats reject this option (exit 64). |
| `--project FILE` | `<board>.kicad_pro` | Read the rules from FILE. |
| `--no-project` | | Ignore the project: built-in defaults plus the options below. |
| `--rules FILE` | `<board>.kicad_dru` | Read the custom rules from FILE. |
| `--no-custom-rules` | | Ignore `<board>.kicad_dru`. |
| `--clearance-um N` | 200 | Default net class clearance. |
| `--min-clearance-um N` | 0 | Board-wide floor under every clearance. |
| `--netclass NAME=N` | | Clearance of net class NAME (`Default` sets the Default class). Repeatable. |
| `--net-class NET=NAME` | | Assign net NET to class NAME. Repeatable. |
| `--netclass-pattern PAT=NAME` | | Nets matching PAT (whole-name wildcard with `*` and `?`, or a regular expression; case-sensitive, like KiCad) are in class NAME. Repeatable. See [limits on long patterns](docs/USER_GUIDE.md). |
| `--min-connection-um N` | 0 (off) | Minimum width of a copper connection. A custom `connection_width` rule can override this value. |
| `--min-track-width-um N` | 0 (off) | Minimum track width. |
| `--min-via-diameter-um N` | 0 (off) | Minimum via diameter. |
| `--min-drill-um N` | 0 (off) | Minimum via drill (KiCad's minimum through hole). |
| `--min-annular-um N` | 0 (off) | Minimum via annular ring. |
| `--hole-to-hole-um N` | 250 | Drill to drill, any nets (0 = off, co-located holes included, unless a custom rule sets one: KiCad skips the test). |
| `--hole-clearance-um N` | 250 | Drill to other-net copper (0 = only holes cutting copper). |
| `--edge-clearance-um N` | 500 | Copper to `Edge.Cuts` and `Margin` (0 checks contact). |
| `--epsilon-um N` | 0.5 | Distance rules are relaxed by this much (KiCad's `DRCEpsilon`). |
| `--all-track-errors` | | A pair with a copper finding also gets its hole clearance finding (as `kicad-cli pcb drc --all-track-errors`). |
| `--keep-nets` | | Keep every track's and via's net as in the file (KiCad gives them the net of the pads they touch first). |
| `--creepage-table FILE` | | Write a [CSV table](docs/USER_GUIDE.md#5a-creepage) for design review (`-` for stdout). Both outputs use LF. Each row gives the required distance, measured distance and margin for one rule and net pair. If no path is in range, the row gives lower bounds. Use a separate output from `--report`. |
| `--only TYPES` | all types | Check only these finding types (a list with commas). Repeatable. The reader skips the items that no selected check uses. `--help` lists the types. |
| `--skip TYPES` | | Check all types (or those of `--only`) except these. Repeatable. |
| `--font FACE=FILE` | | Map outline font `FACE` to exact font `FILE` (repeatable, requires `-DHD_OUTLINE_FONTS=ON`). |
| `--font-file FILE` | | Add exact outline font `FILE` without system fonts (repeatable, requires `-DHD_OUTLINE_FONTS=ON`). |
| `--font-dir DIR` | | Add outline font files from `DIR` without system fonts (repeatable, requires `-DHD_OUTLINE_FONTS=ON`). |
| `--fontconfig` | | Resolve outline fonts with system Fontconfig as KiCad 10.0.9 does (needs `-DHD_OUTLINE_FONTS=ON`). |
| `--threads N` | all cores | Threads for reading and checking (reading uses 8 at most by default, and one for a file below 4 MiB). The output is identical for any N. |
| `--max-print N` | 20 | Violations listed on stdout (0 = none). |
| `--max-per-type N` | no limit | List only the first N findings of each type, in the report and on stdout (0 = none, only their number). The report gives the number removed for each type (`removed`). `counts` and the exit code still cover all the findings. |
| `--severity-error`, `--severity-warning`, `--severity-exclusions`, `--severity-all` | Errors and warnings count. KiCad formats omit exclusions. | Report only the findings of these severities, as `kicad-cli pcb drc`. You can combine the options. The report, stdout and the exit code then cover only the severities that you select. `--severity-exclusions` selects the excluded findings, which then count as violations. |
| `--exit-code-violations` | | Exit code 5 (not 2) when there are violations, as `kicad-cli pcb drc`. |
| `-q`, `-v` | | Quiet (no summary); verbose (notes, and the time of each stage, on stderr). |
| `--timing` | | Add the time of each stage to the HyperDRC JSON report only (`timing`, in seconds). It describes the run, so it differs from run to run. |

Exit codes: `0` no violations, `2` violations found, `3` no violations but incomplete checks
(a custom rule HyperDRC can't apply or can't fully check, a zone KiCad hasn't filled, an
outline, pad or net tie it can't check fully, a scaled footprint whose pads are not read,
a footprint whose nets can't be compared with the netlist, or an omitted check),
`1` error (nothing written), `64` bad command line. Exclusions count only with `--severity-exclusions` or `--severity-all`. With
`--baseline`, only new violations count. With `--exit-code-violations`, the exit code for violations is `5`, not `2`. The other exit codes do
not change, so `3` still tells you that the check is not complete (`kicad-cli` uses `3` for a
board that it cannot read). An ambiguous `fromTo()` call always gives `3`, even
with findings. The JSON report includes `"ambiguous_paths": true` in this case.

### In KiCad: the action plugin

Copy (or symlink) `kicad_plugin/hyperdrc` into KiCad's scripting plugins folder and put the
`hyperdrc` binary in the plugin's `bin/` folder (or on the PATH, or set `HYPERDRC` to its
path). In the PCB editor, use **Tools > External Plugins > HyperDRC** or its toolbar button.
It checks a temporary copy of the board as it is in the editor (unsaved edits included)
with the project settings and the saved `.kicad_dru` rules. It lists the findings. The release zips package the plugin with
the binary inside.

## Compare with KiCad's DRC

```bash
python3 tools/bench.py --hyperdrc build/hyperdrc --demos --json bench.json
```

Runs hyperdrc and `kicad-cli pcb drc` on the same boards and reports both times and, for the
violation types and items hyperdrc covers, which findings both report, which KiCad reports
but hyperdrc misses, and which hyperdrc reports alone. The `kicad-compare` CI job runs it
with KiCad 10 on the bundled demos and the boards in `tests/kicad`, and fails on a missed
finding, an extra finding or a severity difference (`--max-missed 0 --max-extra 0 --max-severity-diff 0`).
On Linux and macOS the table also shows the peak resident memory of each HyperDRC
process in MB. The JSON field `hyperdrc_peak_rss_bytes` gives the value in bytes.
If the value is unavailable, the table shows a dash and the JSON value is `null`.
Use `--max-peak-rss-mb N` to fail the comparison if a peak exceeds N million bytes or
if a measurement is unavailable.

If KiCad reaches both 499 clearances and 199 hole clearances, it skips the copper
graphic check. The comparison counts additional shorts between a graphic and a pad
or another graphic as beyond KiCad's limit. KiCad checks graphics against tracks,
arcs and vias earlier, so the comparison still checks those pairs.

The comparison checks exclusions and their comments. It lists unconfirmed exclusions separately.
KiCad's JSON report gives only the layer and severity of a copper sliver. The comparison
checks the number of slivers of each severity on each layer. HyperDRC also gives the tip
position in mm and the angle in degrees.

The comparison uses KiCad's creepage model. For a positive project groove width,
it selects `--creepage-kicad-groove` and sets `EnableCreepageSlot=1` in a temporary
KiCad configuration. Otherwise it selects `--creepage-kicad`. Equal paths can give
different witness items between runs. The comparison uses the rule, the displayed
net pair and the distance. Distances can differ by up to 1 µm, even when one is zero.
`--no-creepage` runs both checkers on
a copy of the board whose custom rules have their creepage constraints taken out, for boards
where KiCad's creepage check runs out of memory; any creepage findings of hyperdrc's are then
counted apart, not compared. Outline findings (`invalid_outline`, `text_on_edge_cuts`) are
compared with their positions through KiCad exclusions in a copy of the project. For a missing
outline, KiCad reports the board origin, so `check_kicad.py --clusters` checks the marker
against the centre of KiCad's board bounding box, including displayed text.
For a board with a schematic,
`bench.py` exports the netlist, passes `--schematic-parity` to KiCad and
`--netlist` to hyperdrc, and compares those findings by type, items and message. Reports are deleted
before each run, so a failed checker can never leave an old report standing in. The same job
fails when the installed KiCad is not the release `tests/kicad/expect.json` holds the answers
of (`tools/kicad_version.py`), and when the boards in `tests/kicad` are not exactly what
`make_boards.py` writes. Releases are built only from a commit `ci` passed
(`tools/release_gate.py`).

`tools/parity_fuzz.py` adds randomised parity: it generates small boards from a seed (2 to 6
layers, tracks, arcs both ways, every via type, every pad shape at any rotation, filled pours,
board and footprint text, rule areas, net classes and custom rules), with geometry placed at
the rules' thresholds, and
compares both checkers' findings the same way. KiCad fills the pours and saves the board first.
The fuzzer uses one KiCad worker for this step because concurrent updates to the component
class cache can crash KiCad 10.0.9. Both checkers then read the saved file.
`kicad-compare` runs 200 fixed seeds and then the seeds in
`tools/parity_seeds.json`. It fails if a check is incomplete or a finding or its severity differs. If KiCad gives different
answers for the same file, one must match the original HyperDRC report. The
`parity-nightly` workflow runs 5,000 new seeds a night and opens (or
updates) one issue when they differ, with the failing boards shrunk to the few items that
still differ in its artifact. The issue comments include each failed seed and its UTC date.
Confirm the cause before you add a seed to the list.

`tools/old_formats.py` checks the reader on older files. It gets KiCad's demo boards of KiCad 6, 7, 8
and 9 from KiCad's repository, and `kicad-cli pcb upgrade` writes a copy of each in the format of
KiCad 10. HyperDRC must give the same findings for the old board and for the copy, with the board's
own rules and with strict rules that give many findings. `kicad-compare` runs it and fails on a
difference. The microwave demo uses the KiCad 5 format (20171130). The comparison ignores new
IDs that KiCad assigns to text, pads and graphics in this format. A graphic without a net or an ID
can touch copper. The order of the new IDs determines whether KiCad reports a short or a
clearance violation. The comparison accepts this change only at zero distance. The severity,
layer, required clearance and number of findings must still agree.

`tools/corpus.py` compares two sets of saved boards with KiCad. The first set has 37
open hardware boards in KiCad 6 to 10 formats (`tools/corpus.json`). The second has five
KiCad 10.0.9 regression boards (`tools/kicad_qa.json`). The runner downloads each board
from a fixed commit. The `corpus-weekly` workflow runs each week and on pull requests
that change a manifest or the runner. A full weekly run reports failures from both
sets in one issue. See the [comparison instructions](docs/USER_GUIDE.md#weekly-board-comparisons).

`tools/platform_reports.py` makes sure that the report is the same on each platform. Each build job
in CI writes the reports of the boards in `tests/kicad` and of 200 generated boards. The
`platform-reports` job compares them byte for byte for Linux x86-64, Windows x86-64 and macOS
arm64, without the fields `seconds` and `threads`. This needs no KiCad.

`tools/metamorphic.py` needs no KiCad. It moves, turns and mirrors those generated boards, changes
the sequence of their items and cuts a track into two, and fails when the findings change.
`ctest` runs it on 200 seeds.

Every KiCad finding outside that scope goes into a ledger, printed as the table "What KiCad
finds that HyperDRC doesn't check" and kept per board in the JSON with hyperdrc's stage times.
`tools/kicad_io_timing.py --demos` times KiCad's own load and save of each board with its
Python module, the cost of the save the action plugin forces before every check.

`tools/kicad_types.json` is the scope map: each of KiCad's 67 finding types, with the status
"checked", "planned" or "out of scope". [docs/ROADMAP.md](docs/ROADMAP.md) shows it as a table.
`kicad-compare` fails when KiCad writes a type into a new project, or gives a type in a report,
that the map does not have.

## Repository layout

| Path | What |
|---|---|
| `include/hd/`, `src/` | Checker library and CLI ([docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)) |
| `third_party/clipper2/` | KiCad 10.0.9 copy of Clipper2 for polygon sets. See the [comparison with KiCad](docs/research/polygon-union/README.md). |
| `tools/polyset/` | Compare unions and simplification with KiCad on vme-wren and generated polygons |
| `tests/` | Catch2 unit tests (synthetic boards, brute-force cross-checks, mutation fuzzing; about 95% line coverage) and Python tests of the tools, the plugin, the `tests/kicad` scripts (without KiCad) and the plan's consistency |
| `tests/kicad/` | Purpose-made boards, each isolating a case where HyperDRC must agree with KiCad, KiCad's answers on them (`expect.json`), and the scripts that make and check them |
| `schemas/edit_diff.v1.json` | JSON schema for the comparison from `tools/edit_diff.py` |
| `tests/schemas/` | A copy of KiCad's JSON Schema for its DRC report ([origin and licence](tests/schemas/README.md)) |
| `fuzz/` | libFuzzer harnesses: board and project readers and the checker; custom rules; the netlist reader and schematic parity checks; the outline check (`fuzz_outline`); the polygon kernel, polygon sets, curve conversions, area tests and KiCad polygons (`fuzz_kicad_poly`); the creepage engine and groove model (`fuzz_kicad_groove`); the ports of KiCad's integer, arc and pad geometry; the scan and the parallel reader of large files (`-DHD_FUZZ=ON`, Clang). `sexpr_mutator.hpp`: the board reader's mutator, which changes full S-expressions. Seed corpora, including a board for each kind of item and inputs that once failed, in `fuzz/corpus*` |
| `tools/` | `edit_diff.py` compares all findings on two saved boards. `bench.py`: speed, peak memory and findings against `kicad-cli pcb drc`, and the ledger of what KiCad finds outside HyperDRC's scope; `bench_history.py`: the benchmark record of each commit, and the instruction budget that CI holds it to (`perf_budget.json`; `perf_slowdown.c` is the slowdown put in on purpose that tests the gate); `stage_compare.py`: the stage times and the reports of two builds; `compare_builds.py`: compares two builds on speed and findings; `thread_sweep.py`: sweeps 1 to N threads, measures per-stage speedups and shares, and flags non-scaling stages; `metamorphic.py`: tests by transformation (the same findings on a board that is moved, turned, mirrored or written in a different sequence); `compared_coverage.py`: the lines of `src` that no board compared with KiCad runs, and the gate on their number (`compared_coverage.json`); `corpus.py` compares the boards in `corpus.json` and `kicad_qa.json` each week; `shrink_board.py`: shrinks any real `.kicad_pcb` board (top-level items, Edge.Cuts, footprint children, and `.kicad_dru` rules) while preserving a parity difference or HyperDRC crash, with a privacy warning for boards not in `tools/corpus.json`; `kicad_io_timing.py`: KiCad's load and save times; `kicad_version.py`: the KiCad release check; `kicad_types.py`: the scope map and its comparison with KiCad; `plan_graph.py`: makes the dependency graph in `docs/PLAN.md` from the plan's own tables (`--write`, `--check`); `release_gate.py`: the release workflow's check for a green `ci` run; `parity_fuzz.py`: randomised parity against KiCad (generator, comparison, shrinker, the nightly issue, boards for the reader's fuzz corpus; `parity_fuzz_ignore.json` lists documented KiCad nondeterminism, with its reason); `old_formats.py`: boards in the formats of KiCad 6 to 9 against their upgraded copies; `platform_reports.py`: writes the reports of one platform and compares those of all platforms; `creepage_summary.py`: creepage in both models with time and peak memory, as summary numbers only (CI's private board); `dump_pads.cpp` (the `hd_dump_pads` developer tool, built alongside `hyperdrc` and not installed): pad shapes as read, for `tests/kicad/check_pads.py` |
| `kicad_plugin/` | KiCad action plugin (one-click check from the PCB editor) |
| `docs/` | User guide, architecture, roadmap, benchmark results |
| `docs/research/` | Reference material on the MPS Switching Cell checks, polygon unions and Backplane |
| `AGENTS.md`, `CLAUDE.md` | In the repository only: the standing brief for AI agents working on the code (gates, how work is done, traps). `CLAUDE.md` points to `AGENTS.md` |
| `docs/PLAN.md` | In the repository only: the numbered plan of what is built next (items 1 to 160), with its order of work and a dependency graph, updated by the pull request that completes each item; `tests/python/test_docs.py` checks it and the briefs hold together, and `tests/python/test_plan_graph.py` that the graph is the one its tables give |

## Licence

Copyright (C) 2026 Lee Farrand. This program is free software: you can redistribute it and/or
modify it under the terms of the GNU Affero General Public License as published by the Free
Software Foundation, either version 3 of the License, or (at your option) any later version.
It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even
the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See
[LICENSE](LICENSE) for the full text. HyperDRC source files use `AGPL-3.0-or-later`.
Clipper2 uses the [Boost Software License 1.0](third_party/clipper2/LICENSE). See [NOTICE](NOTICE).

Under the AGPL, anyone who distributes the checker, or modifies it and lets others use it over
a network (for example as a web service), must make their source available under the same
licence.
