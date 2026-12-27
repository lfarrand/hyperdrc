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
an outline font with a positive minimum and no verified glyphs, text, a barcode, a table, a dimension or a target
on a copper layer, a scaled footprint, an item of an unknown kind, a courtyard that HyperDRC cannot build as KiCad does,
copper too near a bore where KiCad does not look, a part of a
KiCad 5 file that it doesn't read, or a check that you did not select), so it drops into scripts and pre-commit hooks:

```bash
hyperdrc --input board.kicad_pcb -q || echo "DRC failed"
```

`-v` adds notes (which project and rule files were read, what was skipped or read
approximately) and the time of each stage on stderr. `--timing` puts the same stage times in
the JSON report (section 6).

A program that has the board as text can send it to standard input, with no temporary file:

```bash
hyperdrc --input - --project my_board.kicad_pro --rules my_board.kicad_dru --report - < my_board.kicad_pcb
```

HyperDRC then finds no file by name. Give the project with `--project`, or use `--no-project`.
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
  clearance, copper to edge clearance, silkscreen text height and stroke thickness.
- **Net classes**: each class's clearance and diff pair gap, nets assigned explicitly, and
  pattern assignments (wildcards and regular expressions, matched case-sensitively against
  the net name). A wildcard `?` or a regex dot matches one character.
  The recursive matcher accepts up to 256 Unicode characters in each regex
  and net name. For longer inputs, HyperDRC still checks literal names,
  successful wildcard matches and some simple expressions. These include
  anchored text, literal alternatives and one repetition, as in `AX+`,
  `(Aé)+` or `A+[12]`. Other expressions make the report incomplete.
  KiCad adds regex anchors without a group and requires a match at the start.
  For example, `A|B` matches `AXX`. Use `(A|B)` for only `A` and `B`.
  With KiCad 9's multiple classes per net, the highest-priority class
  that sets a clearance wins. For equal priorities, the first class in alphabetical
  order wins. If no class sets a clearance, HyperDRC uses Default.
  HyperDRC uses the same method to find the diff pair gap.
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
  footprints (`A.memberOfFootprint('U1')`, `A.Reference`), groups (`A.memberOfGroup('Buck*')`),
  schematic sheets (`A.memberOfSheet('/power/')`, `A.memberOfSheetOrChildren('/power/')`),
  diff pairs (`A.inDiffPair('*')`, `isCoupledDiffPair()`), paths (`A.fromTo('U1-1', 'U2-1')`),
  and areas and courtyards (`A.intersectsArea('underBGA')`,
  `A.enclosedByArea(...)`, `A.insideArea(...)`, `A.intersectsCourtyard('U1')`). The
  constraints checked are `clearance`, `hole_clearance`, `edge_clearance`, `hole_to_hole`,
  `track_width`, `via_diameter`, `hole_size`, `annular_width`, `track_angle`,
  `track_segment_length`, `length`, `skew` (group and `within_diff_pairs`), `via_count`,
  `diff_pair_gap`, `diff_pair_uncoupled`, `via_dangling` (its severity only), `zone_connection`,
  `min_resolved_spokes`, `thermal_relief_gap`, `text_height`, `text_thickness`, `courtyard_clearance`, `disallow` and `creepage`
  (section 5a).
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
  something HyperDRC can't evaluate yet (`getField()`, text variables, time-domain `length` or `skew` limits, ...)
  is listed in the notes and the report as not applied, and the exit code is 3 instead of 0.
  Use a nonempty string for a group or sheet name. An empty name, a missing name,
  a property such as `A.Reference` or a single number without units can invalidate the file.
  A function call with more than 100 arguments invalidates the file.
  `--rules FILE` reads a different file, and `--no-custom-rules` ignores the file.
- **Rule areas** (keepouts): tracks, vias, pads, copper pours and footprints they bar.

Any rule can be overridden on the command line (`--clearance-um 150`, `--netclass HV=2000`,
...; see `hyperdrc --help`), or the project ignored with `--no-project`. If no `.kicad_pro`
file exists next to the board (and `--no-project` is not given), HyperDRC uses KiCad's
default board setup rules (0.2 mm clearance, 0.2 mm track width, 0.5 mm via diameter,
0.3 mm via drill, 0.1 mm annular width, 0.2 mm microvia diameter, 0.1 mm microvia drill,
0.25 mm hole to hole, 0.25 mm hole clearance, 0.5 mm edge clearance, 0.8 mm silkscreen
text height and 0.08 mm silkscreen text thickness). With `--no-project`,
the defaults are 0.2 mm clearance, 0.25 mm hole to hole, 0.25 mm hole clearance, 0.5 mm
edge clearance, 0.8 mm silkscreen text height and 0.08 mm silkscreen text thickness,
and the track and via size checks are off unless set on the command line.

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
- Microvias are held to the board's microvia minimums (diameter and drill) instead of the
  via ones, and a microvia drill out of range is a `microvia_drill_out_of_range` finding; the
  annular ring minimum applies to them as to any via. See `via_class_drill` in
  `tests/kicad`.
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
- `fromTo()` selects items on paths between matching pads.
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
- A through via spans the outer copper layers even if its layer pair names
  a removed inner layer. A disabled endpoint on another via type makes the
  check incomplete. A disabled padstack rule layer also makes it incomplete.
  This includes the inner entry of a grouped padstack on a two-layer board.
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
- Zone fills are checked as they are in the file: refill your zones in KiCad before checking
  (HyperDRC can't tell a stale fill from a current one). A zone with no fill at all is
  reported as not checked.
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
  cutout to another, may cross tracks. For two circles, KiCad rounds the centre
  distance to the nearest nm. For two track ends, it keeps the fractional part.
  HyperDRC uses the same calculations in this model. `tools/bench.py` uses
  this model for comparison with KiCad.

Either way the rule is KiCad's: with no conditional creepage rule, each pair of nets gets the
value for two plain tracks of those nets; with one, the value for the two items the path
starts and ends on. Of equally short paths, the witnesses are the items with the lowest
uuids. One item pair is reported once, on the first layer where it fails. The report adds the
path to each creepage finding (`path`: its points, mm) and the counts `creepage_pairs` and
`creepage_searches` to `stats`. `--no-creepage` skips creepage: its rules are then listed as
not applied and the exit code is 3. When the rule file has no creepage rule, `--no-creepage` does
not change the exit code. `--skip creepage` also skips creepage, but it does not change the rules:
a rule with a clearance and a creepage constraint still applies its clearance.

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
  no finding. Use the physical model for those paths.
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
            "pairs_tested": 220935, "footprints": 1125, "pads": 4862, "zones": 131, "zones_not_checked": 0, "items_not_checked": 0},
  "rules": {"clearance": 0.1, "min_clearance": 0.1, "...": 0},
  "custom_rules": {"file": "board.kicad_dru", "complete": true, "errors": [],
                   "rules": [{"name": "85_ohm_inner", "line": 4, "status": "applied", "why": []}]},
  "checks": {"checked": ["annular_width", "clearance", "..."], "not_checked": []},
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
| `read_rules` | the project file and the custom rules |
| `connectivity` | which items and fills touch, net propagation, via and pad copper layers, missing connections and zone connections |
| `area_classes` | the custom-rule area and courtyard functions, answered for every item |
| `build_shapes` | rule keys, shapes and their boxes |
| `broad_phase` | the grid |
| `narrow_phase` | the pair tests |
| `zones` | zone fills against the shapes, and zone against zone |
| `single_item_checks` | track widths, via diameters, drills, annular rings, hole sizes, track angles and lengths, bored track ends, off-centre via ends |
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

`--max-per-type N` limits the size of a report. The report then lists only the first N
findings of each type. These are the same findings, in the same order, as the first N of a run
with no limit. Two more fields come after `counts`:

```json
  "counts": {"clearance": 357, "creepage": 803482},
  "max_per_type": 199,
  "removed": {"clearance": 158, "creepage": 803283},
```

`removed` gives the number of findings that are not in the list, for each type (`{}` when the
limit removed none). `counts` always gives all the findings, so the list has `counts` minus
`removed` findings of a type. The exit code does not change: it is 2 when there are findings,
also with `--max-per-type 0`, which lists none. A report without the option does not have these
two fields.

Distances and positions are in mm; for `track_angle`, `actual`, `gap` and `required` are in
degrees. For `starved_thermal` and `too_many_vias` these fields give whole counts. If present,
`ignored_spokes` gives the number that connect to an isolated island. `missing_tuning_profile`
has an empty `items` array. `stats` also includes `net_lengths_unchecked`,
`pair_gaps_unchecked` and `pair_lengths_unchecked`.
`actual` is more than `required` when a maximum is exceeded. `actual` is clamped at 0
for overlapping items, as in KiCad's reports. An outline font finding gives no measured
width. Its `actual` and `gap` fields are zero. Its description identifies insufficient stroke
weight. `rule` names the custom rule (or keepout) behind a finding, when there is
one. Item `kind` is `track`, `arc`, `via`, `pad`, `zone`, `footprint`, `graphic`, `text` or `edge`. `layer` is empty when the finding applies to several layers (two through
vias, say). Item `uuid`s match KiCad's, so findings can be matched with a
`kicad-cli pcb drc --format json` report (that is what `tools/bench.py` does). The violation
order is fixed: sorted by type and then by item, identical for any thread count.

## What it doesn't check yet

- **Copper geometry of text**, on the board or inside footprints. This includes text boxes,
  tables, dimensions, targets and barcodes. The report lists these items.
- **Creepage along copper graphics and text**: the report says that creepage is not fully
  checked.
- Custom `disallow text` rules, and `disallow graphic` rules that are not limited to copper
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
- Silkscreen overlap and clearance and solder mask bridges.
- A few custom rule functions: `getField()`, component classes, and the
  `'A'`/`'B'` forms of the area functions. A rule using one is reported as not applied.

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
