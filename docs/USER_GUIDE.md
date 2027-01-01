# HyperDRC user guide

[Download the illustrated guide as a PDF](HyperDRC-User-Guide.pdf)

Use HyperDRC after a routing change to check a board in KiCad, from a terminal or in CI.
It reads the board, project settings and saved custom rules. It can check unsaved board
edits in the PCB Editor. The command line also lets you save reports and compare revisions.

**Refill zones before checking.** HyperDRC reads the stored fills and cannot tell when
a fill is stale. Check for an incomplete result even if there are zero violations.
Run KiCad's full DRC before release. See [What it doesn't check yet](#what-it-doesnt-check-yet)
and the [known differences from KiCad](BENCHMARKS.md#path-selection-on-vme-wren).

![Where to run HyperDRC and how to interpret its exit codes](images/hyperdrc-workflow-overview.png)

## Contents

- [1. Get it](#1-get-it)
- [2. Check a board from the PCB editor](#2-check-a-board-from-the-pcb-editor)
  - [What the plugin checks](#what-the-plugin-checks)
  - [Read the result](#read-the-result)
  - [Find the checker and troubleshoot installation](#find-the-checker-and-troubleshoot-installation)
  - [When the editor and the CLI disagree](#when-the-editor-and-the-cli-disagree)
- [3. Check a board from the command line](#3-check-a-board-from-the-command-line)
  - [Locate a finding on the board](#locate-a-finding-on-the-board)
  - [Only the new findings](#only-the-new-findings)
  - [Read a board from standard input](#read-a-board-from-standard-input)
  - [Compare two saved boards](#compare-two-saved-boards)
  - [Select the checks](#select-the-checks)
  - [Command-line reference and exit codes](#command-line-reference-and-exit-codes)
  - [Interpret the exit code](#interpret-the-exit-code)
- [4. Rules](#4-rules)
- [4a. Findings that you excluded in KiCad](#4a-findings-that-you-excluded-in-kicad)
- [5. How it decides, compared with KiCad](#5-how-it-decides-compared-with-kicad)
- [5a. Creepage](#5a-creepage)
- [5b. Assertions](#5b-assertions)
- [6. The JSON report](#6-the-json-report)
- [6a. The SARIF report](#6a-the-sarif-report)
- [6b. The report in KiCad's formats](#6b-the-report-in-kicads-formats)
- [What it doesn't check yet](#what-it-doesnt-check-yet)
  - [Weekly board comparisons](#weekly-board-comparisons)
- [7. Shrinking a board to isolate a bug](#7-shrinking-a-board-to-isolate-a-bug)

## 1. Get it

Choose the archive for your system on the [releases page](https://github.com/lfarrand/hyperdrc/releases)
or [build from source](../README.md#build). The release workflow targets `linux-x86_64`,
`windows-x86_64` and `macos-arm64`. This guide covers the development build.
Use `hyperdrc --help` to see which options your build supports.

| Archive | What to do with it |
|---|---|
| `hyperdrc-kicad-plugin-<tag>-<os>.zip` | Install the action plugin in KiCad. It includes the checker. |
| `hyperdrc-<tag>-<os>.zip` | Extract the checker and put its directory on your `PATH` for terminal or CI use. |

The default build (`-DHD_OUTLINE_FONTS=OFF`) needs no font libraries. To check
outline fonts from files, install the development libraries for FreeType,
HarfBuzz and Fontconfig. Run these commands from the source directory.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DHD_OUTLINE_FONTS=ON
cmake --build build --config Release --parallel
```

Use the font options in section 3 to select the files. Section 5 explains when
HyperDRC can use the glyphs that KiCad saved in the board.

## 2. Check a board from the PCB editor

This is a Python action plugin for the KiCad PCB Editor. It needs KiCad's `pcbnew`
and `wx` modules. The menu names below are from KiCad 10.0.9 in English.

1. Open a board in **PCB Editor**. Choose **Tools > External Plugins > Open Plugin Directory**.
   If KiCad offers to create the directory, choose **Yes**.
2. Extract the plugin archive and put its `hyperdrc` folder directly inside that directory.
   Check the paths below. An extra folder named after the archive can hide the plugin.
3. Choose **Tools > External Plugins > Refresh Plugins**. Check that **HyperDRC** appears in that menu.
4. Save project settings and custom rules. See the [KiCad 10.0.9 settings precaution](#find-the-checker-and-troubleshoot-installation).
   Press **B** for **Fill All Zones** (default shortcut).
   You can leave routing edits unsaved.
5. Choose **Tools > External Plugins > HyperDRC** or click its toolbar button if visible.
   Read the message, then choose **OK** to return to the board.

```text
plugins/
  hyperdrc/
    __init__.py
    action.py
    bin/
      hyperdrc           (macOS and Linux)
      hyperdrc.exe       (Windows)
```

Keep the binary for your system. Use the folder KiCad opens. Here are the usual paths for KiCad 10.0.

| System | User plugin directory |
|---|---|
| macOS | `~/Documents/KiCad/10.0/scripting/plugins/` |
| Linux | `~/.local/share/kicad/10.0/scripting/plugins/` |
| Windows | `%USERPROFILE%\Documents\KiCad\10.0\scripting\plugins\` |

Redirected Documents folders, `XDG_DATA_HOME` on Linux and `KICAD_DOCUMENTS_HOME`
can change these locations. For a source build, copy or symlink the repository's
`kicad_plugin/hyperdrc` directory into the same folder.

### What the plugin checks

The plugin uses `pcbnew.SaveBoard` to write a temporary copy of the open board,
including unsaved edits. It leaves the original board file alone. For a named board,
it keeps the filename and looks for two files next to the original board.

- If the `.kicad_pro` file exists, the plugin passes its path with `--project`.
- If the `.kicad_dru` file exists, the plugin copies it beside the temporary board
  so the checker can discover it. A copy failure stops the check.

For an unnamed board the plugin uses `board.kicad_pcb` without an explicit project
or copied rules. KiCad can also write settings next to the copy. Without
`--project`, HyperDRC looks there before falling back to KiCad's defaults.

The plugin runs `hyperdrc --input COPY --report REPORT -q` with the optional project.
It accepts exit codes 0, 2 and 3 with a readable JSON report. It requests the default
checks, including physical creepage when rules require it. It supplies no schematic
netlist or font options. Use the CLI to specify fonts, a netlist, other models,
filters or a permanent report.

### Read the result

![Illustrated plugin dialogs with actual summary text for a clearance error, an unfilled zone and a complete check](images/kicad-plugin-gui.png)

The plugin opens one information dialog titled **HyperDRC**. It adds no markers to the
editor. The illustration shows three separate runs on a two-track example. The project
ignores dangling ends. The dialog's appearance varies by system.

- **Check the first line.** `The check is incomplete.` means `complete` is false.
  Even `0 violations` then needs investigation. Refill missing zones and run again.
  If the warning remains, save the board and run the command below for all notes.
- **Read the count and time.** The summary counts active findings, including warnings,
  then lists nonzero counts by type in alphabetical order. It gives the number of
  confirmed exclusions, if any, and the checker time in seconds to three decimal places.
  Unconfirmed exclusions remain active.
- **Locate a finding.** Read the layer, coordinates and item names in its description.
  In the example, the two tracks are 0.150 mm apart and need 0.200 mm. Line numbers
  refer to the temporary board copy. Use the coordinates to find the tracks in KiCad.
- **Check the end of the message.** The dialog lists at most 40 active findings.
  With 43 active findings, it adds `... and 3 more (see the JSON report)`. The plugin removes its temporary files.
  Save the board and run this command to keep a full report.

```bash
hyperdrc --input my_board.kicad_pcb --report drc.json -v
```

A `Not checked yet:` line can list unfilled zones, track joints, track or net lengths,
unread items, pads or annular widths. It ends with `Run KiCad's DRC for those.`
The dialog also shows selected notes about missing projects, custom rules, partially
checked features and ambiguous `fromTo()` paths. Some incomplete checks have no detail
in the dialog. The verbose command shows all notes.

### Find the checker and troubleshoot installation

The plugin takes the first executable it finds. It uses `realpath` to resolve
symlinks to `action.py` before searching relative to that file’s directory. In the table, `EXE` means `hyperdrc.exe`
on Windows and `hyperdrc` elsewhere.

| Order | Location |
|---|---|
| 1 | The file named by the `HYPERDRC` environment variable. Use an absolute path to the executable. |
| 2 | `bin/EXE` inside the plugin's `hyperdrc` folder. |
| 3 | `../../build/EXE` relative to `action.py`, the normal source build. |
| 4 | `../../build/Release/EXE`, the usual Visual Studio Release build. |
| 5 | `shutil.which("hyperdrc")` using KiCad's `PATH`. |

- **No menu entry.** Check the folder nesting and refresh the plugins. Registration
  failures are written to standard error as `hyperdrc: plugin not loaded:` followed
  by the cause. Start KiCad from a terminal to see it.
- **Missing executable.** The error reads `hyperdrc binary not found. Put it in the plugin's bin folder, on the PATH, or set HYPERDRC.`
  Check the filename and permissions. On macOS or Linux, run `chmod +x bin/hyperdrc`
  from the plugin's `hyperdrc` folder if necessary. A desktop launch may see a different
  environment from your shell. Restart KiCad after changing its environment.
- **The checker cannot run.** Try `bin/hyperdrc --version` from the same folder
  (`.\bin\hyperdrc.exe --version` in PowerShell). If macOS blocks a quarantined download,
  verify its source and follow the system's **Privacy & Security** instructions.
- **`HyperDRC failed:`** Read the reason after the prefix. `KiCad could not save the board copy`
  means the temporary export failed. Check free space and permissions. Other causes
  include an unreadable rules file, a failed process, or a missing or invalid report.

**KiCad 10.0.9 project settings.** The plugin calls `SaveBoard` with its default
settings. In a standalone KiCad Python test this changed the settings manager's
project path to the temporary copy. The plugin removes that directory after the
check. Save project settings before use. If settings stop persisting, reopen the
original project and verify the saved settings before continuing.

### When the editor and the CLI disagree

1. Refill the zones, save the board and save project and rule changes. The terminal
   reads the saved board. Before saving, only the plugin sees the routing edits.
2. Run the same executable as the plugin. A bundled checker can take precedence
   over a newer copy on your shell's `PATH`.
3. Check the saved board without extra options such as `--only`, `--netlist` or
   `--creepage-kicad`. Add `-v` to confirm the project and rule files.
4. Compare the active counts and item coordinates. The CLI lists up to 20 findings
   by default and the plugin lists up to 40. File line numbers can differ after export.
5. Check rules that use `${FILEPATH}`. The plugin checks a temporary copy, so the
   path differs from the path of the saved board.

## 3. Check a board from the command line

From a terminal in the board directory, replace `my_board.kicad_pcb` with the saved
board's filename. Quote paths that contain spaces. The examples use `hyperdrc` on
your `PATH`. From a source checkout you can use `./build/hyperdrc` or, with Visual
Studio, `.\build\Release\hyperdrc.exe`.

```bash
hyperdrc --input my_board.kicad_pcb
```

For example, the two tracks from section 2 give this result.

```text
1 violation (clearance: 1)
  clearance: 0.150 mm < 0.200 mm on F.Cu at (5.000, 5.200) mm: track GND (line 83) / track +5V (line 91)
```

Read the type and the measured value first. Here the gap is 0.050 mm too small.
The layer, position, net names and board file lines help you locate the items.

![Terminal output showing stage times, a baseline and a partial check with 2 selected and 58 omitted finding types](images/cli-terminal-quickstart.png)

### Locate a finding on the board

![Five reported positions on the RoyalBlue54L Feather demo board, with matching item names and coordinates in millimetres](images/board-drc-visual-map.png)

The numbered markers above are annotations on a KiCad SVG export. They use `pos`
from the JSON report, measured from the board file's origin. The design is
[RoyalBlue54L Feather by Lord's Boards](https://gitlab.com/kicad/code/kicad/-/tree/10.0.9/demos/royalblue54L_feather),
distributed with KiCad 10.0.9 under CERN-OHL-P-2.0.

### Check for an incomplete result

By default, active findings give exit code 2, even if the check is incomplete.
With no active findings, a complete check returns 0 and an incomplete one returns 3.
Use `-v` to see why. Common causes include unfilled zones, omitted checks, unsupported
custom rules and items HyperDRC cannot fully read. See [What it doesn't check yet](#what-it-doesnt-check-yet).
An ambiguous `fromTo()` call gives exit code 3 even with findings and even
with `--exit-code-violations`. Look for `"ambiguous_paths": true` in the JSON report.

HyperDRC accepts one `(scale 1 1)` inside a single footprint transform. It skips the
footprint pads and graphics if the scale is different, repeated or outside the transform.
It also skips them if the footprint has two transforms. The summary gives the number
of skipped footprints. A scale on a 3D model does not change the copper. KiCad 10.0.9
cannot load a footprint transform.

In a shell script, preserve a failed check's exit status.

```bash
hyperdrc --input board.kicad_pcb -q || exit "$?"
```

For schematic checks, export the netlist again when the schematic changes.

```bash
kicad-cli sch export netlist -o board.net board.kicad_sch
hyperdrc --input board.kicad_pcb --netlist board.net
```

`-v` adds notes (which project and rule files were read, what was skipped or read
approximately) and the time of each stage on stderr. `--timing` puts the same stage times in
the HyperDRC JSON report (section 6). See section 6a for SARIF and section 6b for KiCad reports.
See [CI checks](CI.md) for the hook and a GitHub Actions example.

### Only the new findings

A board with an active clearance error normally gives exit code 2 on each run.
Review the full report before accepting it as a baseline. Then compare the next
revision with it. If the same error persists and no new finding appears, the
summary looks like the one below.

```bash
hyperdrc --input board.kicad_pcb --report baseline.json
# change the board
hyperdrc --input board.kicad_pcb --report drc.json --baseline baseline.json
```

```
0 new violations, 1 known in the baseline
```

- A finding is known when the baseline has one with the same type and the same items. The items are
  compared by their UUIDs. The position, distance, severity and rule can be different. Thus a
  known finding that becomes worse is still known.
- Each finding in the baseline makes one finding known. If two items had one finding of a type
  and now have two, one of the two is new. It is the one that is at a new place.
- Only the new findings are listed on stdout, and only they count for the exit code. The JSON
  report has all the findings (section 6).
- An incomplete check still gives exit code 3 when there is no new finding.
- An item with no UUID in the board file can't be compared. Its findings are new on each run, and a
  note gives their number.
- Creepage names the two items at the ends of the path. If a change moves the path to different
  items, the finding is new.
- Use the same options and rules for the two runs. A check that the first run did not make gives
  new findings. A severity filter on the first run can leave findings out of the baseline.
- A finding that you excluded in KiCad (section 4a) is not a violation, so it is not in the two
  numbers. If you remove the exclusion, the finding is new, because the baseline did not count it.
- The baseline must be a JSON report of HyperDRC. KiCad's reports are not read. If the file can't be
  read, the exit code is 1.
- `--report` can't replace the baseline: the next run would then know the new findings. To accept
  them, copy the new report over the baseline.

### Read a board from standard input

A program that has the board as text can send it to standard input, with no temporary file:

```bash
hyperdrc --input - --project board.kicad_pro --rules board.kicad_dru --report - < board.kicad_pcb
```

HyperDRC then finds no file by name. Give the project with `--project`, or use `--no-project`.
Without one of these options the exit code is 64. Give the custom rules with `--rules`. Without
`--rules`, no custom rule is applied, and `custom_rules` in the report is `null`. Empty input
and input that is cut off are errors (exit code 1).

The report gives `-` as the `source`. Standard input has no board filename or path.
If a rule needs `${FILENAME}` or `${FILEPATH}`, the check can be incomplete.
Save the board and pass its path to `--input` to supply these values.

### Compare two saved boards

![Suggested CI checks and how to read the results of a comparison between two revisions](images/ci-sarif-and-edit-diff.png)

Save each revision in a separate directory. Keep its `.kicad_pro` and
`.kicad_dru` files with it. Run this command from the HyperDRC source directory.

```bash
python3 tools/edit_diff.py before/board.kicad_pcb after/board.kicad_pcb --out review
```

Use a new directory for `--out`. Use `--hyperdrc PATH` to select the executable.
Use `--threads N` to set the thread count. Both runs use the physical creepage
model by default. Use `--creepage-kicad` to select KiCad's model for both runs.
The tool checks the whole board without a baseline, severity filter or limit.
It does not change the board, project or rules.

Open `review/diff.json` or read the same JSON on standard output.
Indices start at zero in the `violations` arrays of `before.json` and `after.json`.

| Field | Meaning |
|---|---|
| `added` | Indices of new findings in the second report. |
| `disappeared` | Indices in the first report only. A deleted item or a rule change can remove a finding. Check the cause before you accept a repair. |
| `unchanged` | Each pair gives the `before` and `after` indices. A move alone does not change the finding. |
| `changed` | Each pair also gives the values `from` and `to` for severity, exclusion, rule name and index, actual value, gap and limit (`required`). |
| `unpaired` | The `before` and `after` lists give indices that the tool cannot compare. |
| `before_exit`, `after_exit` | Each HyperDRC exit code. A null value means that the process could not start. |

The tool uses the baseline identities. It pairs exact matches first, then uses
the layer, position and severity to distinguish repeated findings. It can pair
one remaining finding on each side after a move. An exclusion can change in
either direction. A missing identity or an ambiguous pair makes the comparison
fail. An unconfirmed exclusion also makes it fail.

Exit code 0 and `comparable: true` mean that the comparison is complete.
The board can still have errors. If a run fails, a report is incomplete or
the checked types differ, the tool gives no added or disappeared findings.
The tool rejects a report that lists any type in `checks.not_checked` even
if `complete` is true.
The tool returns 1 if the comparison fails or if it cannot write the output.
It returns 2 for a command line error. Read `errors` in the comparison or
the message on standard error. The [JSON schema](../schemas/edit_diff.v1.json)
specifies the output format.

### Select the checks

Use `--only` or `--skip` for a faster run after an edit:

```bash
hyperdrc --input board.kicad_pcb --only clearance,shorting_items   # only these two types
hyperdrc --input board.kicad_pcb --skip creepage                   # all types but this one
```

- Give the types as a list with commas and no spaces. You can repeat each option.
- With the two options together, HyperDRC checks the types of `--only` that are not in `--skip`.
- `hyperdrc --help` lists the types. An unknown type, or a selection with no type, is an error
  (exit code 64).
- The findings of a selected type are the same as in a full run.
- HyperDRC does not read the items that no selected check uses. Thus it does not find an error in
  the file inside such an item.

A type that is not selected is not checked. The summary and the report list these types
(`checks`, section 6), and the exit code is 3 when there are no violations. Do a full run before
you call the board clean.

### Command-line reference and exit codes

Start with `hyperdrc --input FILE`. Run `hyperdrc --help` to list the options
and the 64 finding types. Use separate arguments for an option and its value.

| Input and output | Meaning |
|---|---|
| `--input FILE` | Read a board. With `-` for standard input, specify `--project FILE` or `--no-project`. |
| `--project FILE` or `--no-project` | Use this project or ignore project settings. The default looks for the adjacent `.kicad_pro`. |
| `--rules FILE` or `--no-custom-rules` | Use this rule file or ignore custom rules. File input normally finds the adjacent `.kicad_dru` independently of the project. |
| `--netlist FILE` | Enable the seven schematic checks using the output of `kicad-cli sch export netlist`. |
| `--report FILE` | Write a report. Use `-` for stdout without a summary. Input files are protected (section 6). |
| `--creepage-table FILE` | Write one CSV row for each rule and net pair that the checker examined. See [Creepage](#5a-creepage). |
| `--format FORMAT` | Requires `--report`. Choose `json` (default), `sarif`, `kicad-json` or `kicad-report`. |
| `--baseline FILE` | Compare with prior HyperDRC JSON. Only new findings count. Both KiCad output formats reject this option. |
| `-q`, `--quiet` | Suppress the stdout summary. |
| `-v`, `--verbose` | Print notes and stage times in milliseconds on stderr. |
| `--timing` | Add stage times in seconds to a HyperDRC JSON report. |
| `-h`, `--help` or `--version` | Print help or the build version and exit. |

| Checks and limits | Meaning |
|---|---|
| `--only TYPES`, `--skip TYPES` | Include or omit comma-separated types. Both options can repeat. Skipping any type this way makes the check incomplete. |
| `--severity-error`, `--severity-warning`, `--severity-exclusions` | Select one or more severities. By default errors and warnings count. |
| `--severity-all` | Select all three, including confirmed exclusions. |
| `--exit-code-violations` | Return 5 for counted findings. |
| `--all-track-errors` | Also report hole clearance for pairs with a copper finding. |
| `--keep-nets` | Keep saved track and via nets without propagating pad nets. |
| `--threads N` | Use 1 to 1024 threads. By default the checker uses available cores, with up to eight threads for reading. |
| `--max-print N` | List at most N findings on stdout (default 20, zero for none). |
| `--max-per-type N` | Limit each type in the report and on stdout. By default there is no cap. Zero hides every entry. Totals and exit status still count them. |

Distances below are in micrometres. The defaults here apply with `--no-project`.
A missing project normally gives KiCad's board setup defaults (section 4).

| Rule override | Meaning |
|---|---|
| `--clearance-um N` | Default net class clearance (200). |
| `--min-clearance-um N` | Board minimum clearance (0). |
| `--netclass NAME=N` | Set a class clearance. Repeat for other classes. |
| `--net-class NET=NAME` | Assign a net to a class. Repeat for other nets. |
| `--netclass-pattern PAT=NAME` | Assign by case-sensitive wildcard or regular expression. Repeat for other patterns. |
| `--min-connection-um N` | Minimum copper connection width (0, off). |
| `--min-track-width-um N` | Minimum track width (0, off). |
| `--min-via-diameter-um N` | Minimum via diameter (0, off). |
| `--min-drill-um N` | Minimum via drill (0, off). |
| `--min-annular-um N` | Minimum via annular ring (0, off). |
| `--hole-to-hole-um N` | Drill spacing (250). Zero disables the check unless a custom rule sets it. |
| `--hole-clearance-um N` | Drill to other-net copper (250). |
| `--edge-clearance-um N` | Copper to `Edge.Cuts` and `Margin` (500). Zero checks for contact (section 5). |
| `--epsilon-um N` | Distance tolerance (0.5). |

| Creepage | Meaning |
|---|---|
| `--creepage-kicad` | Use KiCad's per-layer model. The default is the physical surface model. |
| `--creepage-kicad-groove` | Use KiCad's model with `EnableCreepageSlot=1`. See section 5a for width limits. |
| `--creepage-groove-um N` | Physical model only. Set groove width X in micrometres (default project value or zero). |
| `--pollution-degree N` | Physical model only. Set X to 250, 1000 or 1500 µm for degree 1, 2 or 3. Choose only one way to set X. |
| `--no-creepage` | Skip creepage. If the rule file contains a creepage constraint, its rule is marked as unapplied and the check is incomplete. |

All four font options require `-DHD_OUTLINE_FONTS=ON` (section 1). The default
build returns exit code 64 if you use any of them.

| Outline fonts | Meaning |
|---|---|
| `--font FACE=FILE` | Use this exact file for the named face. Repeat for other faces. |
| `--font-file FILE` | Add a file. HyperDRC uses its font family name. Repeat for other files. |
| `--font-dir DIR` | Add the font files in this directory. Repeat for other directories. |
| `--fontconfig` | Allow Fontconfig to select system fonts. Only this option enables system fonts. |

For example, if the board uses the face `Noto Sans`, specify its file.
Quote the full argument when the name or path contains spaces.

```bash
hyperdrc --input my_board.kicad_pcb --font "Noto Sans=fonts/NotoSans-Regular.ttf"
```

### Interpret the exit code

Exclusions count only when selected. With a baseline only new findings count.
A counted finding takes precedence over an incomplete check. Inspect `complete` in
HyperDRC JSON or `executionSuccessful` in SARIF even for exit 2 or 5.

| Code | Meaning |
|---|---|
| `0` | The check finished and no finding counts. Help and version requests also return 0. |
| `1` | An input, output or processing error occurred. |
| `2` | One or more findings count. |
| `3` | No finding counts, but the check is incomplete. Run with `-v` and inspect the report. |
| `5` | One or more findings count and `--exit-code-violations` was set. |
| `64` | Invalid arguments, incompatible options or a report path that names a protected input. |

## 4. Rules

![Sources of clearance rules and the effect of confirmed and unconfirmed exclusions](images/rules-and-exclusions-flow.png)

HyperDRC reads `my_board.kicad_pro` next to the board, exactly the file KiCad uses:

- **Board-wide constraints** (Board Setup > Design Rules > Constraints): minimum clearance,
  track width, copper connection width, via diameter, through-hole (via drill), annular width, hole to hole, hole
  clearance, copper to edge clearance, microvia diameter and drill,
  silkscreen text height and stroke thickness.
- **Net classes** set clearance, diff pair gap, microvia diameter and drill size.
  Assign nets by name, wildcard or regular expression. Matches are case-sensitive.
  A wildcard `?` or a regex dot matches one character.
  The recursive matcher accepts up to 256 Unicode characters in each regex
  and net name. For longer inputs, HyperDRC still checks literal names,
  successful wildcard matches and some simple expressions. These include
  anchored text, literal alternatives and one repetition, as in `AX+`,
  `(Aé)+` or `A+[12]`. Other expressions make the report incomplete.
  KiCad adds regex anchors without a group and requires a match at the start.
  For example, `A|B` matches `AXX`. Use `(A|B)` for only `A` and `B`.
  Since KiCad 9, a net can have several classes. Use the highest-priority class
  that sets the value. Break ties alphabetically. If none sets it, use Default.
  HyperDRC expands bus patterns before it matches the names. For example,
  `G{A[2..0],B}` gives `A0`, `A1`, `A2` and `B`. A class assignment on
  the bus takes precedence. Otherwise, the bus inherits the effective class
  only if all members have the same class.
- **Diff pair gaps**: within a differential pair (nets named like `USB_DP`/`USB_DN`,
  `CLK+`/`CLK-`, `TX_P_1`/`TX_N_1`), a class's diff pair gap replaces its clearance when it
  is smaller, as KiCad does.
- **Tuning profiles**: KiCad 10 impedance and geometric tuning profiles assigned to net
  classes. Missing profiles on named net classes report `missing_tuning_profile`. Assigned
  profiles apply minimum and maximum track width, differential pair gap and clearance rules
  using the `tuning_profile_track_geometries` severity.
- **Violation severities** (Board Setup > Design Rules > Violation Severity).
  Use *ignore* to omit a type or *warning* to report it as a warning.
  KiCad's defaults for unlisted types ignore `missing_courtyard` and `track_not_centered_on_via`.
- **Pad and footprint overrides** replace electrical clearance rules except
  the board minimum. A zone can raise the clearance.
- **Component classes** come from the board or the project (Board Setup > Design Rules >
  Component Classes). The project assigns them by reference, footprint, field, side,
  rotation, sheet name or custom condition. If you enable one class per sheet,
  HyperDRC lists rules that use component classes as unapplied.
- **Rule areas** (keepouts): tracks, vias, pads, copper pours and footprints they bar.

### Custom rules and conditions

Save custom rules in `my_board.kicad_dru` from **Board Setup > Design Rules > Custom Rules**.
Use the same stem as the board. A later matching rule can replace an earlier constraint.
Assertions apply independently (section 5b).

HyperDRC expands variables once on each rule line. If a variable remains in a
rule name, condition or limit, the rule file is invalid. KiCad keeps the
`${Class:...}` selector for the expression check.

Conditions can use net names and classes (`A.NetName == 'USB_*'`, `A.NetClass == 'HV'`, `hasNetclass()`,
`hasExactNetclass()`), item
types and properties (`A.Type == 'Via'`, `A.Pad_Type`, `A.Via_Type`, `A.Width`,
`A.Fabrication_Property`, `A.Net != B.Net`), layers (`(layer outer)`, `A.existsOnLayer()`),
footprints (`A.memberOfFootprint('U1')`, `A.Reference`), the fields of a footprint
(`A.getField('Voltage') == '230V'`, see below), groups (`A.memberOfGroup('Buck*')`),
schematic sheets (`A.memberOfSheet('/power/')`, `A.memberOfSheetOrChildren('/power/')`),
component classes (`A.hasComponentClass('power')`, `A.ComponentClass == 'power'`,
`A.Component_Class == 'analog,power'` for the full name, and
`'${Class:power}'` in place of a footprint's reference),
diff pairs (`A.inDiffPair('*')`, `isCoupledDiffPair()`), paths (`A.fromTo('U1-1', 'U2-1')`),
and areas and courtyards (`A.intersectsArea('underBGA')`,
`A.enclosedByArea(...)`, `A.insideArea(...)`, `A.intersectsCourtyard('U1')`). With `'A'` or
`'B'` as its argument, an area function asks about that item itself: `A.intersectsArea('B')`
is true for a track inside the outline of the pour it is checked against, and
`A.intersectsCourtyard('A')` for a footprint in its own courtyard. KiCad's old names
`memberOf()`, `insideCourtyard()`, `insideFrontCourtyard()` and `insideBackCourtyard()` work too.

### Supported constraints

HyperDRC checks `clearance`, `hole_clearance`, `edge_clearance`, `hole_to_hole`,
`physical_clearance`, `physical_hole_clearance`, `track_width`, `connection_width`,
`via_diameter`, `hole_size`, `annular_width`, `track_angle`,
`track_segment_length`, `length`, `skew` (group and `within_diff_pairs`), `via_count`,
`diff_pair_gap`, `diff_pair_uncoupled`, `via_dangling` (its severity only), `zone_connection`,
`min_resolved_spokes`, `thermal_relief_gap`, `text_height`, `text_thickness`, `courtyard_clearance`, `disallow` and `creepage`
(section 5a) and `assertion` (section 5b).

A `physical_clearance` rule sets the minimum gap between shapes on each common
layer. It also applies to items on the same net and to non-copper layers.
A `physical_hole_clearance` rule measures from a drill to the other shape.
The report gives `clearance` and `hole_clearance`, respectively.
Use these finding types with `--only` or `--skip`.
A short or an electrical clearance finding does not suppress a physical finding.

Use `disallow text` to prohibit text or `disallow graphic` to prohibit graphics.
Use `disallow text graphic` for both. The finding type is `items_not_allowed`.
This example restricts the rule to the area named `legend` on both silkscreens.

```text
(rule "Keep the legend clear"
  (layer "*.SilkS")
  (condition "A.intersectsArea('legend')")
  (constraint disallow text graphic))
```

### Properties and fields

Use underscores for spaces in property names. For example, `A.Pin_Type == 'Power input'`
matches a pad with pin type `power_in`. `A.Layer_Top == 'F.Cu'` tests a via.
`A.Clearance_Override == null` tests for an absent override. An explicit zero is a
value in KiCad 9 and 10. A pad can use a property of its footprint, such as
`A.Library_Link`. If the pad has its own property, that property takes precedence.
For a graphic arc, KiCad can exchange the endpoints when it reads the file. In a rule,
`Center_X` and `Center_Y` give the start coordinates. Use `Position_X` and
`Position_Y` for the arc centre.

See the [property list](../tools/kicad_properties.json) for each class, name, type
and status. The list gives the cause for each property that is not answered.
On a board with dimensions, HyperDRC leaves text rules that use `Text` or
`Orientation` unapplied. These properties need the dimension settings.
Text rules can use `A.Width`, `A.Height`, `A.Thickness`, `A.Auto_Thickness`,
`A.Bold`, `A.Italic`, `A.Mirrored` and `A.Knockout`. Area conditions on text
need the character shapes. A `disallow` rule can use the strokes of supported
ASCII characters in plain text. The check is incomplete if the condition needs
geometry that HyperDRC cannot read. The notes and the report list rules that
HyperDRC cannot apply, including time limits on `length` or `skew`.
An incomplete check with no counted findings returns 3.

Use a nonempty string for a group, sheet, component class, area, courtyard or footprint name. An empty name, a missing name,
a property such as `A.Reference` or a single number without units can invalidate the file.
A function call with more than 100 arguments invalidates the file.
`--rules FILE` reads a different file, and `--no-custom-rules` ignores the file.

`getField()` gives the text of a field only if the item is a footprint, as in KiCad 10. Use it
in a rule such as `disallow footprint`. For a pad, a track, a via or a zone it gives an empty
text, also when the item is part of a footprint. A field that the footprint does not have gives
an empty text too. Write the name of the field exactly, with its capital letters.

### Project defaults

Use CLI options to override specific settings, such as `--clearance-um 150` or
`--netclass HV=2000`. Use `--no-project` to ignore the project. If no `.kicad_pro`
file exists next to the board (and `--no-project` is not given), HyperDRC uses KiCad's
default board setup rules (0.2 mm clearance, 0.2 mm track width, 0.5 mm via diameter,
0.3 mm via drill, 0.1 mm annular width, 0.3 mm microvia diameter from the Default net class, 0.1 mm microvia drill,
0.25 mm hole to hole, 0.25 mm hole clearance and 0.5 mm edge clearance). With `--no-project`,
the defaults are 0.2 mm clearance, 0.25 mm hole to hole, 0.25 mm hole clearance and 0.5 mm
edge clearance, and the size checks are off unless set on the command line.
The silkscreen text limits are 0.8 mm for height and 0.08 mm for thickness.

## 4a. Findings that you excluded in KiCad

In KiCad's DRC window you can exclude a finding and write a comment. KiCad keeps these exclusions
in the project file (`drc_exclusions`), and HyperDRC reads them there, in the form of KiCad 10 and
in the older one without comments. An excluded finding

- stays in the JSON report, with `"excluded": true` and your `comment`;
- is not in `counts`, is not listed on stdout (the summary line gives the number of excluded
  findings), and does not change the exit code.

With `--severity-exclusions` or `--severity-all` you ask for the excluded findings. They then count
as violations in `counts`, on stdout and in the exit code, as in `kicad-cli`.

A custom rule with `(severity exclusion)` does the same for each of its findings. As in KiCad, the
`severity` of an excluded finding is that of its type on the board, not that of its custom rule.

Most exclusions use the type, the position to 1 nm and the two items in KiCad's order.
A thermal marker also includes the copper layer. KiCad uses `F.Cu` for an unknown
layer name or a marker from before KiCad 7. A known layer such as `F.Mask` keeps
its name. An isolated fill uses its first vertex. A length marker on an arc uses the
centre of the arc. `--no-project` reads no exclusions.

For clearance between a straight track and a three-point arc, HyperDRC can
confirm the marker when one end of the track faces the arc and the track
runs away from the circle. This includes arcs on rotated footprints. The
marker can be on the track or on the arc.

A custom disallow rule uses the position of the board or footprint graphic.
Size and mirror checks use the anchor of the text, field, text box, dimension
or table cell. A missing courtyard uses the footprint position. A hole in
a courtyard uses the pad position. For a track on a post-machined layer,
KiCad marks the first end that hits the original via or pad. If neither end
hits, it marks the midpoint between the ends.

For copper and hole clearance, HyperDRC can also confirm markers on
straight-edged graphics and custom pads, chamfered pads, and a single
rectangular fill less than 10 mm wide and high. Equal distances to two
parts of a fill must give the same marker. In a rectangular keepout,
HyperDRC can confirm a surface-mount pad with one shape across layers.

**Limits.** HyperDRC must calculate the position of KiCad's marker to the nanometre. For some
findings it cannot. If an exclusion in the project names the type and the items of such a finding,
HyperDRC does not guess: the finding stays in the counts and in the exit code, it has
`"exclusion_unconfirmed": true` in the report, and a note gives the number of these findings.
When HyperDRC prints the command-line summary, it also gives a warning on stderr.
This includes findings that the baseline already contains.
If you ask for exclusions but not for the severity of such a finding, HyperDRC cannot tell if the
finding belongs in the report. The check is then incomplete (exit 3 if no other finding counts).
This applies to

- creepage, except for a direct path between two isolated round pads that HyperDRC can confirm.
  Paths of equal length can end at different points. If the project names a different
  pair of round pads with the same direct distance on the same nets and layer, HyperDRC
  also marks the exclusion as unconfirmed when the marker position and item order match.
- graphic collisions on footprints turned by other than a multiple of 90 degrees,
  apart from the arc case above. Even for a disallow rule, a rotation tie can
  move the marker by 1 nm between systems.
- missing connections unless each separate group is a single via or a pad
  with one unoffset shape, the net has two groups and the source is unique.
  KiCad consumes one exclusion at the source position, regardless of the item IDs.
- length, skew, via count and uncoupled length findings when KiCad can choose
  different items for the marker.
- tracks with several possible vias or post-machined neighbours, or an uncertain pad hit.
- courtyard overlaps except at zero clearance on simple rectangles and circles
  with a known triangle order. A malformed courtyard needs straight lines
  placed at a multiple of 90 degrees.
- board and item checks added in Group L (`assertion_failure`, `item_on_disabled_layer`,
  `invalid_outline`, `text_on_edge_cuts`, `padstack`, `padstack_invalid`,
  `through_hole_pad_without_hole`, `footprint`, `footprint_type_mismatch`, and the
  seven schematic parity types).
- other arc collisions, curved outlines, complex fills, custom pads with arcs,
  and zones against each other.
- other pads, zones, footprints and arc tracks in a keepout.
  For a zone, KiCad can test the outline or the fill first. If the order
  changes the marker, HyperDRC keeps the finding active. A rule with
  `(severity exclusion)` can also be uncertain, even if the project has
  no exclusion for the zone.
- an item that is too near two pieces of the outline, if not all of these are excluded: KiCad
  reports only the first one that it finds;
- pads with a different shape on each layer near the outline, a rectangle in the outline that is
  part of a footprint, and items more than 1 m from the origin.

Without `--all-track-errors`, HyperDRC reports one finding for two items that are too near each
other, also if their copper and a hole, or their copper on two layers, are too near. KiCad can have
a marker for each. The finding is excluded only if each marker is.

A missing tuning profile has no board item. KiCad puts its marker at the
origin with two nil IDs. One such exclusion covers all missing profiles.
The JSON report gives the names in `net_class` and `tuning_profile`.
Baselines and SARIF fingerprints use each name separately. The names
are case sensitive. If an old report has only the display text, the
finding is new.

`via_diameter` findings cannot be excluded: KiCad 10.0.9 drops these exclusions when it reads the
project. HyperDRC ignores them too, and says so in a note.

## 5. How it decides, compared with KiCad

### Copper clearance, holes and vias

- For track, via, pad and edge clearance, KiCad reduces the minimum by 0.5 µm
  (the DRC epsilon). Creepage uses the full minimum.
- The usual copper clearance check skips tracks and vias on the same net.
  This includes tracks and vias with no net. Hole spacing and custom physical
  clearance rules apply even on the same net.
- Touching or overlapping copper of different nets is a `shorting_items` finding (whichever
  side has no net; two pads only when both have one), or `tracks_crossing` when two straight
  tracks' centre lines meet, rather than a clearance one. As in KiCad 10.0.9, a gap under 1 nm
  counts as touching. One KiCad exception applies: when a circular copper shape (a flashed or
  bare-hole via, a round pad, or a square oval pad) lies strictly inside an axis-aligned
  rectangular pad (or inside the inner rectangle of an axis-aligned round-rect pad without
  touching its rounded border), KiCad reports a `clearance` finding instead of
  `shorting_items`, even if the distance to the rectangle edge exceeds the required clearance.
  If you set shorts to *ignore*, a copper contact can still cause a `clearance` finding. If you
  ignore both copper and hole clearance, the track check does not run. The crossing test also
  requires copper clearance or shorts.
- At a required distance of 0 (an edge or hole clearance of 0), copper exactly touching the
  outline or a hole is a finding only where KiCad's geometry says so: a rectangular or
  polygonal pad or an arc touching the outline is; a track, via or round pad touching it, or
  anything touching a hole, isn't (1 nm over always is).
- By default an electrical hole clearance finding requires a pair with no copper finding.
  Use `--all-track-errors` to report both.
- Hole spacing applies to round drills on common layers. It excludes pairs of
  microvias and all slots. If the centres are less than 0.5 µm apart, the result
  is `holes_co_located`. Otherwise, HyperDRC rounds the centre distance to the
  nearest nm and subtracts each radius in whole nm. A gap equal to the minimum
  less 0.5 µm passes. Both checks require a hole spacing rule above zero.
- A microvia has its own minimum diameter and drill. A microvia drill out of range is a
  `microvia_drill_out_of_range` finding. The annular ring minimum applies to it as to any via.
  - **Diameter:** the microvia diameter of the net class replaces the board's minimum, also
    when it is smaller. If the class of the net has no value, the Default class gives it.
  - **Drill:** the board's minimum applies. The net class gives the drill size
    for a microvia whose saved drill is zero.
  - If the Default class has no value, a net without a class keeps the board's minimum, and a
    net with a class that has no value gets no minimum. KiCad does the same.
  - If the project does not define the Default class, KiCad's built-in value applies (0.3 mm).
- Tracks and vias first take the net of the pads they touch, as KiCad does before its DRC,
  so a stray track joining a pad to copper of another net is reported where KiCad reports it
  (`--keep-nets` keeps the nets in the file instead). Copper of several nets touching with no
  pad among it takes the net of the first of it in the file. KiCad's own choice there depends
  on memory layout and can change from run to run, so the report notes each such group.
- Edge clearance custom rules apply whatever their `(layer ...)`: KiCad evaluates them on no
  particular layer. The board outline has a net (0) in rule conditions, so `A.Net != B.Net`
  holds between copper and the edge.
- A turned pad's annular ring is measured as KiCad does, between two points turned with the
  pad and rounded to whole nm: a ring exactly at the minimum can come out 1 nm short.
- The annular width check can need the combined outline of pads
  with the same number. It supports round drills and slots in circles, ovals,
  trapezoids and rectangles with square, round or chamfered corners.
  Other shapes or coordinates outside the supported range make this check
  incomplete. See `annular_widths_unchecked` in the report.

### Track angles, lengths and routing rules

- `track_angle` applies to two straight tracks on one layer whose copper touches and whose
  centre lines meet. The limits are whole degrees with no unit: `(min 90)`. The angle is 180
  degrees for a track that continues straight on, and near 0 for a track that folds back. Where
  the joint is not an end of both tracks (a T or a crossing), the angle is that between the
  directions in which the tracks were drawn, less 90 degrees when it is more than 90. This is
  KiCad's rule. A joint in a pad on that layer is not checked, and arcs are not checked.
  Each direction that fails gives a finding. The two angles can differ when KiCad rounds the joint.
  The JSON report gives each angle to 10 decimal places, or to 8 digits below 0.0005 degrees.
  More digits are not the same on each platform.
- When the joint is at the edge of a custom pad (within 2 nm of a straight edge, or about 10 µm
  of a round one), or a track is more than 1 m from the origin, HyperDRC cannot tell if KiCad
  finds the joint in the pad. The notes then say `track_angle not fully checked`, and the
  report has `complete: false`. The exit code is 3 if no violation was found and 2 otherwise.
  The JSON field `stats.track_joints_unchecked` gives the number of joints that HyperDRC could not check.
- `track_segment_length` applies to each track and each arc on its own, not to the net. The
  report marks the check incomplete if the length in whole nm exceeds 2,147,483,647.
  The JSON field `stats.track_lengths_unchecked` gives the number of lengths outside this range.
  The length of an arc is the one KiCad calculates. It is too short when the arc's mid point is more
  than half a turn from one of its ends.
- `length`, `skew` and `via_count` select tracks, arcs, vias and pads by custom rule and
  group items by rule and propagated net. `length_out_of_range` and `skew_out_of_range`
  measure route length with KiCad's collinear track merging, pad/via clipping, stackup via
  heights and pad-to-die lengths; time-domain limits (`ps`, `fs`) are marked not applied.
  `too_many_vias` counts selected vias per net when `use_height_for_length_calcs` is enabled
  (zero when disabled). Use finite, unitless count limits. For `via_count`,
  `length`, `skew`, `diff_pair_gap` and `diff_pair_uncoupled`, KiCad 10.0.9
  accepts division by zero. HyperDRC uses the Linux x86-64 result of
  −2147483648 counts or nm. KiCad on macOS arm64 gives 2147483647 for `2 / 0` and zero
  for `0 / 0`. The other rules still apply.
- `fromTo()` selects items on paths between matching pads. You can use it in a rule
  condition or an assertion.
  Unread copper graphics on the board keep these rules from being applied.
  When more than one path connects the pads, KiCad can select different paths
  on successive runs. HyperDRC uses a fixed order. It marks the report
  incomplete if changing the neighbour order changes the answer to a
  `fromTo()` call that a rule evaluates. A skipped branch does not cause
  this warning. HyperDRC tries the reverse order and up to 24 trials per
  connected component. Each trial can order up to eight competing items.
  If a limit stops the search, a call on an item whose membership is still
  uncertain also gives this warning and exit code 3.
  On `vme-wren`, HyperDRC can miss
  a [length finding on `/DDR4-PS.DM1`](BENCHMARKS.md#path-selection-on-vme-wren).
- Mixed `intersectsArea()` and `intersectsKeepout()` rules on the same area can
  depend on track order because KiCad 10.0.9 checks tracks in parallel and caches
  the first answer per area, pour and layer. HyperDRC reports findings in board
  order and marks the check incomplete (`complete: false`, exit code 3 if clean)
  when another eligible track running first changes a reported finding.
- `diff_pair_gap` and `diff_pair_uncoupled` check coupled parallel tracks and concentric arcs
  of differential pairs (`diff_pair_gap_out_of_range`, `diff_pair_uncoupled_length_too_long`).
  Intervening copper blocks coupling; unread copper graphics or out-of-range coordinates mark
  the check incomplete (`stats.pair_gaps_unchecked`, `stats.pair_lengths_unchecked`).
- Net class regex patterns are evaluated with ECMAScript regular expressions (with KiCad's
  anchoring, UTF-8 code-point matching and octal/hex escape rules). When a project uses
  `wxRE_ADVANCED` syntax not matched by ECMAScript (such as `(?i:...)`, `(?i)`, lookbehind
  `(?<=...)`, `\Q...\E`, POSIX classes `[[:alpha:]]` or possessive quantifiers) and wildcard
  matching does not assign the class, HyperDRC marks the check incomplete (`complete: false`,
  exit code 3 if clean) rather than silently missing a class assignment.
- Tuning profiles check named net classes for `missing_tuning_profile` (reported with no board
  items) and apply layer width, differential pair gap and clearance rules with the
  `tuning_profile_track_geometries` severity.

### Text, courtyards and machined layers

- `silk_overlap` checks the gap between silkscreen items. `silk_edge_clearance`
  checks the board edge. `silk_over_copper` checks for mask openings that clip the
  silk. The edge check includes cutouts. A positive minimum web width can
  join adjacent openings before the check for clipped silk.
- `solder_mask_bridge` identifies openings that expose different nets. The checker
  applies the local margins, `solder_mask_expansion` and `bridged_mask` rules.
  For two openings in different footprints, either footprint can permit a bridge.
  KiCad 10.0.9 can give different results between runs if only one permits it.
- `text_height` and `text_thickness` check visible text. The default silkscreen
  limits are 0.8 mm and 0.08 mm. Set `min_text_height` and `min_text_thickness`
  in the project or use custom minimum and maximum rules. A minimum of zero is valid.
  HyperDRC checks the effective pen width of the stroke font.
- For an outline font, the default build checks the saved glyphs in a board text
  box if the text and angle match. Each line must have one literal word with no
  spaces, tabs, escapes or variables.
- The optional build (section 1) can render outline glyphs for plain board text,
  footprint text, fields, text boxes and table cells. If a specified font file
  does not exist, the exit code is 1. If the file lacks the requested family,
  `--font-file` leaves that family unresolved. Use `--font FACE=FILE` to specify
  a substitute.
- If the minimum thickness is positive, HyperDRC needs a resolved font or
  verified saved glyphs. Otherwise the check is incomplete. The check is also
  incomplete for outline text on dimensions and leaders with a positive minimum.
  The saved text can differ from the formatted text. The renderer skips outline
  text containing variables even when the variable check can resolve them.
- HyperDRC expands board, project, sheet and footprint field variables. It reports
  `unresolved_variable` if a variable has no value. Each `${DRC_WARNING ...}`
  marker gives a `generic_warning`. Each `${DRC_ERROR ...}` marker gives a
  `generic_error`. The report includes the message from the marker.
  HyperDRC skips the unresolved variable test on an item with a marker.
  If you set `unresolved_variable` to *ignore* in the project, HyperDRC skips
  all three checks.
- `mirrored_text_on_front_layer` and `nonmirrored_text_on_back_layer` check
  the enabled outer copper, silkscreen, mask and fabrication layers.
- Vias and pads with "remove unused layers" have copper only where something of their net
  connects; elsewhere their bare hole is checked with the copper clearance.
- **Courtyards** (`courtyards_overlap`, `pth_inside_courtyard`, `npth_inside_courtyard`,
  `malformed_courtyard`, `missing_courtyard`): HyperDRC chains footprint courtyard graphics as
  KiCad 10.0.9 does, reports each open gap or self-intersection, shrinks closed courtyards by
  5 µm, checks front against front and back against back (applying custom `courtyard_clearance`
  rules), and checks plated and unplated pad holes against other footprints' courtyards. A
  footprint with `allow_missing_courtyard` is exempt from `missing_courtyard`. Footprints with
  courtyards HyperDRC cannot build identically to KiCad are counted in
  `stats.courtyards_not_checked` and mark the check incomplete.
- **Backdrills, counterbores and countersinks** (`track_on_post_machined_layer`): tracks or
  arcs connected to a via or pad on a bored layer produce one finding per track. On bored
  layers, the track end check uses the bore shape. A zone cannot connect to a pad
  or via on those layers. HyperDRC uses the board stackup to calculate the depth.
  In KiCad's creepage model, a via keeps its full diameter until the bore removes
  all the copper. A pad with copper left uses the bore circle. Copper left around a narrower bore or
  outside KiCad's search box for a wide bore is flagged as incomplete when too close to other
  copper or a rule area.
- **`track_not_centered_on_via`** (ignored by default): reports a track or arc with an end in a
  connected via but not at its centre (0 nm tolerance; cleared if another track ends at the
  centre on that layer; at most one finding per track). For a via with
  different pad diameters, the connection uses the pad on the track layer.
  KiCad tests the endpoint against the widest pad. A point on its radius
  counts as inside. HyperDRC uses the same tests.
- A through via spans the outer copper layers even if the file names an
  inner layer that the board no longer uses. KiCad checks each saved
  padstack diameter and annular width, including those on disabled layers.
  If the drill size is zero, HyperDRC gets the size from the effective net
  class after net propagation. Microvias use `microvia_drill`. Through,
  blind and buried vias use `via_drill`. An explicit size takes precedence.
  If the project defines Default but omits the required field, KiCad checks
  a drill of −1 nm. A class value of zero gives 0 nm. Both give a hole radius
  of 0 nm. The report is incomplete for an unsupported bus expression,
  an invalid drill size or an unstable choice after net propagation.

### Connectivity and zone fills

- A track with an end that touches no pad, via, pour or other track of its net is a
  `track_dangling` finding: one for each track, at the end that is not connected. When one other
  track touches both ends, it counts for one end only, as in KiCad. A pad, via or pour that
  touches both ends counts for both. A pour of another net also counts, as in KiCad.
- KiCad does not connect an arc to a rectangular pad on the axes unless the arc's centre line
  crosses the outline of the pad. Thus an arc that is fully in such a pad, or that only touches
  it with its edge, is a `track_dangling` finding, as in KiCad.
- A via that does not connect at least two layers is a `via_dangling` finding. The other items
  must start on two different layers. A plated pad starts on the front layer. Thus a via that
  touches only a plated pad and a front track dangles, as in KiCad. A pour on an inner layer
  counts as a connection. A via with no net and no connection is not a finding.
- Both types are warnings unless the project gives a different severity. A custom rule with
  `(constraint via_dangling)` changes the severity for the vias it matches, or ignores them.
- A missing connection is an `unconnected_items` error unless the project changes the
  severity. A net with three separate copper clusters needs two connections. A zone
  fill can connect items. An island without an anchor adds no connection.
  Items with no net do not count. Two equally short routes can give different item
  pairs in KiCad and HyperDRC.
- A board graphic connects items on its copper layer. The check uses its strokes
  and fill. A graphic in a footprint does not join the net. An unsupported board
  graphic makes checks for missing connections, dangling items and zone connections
  incomplete. A rule that uses `fromTo()` then stays unapplied.
- `isolated_copper` is a warning for each stored fill with no path to a non-free
  pad of its net. A via alone does not give the fill a connection.
- `starved_thermal` is an error when a thermal relief has too few spokes. The
  default minimum is two. Set `min_resolved_spokes` in the project or use
  `(constraint min_resolved_spokes 3)` in a rule. Zero disables this test.
  The pad can override the connection type and thermal gap. Otherwise pad rules
  take precedence over footprint rules, then local footprint and zone settings.
  Width affects the fill. Refill the board in KiCad after you change it.
  For a custom pad, the checker joins the anchor and primitives before it
  counts spokes. The report marks the check incomplete if the outline cannot
  be built or the geometry exceeds the integer range of the test.

### Copper necks, slivers and zone intersections

- `connection_width` checks narrow connections in the copper of each net on each layer.
  It includes tracks, arcs, pads, vias and saved zone fills. Set `min_connection` in the
  project or use `--min-connection-um N`. A custom rule can set a different minimum.
  With the default settings, KiCad allows 6 µm on each side. For a minimum of 0.2 mm,
  a neck of 0.188 mm passes. A neck of 0.187999 mm can give a warning.
  The report gives the centre in `pos` and the two ends of the measurement in `path`.
  Each neck has its own finding. Several findings can name the same items.
  The report marks the check incomplete if a custom pad curve cannot be converted,
  if a polygon operation fails or if the choice of items can change the finding.
  Copper graphics can select a rule at a neck. They do not add to the measured width.
- `copper_sliver` checks the outer edges of the combined copper on each layer.
  It reports a tip if the angle is less than 20 degrees and the chord is longer
  than 80 µm. KiCad also rejects angles too close to zero. The report gives
  the position of the tip and the angle. The check includes rounded rectangles
  and treats hatched copper graphics as solid. It uses the rotated bounds
  of stroke text and the solid outline of a text box. If HyperDRC cannot read
  all the copper on a layer, it skips that layer and increases `stats.sliver_layers_unchecked`.
- Zone fills are checked as they are in the file: refill your zones in KiCad before checking
  (HyperDRC can't tell a stale fill from a current one). A zone with no fill at all is
  reported as not checked.
- Two zones of one net that have the same priority must not overlap or touch on a layer that both
  are on (`zones_intersect`). KiCad cannot know which one to fill first. Give them different
  priorities, or make one zone of them. The check uses the zone outlines, so it includes zones
  that are not filled. Each shared enabled layer gives one finding. A detail of 50 nm or less
  can change whether two zones meet. HyperDRC accepts gaps over 103 nm and intersections
  confirmed by KiCad's triangle test. It marks the pair incomplete if the detail can still
  change the answer. A shift of 1 nm at a self-crossing can also make the result uncertain.
  Check those zones in KiCad.
  The JSON field `stats.zone_pairs_unchecked` gives the number of these pairs.
- A keepout's "vias" are through vias only (KiCad's meaning); an item barely touching a rule
  area's outline (within the epsilon) isn't in it.

### Rounding, board outlines and older files

- Near a clearance limit, HyperDRC uses KiCad's rounding for turned pads and zone
  fills. If the pad file omits the radius ratio for a chamfered pad, the other
  corners have a radius of one quarter of the shorter side. An explicit zero
  keeps these corners square.
- HyperDRC checks arc tracks and curved edges with KiCad's integer arithmetic near a limit.
  It checks a three-point arc with equal ends and a different midpoint as a circle.
  For a radius of about 1.074 m or more, KiCad can use two chords against a segment.
  HyperDRC uses these chords too. For polygon arcs, it uses KiCad's polygon segments.
  For Bezier curves on Edge.Cuts, it uses the project setting `max_error`.
  HyperDRC reads arcs on Edge.Cuts in the format before KiCad 6. These arcs
  specify a centre, a start point and a signed angle.
  A rounded rectangle on Edge.Cuts makes the check incomplete if it has a fill
  or if its footprint angle is not a multiple of 90 degrees.
  If the selected model uses a positive groove width, a rounded rectangle also makes
  the creepage check incomplete.
- HyperDRC checks copper edge clearance separately on `Edge.Cuts` and `Margin`.
  Both checks give `copper_edge_clearance` findings. KiCad and HyperDRC ignore
  the stroke width on `Edge.Cuts` and keep it on `Margin`.
  Board and footprint graphics on `Margin` do not form the board outline or
  affect creepage paths.
- If an older file has a negative graphic stroke width, KiCad and HyperDRC
  use 0 for a filled graphic and 0.1 mm for an unfilled graphic.
- For copper clearance to Edge.Cuts, KiCad and HyperDRC use the full area of
  solid rectangles and polygons. They use the full disc for solid and hatched
  circles. The fill does not change the creepage path.
- The reader accepts KiCad 6 to 10 and KiCad 11.0.0-rc1 files. In a file older than KiCad 6, HyperDRC does not
  read some arcs, zone fills, layer names and the rules in the board file. The notes give each, and
  `complete` is false. Make a copy, upgrade it with `kicad-cli pcb upgrade` and check the copy.
- Copper keeps its edge clearance from the lines of a graphic on `Edge.Cuts`, and from the
  whole area of a solid graphic (`fill yes`, or a zero-width rectangle or circle with no fill
  flag in older files). Missing, open, too-small, or self-crossing outlines give
  `invalid_outline`. Text on `Edge.Cuts` gives `text_on_edge_cuts`.
- If the outline is missing, HyperDRC puts the marker at the centre of the
  board bounding box. This box includes drawings visible with the CLI defaults.
  HyperDRC expands variables before it measures single-line ASCII text in
  KiCad's regular stroke font. DRC markers expand to empty text. Unresolved
  names remain literal. Unsupported text makes the marker position uncertain
  and the report incomplete. Check `stats.outline_unchecked` and `notes`.

### Pad definitions, layers and schematic checks

- Pad definitions are checked layer by layer (`padstack`, `padstack_invalid`,
  `through_hole_pad_without_hole`), and net-tie drawn copper is checked for shorts between
  ungrouped pads, including on `In1.Cu` on a two-layer board. Ignoring both `padstack`
  and `through_hole_pad_without_hole` skips pad definition checks, including `padstack_invalid`.
  Project severity overrides for `padstack_invalid`, `via_diameter` and `assertion_failure`
  have no effect. Footprints are checked for unknown net-tie pad numbers (`footprint`) and,
  when enabled in project severities, for SMD vs through-hole type mismatches
  (`footprint_type_mismatch`).
- Items on disabled copper layers (tracks, non-through via ends, graphics, text, fields,
  dimensions, targets, tables and board barcodes) give `item_on_disabled_layer`.
- With `--netlist FILE` (from `kicad-cli sch export netlist`), HyperDRC runs all seven
  schematic parity checks (`duplicate_footprints`, `missing_footprint`, `extra_footprint`,
  `net_conflict`, `footprint_symbol_mismatch`, `footprint_filters_mismatch`,
  `footprint_symbol_field_mismatch`) with KiCad's messages.
- For electrical clearance, HyperDRC combines a pair's layer findings.
  An error on any layer gives an error. The outline counts as one item.
  Physical clearance and `zones_intersect` can give findings on each shared layer.

## 5a. Creepage

![A physical path around a board edge, a blocked KiCad path and the physical groove width rule](images/creepage-models-comparison.png)

A `creepage` constraint in a custom rule asks for a minimum distance between two nets
measured along the board's surface, around slots, holes and the board edge, not straight
through the air. HyperDRC checks every pair of nets (copper with no net counts too, as in
KiCad) that a path no longer than the largest creepage any rule asks for could join, and
reports a `creepage` finding when the shortest path is shorter than the rule that applies to
it. There are no default creepage values: only custom rules set them.

Choose one of the following models.

- **Physical (the default).** The two outer faces are one surface joined over the board
  edge and down the walls of slots, cutouts and unplated holes, each the board's thickness
  high (from the board file). Copper of every other net, and floating copper, is crossed for
  free: a path from A to B may jump from A to a third net's track and on to B, and only the
  gaps count. So two nets far apart are still checked when other copper lies between them.
  A via or plated pad on both faces lets a path change face. Floating copper is a bridge
  item by item: two unconnected no-net pads are not one conductor, and a net is measured to
  the nearest floating item it can reach. Inner layers are each checked on their own, with
  other copper free there too. When the rules can ask different amounts on the two outer
  faces (a rule names layers, or looks at the items), each outer face is also searched by
  itself, so a rule for one face is not hidden by a shorter path on the other; a path that
  starts on one face and ends on the other is asked the larger of the two. This is never
  longer than KiCad's measure. On a dense board, a rule
  that applies to every pair of nets reports far more here than in KiCad, because chains of
  short gaps between other nets' copper count; rules usually name the nets that matter
  (high-voltage nets against the rest).
- **KiCad's model (`--creepage-kicad`).** What KiCad 10.0.9 measures: each copper layer on its
  own, only the two nets' copper, and a path may not cross or touch the centre line of any
  track on the layer, nor bend round a track's end. Steps along the board's edge, or from one
  cutout to another, may cross tracks. For two circles, KiCad rounds the centre
  distance to the nearest nm. For two track ends, it keeps the fractional part.
  HyperDRC uses the same calculations in this model. `tools/bench.py` uses
  this model for comparison with KiCad.
- **KiCad's model with a minimum groove width (`--creepage-kicad-groove`).** A project can have a
  minimum groove width (`min_groove_width` in the `.kicad_pro` file, 0 to 25 mm, default 0). KiCad
  10.0.9 reads the value, but uses it only when the line `EnableCreepageSlot=1` is in its
  `kicad_advanced` file. This option gives the result of KiCad with that line. A path then goes
  straight across a slot, a cutout or the gap between two boards of a panel that is narrow enough.
  The width that it crosses counts in the distance, and the middle of the step must be on the board.
  At a round wall, a path that is longer than the width leaves the wall one chord of that width
  before the end. A width of 0 gives the same result as `--creepage-kicad`.

KiCad compares the square of a groove with the square of the setting in a number of 32 bits. Thus
the limit is not the setting, and it is never more than 65.5 µm:

| Setting | A path crosses a groove of up to |
|---|---|
| up to 0.046 mm | the setting |
| 0.1 mm | 37.551 µm |
| 0.2 mm | 36.678 µm |
| 0.5 mm | 29.865 µm |
| 2 mm | 37.222 µm |

For some settings (for example 0.05, 0.25, 0.3, 1 and 1.5 mm), that number is negative in KiCad for
Linux and positive in KiCad for macOS. When the two programs get different distances for a pair of
nets, HyperDRC uses the shorter one. It then says "creepage not fully checked".

What each model does when the project has a minimum groove width above 0 and a creepage rule:

| Option | Result |
|---|---|
| `--creepage-kicad-groove` | The width is used. The run says "creepage not fully checked" where the two KiCad programs do not agree, where the board outline is not closed, and where a rectangle on Edge.Cuts has round corners. |
| `--creepage-kicad` | The width is not used, as in KiCad without the line in `kicad_advanced`. A note says so. |
| neither (the physical model) | The project width applies unless you set a width or a pollution degree. |

A run that says "creepage not fully checked" exits 3 when it finds nothing.

**Groove width in the physical model.** The widths and V-groove rule follow the creepage
measurement rule in IEC 60664-1.
The project sets the minimum width X. If the project has no value, X is zero.
Use one of these options to change X for one run.

| Option | X |
|---|---|
| `--creepage-groove-um N` | N micrometres, rounded to the nearest nanometre. Zero disables the rule. |
| `--pollution-degree 1` | 0.25 mm |
| `--pollution-degree 2` | 1.0 mm |
| `--pollution-degree 3` | 1.5 mm |

These options require the physical model. They do not set the required creepage distance.
Set that distance in the custom rules.

- A path can cross a slot or hole if its width is less than X. At X or more, the path
  goes around it. The full length of an oblique crossing counts. For a positive X,
  the physical model uses the full drill diameter or slot width, including an
  odd number of nanometres.
- At a V-groove whose included angle is less than 80 degrees, an insulating link of
  length X replaces as much of the contour at the tip as possible. If the mouth is
  narrower than or equal to X, the path crosses the mouth. The link itself counts.
  Corners of 80 degrees or more are not bridged.
- A triangular cutout narrower than X in perpendicular width is bridged across. For a
  wider triangular cutout, HyperDRC bridges every corner with an included angle less
  than 80 degrees, or reports an incomplete check if two corner links overlap on a side.
- The link applies on each face. The real walls still connect the two faces.
- The check includes round holes, oval slots, rectangular cutouts, straight U-slots
  whose mouth and bottom are perpendicular to the walls, and V-shaped notches. For
  skewed parallelograms, non-perpendicular U-slots, other curved profiles, complex
  notches or cutouts that it cannot measure, round corners on an Edge.Cuts rectangle,
  or an open outline, HyperDRC reports an incomplete check. A slot drawn with
  two arcs and two sides must have equal semicircular ends and tangent sides.
  For a Bezier edge, both control points must lie on the straight segment
  between the ends. Otherwise the physical groove check is incomplete.
  If centre rounding hides a different end shape, or the angle of a notch
  cannot be distinguished from 80 degrees, the check is incomplete. The
  creepage summary reports `incomplete (groove width)` for these cases.

Either way the rule is KiCad's: with no conditional creepage rule, each pair of nets gets the
value for two plain tracks of those nets; with one, the value for the two items the path
starts and ends on. Of equally short paths, the witnesses are the items with the lowest
uuids. One item pair is reported once, on the first layer where it fails. The report adds the
path to each creepage finding (`path`: its points, mm) and the counts `creepage_pairs` and
`creepage_searches` to `stats`. `--no-creepage` skips creepage: its rules are then listed as
not applied. If no finding counts, that gives exit 3. Without a creepage rule,
`--no-creepage` alone does not make the check incomplete. `--skip creepage` also skips creepage, but it does not change the rules:
a rule with a clearance and a creepage constraint still applies its clearance.

**Creepage table for design review.** Use `--creepage-table FILE` to write a CSV
file. Use `-` for standard output. Both outputs use LF on all platforms.
The table has one row for each rule and net pair that HyperDRC examined.
It supports the physical model and `--creepage-kicad`.

```csv
rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer
```

The margin is the measured distance minus the required distance, in millimetres.
A negative margin means that the pair fails the rule. A shortfall that rounds
to zero is written as `-0.000000`. Check the leading minus sign before converting
the field to a number, since a numeric comparison treats both zeros as equal.
If the search finds no path within its limit, the table gives lower bounds for
the distance and margin.
For example, a 5 mm rule with an 8 mm search limit gives `more than 8.000000`
and `more than 3.000000`. Check the report for incomplete checks before you use
the table.

For a pair on several layers or panel outlines, the table keeps the smallest
measured margin. If no search found a path, it keeps the smallest margin bound.
HyperDRC sorts rows by rule and net names. The output is the same for all thread
counts. If no creepage rule applies, or you disable creepage, the file contains
only the header.

Use `--only creepage` to select this check alone. You can also write a report.
Use a separate output path for each file. Only one can use standard output.
Both files have the same protection against overwriting inputs. The `--format`
option applies only to `--report`.

Both models use copper graphics on the board. Only the physical model uses
footprint drawings and plain stroke text to bridge gaps. A path can end on a rectangular board text
box border or a verified saved glyph without holes. Gaps between separate
glyphs count in the physical model. If a creepage rule applies and the reader
cannot get all the copper geometry, the report says "creepage not fully checked".
The exit code is 3 if there are no findings.

Known differences from KiCad, by design or KiCad's:

- Arc tracks and touching copper. KiCad 10.0.9 doesn't measure these by the surface: it tests
  an arc track's ring and its two end caps apart, so it can find no path from an arc to a
  track that crosses its circle, or a longer one between two arcs (a custom pad's stroked arc
  is measured the same way); where two nets' copper
  overlaps it reports a small number of its own, or nothing (overlapping round pads). With
  `--creepage-kicad`, HyperDRC measures these as KiCad does. The physical model (the default)
  measures the surface distance and gives 0 for touching copper. If a track misses
  the ring of an arc, KiCad 10.0.9 and HyperDRC keep the shortest candidate path.
- For a copper arc near a round hole, KiCad tests the arc against its own
  outer circle and end caps. With a minimum groove width, HyperDRC follows
  this test and also checks the ends of a curved board edge when necessary.
  Without a minimum groove width, an arc near a curved edge or hole can
  cause "creepage not fully checked". HyperDRC then exits 3 when it has
  no finding. For a full copper ring next to a round hole, HyperDRC checks
  KiCad's candidates against its outer circle and end caps. If neither
  gives a path, the check is complete for this pair. Use the physical
  model for the surface distance.
- A path cannot follow a wall through another cutout. The physical model joins
  overlapping polygonal cutouts. If their combined boundary encloses an island
  of board material, HyperDRC checks the island as a separate surface. A path
  can change faces at its rim. On a two-sided board, a curved wall that overlaps another
  cutout near copper can also make the physical check incomplete.
- A cutout that crosses or touches the outer outline makes the creepage check
  incomplete in all models.
- An unplated pad whose hole takes all of its copper is copper with no net in KiCad's creepage check.
  `--creepage-kicad` and `--creepage-kicad-groove` do the same. The physical model does not.
- A path round an unplated hole may cross the centre line of a track that runs through the
  hole, in KiCad and so in KiCad's model here.
- The physical model uses circular arcs for rounded board edges and cutouts.
  It uses chords for copper arcs. The chords increase the copper by at most
  0.1 µm. This can make a path shorter.
- On a panel, each board has its own search if it has copper of both nets.
  Copper outside all outlines has a search without a boundary. With a positive
  minimum groove width, `--creepage-kicad-groove` searches the panel as a whole.

## 5b. Assertions

An `assertion` constraint gives an expression that must be true for each item that the rule
selects:

```
(rule power_vias (condition "A.Type == 'Via' && A.NetClass == 'Power'")
   (constraint assertion "A.Hole >= 0.4mm"))
```

HyperDRC calculates the expression for each selected item. If the expression is false, it reports
an `assertion_failure` with the rule and the item. The results are the same as KiCad's:

- Each assertion rule applies independently. A later rule does not replace an earlier rule.
- `(layer ...)` does not limit an assertion rule. Use `A.Layer` or `L.Layer` in the condition.
- There is no item B.
- A property that an item does not have is not equal to a value and not different from it.
  Thus `A.Width > 0mm` is false for a via.
- An empty expression is true.
- A number without a unit is in nanometres. One such number alone is an error in a condition, but
  not in an assertion.
- The severity `exclusion` gives an error, as in KiCad's report.

KiCad also applies assertions to text, text boxes, tables, dimensions, targets, barcodes and
graphics. HyperDRC checks assertions on outline graphics and copper drawings, including
board and footprint drawings on disabled copper layers.
For an outline rectangle, assertions use the original shape, width and stroke.
A footprint rectangle can have a signed width of −1 nm. The arc start
and end follow KiCad's order, which can differ from the file order.
The edge clearance check uses separate segments for an unfilled rectangle.
Assertions can depend on other drawings or on text properties
that the checker cannot evaluate. In this case HyperDRC reports the failures that it finds
and gives the rule the status `partly applied`. The note "custom rule '...' not fully checked"
tells you which kinds of item are the cause. If there are no violations, the exit code is then 3.

To get a complete check, put the item type in the condition. For example, use
`A.Type == 'Via'`. For the board outline, use `A.Type == 'Graphic' && A.Layer == 'Edge.Cuts'`.

If the expression has a property or a function that HyperDRC does not know, or if it has a syntax
error, the rule is not applied. KiCad reports each selected item for such a rule.

## 6. The JSON report

![Side-by-side comparison of HyperDRC JSON, SARIF 2.1.0, KiCad JSON and KiCad text report formats](images/report-formats-matrix.png)

For all report formats, use a different file from the board, its project, its custom rules
(`.kicad_dru`), input fonts, netlist and baseline. Naming an input as the report target gives exit code 64.
This also protects hard links, symbolic links, explicitly named inputs with standard
input and the adjacent project and rules even when overridden. HyperDRC creates an
exclusive temporary file beside the report and renames it into place after writing.
It retries occupied temporary names. A write or rename failure gives exit code 1.

Here are selected fields from `--report drc.json` for the two tracks in section 2.
The full report also includes the rules, statistics, selected checks and item IDs.

```json
{
  "hyperdrc_version": "0.1.0",
  "source": "board.kicad_pcb",
  "units": "mm",
  "complete": true,
  "counts": {"clearance": 1},
  "exclusions": {"in_project": 0, "excluded": 0, "unconfirmed": 0},
  "notes": ["rules from board.kicad_pro"],
  "violations": [
    {"type": "clearance", "severity": "error", "layer": "F.Cu",
     "actual": 0.15, "gap": 0.15, "required": 0.2, "pos": [5, 5.2]}
  ]
}
```

`exclusions` gives the number of DRC exclusions in the project, of excluded findings and of
findings whose exclusion is not confirmed (section 4a). A finding of the last two kinds has
`"excluded": true` with a `comment`, or `"exclusion_unconfirmed": true`, after its `severity`.
If a custom rule sets `severity` to `exclusion`, its entry in `custom_rules.rules` shows this setting.
If HyperDRC cannot confirm this exclusion for a zone, the active finding has an
`exclusion_rule_index`. This is the index of the rule in that list, starting at zero.
The index distinguishes rules with the same name. The finding keeps the board severity.
`counts` includes the excluded findings only with `--severity-exclusions` or `--severity-all`;
`violations` also has them when there is no severity filter.

With `--baseline FILE` the `baseline` object gives the file and the numbers of
new and known findings. The sum of `new` and `known` equals the total in `counts`.
Each finding has a `known` flag. Review a full, unfiltered report before accepting
it as the next baseline.

The top-level `complete` field is false if HyperDRC could not finish a requested check.
Read this field even when the exit code is 2 or 5. For example, a track can be too narrow on a
board where HyperDRC cannot check all creepage paths. The `notes` list gives the reasons.
The separate `custom_rules.complete` field applies only to the custom rules.

In the summary, JSON descriptions and SARIF messages, HyperDRC usually gives lengths
to three decimal places in mm. It gives text height and thickness to six decimal
places. For other lengths, it uses six when three would hide a difference of
at least 1 nm between a value and its limit.

An item's `net` (and the net in `description`) is the net it was checked with: for a track or
via, its net after net propagation, as KiCad names it in its own findings. A via the file puts
on `HV2` that touches `N1`'s copper with no pad in the group is reported on `N1`. With
`--keep-nets` it is the net in the file.

`checks` lists the finding types that the run checked, and the types that it did not check because
of `--only`, `--skip` or `--no-creepage`. A type with the severity *ignore* in the project stays in
`checked`, but its findings are not reported. `stats` counts only the items that were read.

| JSON field | Meaning |
|---|---|
| `stats.texts` | Number of visible text items. |
| `stats.text_thickness_unchecked` | Items with a positive minimum thickness for which the glyph check is incomplete. |
| `stats.text_thickness_unchecked_uuids` | IDs of these items. This list appears when you supply font options and the count is positive. |
| `stats.text_variables_unchecked` | Number of incomplete variable checks, including any custom drawing sheet that HyperDRC cannot check. |
| `stats.disallow_unchecked` | Number of incomplete `disallow` checks. |
| `stats.physical_unchecked` | 1 if the physical clearance check is incomplete, 0 otherwise. |
| `stats.outline_unchecked` | Number of problems that prevented a full outline check. Read `notes` for the causes. |

For nets with missing connections, `split_clusters` gives the net and the item UUIDs
in each cluster. One zone UUID can occur in several clusters. The optional `zone_links`
list gives the zones that touch the cluster. KiCad can display them as endpoints.

In `custom_rules`, the `status` of a rule is `applied`, `partly applied` (an assertion that can
fail for items that HyperDRC does not read, section 5b) or `not applied`, and `why` gives the
reasons. `complete` is true only if each rule is `applied`.

### Limits and severity filters

`--max-per-type N` limits the size of a report. The report then lists only the first N
findings of each type. These are the same findings, in the same order, as the first N of a run
with no limit. For example, a limit of two removes one of three clearance findings.

```json
{
  "counts": {"clearance": 3, "track_width": 1},
  "max_per_type": 2,
  "removed": {"clearance": 1}
}
```

`removed` gives the number of findings that are not in the list, for each type (`{}` when the
limit removed none). HyperDRC matches the baseline and selects severities before it limits
the list. The limit leaves counts and exit codes unchanged, even with `--max-per-type 0`.
The list can include excluded findings that do not count. A report without the option
does not have these two fields.

With a severity filter, the report has only the findings of the severities that you select.
For example, this report includes only errors.

```json
{
  "included_severities": ["error"],
  "severity_counts": {"error": 3, "warning": 1}
}
```

`included_severities` gives the severities that you selected, with KiCad's names (`error`,
`warning`, `exclusion`). `severity_counts` gives all the findings for each severity, also those
that are not in the report. There, an excluded finding is an `exclusion`. The numbers in
`exclusions` are also for all the findings. `counts` gives only the findings that you selected. A report without
a severity filter does not have these two fields.

### Stage timings

With `--timing` the report also has a `timing` object, right after `threads`: the run's
wall time in seconds (`total`), and the seconds spent in each stage, in this order:

| Key | Stage |
|---|---|
| `map_file` | reading the file into memory, and releasing it (with `--input -`, this includes the wait for the program that writes the board) |
| `scan` | the scan for top-level items, on files of 4 MiB and more read on several threads (0 otherwise: there it is part of `parse`) |
| `parse` | building the S-expression tree, and freeing it once the board is built |
| `build_board` | turning the tree into tracks, vias, pads, footprints and zones, fills excepted |
| `read_fills` | zone fills: their coordinates and polygons |
| `read_rules` | the project file, the custom rules and the baseline |
| `read_netlist` | loading the schematic netlist (zero without `--netlist`) |
| `connectivity` | which items and fills touch, net propagation, via and pad copper layers, missing connections and zone connections |
| `area_classes` | the custom-rule area and courtyard functions, answered for every item |
| `build_shapes` | rule keys, shapes and their boxes |
| `broad_phase` | the grid |
| `narrow_phase` | the pair tests |
| `zones` | zone fills against the shapes, zone against zone, copper slivers and copper connection width |
| `single_item_checks` | track widths, via diameters, drills, annular rings, hole sizes, track angles and lengths, bored track ends, off-centre via ends |
| `dangling` | tracks and vias that connect to nothing |
| `keepouts` | rule areas and `disallow` rules |
| `courtyards` | footprint courtyard building, overlaps, and holes inside courtyards |
| `creepage` | creepage: the board as a surface, and the shortest paths between nets |
| `schematic_parity` | comparing footprints and pad nets with the netlist |
| `sort` | ordering, de-duplication, text variables, physical clearance and severities |
| `write` | formatting the report (writing it to disk comes after, and isn't in it) |

The stages from `connectivity` through `sort` add up to about `seconds`. The
`total` also includes reading and report formatting. The table follows report
order. Single-item checks, dangling items and keepouts run before the broad phase.
Leave `seconds`, `threads` and `timing` out when comparing reports.

### Measurements and item IDs

Distances and positions are in mm. For `track_angle` and `copper_sliver`, `actual`, `gap` and `required` are in
degrees. For `starved_thermal` and `too_many_vias` these fields give whole counts. If present,
`ignored_spokes` gives the number that connect to an isolated island. `missing_tuning_profile`
has an empty `items` array. `stats` also includes `net_lengths_unchecked`,
`pair_gaps_unchecked` and `pair_lengths_unchecked`.
`actual` is more than `required` when a maximum is exceeded. `actual` is clamped at 0
for overlapping items, as in KiCad's reports. An outline font finding gives no measured
width. Its `actual` and `gap` fields are zero. Its description identifies insufficient stroke
weight. `rule` names the custom rule (or keepout) behind a finding, when there is
one. When a finding comes from a custom rule, `rule_index` gives its zero-based index in
`custom_rules.rules`; this distinguishes a custom rule named `""` from board setup constraints
and separates rules with the same name. Item `kind` is `track`, `arc`, `via`, `pad`, `zone`, `footprint`, `graphic`, `text` or `edge`. `layer` is empty when the finding applies to several layers (two through
vias, say). Item `uuid`s match KiCad's, so findings can be matched with a
`kicad-cli pcb drc --format json` report (that is what `tools/bench.py` does). The violation
order is fixed: sorted by type and then by item, identical for any thread count.

## 6a. The SARIF report

`--report drc.sarif --format sarif` writes the findings as a SARIF 2.1.0 file. Upload it to
GitHub code scanning to annotate a pull request. See the [workflow example](CI.md#upload-sarif-with-github-actions).

- Each finding type is a rule, with KiCad's name for the type as its `ruleId`. The file lists all
  the types, also those with no finding.
- `level` is the severity: `error` or `warning`.
- An excluded finding (section 4a) has an entry in `suppressions`, with your comment as its
  `justification`. If HyperDRC cannot confirm an exclusion, the finding has no entry, and it has
  `exclusion_unconfirmed` in `properties`.
- With `--baseline`, each finding has a `baselineState`: `new`, or `unchanged` when the baseline has
  it. The file does not list the findings that are only in the baseline. The baseline itself must be
  a JSON report.
- With a severity filter, the file has only the findings that you select.
- The first item of a finding is its location, and the other items are related locations. A
  location has the line of the item in the board file (`region.startLine`) only when HyperDRC
  knows the line. Each location gives the item's `uuid` and `layer` in `properties`.
- Each result's `properties` hold `layer`, `pos`, `rule` and, when a custom rule matched,
  `rule_index` (its zero-based index in `custom_rules.rules`).
- `partialFingerprints.primaryLocationLineHash` identifies a finding from one run to the next. It
  comes from the type and the `uuid`s of the items. It does not change when other items move or
  when the lines of the file change. GitHub reads only the fingerprint with this name.
- `invocations[0].executionSuccessful` is false when the check is not complete, and the first
  notification then has the level `error`. This agrees with `complete: false` in the JSON
  report. The other notifications are the `notes`.
- The file has no times: it is the same for each run and for any number of threads.

Run HyperDRC in the root folder of the repository, with a relative path to the board:

```bash
hyperdrc --input hardware/board.kicad_pcb --report drc.sarif --format sarif -q
```

GitHub then finds the board file. A relative path stays relative in the report (to
`%SRCROOT%`). An absolute path, or a path with `..`, becomes an absolute `file:` address, which
is different on each computer.

In the text of a message, SARIF writes `{` as `{{` and `}` as `}}`: the net `~{RESET}` is
`~{{RESET}}` in the file. GitHub refuses a file with more than 25,000 findings or more than 10 MB
after compression, and shows at most 5,000 findings. The upload action of GitHub also calculates
a fingerprint from the text of the file. It prints a warning when that value is different, and
keeps the fingerprint of HyperDRC.

## 6b. The report in KiCad's formats

Some tools read the report of `kicad-cli pcb drc`. They can read HyperDRC's findings too:

```bash
hyperdrc --input board.kicad_pcb --report drc.json --format kicad-json
hyperdrc --input board.kicad_pcb --report drc.rpt --format kicad-report
```

`kicad-json` agrees with KiCad's schema `drc.v1.json`. `kicad-report` is KiCad's text report. The
findings, the severities, the descriptions and the items are written as KiCad 10.0.9 writes them.
The report lists selected exclusions first, then errors, then warnings.
Use `--baseline` with HyperDRC JSON or SARIF only. Both KiCad formats give exit code 64
with this option. Only HyperDRC JSON accepts `--timing`.

Read these limits before you use one of these reports as a sign-off:

- **Text box descriptions.** HyperDRC expands variables and preserves explicit
  line breaks. KiCad can also insert line breaks to fit the box, so the same
  finding can show different spacing in its item description.
- **An incomplete check.** KiCad's formats have no field for it. HyperDRC gives a warning on
  stderr. The exit code is 3 if there are no findings or if a `fromTo()` call is ambiguous.
  Read the exit code and stderr, or use
  HyperDRC's own format, which has the `complete` field.
- **Checks that HyperDRC does not have.** `ignored_checks` lists the checks that the project
  ignores, as KiCad does. It also lists each KiCad check that HyperDRC does not do, with
  "(not checked by HyperDRC)" at the end of its description. An empty `unconnected_items` or
  `schematic_parity` list does not show that the board has no such fault.
- **`kicad_version`** is `10.0.9`: the version whose format and rules HyperDRC follows. KiCad did
  not make the report.
- **Severities.** By default, both formats include errors and warnings. Use
  `--severity-exclusions` for exclusions only. Use `--severity-all` for all three.
  Each selected exclusion has its comment, if any. If HyperDRC cannot confirm an exclusion,
  it sends a warning to stderr. The finding still counts at its original severity (section 4a).
- **The number after "actual"** is HyperDRC's distance. KiCad measures some curved shapes as
  polygons, so its number can be different by a small amount. For two zones that overlap,
  HyperDRC gives 0.
- **Creepage.** KiCad's choice of the two items can change from run to run. HyperDRC's choice
  does not change.
- **The rule line of the text report.** For a via's diameter and hole, KiCad can name the net
  class. HyperDRC names the board setup, because it does not read those net class values.

## What it doesn't check yet

- **Text geometry.** The pair checks use KiCad stroke text on copper. The report
  identifies unsupported layouts, knockout text on enabled copper and missing
  outline geometry. Silkscreen checks handle axis-aligned stroke-font knockout
  labels, including the cutouts. The edge check handles these labels on
  disabled copper layers. It also checks the border and glyphs
  of a turned stroke text box on a disabled copper layer.
- **Creepage along unread copper text.** This includes unsupported layouts, glyphs
  with holes and text boxes with a polygon outline, multiple layers or an
  angle that is not a multiple of 90 degrees.
- Physical clearance on unread shapes, including text on a selected layer.
  The report marks the check incomplete if the rule can use these shapes.
- Text variables in a custom drawing sheet. If the file is missing after
  expansion of project and environment variables, KiCad and HyperDRC use the
  default sheet. HyperDRC checks its title block, including the first four
  comments. An existing custom sheet, an embedded sheet or a path that
  HyperDRC cannot resolve reliably makes the check incomplete.
- An assertion that can fail on text or graphics that the checker cannot
  evaluate is partly applied (section 5b).
- **Net-tie footprints.** The report marks the check incomplete for unread
  copper, old fills that KiCad expands, or coordinates outside the supported range.
- **A track near a ring** (the stroke of a circle on a copper layer): HyperDRC gives KiCad's
  answer, and KiCad does not subtract half of the ring's line width from the distance. Make the
  ring from two arcs if you must have the exact clearance.
- **KiCad 11 fields.** The reader reports net chains, custom properties, microvia stacks,
  via stitching, guard zones, copper thieving and non-component pads. It also reports
  missing geometry such as an ellipse on copper or Margin, or a line ending in a courtyard.
  A drill chart or stackup table makes the check incomplete if the table or a cell
  names a copper layer (even a disabled one) or `Edge.Cuts`.
  These notes also apply with `--only`. See the
  [field list](ARCHITECTURE.md#kicad-11-board-fields).
- **Scaled footprints.** A note says so, and the exit code is 3 when there is no violation.
- **Items of an unknown kind.** A newer KiCad can write item kinds that HyperDRC does not
  know. Each one gives the note "unknown item kind" with its name, and the exit code is 3 when
  there is no violation.
- Mask constraints with area conditions and custom mask openings that the checker
  cannot construct. The report gives the number of incomplete mask faces in
  `stats.mask_faces_unchecked`.

`items_not_checked` in the report's `stats` counts unread items on copper layers, the scaled
footprints, items of an unknown kind and unchecked KiCad 11 board fields. Of these, `copper_graphics_not_checked`
counts individual board and footprint graphics the reader skipped on copper layers.
It excludes text and the graphics that the reader can use.
Use a run with all checks selected, since a filtered run may skip reading graphics.

See [ROADMAP.md](ROADMAP.md) for what is planned, and section 4 of [PLAN.md](PLAN.md) for the
order these are coming in.

### Weekly board comparisons

The weekly job compares 37 open hardware boards (`tools/corpus.json`) and five KiCad
regression boards (`tools/kicad_qa.json`) with KiCad 10.0.9. To run only the KiCad set,
use this command with `kicad-cli` on your path.

```bash
python3 tools/corpus.py run --manifest tools/kicad_qa.json --hyperdrc build/hyperdrc --json qa.json
```

The runner downloads the saved board and the specified project and rule files.
Both checkers read the same input. In the KiCad QA table, `unchecked` means the
comparison does not cover that type. A zero means the check ran and found no
violation in scope. This gives no evidence that the check can detect a violation.
A count with ≥ is a lower bound because KiCad reached its reporting limit.

The KiCad set fails if a report is incomplete or if the arc or keepout board
has no finding of its intended type. For open hardware, the runner lists incomplete
checks and compares the findings in scope. A difference or a run error in either
set fails the job. Only full runs outside pull requests can update the shared issue.

## 7. Shrinking a board to isolate a bug

If HyperDRC disagrees with KiCad or crashes on a real board, `tools/shrink_board.py` reduces
the board to a small reproducing case:

```bash
python3 tools/shrink_board.py --hyperdrc build/hyperdrc --out shrunk board.kicad_pcb
python3 tools/shrink_board.py --mode crash --hyperdrc build/hyperdrc --out shrunk board.kicad_pcb
```

The tool removes top-level board items, `Edge.Cuts` pieces, children inside remaining
footprints, custom rules in the sidecar `.kicad_dru` file, and unused net declarations while
the difference or crash remains. Use `--finding-type TYPE` to isolate one finding type in
parity mode, or `--refill-zones` if the input board has unfilled zones. A shrunk copy of a
private board is still private: the tool writes a warning to stderr for every board that is
not listed in `tools/corpus.json`.
