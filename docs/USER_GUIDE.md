# HyperDRC user guide

HyperDRC checks a KiCad board against its design rules in a fraction of the time KiCad's
full DRC takes, so you can re-check after every change. It checks the copper of tracks, arcs,
vias, pads and zone fills against each other, the board outline and rule areas, with the
board's net classes and custom rules (creepage included), and finds exactly what KiCad's DRC
finds for those checks on every board it has been compared on. It is a fast first pass, not
yet a replacement: connectivity, silkscreen, solder mask and courtyard overlap are left to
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

The plugin checks a temporary copy of the board. The copy includes unsaved board edits.
For a named board, the plugin uses the project settings and copies the saved `.kicad_dru`
file if it exists. Save changes to custom rules before you run the check. If the plugin
cannot copy the rules, it shows an error. The result shows the number of violations, the
first 40 violations and the counts of unchecked track joints and lengths.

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
the items with their nets and their line in the board file. The exit code is 0 when clean, 2
when there are violations, and 3 when there are none but the board isn't proven clean (a
custom rule HyperDRC can't apply or can't fully check, a zone KiCad hasn't filled, or a part of a
KiCad 5 file that it doesn't read), so it drops into scripts and pre-commit hooks:

```bash
hyperdrc --input board.kicad_pcb -q || echo "DRC failed"
```

`-v` adds notes (which project and rule files were read, what was skipped or read
approximately) and the time of each stage on stderr. `--timing` puts the same stage times in
the JSON report (section 6).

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
- **Pad and footprint overrides**: a pad's or footprint's own clearance beats every rule but
  the board minimum, as in KiCad; a zone's own clearance raises the clearance around it.
- **Custom rules** in `my_board.kicad_dru` (Board Setup > Custom Rules): applied to every item
  HyperDRC checks, in file order, each match overriding the ones before it. Conditions can use
  net names and classes (`A.NetName == 'USB_*'`, `A.NetClass == 'HV'`, `hasNetclass()`), item
  types and properties (`A.Type == 'Via'`, `A.Pad_Type`, `A.Via_Type`, `A.Width`,
  `A.Fabrication_Property`, `A.Net != B.Net`), layers (`(layer outer)`, `A.existsOnLayer()`),
  footprints (`A.memberOfFootprint('U1')`, `A.Reference`), groups (`A.memberOfGroup('Buck*')`),
  schematic sheets (`A.memberOfSheet('/power/')`, `A.memberOfSheetOrChildren('/power/')`),
  diff pairs (`A.inDiffPair('*')`, `isCoupledDiffPair()`), and areas and courtyards (`A.intersectsArea('underBGA')`,
  `A.enclosedByArea(...)`, `A.insideArea(...)`, `A.intersectsCourtyard('U1')`). The
  constraints checked are `clearance`, `hole_clearance`, `edge_clearance`, `hole_to_hole`,
  `track_width`, `via_diameter`, `hole_size`, `annular_width`, `track_angle`,
  `track_segment_length`, `disallow` and `creepage` (section 5a). A rule using
  something HyperDRC can't evaluate yet (`fromTo()`, `getField()`, text variables, ...)
  is listed in the notes and the report as not applied, and the exit code is 3 instead of 0.
  Use a nonempty string for a group or sheet name. An empty name, a missing name,
  a property such as `A.Reference` or a single number without units can invalidate the file.
  `--no-custom-rules` ignores the file.
- **Rule areas** (keepouts): tracks, vias, pads, copper pours and footprints they bar.

Any rule can be overridden on the command line (`--clearance-um 150`, `--netclass HV=2000`,
...; see `hyperdrc --help`), or the project ignored with `--no-project`. Without a project
the defaults are 0.2 mm clearance, 0.25 mm hole to hole, 0.25 mm hole clearance and 0.5 mm
edge clearance, and the size checks are off.

## 5. How it decides, compared with KiCad

HyperDRC follows KiCad's DRC rules of thumb, so its findings line up with KiCad's:

- Distance rules are relaxed by KiCad's DRC epsilon (0.5 µm): a gap that misses the rule by
  less than that is not a violation.
- Items on the same net never conflict, and that includes two items that have no net.
- Touching or overlapping copper of different nets is a `shorting_items` finding (whichever
  side has no net; two pads only when both have one), or `tracks_crossing` when two straight
  tracks' centre lines meet, rather than a clearance one. As in KiCad, a gap under 1 nm counts
  as touching. If you set shorts to *ignore*, a copper contact can still cause a
  `clearance` finding. If you ignore both copper and hole clearance, the track check does
  not run. The crossing test also requires copper clearance or shorts.
- At a required distance of 0 (an edge or hole clearance of 0), copper exactly touching the
  outline or a hole is a finding only where KiCad's geometry says so: a rectangular or
  polygonal pad or an arc touching the outline is; a track, via or round pad touching it, or
  anything touching a hole, isn't (1 nm over always is).
- A hole clearance finding is only reported for two items that have no copper finding.
- Hole to hole only applies to holes whose layers overlap (never two microvias, never slots);
  holes closer than the epsilon are `holes_co_located`. As in KiCad, neither is checked when
  no hole to hole rule (the board's or a custom rule's) is above 0.
- Microvias are held to the board's microvia minimums (diameter and drill) instead of the
  via ones, and a microvia drill out of range is a `microvia_drill_out_of_range` finding; the
  annular ring minimum applies to them as to any via. (Unit-tested; not yet one of the cases
  compared with KiCad in `tests/kicad`.)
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
- Vias and pads with "remove unused layers" have copper only where something of their net
  connects; elsewhere their bare hole is checked with the copper clearance.
- Zone fills are checked as they are in the file: refill your zones in KiCad before checking
  (HyperDRC can't tell a stale fill from a current one). A zone with no fill at all is
  reported as not checked.
- A keepout's "vias" are through vias only (KiCad's meaning); an item barely touching a rule
  area's outline (within the epsilon) isn't in it.
- HyperDRC uses circular arcs for clearance. KiCad can use chords for an arc in an
  Edge.Cuts polygon or for an arc or circle with a radius of about 1.074 m or more. A three-point
  arc with equal ends and a different midpoint also needs a KiCad check. HyperDRC does not
  read Bezier curves on Edge.Cuts or arcs in the format before KiCad 6. In these
  cases, the report identifies the geometry and sets `complete` to false. Use KiCad
  to check the board. The exit code is 3 without findings and 2 with findings.
- Boards in the formats of KiCad 6 to 10 are read. In a file older than KiCad 6, HyperDRC does not
  read some arcs, zone fills, layer names and the rules in the board file. The notes give each, and
  `complete` is false. Make a copy, upgrade it with `kicad-cli pcb upgrade` and check the copy.
- One finding per pair of items: a board outline made of many pieces counts as one item.
  KiCad reports a pair one time for each layer, with the severity of the rule for that layer.
  If one of the layers has an error, the HyperDRC finding is an error.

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
  cutout to another, may cross tracks. `tools/bench.py` uses it to compare with
  KiCad.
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
  goes around it. The full length of an oblique crossing counts.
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
  or an open outline, HyperDRC reports an incomplete check.

Either way the rule is KiCad's: with no conditional creepage rule, each pair of nets gets the
value for two plain tracks of those nets; with one, the value for the two items the path
starts and ends on. Of equally short paths, the witnesses are the items with the lowest
uuids. One item pair is reported once, on the first layer where it fails. The report adds the
path to each creepage finding (`path`: its points, mm) and the counts `creepage_pairs` and
`creepage_searches` to `stats`. `--no-creepage` skips creepage: its rules are then listed as
not applied and the exit code is 3.

For a design review of a high-voltage board, `--creepage-table FILE` (`-` for stdout) writes
an RFC 4180 CSV file with LF line endings and one row for each rule and net pair that
HyperDRC searched, in both the physical model and `--creepage-kicad`:

```
rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer
```

All distances are in mm with 6 decimal places. `net_a` and `net_b` are ordered by net name
(empty string for copper with no net). When a path is found, `distance_mm` is the shortest
path and `margin_mm` is `distance_mm - required_mm` (negative for a failing pair, zero or
positive for a passing pair). When no path is found within the search limit, `distance_mm` is
`more than <limit>` and `margin_mm` is `more than <limit - required>`. When a rule and net
pair is searched on several layers or panel outlines, the row keeps the tightest result. Rows
are sorted in a fixed sequence by rule name, net names, and layer, so the file is identical
for any thread count. A board with no creepage rules (or with `--no-creepage`) writes only
the header row. `--creepage-table` does not change DRC findings or exit codes.

Creepage depends on all the copper being there, because other copper bridges a path.
Graphics and text on copper layers are not read yet, so on a board that has any (on the board
or in a footprint; hidden text doesn't count) a run with a creepage rule adds the note
"creepage not fully checked" and exits 3 when it finds nothing, not 0.

Known differences from KiCad, by design or KiCad's:

- Arc tracks and touching copper. KiCad 10.0.9 doesn't measure these by the surface: it tests
  an arc track's ring and its two end caps apart, so it can find no path from an arc to a
  track that crosses its circle, or a longer one between two arcs (a custom pad's stroked arc
  is measured the same way); where two nets' copper
  overlaps it reports a small number of its own, or nothing (overlapping round pads). With
  `--creepage-kicad`, HyperDRC measures these as KiCad does. The physical model (the default)
  measures the surface: the true distance, and 0 for touching copper. There are two
  exceptions:
  - From an arc round a curved board edge or a round hole, KiCad's own connection is
    unsound, and HyperDRC doesn't reproduce it. Such a run says "creepage not fully checked"
    and exits 3 when it has no finding. Use the physical model for those paths.
  - Between an arc and a track that doesn't face the arc's ring, KiCad's answer depends on
    memory reuse in KiCad itself. HyperDRC takes the shortest candidate, so it can report a
    distance where KiCad reports none.
- Where two cutouts in Edge.Cuts overlap, HyperDRC can follow the wall of one through the
  other. The distance is then too short in the two models, and a finding can be false.
- An unplated pad whose hole takes all of its copper is copper with no net in KiCad's creepage check.
  `--creepage-kicad` and `--creepage-kicad-groove` do the same. The physical model does not.
- A path round an unplated hole may cross the centre line of a track that runs through the
  hole, in KiCad and so in KiCad's model here.
- Curved board edges, and arc tracks in the physical model, are measured through chords, at
  most 0.1 µm from the true curve and always on the side that shortens a path (the board
  grows, copper grows).
- On a panel with several board outlines, both models search a pair on every board that
  holds copper of both nets, each bounded by its own outline (copper outside every outline
  is searched unbounded).

## 6. The JSON report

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
            "track_lengths_unchecked": 0, "outline_items": 6, "shapes": 34039,
            "pairs_tested": 220935, "footprints": 1125, "pads": 4862, "zones": 131, "zones_not_checked": 0},
  "rules": {"clearance": 0.1, "min_clearance": 0.1, "...": 0},
  "custom_rules": {"file": "board.kicad_dru", "complete": true, "errors": [],
                   "rules": [{"name": "85_ohm_inner", "line": 4, "status": "applied", "why": []}]},
  "counts": {"clearance": 357},
  "notes": ["rules from board.kicad_pro", "custom rules in board.kicad_dru: 5 applied, 0 not applied, ..."],
  "violations": [
    {"type": "clearance", "severity": "error", "actual": 0.09, "required": 0.1, "layer": "In3.Cu",
     "pos": [100.25, 50.0], "description": "clearance: ...",
     "items": [{"kind": "track", "net": "GND", "layer": "In3.Cu", "uuid": "...", "line": 1234},
               {"kind": "via", "net": "+5V", "layer": "F.Cu-B.Cu", "uuid": "...", "line": 2001}]}
  ]
}
```

The top-level `complete` field is false if HyperDRC could not finish a requested check.
Read this field even when the exit code is 2. For example, a track can be too narrow on a
board where HyperDRC cannot check all creepage paths. The `notes` list gives the reasons.
The separate `custom_rules.complete` field applies only to the custom rules.

An item's `net` (and the net in `description`) is the net it was checked with: for a track or
via, its net after net propagation, as KiCad names it in its own findings. A via the file puts
on `HV2` that touches `N1`'s copper with no pad in the group is reported on `N1`. With
`--keep-nets` it is the net in the file.

With `--timing` the report also has a `timing` object, right after `threads`: the run's
wall time in seconds (`total`), and the seconds spent in each stage, in this order:

| Key | Stage |
|---|---|
| `map_file` | reading the file into memory, and releasing it |
| `scan` | the scan for top-level items, on files of 4 MiB and more read on several threads (0 otherwise: there it is part of `parse`) |
| `parse` | building the S-expression tree, and freeing it once the board is built |
| `build_board` | turning the tree into tracks, vias, pads, footprints and zones, fills excepted |
| `read_fills` | zone fills: their coordinates and polygons |
| `read_rules` | the project file and the custom rules |
| `connectivity` | net propagation, and on which layers vias and pads have copper |
| `area_classes` | the custom-rule area and courtyard functions, answered for every item |
| `build_shapes` | rule keys, shapes and their boxes |
| `broad_phase` | the grid |
| `narrow_phase` | the pair tests |
| `zones` | zone fills against the shapes, and zone against zone |
| `single_item_checks` | track widths, via diameters, drills, annular rings, hole sizes, track angles and lengths |
| `keepouts` | rule areas and `disallow` rules |
| `creepage` | creepage: the board as a surface, and the shortest paths between nets |
| `sort` | ordering, de-duplication and severities |
| `write` | formatting the report (writing it to disk comes after, and isn't in it) |

`connectivity` to `sort` are the checker's own stages and add up to `seconds`; all of them add
up to `total`, less a little glue between stages. The stages run in a different order from the
list (single-item checks and keepouts run before the broad phase). Like `seconds` and
`threads`, `timing` describes the run, not the board: leave all three out when comparing two
reports. Without `--timing` the report has no `timing` object.

Distances and positions are in mm; for `track_angle`, `actual`, `gap` and `required` are in
degrees. `actual` is more than `required` when a maximum is exceeded. `actual` is clamped at 0
for overlapping items, as in KiCad's reports. `rule` names the custom rule (or keepout) behind a finding, when there is
one. Item `kind` is `track`, `arc`, `via`, `pad`, `zone`, `footprint` or `edge`. `layer` is empty when the finding applies to several layers (two through
vias, say). Item `uuid`s match KiCad's, so findings can be matched with a
`kicad-cli pcb drc --format json` report (that is what `tools/bench.py` does). The violation
order is fixed: sorted by type and then by item, identical for any thread count.

## What it doesn't check yet

- **Connectivity**: unconnected items, dangling tracks and vias, isolated copper, starved
  thermal reliefs.
- **Graphics and text on copper layers**, on the board or inside footprints (noted in the
  report when present, and creepage then says it is not fully checked), and custom
  `disallow text` / `disallow graphic` rules (reported as not applied).
- Silkscreen, solder mask, courtyard overlap, text and every other non-copper check.
- A few custom rule functions: `fromTo()`, `getField()`, component classes, and the
  `'A'`/`'B'` forms of the area functions. A rule using one is reported as not applied.

See [ROADMAP.md](ROADMAP.md) for what is planned, and section 4 of [PLAN.md](PLAN.md) for the
order these are coming in.
