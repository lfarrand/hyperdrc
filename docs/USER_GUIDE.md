# HyperDRC user guide

HyperDRC checks a KiCad board against its design rules in a fraction of the time KiCad's
full DRC takes, so you can re-check after every change. It is a fast first pass, not yet a
replacement: it checks tracks, arcs, vias and the board outline, and leaves pads, zones,
footprint graphics and custom rules to KiCad (see [What it doesn't check yet](#what-it-doesnt-check-yet)).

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

It checks the board as it is in the editor, unsaved edits included (a temporary copy is
checked; your files are not touched), against the rules in the project, and shows how many
violations it found and the first 40 of them.

## 3. Check a board from the command line

```bash
hyperdrc --input my_board.kicad_pcb
```

```
2 violations (clearance: 1, hole_to_hole: 1)
  clearance: 0.150 mm < 0.200 mm on F.Cu at (100.250, 50.000) mm: track GND (line 1234) / track +5V (line 1250)
  hole_to_hole: 0.200 mm < 0.250 mm at (120.000, 60.000) mm: via GND (line 2001) / via GND (line 2010)
not checked yet: 71 footprints, 12 zones
```

Each line gives the type (KiCad's name for it), the actual distance or size against the
rule, the layer, where to look, and the two items with their nets and their line in the
board file. The exit code is 0 when clean and 2 when there are violations, so it drops into
scripts and pre-commit hooks:

```bash
hyperdrc --input board.kicad_pcb -q || echo "DRC failed"
```

`-v` adds notes (which project file was read, what was skipped) and timing on stderr.

## 4. Rules

HyperDRC reads `my_board.kicad_pro` next to the board, exactly the file KiCad uses:

- **Board-wide constraints** (Board Setup > Design Rules > Constraints): minimum clearance,
  track width, via diameter, through-hole (via drill), annular width, hole to hole, hole
  clearance and copper to edge clearance.
- **Net classes**: each class's clearance and diff pair gap, nets assigned explicitly, and
  pattern assignments (wildcards and regular expressions, matched case-sensitively against
  the whole net name). With KiCad 9's multiple classes per net, the highest-priority class
  that sets a clearance wins; otherwise Default.
- **Diff pair gaps**: within a differential pair (nets named like `USB_DP`/`USB_DN`,
  `CLK+`/`CLK-`, `TX_P_1`/`TX_N_1`), a class's diff pair gap replaces its clearance when it
  is smaller, as KiCad does.
- **Violation severities** (Board Setup > Violation Severity): types set to *ignore* are not
  reported; *warning* findings are labelled as warnings.

Any rule can be overridden on the command line (`--clearance-um 150`, `--netclass HV=2000`,
...; see `hyperdrc --help`), or the project ignored with `--no-project`. Without a project
the defaults are 0.2 mm clearance, 0.25 mm hole to hole, 0.25 mm hole clearance and 0.5 mm
edge clearance, and the size checks are off.

## 5. How it decides, compared with KiCad

HyperDRC follows KiCad's DRC rules of thumb, so its findings line up with KiCad's:

- Distance rules are relaxed by KiCad's DRC epsilon (0.5 µm): a gap that misses the rule by
  less than that is not a violation.
- Items on the same net never conflict, and that includes two items that have no net.
- Overlapping copper of different nets is a `shorting_items` finding, or `tracks_crossing`
  when two straight tracks' centre lines meet, rather than a clearance one.
- A hole clearance finding is only reported for two items that have no copper finding.
- Hole to hole only applies to vias whose layers overlap; holes closer than the epsilon are
  `holes_co_located`.
- Arcs are exact (no polyline approximation), so tight arc-to-arc gaps are measured to the
  nanometre.
- One finding per pair of items: a board outline made of many pieces counts as one item.

## 6. The JSON report

`--report drc.json` writes:

```json
{
  "hyperdrc_version": "0.1.0",
  "source": "board.kicad_pcb",
  "file_version": "20241229",
  "units": "mm",
  "seconds": 0.021,
  "threads": 8,
  "stats": {"track_items": 22151, "vias": 3235, "outline_items": 6, "shapes": 28627,
            "pairs_tested": 263405, "footprints_not_checked": 950, "zones_not_checked": 120},
  "rules": {"clearance": 0.1, "min_clearance": 0.1, "...": 0},
  "counts": {"clearance": 31},
  "notes": ["rules from board.kicad_pro", "custom rules in board.kicad_dru are not applied yet"],
  "violations": [
    {"type": "clearance", "severity": "error", "actual": 0.09, "required": 0.1, "layer": "In3.Cu",
     "pos": [100.25, 50.0], "description": "clearance: ...",
     "items": [{"kind": "track", "net": "GND", "layer": "In3.Cu", "uuid": "...", "line": 1234},
               {"kind": "via", "net": "+5V", "layer": "F.Cu-B.Cu", "uuid": "...", "line": 2001}]}
  ]
}
```

Distances and positions are in mm. `actual` is clamped at 0 for overlapping items, as in
KiCad's reports. `layer` is empty when the finding applies to several layers (two through
vias, say). Item `uuid`s match KiCad's, so findings can be matched with a
`kicad-cli pcb drc --format json` report (that is what `tools/bench.py` does). The violation
order is fixed: sorted by type and then by item, identical for any thread count.

## What it doesn't check yet

- **Pads and footprints**: pad clearances, pad holes, footprint copper and graphics,
  courtyards. The report counts the footprints skipped.
- **Zones**: copper pours (and their clearances, starved thermals, isolated copper) and rule
  areas (keepouts). The report counts the zones skipped.
- **Custom rules** in `board.kicad_dru`: reported as a note when the file exists. Boards that
  rely on them (for example to allow tighter clearances under a BGA) will show findings that
  KiCad's custom rules would waive.
- **Microvia size rules** (they have their own minimums): microvias are still checked for
  clearance, but not for diameter or drill.
- **Connectivity**: unconnected items, dangling tracks and vias.
- Per-layer via sizes from KiCad 9 padstacks: the main size is used (noted in the report).
- Silkscreen, solder mask, text, courtyard and every other non-copper check.

See [ROADMAP.md](ROADMAP.md) for the order these are coming in.
