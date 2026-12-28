# HyperDRC user guide

HyperDRC checks a KiCad board against its design rules in a fraction of the time KiCad's
full DRC takes, so you can re-check after every change. It checks the copper of tracks, arcs,
vias, pads and zone fills against each other, the board outline and rule areas, with the
board's net classes and custom rules (creepage included), and finds exactly what KiCad's DRC
finds for those checks on every board it has been compared on. It is a fast first pass, not
yet a replacement: connectivity, custom solder mask constraints and courtyard overlap are left to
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
custom rule HyperDRC can't apply or can't fully check, a zone KiCad has not filled,
an outline font with a positive minimum thickness, unsupported text, a barcode, a table, a dimension or a target
on a copper layer, a scaled footprint, or an item of an unknown
kind), so it drops into scripts and pre-commit hooks:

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
  clearance, copper to edge clearance, silkscreen clearance, text height and stroke thickness.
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
  `track_segment_length`, `silk_clearance`, `text_height`, `text_thickness`, `disallow` and `creepage` (section 5a).
  Text rules can use `A.Width`, `A.Height`, `A.Thickness`, `A.Auto_Thickness`,
  `A.Bold`, `A.Italic`, `A.Mirrored` and `A.Knockout`. Area conditions on text
  need a rule that names copper layers. A rule using
  something HyperDRC can't evaluate yet (`fromTo()`, `getField()`, text variables, ...)
  is listed in the notes and the report as not applied, and the exit code is 3 instead of 0.
  Use a nonempty string for a group or sheet name. An empty name, a missing name,
  a property such as `A.Reference` or a single number without units can invalidate the file.
  `--no-custom-rules` ignores the file.
- **Rule areas** (keepouts): tracks, vias, pads, copper pours and footprints they bar.

You can override some rules on the command line (`--clearance-um 150`, `--netclass HV=2000`,
...). Use `--no-project` to ignore the project. Without a project
the defaults are 0.2 mm clearance, 0.25 mm hole to hole, 0.25 mm hole clearance and 0.5 mm
edge clearance. The silkscreen text limits are 0.8 mm for height and 0.08 mm for thickness.
The track and via size checks are off.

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
- `solder_mask_bridge` checks both faces. The board sets the minimum width of
  mask between openings. A pad margin overrides the footprint margin. The
  footprint margin overrides the board margin. The project sets the clearance
  from an opening to other copper. Fill zones in KiCad before you run this check.
  HyperDRC applies the board and footprint permissions for solder mask bridges.
  It also checks which side of each via has a mask cover. A custom
  `solder_mask_expansion`, `bridged_mask` or `solder_mask_sliver` constraint
  makes the check incomplete. Other constraints in the same rule still apply.
- On copper layers, HyperDRC checks the strokes of board and footprint text, visible
  fields and rectangular text boxes. It checks clearance to other copper, holes and board
  edges. Custom text bans on copper layers also apply to hidden copper text items.
- `silk_overlap` checks the spacing between silkscreen items on the same face.
  Set `min_silk_clearance` in the project. The default is 0 mm. Two graphics
  in the same footprint or two board graphics are exempt. Labels still count.
- `silk_edge_clearance` checks the board outline, cutouts, Margin and non-plated
  slots. `silk_over_copper` checks individual solder mask openings when the
  minimum mask web width is zero, and heals narrow webs into a combined mask
  polygon when it is positive. A tented via has no opening on the covered face.
  Custom `silk_clearance` rules apply across all KiCad target layers (silkscreen,
  mask, adhesive, paste, courtyard, fabrication, outer copper, Edge.Cuts and
  Margin) and evaluate area and courtyard conditions.
- `text_height` and `text_thickness` check visible text. The default silkscreen
  limits are 0.8 mm and 0.08 mm. Set `min_text_height` and `min_text_thickness`
  in the project or use custom minimum and maximum rules. A minimum of zero is valid.
  HyperDRC checks the effective pen width of the stroke font. The report gives the
  number of visible items in `stats.texts`. The field `stats.text_thickness_unchecked`
  counts text items with an outline font and a positive minimum. Use KiCad to check these glyphs.
- `mirrored_text_on_front_layer` and `nonmirrored_text_on_back_layer` check
  the enabled outer copper, silkscreen, mask and fabrication layers.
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

It measures one of two ways:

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

Either way the rule is KiCad's: with no conditional creepage rule, each pair of nets gets the
value for two plain tracks of those nets; with one, the value for the two items the path
starts and ends on. Of equally short paths, the witnesses are the items with the lowest
uuids. One item pair is reported once, on the first layer where it fails. The report adds the
path to each creepage finding (`path`: its points, mm) and the counts `creepage_pairs` and
`creepage_searches` to `stats`. `--no-creepage` skips creepage: its rules are then listed as
not applied and the exit code is 3.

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
            "pairs_tested": 829305, "footprints": 1125, "pads": 4862, "zones": 131, "zones_not_checked": 0, "items_not_checked": 0},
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
| `scan` | the serial scan for top-level items, on files of 4 MB and more read on several threads (0 otherwise: there it is part of `parse`) |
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
one. Item `kind` is `track`, `arc`, `via`, `pad`, `zone`, `footprint`, `graphic`, `text` or `edge`. `layer` is empty when the finding applies to several layers (two through
vias, say). Item `uuid`s match KiCad's, so findings can be matched with a
`kicad-cli pcb drc --format json` report (that is what `tools/bench.py` does). The violation
order is fixed: sorted by type and then by item, identical for any thread count.

A solder mask bridge normally names two items. An opening without copper or
a free pad can expose two other items on different nets. In this case the
report names the opening and both items. The three distance fields are zero
for this case. KiCad 10.0.9 writes only the first two IDs in its JSON report.

## What it doesn't check yet

- **Connectivity**: unconnected items, dangling tracks and vias, isolated copper, starved
  thermal reliefs.
- **Unsupported text on copper or solder mask.** This includes knockout and outline text, variables,
  complex markup and boxes at non-cardinal angles. See [ROADMAP.md](ROADMAP.md) for
  all limits. The report also lists tables, dimensions, targets and barcodes on copper.
- **Creepage along copper graphics and text**: the report says that creepage is not fully
  checked.
- Custom `disallow text` and `disallow graphic` rules that are not limited to copper
  layers (`(layer "F.Cu")`, for example). The report lists them as not applied.
- **Net-tie footprints.** The checker can use one zone fill on a layer if the fill has the
  same boundary as the zone and there are no other copper graphics on that layer of the
  footprint. For older fills that KiCad expands, other unsupported fills, or a pad inside
  a loop of several graphics, the report says
  "net-tie pad groups not fully checked".
- **A track near a ring** (the stroke of a circle on a copper layer): HyperDRC gives KiCad's
  answer, and KiCad does not subtract half of the ring's line width from the distance. Make the
  ring from two arcs if you must have the exact clearance.
- **Scaled footprints.** A note says so, and the exit code is 3 when there is no violation.
- **Items of an unknown kind.** A newer KiCad can write item kinds that HyperDRC does not
  know. Each one gives the note "unknown item kind" with its name, and the exit code is 3 when
  there is no violation.
- Custom solder mask constraints and courtyard overlap.
- Zones on silk or mask, unsupported text geometry and knockout interiors.
  A custom `silk_clearance` rule that targets a non-copper layer with
  unsupported text or a non-rule-area zone marks the check incomplete.
- A few custom rule functions: `fromTo()`, `getField()`, component classes, and the
  `'A'`/`'B'` forms of the area functions. A rule using one is reported as not applied.

`items_not_checked` in the report's `stats` counts unread items on copper layers, the scaled
footprints and the items of an unknown kind.

See [ROADMAP.md](ROADMAP.md) for what is planned, and section 4 of [PLAN.md](PLAN.md) for the
order these are coming in.
