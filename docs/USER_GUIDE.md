# HyperDRC user guide

HyperDRC checks a KiCad board against its design rules in a fraction of the time KiCad's
full DRC takes, so you can re-check after every change. It checks the copper of tracks, arcs,
vias, pads and zone fills against each other, the board outline and rule areas, with the
board's net classes and custom rules (creepage included), and finds exactly what KiCad's DRC
finds for those checks on every board it has been compared on. It is a fast first pass, not
yet a replacement. Leave silkscreen and solder mask to
KiCad (see [What it doesn't check yet](#what-it-doesnt-check-yet)).

## 1. Get it

Download a release zip for your platform, or build it (see the [README](../README.md#build)).
The release has two zips: `hyperdrc-<version>-<os>.zip` with the command-line binary, and
`hyperdrc-kicad-plugin-<version>-<os>.zip` with the KiCad plugin and the binary inside it.

## 2. Check a board from the PCB editor

1. Unzip the plugin zip into KiCad's scripting plugins folder (in KiCad: **Tools > External
   Plugins > Open Plugin Directory**), so that you have `.../plugins/hyperdrc/action.py` and
   `.../plugins/hyperdrc/bin/hyperdrc`.
2. **Tools > External Plugins > Refresh Plugins**.
3. Click the HyperDRC toolbar button, or **Tools > External Plugins > HyperDRC**.

The plugin keeps one persistent `hyperdrc --serve` process (protocol version 1,
[PROTOCOL.md](PROTOCOL.md)) and one stable temporary folder per open board, so repeated runs
reuse the incremental cache and shut down cleanly when KiCad exits. Each check includes unsaved
board edits. Save changes to the project settings (`.kicad_pro`) and custom rules
(`.kicad_dru`) before a check. The plugin copies these files to its temporary folder. If a copy fails,
the plugin shows an error. The SWIG plugin saves only the board. It tells KiCad to skip
the project settings so the open project keeps its original path.
On a nonempty board, KiCad 10.0.9 can mark the board as modified when
it runs a SWIG action. We saw this even on a read-only board. Neither
the board nor the project file changed on disk.

Board line numbers in findings and IPC markers refer to the live board text for
a direct check and the temporary copy for a file check. KiCad can format the
saved file differently. Use the findings list to locate the items in the editor.

The findings window stays open while you edit the board. Click a finding to select its items.
The SWIG plugin also zooms to the first item. A missing tuning profile has no board item to select.
If the window shows **The check is incomplete** above the violation count, run KiCad's
DRC even if the list is empty. The summary gives the counts of unchecked track joints,
track lengths, net lengths and pad layers that need an annular width check. It
counts skipped items and text with unchecked stroke thickness. It also gives
the reasons for incomplete differential pair and net-tie checks.
If the checker finds that the search order changes the items selected by
`fromTo()`, the summary warns that KiCad can select a different path.
You can turn on **Check in background** even if the list is empty.
The plugin checks again after you pause edits to the board or save changes to either rule
file. Before the window shows a background result, the plugin reads the inputs
again and discards results for earlier edits. If the plugin cannot read the
inputs, it clears the findings list. It checks again when the inputs are available.
On large boards, KiCad and the findings window can pause for several seconds
while KiCad supplies the board. To stop the checks, turn off the option or close
the window. A SWIG check can still be running when you close the window.
If the toolbar reports a check in progress, wait for it to finish and run
HyperDRC again.

For KiCad 10.0.9, the `kicad_plugin/` folder also provides an IPC plugin
manifest (`plugin.json`, `requirements.txt`) and toolbar
action (`toolbar.py`) built on `kicad-python` (`kipy`). Enable the IPC API in
KiCad Preferences and copy the entire `kicad_plugin/` folder into KiCad's IPC plugins
folder. Keep `hyperdrc.png` next to `plugin.json`. KiCad 10.0.9 needs this icon to
show **Run HyperDRC** on the PCB editor toolbar. Put the checker on the PATH or set
`HYPERDRC` to its path. The plugin needs wxPython in its Python environment for the
findings dialog. The plugin's requirements install kicad-python only.
KiCad 10.0.9 on Ubuntu made system wxPython available to the plugin in
our test.

If wxPython is absent, the check still runs. Click the warning icon in
the KiCad 10.0.9 status bar to open **Messages**. Read the latest
**Run HyperDRC** result. It gives the violation count and warns if the
check is incomplete. The number on the icon counts messages from KiCad
and its plugins. It can appear even when there are no violations.

For details without wxPython, open a terminal in the plugin
folder. With kicad-python available and the PCB editor open, run
`python3 hyperdrc/ipc_action.py`. This checks the current board again.
The terminal summary lists up to 40 findings. The exit code is 0
for a clean check, 2 for findings, 3 for an incomplete check
without findings and 1 for an error.

Both the SWIG plugin (`action.py`) and the IPC plugin
(`ipc_action.py`) share `serve_client.py`, `background.py`, and `findings.py` (including the
opt-in **Check in background** toggle; in the SWIG plugin, background `SaveBoard` calls are
marshaled onto the wx UI thread). Selecting a finding in the list selects its items in the
editor. We verified selection and markers with kicad-python 0.9.3 on KiCad 10.0.9.
To place one DRC marker per finding on the board (each message starting with
`HyperDRC`), turn on **Add HyperDRC markers (modifies the open board)** in the findings dialog, pass
`--inject-markers`, or set `HYPERDRC_INJECT_MARKERS=1`. Adding a marker marks the open
board as modified. The plugin reads the board, project and custom rules again
before it starts adding markers. If any input has changed, run a new check.
If you switch boards, run HyperDRC again. The IPC plugin needs a board
filename and a location. It checks the filename, project name and directory
before it clears the selection, selects items or adds each marker. KiCad
10.0.9 handles each check and change as separate requests. It can switch
boards between them. Wait until the plugin finishes adding markers before
you edit the board or open another one. The plugin checks the contents
once for the batch. It leaves any markers already added in place if it stops.
For a finding with board items, the plugin must find every item by ID.
A finding with no items, such as a missing tuning profile, can still have a marker.
The plugin counts a marker only if KiCad returns its ID. If it confirms no
markers, you can retry. Check the board first if a reply was lost. A background
check refreshes the list and leaves existing markers in place. Run KiCad's own DRC to remove them.
If the checker skips a zone fill with a vertex other than `xy`, the
summary identifies the first affected line in the input it checked.

By default, the IPC plugin reads the live board via
`Board.get_as_string()`. If that method is unavailable, the plugin requests a copy with
`Board.save_as()`. To request a copy directly, use `--board-transport save_copy` or set
`HYPERDRC_IPC_TRANSPORT=save_copy`. The destination is a new temporary board path.
The plugin sets `include_project=False` and copies the saved project and rules separately.
It allows up to 120 seconds for an IPC reply on large boards.

To send the live board text to the running checker without writing a board file,
use `--board-transport direct` or set `HYPERDRC_IPC_TRANSPORT=direct`. This option
requires `Board.get_as_string()`. The plugin still copies the settings and rules
to its temporary directory. It uses a temporary board file for older checkers or
when the board exceeds 256 MiB or the request header exceeds 65,536 bytes.
When the checker receives the board over the pipe, the report names the
input `-`. Board lines refer to the text in memory. This mode was slower
in the [Jetson replay](BENCHMARKS.md).

In KiCad 10.0.9 both plugins use the active project's name for settings
and the board's name for custom rules. For example, if project `active` has a board called
`open.kicad_pcb`, the plugin reads `active.kicad_pro` and `open.kicad_dru` from
the project directory. Both plugins monitor these files during background checks.
If the SWIG plugin cannot verify the active project for a named board, it
stops the check. Older SWIG bindings without project lookup use the files
next to the board with the same base name.
If a link to either file has no target, the check fails. Restore the target
or remove the link if you no longer use that file.

**Use the default transport for normal editing.** KiCad 10.0.9 can save changes to the
open project when it writes a board copy. The plugin therefore refuses the copy method
when the project exists in a writable folder. The default `get_as_string` method reads
the open board without saving the project.

## 3. Check a board from the command line

```bash
hyperdrc --input my_board.kicad_pcb
```

```
3 violations (clearance: 1, hole_to_hole: 1, items_not_allowed: 1)
  clearance: 0.150 mm < 0.200 mm on F.Cu at (100.250, 50.000) mm: R7 pad 1 GND (line 1234) / track +5V (line 1250)
  hole_to_hole: 0.200 mm < 0.250 mm at (120.000, 60.000) mm: via GND (line 2001) / via GND (line 2010)
  items_not_allowed: barred by keepout area 'antenna' at (80.000, 20.000) mm: via SIG (line 2044)
not checked yet: 1 zones (not filled)
```

Each line gives the type (KiCad's name for it), the actual distance or size against the
rule (or, for a barred item, the keepout or rule that bars it), the layer, where to look, and
the items with their nets and their line in the board file.

The exit code is 0 if all requested checks finished and there are no violations. It is 2 if
there are violations (see section 4a for exclusions). If a check is incomplete and there are no violations, the exit code
is 3. This can occur if HyperDRC cannot apply or fully check a custom rule, if KiCad did not
fill a zone, if an outline, courtyard, pad, or net tie cannot be fully checked,
if copper is too close to a bore where KiCad does not look, if a KiCad 5 file has
unread rules, if the checker lacks verified glyphs for a minimum text thickness,
if it cannot read an item or the copper geometry of text, if HyperDRC skipped a footprint
because of its scale, or if you omitted a check.

HyperDRC accepts one `(scale 1 1)` inside a single footprint transform. It skips the
footprint pads and graphics if the scale is different, repeated or outside the transform.
It also skips them if the footprint has two transforms. The summary gives the number
of skipped footprints. A scale on a 3D model does not change the copper. KiCad 10.0.9
cannot load a footprint transform.

You can use this command in a script or a pre-commit hook:

```bash
hyperdrc --input board.kicad_pcb -q || echo "DRC failed"
```

`-v` adds notes (which project and rule files were read, what was skipped or read
approximately) and the time of each stage on stderr. `--timing` puts the same stage times in
the HyperDRC JSON report (section 6). See section 6a for SARIF and section 6b for KiCad reports.
See [CI checks](CI.md) for the hook and a GitHub Actions example.

### Only the new findings

A board with known findings gives exit code 2 on each run. To see only what a change added,
keep a report of the board as it was. Then compare with it:

```bash
hyperdrc --input board.kicad_pcb --report baseline.json
# change the board
hyperdrc --input board.kicad_pcb --report drc.json --baseline baseline.json
```

```
1 new violation (clearance: 1), 12 known in the baseline
  clearance: 0.150 mm < 0.200 mm on F.Cu at (100.250, 50.000) mm: R7 pad 1 GND (line 1234) / track +5V (line 1250)
```

- A finding is known when the baseline has one with the same type and the same items. The items are
  compared by their UUIDs. The position, distance, severity and rule can be different. Thus a
  known finding that becomes worse is still known.
- Each finding in the baseline makes one finding known. If two items had one finding of a type
  and now have two, one of the two is new. It is the one that is at a new place.
- Only the new findings are listed on stdout, and only they count for the exit code. The JSON
  report has all the findings (section 6).
- A check that is not complete still gives exit code 3 when there is no new finding.
- An item with no UUID in the board file can't be compared. Its findings are new on each run, and a
  note gives their number.
- Creepage names the two items at the ends of the path. If a change moves the path to different
  items, the finding is new.
- Use the same options and rules for the two runs. A check that the first run did not make gives
  new findings. So does a `--severity` option of the first run: its report does not have the other
  findings.
- A finding that you excluded in KiCad (section 4a) is not a violation, so it is not in the two
  numbers. If you remove the exclusion, the finding is new, because the baseline did not count it.
- The baseline must be a JSON report of HyperDRC. KiCad's reports are not read. If the file can't be
  read, the exit code is 1.
- `--report` can't replace the baseline: the next run would then know the new findings. To accept
  them, copy the new report over the baseline.

A program that has the board as text can send it to standard input, with no temporary file:

```bash
hyperdrc --input - --project my_board.kicad_pro --rules my_board.kicad_dru --report - < my_board.kicad_pcb
```

HyperDRC then finds no file by name. Give the project with `--project`, or use `--no-project`.
Without one of these options the exit code is 64. Give the custom rules with `--rules`. Without
`--rules`, no custom rule is applied, and `custom_rules` in the report is `null`.

### Watch and serve modes

Use `--watch` or `--serve` to keep one `hyperdrc` process running between edits. Both modes
keep the parsed board, connectivity graph, broad-phase grid and findings in memory.

```bash
hyperdrc --watch my_board.kicad_pcb
```

`--watch` checks the board immediately and then polls the board, project and custom rule
files. When a file changes, it writes one JSON line to stdout. When no file changes, it
writes nothing.

```bash
hyperdrc --serve
```

`--serve` speaks the versioned JSON Lines protocol (version 1; full specification in
[PROTOCOL.md](PROTOCOL.md) and JSON Schemas in `docs/schema/`). Send `hello` first, then one
or more `check` requests, and finish with `quit` or EOF:

```json
{"op":"hello","version":1}
{"op":"check","input":"my_board.kicad_pcb"}
{"op":"quit"}
```

For each request above, `--serve` writes one JSON line to stdout and flushes the stream.

- On `hello`: `{"ok":true,"op":"hello","version":1,"hyperdrc_version":"0.1.0"}`. The server
  refuses any unknown or missing version on the first message and closes with exit code `1`.
- On a completed `check`: `{"ok":true,"op":"check","exit_code":0,"report":{...}}` (or
  `exit_code` `2` or `3`). The `report` object matches `--report -` from a full run.
- On `quit`: `{"ok":true,"op":"quit"}` and exits with code `0`.
- On a malformed request or unreadable file: `{"ok":false,"exit_code":1,"code":"...","error":"..."}`
  (with `"op"` when known). After handshake, the session resets cached board state so a bad
  request does not corrupt later checks.

The optional `check_text` operation takes a byte count and explicit project and
rule paths or `null`. Wait for the server to confirm the byte count before
sending the board bytes and a final LF. See [PROTOCOL.md](PROTOCOL.md) for
both replies and the error cases.

Local edits to tracks, arcs, vias or plain footprints parse only the changed top-level
elements and re-check only the affected items, nets and broad-phase pairs. Global edits
(rules, stackup, nets, groups, zones, board edges, courtyards or large changes) trigger a
full re-check automatically. Neither mode accepts `--report`.

### In-process C API

Callers in the same process can link the static library (`hd_capi_static`) or shared
library (`hd_capi`) and include `include/hd/capi.h`. The interface opens a board session
from in-memory text (`hd_session_open`), applies updated board text incrementally
(`hd_session_edit`), updates rules or options (`hd_session_set_rules`,
`hd_session_set_options`), returns the JSON report (`hd_session_check`, freed with
`hd_free`), and closes the handle (`hd_session_close`). HyperDRC holds no global mutable
state, so independent `hd_session` handles run safely in separate threads.
Without one of these options the exit code is 64. Give the custom rules with `--rules`. Without
`--rules`, no custom rule is applied, and `custom_rules` in the report is `null`. Empty input
and input that is cut off are errors (exit code 1). With the same project
and rules, the report is the same as the report for the file, but `source` is `-`.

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

A program that has the board as text can send it to standard input, with no temporary file:

```bash
hyperdrc --input - --project my_board.kicad_pro --rules my_board.kicad_dru --report - < my_board.kicad_pcb
```

HyperDRC then finds no file by name. Give the project with `--project`, or use `--no-project`.
Without one of these options the exit code is 64. Give the custom rules with `--rules`. Without
`--rules`, no custom rule is applied, and `custom_rules` in the report is `null`.

### Watch and serve modes

Use `--watch` or `--serve` to keep one `hyperdrc` process running between edits. Both modes
keep the parsed board, connectivity graph, broad-phase grid and findings in memory.

```bash
hyperdrc --watch my_board.kicad_pcb
```

`--watch` checks the board immediately and then polls the board, project and custom rule
files. When a file changes, it writes one JSON line to stdout. When no file changes, it
writes nothing.

```bash
hyperdrc --serve
```

`--serve` speaks the versioned JSON Lines protocol (version 1; full specification in
[PROTOCOL.md](PROTOCOL.md) and JSON Schemas in `docs/schema/`). Send `hello` first, then one
or more `check` requests, and finish with `quit` or EOF:

```json
{"op":"hello","version":1}
{"op":"check","input":"my_board.kicad_pcb"}
{"op":"quit"}
```

For each request above, `--serve` writes one JSON line to stdout and flushes the stream.

- On `hello`: `{"ok":true,"op":"hello","version":1,"hyperdrc_version":"0.1.0"}`. The server
  refuses any unknown or missing version on the first message and closes with exit code `1`.
- On a completed `check`: `{"ok":true,"op":"check","exit_code":0,"report":{...}}` (or
  `exit_code` `2` or `3`). The `report` object matches `--report -` from a full run.
- On `quit`: `{"ok":true,"op":"quit"}` and exits with code `0`.
- On a malformed request or unreadable file: `{"ok":false,"exit_code":1,"code":"...","error":"..."}`
  (with `"op"` when known). After handshake, the session resets cached board state so a bad
  request does not corrupt later checks.

The optional `check_text` operation takes a byte count and explicit project and
rule paths or `null`. Wait for the server to confirm the byte count before
sending the board bytes and a final LF. See [PROTOCOL.md](PROTOCOL.md) for
both replies and the error cases.

Local edits to tracks, arcs, vias or plain footprints parse only the changed top-level
elements and re-check only the affected items, nets and broad-phase pairs. Global edits
(rules, stackup, nets, groups, zones, board edges, courtyards or large changes) trigger a
full re-check automatically. Neither mode accepts `--report`.

### In-process C API

Callers in the same process can link the static library (`hd_capi_static`) or shared
library (`hd_capi`) and include `include/hd/capi.h`. The interface opens a board session
from in-memory text (`hd_session_open`), applies updated board text incrementally
(`hd_session_edit`), updates rules or options (`hd_session_set_rules`,
`hd_session_set_options`), returns the JSON report (`hd_session_check`, freed with
`hd_free`), and closes the handle (`hd_session_close`). HyperDRC holds no global mutable
state, so independent `hd_session` handles run safely in separate threads.
Without one of these options the exit code is 64. Give the custom rules with `--rules`. Without
`--rules`, no custom rule is applied, and `custom_rules` in the report is `null`. Empty input
and input that is cut off are errors (exit code 1). With the same project
and rules, the report is the same as the report for the file, but `source` is `-`.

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

## 4. Rules

HyperDRC reads `my_board.kicad_pro` next to the board, exactly the file KiCad uses:

- **Board-wide constraints** (Board Setup > Design Rules > Constraints): minimum clearance,
  track width, via diameter, through-hole (via drill), annular width, hole to hole, hole
  clearance, copper to edge clearance, microvia diameter and drill,
  silkscreen text height and stroke thickness.
- **Net classes**: each class's clearance, diff pair gap, microvia diameter and drill sizes, nets
  assigned explicitly, and pattern assignments (wildcards and regular expressions, matched
  case-sensitively against the net name). A wildcard `?` or a regex dot matches one character.
  The recursive matcher accepts up to 256 Unicode characters in each regex
  and net name. For longer inputs, HyperDRC still checks literal names,
  successful wildcard matches and some simple expressions. These include
  anchored text, literal alternatives and one repetition, as in `AX+`,
  `(Aé)+` or `A+[12]`. Other expressions make the report incomplete.
  KiCad adds regex anchors without a group and requires a match at the start.
  For example, `A|B` matches `AXX`. Use `(A|B)` for only `A` and `B`.
  With KiCad 9's multiple classes per net, the
  highest-priority class that sets a value wins. If priorities match, the first class in alphabetical
  order wins. If no class sets the value, HyperDRC uses Default.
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
- **Violation severities** (Board Setup > Violation Severity): types set to *ignore* are not
  reported; *warning* findings are labelled as warnings. A type not listed in the project uses
  KiCad's default (`missing_courtyard` and `track_not_centered_on_via` are ignored by default).
- **Pad and footprint overrides**: a pad's or footprint's own clearance beats every rule but
  the board minimum, as in KiCad; a zone's own clearance raises the clearance around it.
- **Custom rules** in `my_board.kicad_dru` (Board Setup > Custom Rules): applied to every item
  HyperDRC checks, in file order, each match overriding the ones before it. Conditions can use
  net names and classes (`A.NetName == 'USB_*'`, `A.NetClass == 'HV'`, `hasNetclass()`,
  `hasExactNetclass()`), item
  types and properties (`A.Type == 'Via'`, `A.Pad_Type`, `A.Via_Type`, `A.Width`,
  `A.Fabrication_Property`, `A.Net != B.Net`), layers (`(layer outer)`, `A.existsOnLayer()`),
  footprints (`A.memberOfFootprint('U1')`, `A.Reference`), the fields of a footprint
  (`A.getField('Voltage') == '230V'`, see below), groups (`A.memberOfGroup('Buck*')`),
  schematic sheets (`A.memberOfSheet('/power/')`, `A.memberOfSheetOrChildren('/power/')`),
  component classes (`A.hasComponentClass('power')`, `A.ComponentClass == 'power'`, and
  `'${Class:power}'` in place of a footprint's reference),
  diff pairs (`A.inDiffPair('*')`, `isCoupledDiffPair()`), paths (`A.fromTo('U1-1', 'U2-1')`),
  and areas and courtyards (`A.intersectsArea('underBGA')`,
  `A.enclosedByArea(...)`, `A.insideArea(...)`, `A.intersectsCourtyard('U1')`). With `'A'` or
  `'B'` as its argument, an area function asks about that item itself: `A.intersectsArea('B')`
  is true for a track inside the outline of the pour it is checked against, and
  `A.intersectsCourtyard('A')` for a footprint in its own courtyard. KiCad's old names
  `memberOf()`, `insideCourtyard()`, `insideFrontCourtyard()` and `insideBackCourtyard()` work too. The
  constraints checked are `clearance`, `hole_clearance`, `edge_clearance`, `hole_to_hole`,
  `track_width`, `connection_width`, `via_diameter`, `hole_size`, `annular_width`, `track_angle`,
  `track_segment_length`, `length`, `skew` (group and `within_diff_pairs`), `via_count`,
  `diff_pair_gap`, `diff_pair_uncoupled`, `via_dangling` (its severity only), `zone_connection`,
  `min_resolved_spokes`, `thermal_relief_gap`, `text_height`, `text_thickness`, `courtyard_clearance`, `disallow` and `creepage`
  (section 5a) and `assertion` (section 5b).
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
  need the character shapes and make the check incomplete. A rule using
  something HyperDRC can't evaluate yet (text variables, time-domain `length` or `skew` limits, ...)
  is listed in the notes and the report as not applied, and the exit code is 3 instead of 0.
  Use a nonempty string for a group, sheet, component class, area, courtyard or footprint name. An empty name, a missing name,
  a property such as `A.Reference` or a single number without units can invalidate the file.
  A function call with more than 100 arguments invalidates the file.
  `--rules FILE` reads a different file, and `--no-custom-rules` ignores the file.
  `getField()` gives the text of a field only if the item is a footprint, as in KiCad 10. Use it
  in a rule such as `disallow footprint`. For a pad, a track, a via or a zone it gives an empty
  text, also when the item is part of a footprint. A field that the footprint does not have gives
  an empty text too. Write the name of the field exactly, with its capital letters.
- **Component classes**: the classes in the board file, and the classes that the project assigns
  (Board Setup > Component Classes) by reference, footprint, footprint field, side, rotation,
  sheet name or a custom condition. HyperDRC can't evaluate one class for each sheet yet. If the
  project enables sheet component classes, each custom rule that uses component classes is
  reported as not applied.
- **Rule areas** (keepouts): tracks, vias, pads, copper pours and footprints they bar.

Any rule can be overridden on the command line (`--clearance-um 150`, `--netclass HV=2000`,
...; see `hyperdrc --help`), or the project ignored with `--no-project`. If no `.kicad_pro`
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

**Limits.** HyperDRC must calculate the position of KiCad's marker to the nanometre. For some
findings it cannot. If an exclusion in the project names the type and the items of such a finding,
HyperDRC does not guess: the finding stays in the counts and in the exit code, it has
`"exclusion_unconfirmed": true` in the report, and a note gives the number of these findings.
When HyperDRC prints the command-line summary, it also gives a warning on stderr.
This includes findings that the baseline already contains.
If you ask for exclusions but not for the severity of such a finding, HyperDRC cannot tell if the
finding belongs in the report. The check is then not complete (exit code 3).
This applies to

- creepage, except for a direct path between two isolated round pads that HyperDRC can confirm.
  Paths of equal length can end at different points. If the project names a different
  pair of round pads with the same direct distance on the same nets and layer, HyperDRC
  also marks the exclusion as unconfirmed when the marker position and item order match.
- other graphic collisions, dimensions and table cells. For a custom disallow rule,
  HyperDRC checks the position of a board graphic, a footprint line, a footprint
  polygon or a three-point footprint arc. A rotation can put the marker at
  two adjacent nanometres on different systems. HyperDRC keeps the finding
  active in this case. Other footprint graphics stay unconfirmed. Size and mirror checks use
  the anchor of the text, field or text box, including boxes with saved glyphs.
- missing connections. KiCad matches one exclusion at the source position, independent
  of the item IDs. The source can change with the choice of connections.
- length, skew, via count and uncoupled length findings when KiCad can choose
  different items for the marker.
- courtyard findings (`courtyards_overlap`, `pth_inside_courtyard`, `npth_inside_courtyard`,
  `malformed_courtyard`, `missing_courtyard`), tracks on post-machined layers, and
  track ends not centred on a via.
- board and item checks added in Group L (`assertion_failure`, `item_on_disabled_layer`,
  `invalid_outline`, `text_on_edge_cuts`, `padstack`, `padstack_invalid`,
  `through_hole_pad_without_hole`, `footprint`, `footprint_type_mismatch`, and the
  seven schematic parity types).
- other arc track collisions and collisions with a zone, a curved outline piece,
  or a chamfered or custom pad.
- pads, zones and footprints in a keepout, and arc tracks in a keepout.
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

HyperDRC follows KiCad's DRC rules of thumb, so its findings line up with KiCad's:

- For track, via, pad and edge clearance, KiCad reduces the minimum by 0.5 µm
  (the DRC epsilon). Creepage uses the full minimum.
- Copper tracks and vias on the same net do not conflict. This includes tracks
  and vias with no net. Hole spacing applies even on the same net.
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
- A hole clearance finding is only reported for two items that have no copper finding.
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
  KiCad 10.0.9 accepts division by zero. HyperDRC uses the Linux x86-64 result
  of −2147483648. KiCad on macOS arm64 gives 2147483647 for `2 / 0` and zero
  for `0 / 0`. The other rules still apply.
- `fromTo()` selects items on paths between matching pads. You can use it in a rule
  condition or an assertion.
  Unread copper graphics on the board keep these rules from being applied.
  When more than one path connects the pads, KiCad can select different paths
  on successive runs. HyperDRC uses a fixed order. It marks the report
  incomplete if changing the neighbour order changes the answer to a
  `fromTo()` call that a rule evaluates. A skipped branch does not cause
  this warning. HyperDRC tries the reverse order
  and all orders of up to four competing nodes in each connected component.
  It can miss other paths in larger sets.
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
- `text_height` and `text_thickness` check visible text. The default silkscreen
  limits are 0.8 mm and 0.08 mm. Set `min_text_height` and `min_text_thickness`
  in the project or use custom minimum and maximum rules. A minimum of zero is valid.
  HyperDRC checks the effective pen width of the stroke font. For an outline font,
  it checks the saved glyphs in a board text box if the text and angle match.
  Each line must have one literal word with no spaces, tabs, escapes or variables.
  KiCad regenerates glyphs for plain board text and footprint text. Use KiCad for
  those items and for boxes without a valid cache. The report gives the number
  of visible items in `stats.texts`. The field `stats.text_thickness_unchecked`
  counts items with a positive minimum for which the glyph check is incomplete.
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
  If the pad needs a polygon union or the geometry exceeds the integer range
  of the test, the report marks the check incomplete.
- `connection_width` checks narrow connections in the copper of each net on each layer.
  It includes tracks, arcs, pads, vias and saved zone fills. Set `min_connection` in the
  project or use `--min-connection-um N`. A custom rule can set a different minimum.
  With the default settings, KiCad allows 6 µm on each side. For a minimum of 0.2 mm,
  a neck of 0.188 mm passes. A neck of 0.187999 mm can give a warning.
  The report gives the centre in `pos` and the two ends of the measurement in `path`.
  Each neck has its own finding. Several findings can name the same items.
  The report marks the check incomplete if a custom pad curve cannot be converted,
  if a polygon operation fails or if the choice of items can change the rule.
- Zone fills are checked as they are in the file: refill your zones in KiCad before checking
  (HyperDRC can't tell a stale fill from a current one). A zone with no fill at all is
  reported as not checked.
- Two zones of one net that have the same priority must not overlap or touch on a layer that both
  are on (`zones_intersect`): KiCad cannot know which one to fill first. Give them different
  priorities, or make one zone of them. The check uses the zone outlines, so it includes zones
  that are not filled. Each shared enabled layer gives one finding. If the zone boxes overlap
  and an outline has a detail of 50 nm or less (a short edge, a tip, a neck or a gap), HyperDRC
  gives no answer for the pair and marks the check incomplete. It does the same when an outline
  crosses itself and a move of 1 nm changes the answer. Check those zones in KiCad.
  The JSON field `stats.zone_pairs_unchecked` gives the number of these pairs.
- A keepout's "vias" are through vias only (KiCad's meaning); an item barely touching a rule
  area's outline (within the epsilon) isn't in it.
- Near a clearance limit, HyperDRC uses KiCad's rounding for turned pads and zone
  fills. If the pad file omits the radius ratio for a chamfered pad, the other
  corners have a radius of one quarter of the shorter side. An explicit zero
  keeps these corners square.
- HyperDRC checks arc tracks and curved edges with KiCad's integer arithmetic near a limit.
  It checks a three-point arc with equal ends and a different midpoint as a circle.
  For a radius of about 1.074 m or more, KiCad can use two chords against a segment.
  HyperDRC uses these chords too. For polygon arcs, it uses KiCad's polygon segments.
  For Bezier curves on Edge.Cuts, it uses the project setting `max_error`.
  An outline arc in the format before KiCad 6 makes the check incomplete.
  A rounded rectangle on Edge.Cuts also makes the check incomplete if it has a fill
  or if its footprint angle is not a multiple of 90 degrees.
  If the selected model uses a positive groove width, a rounded rectangle also makes
  the creepage check incomplete.
- For copper clearance to Edge.Cuts, KiCad and HyperDRC use the full area of
  solid rectangles and polygons. They use the full disc for solid and hatched
  circles. The fill does not change the creepage path.
- Boards in the formats of KiCad 6 to 10 are read. In a file older than KiCad 6, HyperDRC does not
  read some arcs, zone fills, layer names and the rules in the board file. The notes give each, and
  `complete` is false. Make a copy, upgrade it with `kicad-cli pcb upgrade` and check the copy.
- Copper keeps its edge clearance from the lines of a graphic on `Edge.Cuts`, and from the
  whole area of a solid graphic (`fill yes`, or a zero-width rectangle or circle with no fill
  flag in older files). Missing, open, too-small, or self-crossing outlines give
  `invalid_outline`. Text on `Edge.Cuts` gives `text_on_edge_cuts`.
- Pad definitions are checked layer by layer (`padstack`, `padstack_invalid`,
  `through_hole_pad_without_hole`), and net-tie drawn copper is checked for shorts between
  ungrouped pads. Footprints are checked for unknown net-tie pad numbers (`footprint`) and,
  when enabled in project severities, for SMD vs through-hole type mismatches
  (`footprint_type_mismatch`).
- Items on disabled copper layers (tracks, non-through via ends, graphics, text, fields,
  dimensions, targets, tables and board barcodes) give `item_on_disabled_layer`.
- With `--netlist FILE` (from `kicad-cli sch export netlist`), HyperDRC runs all seven
  schematic parity checks (`duplicate_footprints`, `missing_footprint`, `extra_footprint`,
  `net_conflict`, `footprint_symbol_mismatch`, `footprint_filters_mismatch`,
  `footprint_symbol_field_mismatch`) with KiCad's messages.
- One finding per pair of items: a board outline made of many pieces counts as one item.
  KiCad reports a pair one time for each layer, with the severity of the rule for that layer.
  If one of the layers has an error, the HyperDRC finding is an error.
  For `zones_intersect`, there is one finding per shared layer.

## 5a. Creepage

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

**Groove width in the physical model.** The source is the creepage measurement rule in
IEC 60664-1. Lee confirmed the widths and the V-groove rule on 2026-12-24.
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
not applied and the exit code is 3. When the rule file has no creepage rule, `--no-creepage` does
not change the exit code. `--skip creepage` also skips creepage, but it does not change the rules:
a rule with a clearance and a creepage constraint still applies its clearance.

**Creepage table for design review.** Use `--creepage-table FILE` to write a CSV
file. Use `-` for standard output. The table has one row for each rule and net
pair that HyperDRC searched. It supports the physical model, `--creepage-kicad`
and `--creepage-kicad-groove`.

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
option applies only to `--report`. You cannot use the table with `--serve` or
`--watch`.

Creepage depends on all the copper being there, because other copper bridges a path.
The creepage search does not use graphics and text on copper layers yet. If a board has any
(on the board or in a footprint; hidden text doesn't count), a run with a creepage rule adds
the note "creepage not fully checked" and exits 3 when it finds nothing, not 0.

Known differences from KiCad, by design or KiCad's:

- Arc tracks and touching copper. KiCad 10.0.9 doesn't measure these by the surface: it tests
  an arc track's ring and its two end caps apart, so it can find no path from an arc to a
  track that crosses its circle, or a longer one between two arcs (a custom pad's stroked arc
  is measured the same way); where two nets' copper
  overlaps it reports a small number of its own, or nothing (overlapping round pads). With
  `--creepage-kicad`, HyperDRC measures these as KiCad does. The physical model (the default)
  measures the surface distance and gives 0 for touching copper. If a track misses
  the ring of an arc, KiCad 10.0.9 and HyperDRC keep the shortest candidate path.
- From an arc round a curved board edge or a round hole, KiCad's own connection is
  unsound. HyperDRC reports "creepage not fully checked" and exits 3 when it has
  no finding. For a full copper ring next to a round hole, HyperDRC checks
  KiCad's candidates against its outer circle and end caps. If neither
  gives a path, the check is complete for this pair. Use the physical
  model for the surface distance.
- A path cannot follow a wall through another cutout. The physical model joins
  overlapping polygonal cutouts. If their combined boundary encloses an island
  of board material, HyperDRC keeps the separate cutouts and reports an incomplete
  physical check. On a two-sided board, a curved wall that overlaps another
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
graphics. HyperDRC checks assertions on copper drawings and outline graphics.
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

For all report formats, use a different file from the board, its project, its custom rules
(`.kicad_dru`), any netlist you specify, and the baseline. If the report or its temporary
file (`<report>.hyperdrc-tmp`) names one of these files,
HyperDRC returns exit code 64 before it writes any data. This also applies to hard links
and symbolic links, to files named with `--project`, `--rules` or `--netlist` on standard input, and
to files next to a board even with overrides. If the temporary path already exists,
HyperDRC leaves it untouched and reports a write error.

`--report drc.json` writes:

```json
{
  "hyperdrc_version": "0.1.0",
  "source": "board.kicad_pcb",
  "file_version": "20241229",
  "units": "mm",
  "complete": true,
  "seconds": 0.219,
  "threads": 2,
  "stats": {"track_items": 22151, "vias": 3235, "track_joints_unchecked": 0,
            "track_lengths_unchecked": 0, "annular_widths_unchecked": 0, "connection_width_unchecked": 0, "zone_pairs_unchecked": 0, "sliver_layers_unchecked": 0,
            "outline_items": 6, "shapes": 34039,
            "pairs_tested": 220935, "footprints": 1125, "pads": 4862, "zones": 131, "zones_not_checked": 0, "items_not_checked": 0},
  "rules": {"clearance": 0.1, "min_clearance": 0.1, "...": 0},
  "custom_rules": {"file": "board.kicad_dru", "complete": true, "errors": [],
                   "rules": [{"name": "85_ohm_inner", "line": 4, "status": "applied", "why": []}]},
  "checks": {"checked": ["annular_width", "clearance", "..."], "not_checked": []},
  "counts": {"clearance": 357},
  "exclusions": {"in_project": 2, "excluded": 1, "unconfirmed": 0},
  "notes": ["rules from board.kicad_pro", "custom rules in board.kicad_dru: 5 applied, 0 not applied, ..."],
  "violations": [
    {"type": "clearance", "severity": "error", "actual": 0.09, "required": 0.1, "layer": "In3.Cu",
     "pos": [100.25, 50.0], "description": "clearance: ...",
     "items": [{"kind": "track", "net": "GND", "layer": "In3.Cu", "uuid": "...", "line": 1234},
               {"kind": "via", "net": "+5V", "layer": "F.Cu-B.Cu", "uuid": "...", "line": 2001}]}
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
`violations` also has them when there is no `--severity` option.

With `--baseline FILE` the report also has a `baseline` object, before `counts`. It gives the file
and the number of new and known findings: `"baseline": {"file": "baseline.json", "new": 1, "known": 12}`.
The sum of the two numbers is the sum of `counts`. Each finding then has a `known` field, true or
false, after `severity`. `counts` and `violations` still have the known findings, so this report
can be the next baseline.

The top-level `complete` field is false if HyperDRC could not finish a requested check.
Read this field even when the exit code is 2. For example, a track can be too narrow on a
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

For nets with missing connections, `split_clusters` gives the net and the item UUIDs
in each cluster. One zone UUID can occur in several clusters. The optional `zone_links`
list gives the zones that touch the cluster. KiCad can display them as endpoints.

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
| `sort` | ordering, de-duplication and severities |
| `write` | formatting the report (writing it to disk comes after, and isn't in it) |

`connectivity` to `sort` are the checker's own stages and add up to `seconds`; all of them add
up to `total`, less a little glue between stages. The stages run in a different order from the
list (single-item checks, dangling items and keepouts run before the broad phase). Like `seconds` and
`threads`, `timing` describes the run, not the board: leave all three out when comparing two
reports. Without `--timing` the report has no `timing` object.

In `custom_rules`, the `status` of a rule is `applied`, `partly applied` (an assertion that can
fail for items that HyperDRC does not read, section 5b) or `not applied`, and `why` gives the
reasons. `complete` is true only if each rule is `applied`.

`--max-per-type N` limits the size of a report. The report then lists only the first N
findings of each type. These are the same findings, in the same order, as the first N of a run
with no limit. Two more fields come after `counts`:

```json
  "counts": {"clearance": 357, "creepage": 803482},
  "max_per_type": 199,
  "removed": {"clearance": 158, "creepage": 803283},
```

`removed` gives the number of findings that are not in the list, for each type (`{}` when the
limit removed none). HyperDRC matches the baseline and selects severities before it limits
the list. The limit leaves counts and exit codes unchanged, even with `--max-per-type 0`.
The list can include excluded findings that do not count. A report without the option
does not have these two fields.

With a `--severity` option, the report has only the findings of the severities that you select.
Two more fields come after `exclusions`:

```json
  "included_severities": ["error"],
  "severity_counts": {"error": 357, "warning": 12},
```

`included_severities` gives the severities that you selected, with KiCad's names (`error`,
`warning`, `exclusion`). `severity_counts` gives all the findings for each severity, also those
that are not in the report. There, an excluded finding is an `exclusion`. The numbers in
`exclusions` are also for all the findings. `counts` gives only the findings that you selected. A report without
a `--severity` option does not have these two fields.

Distances and positions are in mm; for `track_angle`, `actual`, `gap` and `required` are in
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

`--report drc.sarif --format sarif` writes the findings as a SARIF 2.1.0 file. GitHub's code
scanning shows such a file on a pull request.

- Each finding type is a rule, with KiCad's name for the type as its `ruleId`. The file lists all
  the types, also those with no finding.
- `level` is the severity: `error` or `warning`.
- An excluded finding (section 4a) has an entry in `suppressions`, with your comment as its
  `justification`. If HyperDRC cannot confirm an exclusion, the finding has no entry, and it has
  `exclusion_unconfirmed` in `properties`.
- With `--baseline`, each finding has a `baselineState`: `new`, or `unchanged` when the baseline has
  it. The file does not list the findings that are only in the baseline. The baseline itself must be
  a JSON report.
- With a `--severity` option, the file has only the findings that you select.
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

- **An incomplete check.** KiCad's formats have no field for it. HyperDRC gives a warning on
  stderr, and the exit code is 3 if there are no findings. Read the exit code and stderr, or use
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

- **Copper geometry of text**, on the board or inside footprints. This includes text boxes,
  tables, dimensions, targets and barcodes. The report lists these items.
- **Creepage along copper graphics and text**: the report says that creepage is not fully
  checked.
- Custom `disallow text` rules, and `disallow graphic` rules that are not limited to copper
  layers (`(layer "F.Cu")`, for example). The report lists them as not applied.
- An assertion that can fail on text or graphics that the checker cannot
  evaluate is partly applied (section 5b).
- **Net-tie footprints.** The report marks the check incomplete for unread
  copper, old fills that KiCad expands, or coordinates outside the supported range.
- **A track near a ring** (the stroke of a circle on a copper layer): HyperDRC gives KiCad's
  answer, and KiCad does not subtract half of the ring's line width from the distance. Make the
  ring from two arcs if you must have the exact clearance.
- **Scaled footprints.** A note says so, and the exit code is 3 when there is no violation.
- **Items of an unknown kind.** A newer KiCad can write item kinds that HyperDRC does not
  know. Each one gives the note "unknown item kind" with its name, and the exit code is 3 when
  there is no violation.
- Silkscreen overlap and clearance and solder mask bridges.

`items_not_checked` in the report's `stats` counts unread items on copper layers, the scaled
footprints and the items of an unknown kind.

See [ROADMAP.md](ROADMAP.md) for what is planned, and section 4 of [PLAN.md](PLAN.md) for the
order these are coming in. Beyond KiCad's bundled demos, `tools/corpus.py` also checks a weekly
corpus of 37 open-hardware boards (`tools/corpus.json`) against KiCad 10.0.9 to catch real-world
format and rule edge cases.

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
