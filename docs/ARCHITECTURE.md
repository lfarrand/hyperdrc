# Architecture

HyperDRC is a C++20 library (`hd_core`) with a thin CLI (`hyperdrc`). Everything is in
namespace `hd`; units are nanometres held as `double` (KiCad's internal unit is the integer
nanometre, and every value read from a file is rounded to one).

```
 board.kicad_pcb ─► sexpr ─► board ─┐
 board.kicad_dru ─► dru (rules) ────┼─► connectivity ─► drc ─► report (text / JSON)
 board.kicad_pro ─► json ─► project ┘ (rules)
```

| File | Role |
|---|---|
| `sexpr.hpp/.cpp` | S-expression reader for KiCad files (quotes with `\"`/`\\` escapes, line numbers, depth cap). A filter skips unwanted items with a paren scan instead of building them; large files are split across threads. |
| `scan.hpp/.cpp` (internal) | The scan: finds parentheses, quotes and newlines 64 bytes at a time (SSE2, NEON, or 8-byte words), and from them the extent and line of each top-level item, on one or more threads. |
| `file_text.hpp/.cpp` (internal) | A private copy of the board file, made with checks for a change to the file meanwhile. |
| `parallel.hpp` (internal) | Runs a few pieces of work on a thread each; the error of the lowest-numbered piece is thrown. |
| `board.hpp/.cpp` | The board model: copper stack, nets (KiCad ≤ 9 net table or KiCad 10 names), tracks, exact arcs, vias, Edge.Cuts graphics, copper graphics, footprints (placement, attributes, net ties, overrides, courtyard graphics), pads (shape, padstack layers, holes and slots, overrides) and zones (outline, fills, rule-area flags). |
| `item_kinds.hpp/.cpp` (internal) | The item kinds of a board file and of a footprint, each with one status (see *Item kinds* below). |
| `pad.hpp/.cpp` | Pad copper and holes as exact shapes in board coordinates: circles and ovals as segments with a radius, rectangles, round-rects, chamfered rects, trapezoids and custom pads as polygons (with a radius where rounded). |
| `graphic.hpp/.cpp` | Copper graphics (line, rectangle, circle, arc, polygon, Bezier curve) as exact shapes in board coordinates: a stroke as segments and arcs with a radius, a fill as a polygon with the stroke's radius. Curves and round corners become straight lines as KiCad makes them, from the project's maximum error. |
| `polygon.hpp/.cpp` | Polygons with holes (even-odd), with a grid index of edges and a banded point-in-polygon test for large ones; exact distances from points, segments, arcs and other polygons. |
| `geometry.hpp/.cpp` | Exact distances between points, segments and circular arcs, with the closest points. |
| `kicad_int.hpp/.cpp` (internal) | KiCad 10.0.8's integer distances between straight shapes (`SEG::NearestPoint`, `SquaredDistance`, `Intersects`, the circle and segment `Collide`, an exact `rescale`), for ties within a nanometre. |
| `kicad_arc.hpp/.cpp` (internal) | KiCad 10.0.9 uses `CalcArcCenter` to round the centre and measures the radius from the start point. The reader uses this geometry for tracks, custom pads and outline arcs. It sets `Board::incomplete_geometry` for the two-chord fallback (arcs and circles), arcs in Edge.Cuts polygons and three-point arcs with equal ends and a different midpoint. The reader also sets it for an Edge.Cuts graphic that it skips (a Bezier curve or an arc in the format before KiCad 6). |
| `track_checks.hpp/.cpp` (internal) | What KiCad 10.0.9 measures for `track_angle` and `track_segment_length`: the joint of two tracks and its angle, a track's length, the polygon KiCad draws for a pad, and whether a point is in a pad. |
| `connectivity.hpp/.cpp` | KiCad's net propagation and flashing: which items touch, the nets tracks and vias take from the pads they touch, and on which layers vias and pads have copper (`remove_unused_layers`). |
| `areas.hpp/.cpp` (internal) | Courtyards from their graphics, and the area tests: overlap deeper than the DRC epsilon, enclosure, track keepouts. |
| `dru.hpp/.cpp` | Custom rules: the `.kicad_dru` reader, a flat program for each condition, and its evaluation with KiCad's semantics. |
| `rule_program.hpp` (internal) | The interface between the program and the board data in the constraint resolver. |
| `constraints.hpp/.cpp` | Which value of a constraint applies to an item or a pair (`DRC_ENGINE::EvalRules`): implicit rules, then custom rules in file order. |
| `margins.hpp/.cpp` (internal) | How far each kind of item's bounding box is grown, so that the broad phase misses no pair a rule can apply to. |
| `resolve_cache.hpp` (internal) | The cache of resolved constraints: a flat table with a hash map behind it. |
| `json.hpp/.cpp`, `rules.hpp/.cpp`, `project.hpp/.cpp` | The `.kicad_pro` reader: constraints, net classes, assignments, patterns, priorities, diff pair gaps, severities. |
| `drc.hpp/.cpp` | The checker. |
| `creepage.hpp/.cpp` | The creepage engine: the shortest path along both faces and the walls between two conductors, exact, by a tangent visibility graph and Dijkstra; a `Network` of many conductors for many searches. |
| `creepage_board.hpp/.cpp` (internal) | The board as the engine sees it: Edge.Cuts loops and unplated holes as the body, copper as pieces, curves chorded on the side that shortens a path. |
| `kicad_creep.hpp/.cpp` (internal) | KiCad 10.0.9's candidate connections between copper shapes (segments, circles, arcs), board-edge points and round holes, ported step for step for `--creepage-kicad`, quirks included. |
| `report.hpp/.cpp` | Text lines and the JSON report (with `--timing`, its `timing` object). |
| `timing.hpp` | The stages of a run and a scoped timer. The reader, `run_drc` and the report each add their own stages; the CLI merges them for `--timing` and `-v`. |
| `cli.hpp/.cpp` | Options, project and rule file discovery, overrides, atomic report writing, exit codes. |

## Reading a board fast

On large boards the file, not the check, is the cost: 77% of the 85 MB Jetson demo is
footprints and 16% zone fills. The reader builds only what it uses: top-level `segment`,
`arc`, `via`, `gr_*`, `footprint` and `zone` items, and inside footprints only pads, zones,
text, Edge.Cuts and courtyard graphics and copper-layer items (others are skipped by counting
parentheses, respecting quoted strings and counting lines). A scan uses a bit mask for each
64 bytes to find parentheses, quotes and newlines.

For a footprint, the reader checks the full text of each simple placement, layer, UUID and
surface-mount pad. If the field has the expected form, the reader keeps its position in
the file. The loader reads the values directly from that text. An escape, a padstack, a
custom primitive or an unexpected field selects the full parser. This keeps the same
errors and line numbers. Each worker reuses a list for each depth of the tree. It moves
the completed lists into its own memory arena. The loader releases the arenas after it
has read the tree.

For a top-level zone, the reader keeps the text of each `filled_polygon`. It counts the
`xy` entries before it allocates the points. On large boards, workers can read different
fills at the same time. A fill inside a footprint still uses the tree. The loader checks
errors in file order and gives each valid fill a slot on the board. It keeps the points
and the two indexes that identify the zone and the fill. It then releases the node tree,
the worker arenas and the file copy. Workers move the points into the polygons and build
the edge indexes in parallel. Each worker writes to a separate slot.

The tree reader and the zone fill reader use the same coordinate conversion
(`parse_coord` in `src/board.cpp`). For a decimal in mm with up to six fractional digits,
the reader collects the digits in an integer. It multiplies by a power of ten to get nm.
It applies the sign after conversion to `double` to keep negative zero. The limit of
1 km keeps all accepted integer values within the exact range of a `double`.

For an exponent or more than six fractional digits, the reader checks the value in mm
before it rounds to nm. It uses `from_chars` for these numbers, angles and ratios.
KiCad 10.0.9 also scales a `double` before it rounds (`parseBoardUnits` and `KiROUND`).
For example, 0.0001245 mm gives a value just below 124.5 nm and rounds to 124 nm.
The board reader keeps its own range check. KiCad limits the value to its display range.

The parser reads a private copy of the file. Thus a later change to the file has no effect on the
run. On Linux and macOS the reader does not map the file: another program can make a mapped file
shorter, and the next access past the new end stops the process (`SIGBUS`). There, the reader
reads the file two times through the same open file and compares the bytes. For a file of
4 MiB or more, it requests private anonymous pages for the copy. The reader can then
return these pages to the system immediately. If the request fails, it uses the usual
heap allocation.

On Windows the reader copies a local file through a read-only map. It opens the file
so that no other program can open it for
writing, and Windows does not let a program shorten a mapped file. If the map is not possible (a
program has the file open for writing, or the file is on a different machine), Windows also uses
the two reads. If the size, the time of change or a byte is different, the run stops with an
error. This finds usual changes, but it is not an atomic snapshot: a program that changes bytes
and puts them back between the two reads is not found. The path must name a regular file. A pipe
is an error.

Files of 4 MiB and more are read on several threads (`--threads`; 8 at most by default). First
the scan finds where each top-level item starts and ends, and its line. The text is cut into one
part for each thread, at line starts. Each part is scanned as if no quoted string is open where
it starts, and keeps only the lists at the lowest level that it reaches, because the depth at its
start is not known yet. Then the parts are joined in order. If one part ends in a string, the
next one started wrong, and the file is scanned again as one part. After the scan, each thread
builds a run of the items. It jumps over an item that is not kept, and it checks that each item
it builds ends where the scan says. If the text is malformed, or has a quote in an unquoted word
(KiCad writes none), the plain reader reads the file from the start, and reports the error and
its line. `tests/test_scan.cpp` and `fuzz/fuzz_scan.cpp` hold the scan to a byte at a time
reference, and the parallel reader to the plain one.

## Item kinds

`src/item_kinds.cpp` has a list of each keyword that KiCad 10.0.9 accepts directly in
`(kicad_pcb ...)` and directly in `(footprint ...)`. The source is `parseBOARD_unchecked`,
`parseHeader` and `parseFOOTPRINT_unchecked` in `pcb_io_kicad_sexpr_parser.cpp` at the tag.
Each kind has one status:

- **Read:** HyperDRC reads what the checks need.
- **Not copper:** the item never has copper of its own. The reader skips it.
- **Noted:** HyperDRC reports missing copper geometry for these items on copper layers.
  It still checks text size and mirroring.

<!-- item-kinds:begin (tests/python/test_docs.py compares this table with src/item_kinds.cpp) -->

| Status | On the board | In a footprint |
|---|---|---|
| Read | `segment`, `gr_line`, `gr_circle`, `gr_arc`, `gr_poly`, `gr_rect`, `gr_curve`, `via`, `arc`, `net`, `footprint`, `zone`, `version`, `general`, `layers`, `group`, `generated`, `module`, `setup` | `pad`, `fp_line`, `fp_circle`, `fp_arc`, `fp_poly`, `fp_rect`, `fp_curve`, `layer`, `uuid`, `at`, `attr`, `descr`, `solder_paste_margin`, `solder_paste_margin_ratio`, `locked`, `solder_paste_ratio`, `tags`, `zone`, `zone_connect`, `clearance`, `net_tie_pad_groups`, `group`, `sheetname`, `stackup`, `tstamp`, `transform` |
| Noted | `gr_text`, `gr_text_box`, `dimension`, `table`, `barcode`, `target` | `property`, `fp_text`, `fp_text_box`, `dimension`, `table`, `barcode` |
| Not copper | `image`, `point`, `generator`, `generator_version`, `paper`, `title_block`, `property`, `variants`, `embedded_fonts`, `embedded_files`, `net_class`, `page`, `host` | `embedded_fonts`, `path`, `sheetfile`, `model`, `image`, `point`, `duplicate_pad_numbers_are_jumpers`, `jumper_pad_groups`, `units`, `component_classes`, `embedded_files`, `solder_mask_margin`, `placed`, `private_layers`, `variant`, `version`, `generator`, `generator_version`, `tedit`, `autoplace_cost90`, `autoplace_cost180`, `thermal_width`, `thermal_gap` |

<!-- item-kinds:end -->

- `module`, `net_class`, `page`, `host`, `tstamp`, `tedit`, the two `autoplace_cost` kinds,
  `solder_paste_ratio`, `thermal_width` and `thermal_gap` are only in older files. KiCad 10
  reads them and does not write them. `transform` is only in files newer than KiCad 10.
- The outline graphics (`gr_*` and `fp_*` on `Edge.Cuts`) and the courtyard graphics are read.
- `group` and `generated` have no copper of their own: their members are items of their own in
  the file. HyperDRC reads them, and `sheetname`, for the membership functions of custom rules.
- The `stackup` of a footprint stays in the tree for the pad checks (item 58). No check uses it yet.
- A `target` on a copper layer is "noted" because KiCad tests it against zone fills.

KiCad writes `(layers "F.Cu" "F.Mask")` for a graphic with a solder mask opening, and `(layer ...)`
for the others: the reader looks at the two forms. As in KiCad 10.0.9, board text is never hidden, and
graphics and board text without a layer are on `F.Cu`. For graphics, a list with no copper
layer keeps the previous layer. The reader applies each layer field in file order.
In a list, the last copper layer in KiCad layer ID order takes precedence. The reader
selects this layer before it checks the board stack. Thus, `*.Cu` and `*In.Cu` select
`In30.Cu` for a graphic, even when the board has only two copper layers.
In a layer list, KiCad reads the old names `Inner1.Cu` to `Inner14.Cu` in reverse order.
They correspond to `In14.Cu` to `In1.Cu`.
KiCad decodes the escapes in a string before it looks up a layer: `"F\x2eCu"` is `F.Cu`. The
reader keeps all footprint text. A zone fill with a backslash in its layer name goes
through the full parser. A fill without a layer
(KiCad 5) is on the first layer of its zone.
The file reader uses `FileItemKind` for a keyword and its status. The checker uses `ItemKind`
for an item in a finding.

A kind that is not in the list gives the note "unknown item kind" with its name, on each
layer, because its meaning is not known. `Board::items_not_checked` counts the unknown items,
each noted item on a copper layer, and the scaled footprints. When it is not 0, a run without a
finding ends with exit code 3. Item 12 of [PLAN.md](PLAN.md) covers copper text geometry.
The list has only the direct children of
the board and of a footprint. It does not have the fields in a pad, a via or a zone.

## Text

The reader keeps visible text on every layer. It includes empty strings and knockout
text. KiCad restores visibility for board text. It skips hidden footprint fields. The last visibility setting has priority.
Without an effects block, a new user field takes the initial layer style.
A built-in field keeps its original style. A dimension uses its nested text UUID if present. The position is the first dimension
point. KiCad visits cells of board tables only. Text uses the copper layer indices
followed by the other layers. This keeps the copper masks unchanged.

The first font size is the height. For a pen of 0 or 1 nm, KiCad divides the width by
5 for bold and 8 for normal text. It rounds to whole nm. The maximum pen size is one
quarter of the smaller dimension, rounded to whole nm. Project minima apply to both
silkscreen layers. The rule resolver applies the custom bounds in file order on each
layer. Area conditions need text geometry and keep the check incomplete.

The mirror checks apply to enabled front and back copper, mask, silkscreen and
fabrication layers. An outline font needs a different thickness check. KiCad shrinks
the glyphs of the resolved font and tests the number of outlines and holes. It expands
the result and tests the change in area. HyperDRC records an incomplete check for a
positive minimum on these fonts. It still checks their height and mirroring.

## Connectivity

Before checking, `compute_connectivity` repeats KiCad's `RecalculateRatsnest`: items whose
copper overlaps (strictly; cores meeting at a distance of 0 count) are connected, except two
items whose nets differ and that can't change net (pads, free vias). In each connected cluster
(zones excluded), if the pads agree on a net, tracks and vias take it; with no pad, the net of
the cluster's first item with one, in the order KiCad builds its items (tracks and vias in
file order, then pads: `CN_CLUSTER::Add`), not the most common net. KiCad really takes the
item it holds first in a `std::set` of pointers, by heap address, so for such a cluster its
answer can change between runs; `Connectivity::ambiguous` counts them and the report notes
them. This is why KiCad never reports two touching tracks of different nets
when a pad settles them, and `--keep-nets` turns it off. It also decides flashing: a via or
pad with `remove_unused_layers` has copper only on layers where something of its net
connects (or a zone layer connection forces it), else its bare hole is its copper there.

Copper graphics on the board take part in this as KiCad's `PCB_SHAPE` items do: they touch
pads, tracks and vias, and take the net that the pads give. Graphics in a footprint have no
net and do not take part.

## The checker

`run_drc` turns the board into *shapes*. Each is a *core* (a point or segment, an exact arc,
or a polygon) plus a radius, a copper-layer bitmask, a net, a source item and a kind: copper,
hole, a probe (the copper KiCad tests against the outline when that isn't one of the item's
copper shapes) or outline. Tracks and arcs are one copper shape; vias are a copper disc where
they are flashed, a bare-hole disc where not, and a hole; pads are one copper shape per part
of each distinct per-layer shape, plus a hole (round or a slot). A copper graphic is one copper
shape per part (each stroke segment or arc, and the fill). Its shapes come after all pad
shapes, and all have the same item, so the pair keeps only its nearest finding.

**Margins.** Each shape's bounding box is grown by the shape's own *margin*. For each two
shapes, the two margins together are at least the largest distance a rule can require between
them. Thus two shapes that could violate a rule have overlapping boxes. `item_margins`
(`margins.cpp`, which has the proof) calculates a margin for each kind of item:

- It shares each required distance between the two sides: the net class clearance by the class
  of each item, a hole clearance on the hole, an edge clearance on the outline, a pad's own
  clearance on the pad.
- `ConstraintResolver::reaches` finds the items that can be item A or item B of a custom rule.
  `may_hold` evaluates the condition for one item, with the other item unknown (three-valued
  logic: false, true, or not known). Only "false" excludes the item.
- A rule's distance goes on both sides in halves, or on one side in full. The code uses the
  alternative that is likely to give the fewest pairs. For a rule such as "8 mm from the high
  voltage nets to all other nets", only the high voltage copper gets a large margin.

**Broad phase.** Two uniform grids: a fine grid, and a coarse grid for the shapes whose margin
is large in relation to the size of the shapes. The cell size of each is about its mean box
size (at least 50 µm), doubled until the cell count is within 4 × shapes. Each grid is two flat
arrays (CSR). Pairs in one grid are tested only in the cell that holds the low corner of the
boxes' overlap, so there is no "seen" set and no locking. Each coarse shape also looks at the
fine grid below its box, with the same condition for the cell. Work is handed out in chunks
from an atomic counter; each thread appends to its own list. The narrow phase first compares
the distance between the two boxes with the margins of that pair, and stops there if the
shapes are too far apart.

**Narrow phase** (KiCad's `drc_test_provider_copper_clearance`, `hole_to_hole`,
`edge_clearance` and friends), for each pair with a layer in common:

| Pair | Skipped when | Rule | Finding |
|---|---|---|---|
| copper / copper | same net (tracks and vias: no net too; pads: a nonzero net), same item, pads of one net tie or one logical pad (those within the larger clearance are shorts) | clearance from the rules, raised by a pad's or footprint's override, a zone's own clearance; diff pair gap within a pair | `tracks_crossing`, `shorting_items` (touching copper; two pads only when both have a net), else `clearance` |
| copper / hole | same net, the item's own hole, a pad's unflashed layer | hole clearance (above 0) | `hole_clearance` |
| copper / outline | connector and castellated pads; an NPTH slot counts as outline | copper to edge clearance; touching counts | `copper_edge_clearance` (one per via, pad or zone and layer) |
| hole / hole | layers don't overlap; two microvias; slots | hole to hole | `holes_co_located`, else `hole_to_hole` |

Distances are exact for segments, arcs and polygons. A finding is raised when the gap is below
`max(0, rule - epsilon)` (KiCad's `DRCEpsilon`, 0.5 µm).

**Copper graphics.** A graphic has no net, or a net that KiCad does not treat as a connection.
KiCad thus tests a graphic against other copper also when no net is given on either side. When
the two items touch, the type depends on the item with the larger uuid: with a net it is a
short, without a net it is a clearance finding with a distance of 0. In a net-tie footprint, a
graphic that touches a pad of a group can touch copper of that pad's net (`is_net_tie`). KiCad
decides this at the closest point of the pair, and so does HyperDRC: the exempt pair competes
with the pair's other findings and is then dropped (`Violation::exempt`).

A ring (the stroke of a circle, or an arc of more than half a circle whose ends are closer than
the clearance) is a special case, because KiCad does not measure it exactly
(`SHAPE_ARC::Collide`). KiCad measures tracks, lines and polygon sides from the ring's centre
line and does not subtract the ring's half width. It also takes the ring for a full disc, unless
both ends of the track are well inside it. `kicad_ring_gap` (`core_shape.hpp`) gives these
distances. Thus HyperDRC, like KiCad, does not report a track that is too near to a ring by less
than the ring's half width. A filled circle with a stroke, a graphic or a primitive of a custom
pad, is a disc and a ring in KiCad, so its stroke is measured in the same way.

**Net-tie pad groups.** `net_tie_checks` does KiCad's `FOOTPRINT::CheckNetTies`. In a net-tie
footprint, the footprint's graphics that touch are one piece, and all pads that one piece joins
must be in one group. If not, the finding is a `shorting_items`. This check looks on the front,
the first inner and the back layer only. If all pads belong to one declared group, no
outline can join incompatible pads. The group check then needs no polygon union.
The reader decodes quoted strings before it splits pad groups. KiCad accepts up to
two hexadecimal or three octal digits for one byte. Both readers reject a string
that is invalid UTF-8, from raw bytes or from numeric escapes: KiCad reads such a name as an
empty one, and a JSON report cannot hold it. The project reader does the same. The C++ library also checks
groups that a caller supplies directly. The reader keeps declarations in file order. The last group that names
a pad sets its membership. A nonempty string activates the check even when it
contains only commas or spaces. The reader keeps one empty field in this case.
It assigns no pad. Clearing the group list also clears this field. For legacy files through version 20220815 with
tags that start with `net tie`, the reader appends a group made from the pad
numbers separated by commas. An empty pad number stays outside the group.
When the round ends of two opposite lines just
touch at the midpoint between pads, KiCad names the two pads in the short. The nearest
point on the combined polygon is outside both round ends. For two lines, the checker
uses KiCad’s corrected stroke polygons to decide if the two lines join. The polygons
can meet when the circular ends are apart. The checker builds each line polygon once.
It skips pairs with separate bounding boxes and tests the pads against these polygons.
The same check applies to filled rectangles with square corners and no stroke.
An enclosed line, circle or rectangle does not change the boundary. It can still be
the first drawing at the point of the short. For circles and stroked rectangles the
checker tests a box that contains the corrected shape. A layer with several drawings
and an unsupported shape outside this enclosure test leaves the check incomplete.
The same limit applies when more than two polygons form the boundary of a piece
that joins incompatible pads. For two convex polygons the checker clips each edge against
the other polygon and finds the point on the exposed edges nearest the pad midpoint.
KiCad tests that point against the footprint drawings in file order, on all copper layers.
The distance comparison uses whole nanometres. At equal distances the order of edges
after simplification can change the item in the report. The checker uses that order for
axis-aligned rectangular fills, equal-width facing horizontal or vertical strokes and
equal arms of a right angle with pads at their ends. For other two-line or fill cases,
if the tied points give different items, the check is incomplete. A missing outline,
more than 1024 segments per circle or an edge more than 1 m from the midpoint on
either axis also leaves the check incomplete.

The check also uses a single footprint zone fill with the same boundary as its outline.
A change to the first vertex or the winding is permitted. The check is incomplete for
other fills, for a fill and graphics on the same layer, or for a pad inside a closed loop
of several graphics. Before file version 20250210, KiCad also expands the fill unless
the file specifies `(filled_areas_thickness no)`. The checker uses the saved copper and
marks the net-tie check incomplete when this expansion can change the result. The report says "net-tie pad groups not fully checked" and the exit
code is nonzero (`DrcResult::net_ties_unchecked`).

KiCad 10.0.9 omits footprint zones from `BOARD::FillItemMap`. The JSON report can thus
name only the pad in a finding that also involves a footprint zone. The strict comparator
rejects that report. The separate `test_net_tie_zone` test checks the pad identifiers,
types and severities. It also checks the zone identifier in the HyperDRC report.

**Zones.** Fills are as KiCad left them (no refill; a zone with no fill is reported as not
checked and makes the exit code 3). Each fill looks at the cells under it in both grids: items and
holes of other nets (and no-net items against a no-net pour) are clearance and hole clearance
findings, never shorts; the outline gets one finding per zone and layer. Pours of two nets are
compared only when their fills' boxes meet, by their edges; a teardrop is tested like a track.

**Single items.** Track width, via diameter, drill size (vias, and pad holes against the
minimum through hole: the narrow side against the minimum, the long side against the
maximum), annular ring (vias by formula; pads by formula for simple shapes and measured for
custom, offset, trapezoid and chamfered pads), and the length of each track and arc when a
`track_segment_length` rule asks for it.

**Track angles** (`DRC_TEST_PROVIDER_TRACK_ANGLE`, `Checker::track_angle_checks`). The
connectivity pass lists the pairs of tracks whose copper meets, only when a `track_angle` rule
exists. The joint is KiCad's `SEG::Intersect`, rounded to whole nm, and the angle is KiCad's arc
cosine of two unit vectors. Each direction has its own rounded joint and angle. Each direction that fails
gives a finding with the tracks in that order. KiCad skips a joint in a pad, and finds the pad by the polygon it draws for it: chords
inside the round parts, by the project's `max_error`, and an even-odd ray test that has the left
and bottom edges inside. `track_checks.cpp` makes the same polygons. For a custom pad, KiCad
joins several polygons. HyperDRC decides such a pad by its exact shape, and counts a joint too
near its edge as not checked (`DrcResult::track_joints_unchecked`, exit 3).

**Rule areas and custom disallow rules** (`DRC_TEST_PROVIDER_DISALLOW`). A track crossing a
keepout that bars tracks is a finding for every such keepout. Every other item (vias by kind,
pads, copper pours, teardrops as tracks, footprints by their courtyard) is barred by the last
keepout that bars its kind, shares a layer with it and overlaps it by at least the DRC
epsilon (a footprint's own keepout never bars that footprint), unless a custom `disallow`
rule matching it comes later. KiCad's `vias` are through vias only.

**Post-processing.** Violations are sorted and duplicates of an item pair dropped, keeping the
worst. KiCad reports a pair on each layer, with the severity of the rule for that layer. For such
a pair, HyperDRC keeps an error before a warning (`most_severe` for two items with several common
layers, and the sort for the fills of a zone). A `hole_clearance` finding is dropped for a pair with a copper finding (unless
`--all-track-errors`). Types set to `ignore` are dropped; a custom rule's severity wins over
the board's for a finding that has a rule. A short uses the board severity. If the board
ignores shorts, KiCad and HyperDRC test ordinary copper contacts for clearance. The track
check runs if copper clearance or hole clearance is enabled. The crossing test also needs
copper clearance or shorts. The output is identical for any thread count.

## Rules

`Rules::classes_of(net)` is a net's set of classes: explicit assignments plus every matching
pattern (whole-name wildcard or anchored regular expression, case-sensitive). The clearance is
that of the highest-priority class that sets one, else Default's, never below the board
minimum. A diff pair's class gap replaces the clearance between partners.

**Custom rules.** The reader compiles each condition once. It checks the full expression
before it folds constant operations. The program has a flat array of instructions, with a
stack for values. A branch skips the right operand when the left operand decides `&&` or
`||`. Each instruction records which items and test layer its expression uses. The margin
calculation uses this information when it knows only one item.

As in KiCad, `||` binds more tightly than `&&`. String equality ignores case and uses a
wildcard match when the right literal contains `*` or `?`. An absent property is undefined.
Neither `==` nor `!=` succeeds with an undefined operand. The checker tries (A, B) and then
(B, A).

Items that look the same to all conditions share one `RuleItem`. After net propagation and
area classification, `ConstraintResolver::cache_items` prepares the values for this board.
The rule file can serve other boards at the same time.

- The resolver saves numeric results that depend on only one item, net or test layer.
  It uses the item index, net number or layer number to read a result. This includes
  Boolean results. It keeps area answers as layer masks. On a miss, the checker
  executes the same instructions.
- The resolver uses IDs for effective classes and masks for comparisons between layers.
  The masks include layer aliases. Items in the same group or on the same sheet can
  share a membership test.
- When a condition needs both nets and no other input, the first request for that pair
  saves the answer for both orders. A mutex for each such rule protects the answers.
  Up to 512 nets, the resolver can use a triangular table with one byte per pair.
  The table and the saved numeric results share a 32 MiB budget. A larger set of
  nets, a table that exceeds the budget or an index outside the table uses a hash map.
  A missing item, an item without a net property and the special `Other` evaluation of
  `isCoupledDiffPair()` bypass this table. Net zero is a valid key.

Each worker also saves resolved constraints by constraint type, the two item keys and
the layer. The cache
(`resolve_cache.hpp`) is a flat table. It makes the row of a (constraint, kind, layer) when that
row is first necessary, and uses a hash map when the table reaches its limit (2²¹ cells, 8 MB
for each thread, and the same limit for the index of the rows). A layer that the board does not
use has no row: its answers are always in the hash map. A rule using anything
HyperDRC can't evaluate is "not applied": listed in the report, and the run can't come out
clean (exit 3).

**Rule properties.** `tools/kicad_properties.json` lists the KiCad 10.0.9 property
registrations and the names that `PCBEXPR_UCODE::CreateVarRef` adds. To compare the
registrations with a local KiCad source tree, run
`python3 tools/kicad_properties.py --source /path/to/kicad-10.0.9`. Without the source
tree, the test compares the answered names with `kProps` and the `rule_properties`
fixture. A C++ test compiles each name with both receivers.

A condition that needs the original item sets `uses_source`. The checker then keeps
a separate cache entry for each item. Edge clearance uses a zero line width.
For an unfilled rectangle or polygon, each side supplies its own endpoints.
A property lookup can use the parent footprint when the item lacks the property.
An absent optional value is `null` and stops this lookup. A property on
neither item is undefined. The reader keeps overrides in board units and angles
in degrees. A pin type also matches the name that the schematic editor shows.

**Groups and sheets.** The reader puts each item in its group once it has read the whole board,
as KiCad does: a group names its members by id, and they can come after it in the file. An item
is in one group at most, and a group can be in a group. The reader appends each
`members` list. The last `id` or `uuid` identifies a plain group. For a generated
group the first field gives the identifier. `memberOfGroup()` looks at the item's own
group, or at its footprint's group if it has none, and then at each group around that one. A pad
that is in a group inside its footprint is thus not in the footprint's group. `memberOfSheet()`
and `memberOfSheetOrChildren()` compare the sheet path of the item's footprint; an item that is
not in a footprint is in no sheet. The group is part of the interned `RuleItem` only if a rule
asks for it. KiCad refuses the whole rule file if one of these functions has no name to look for,
and HyperDRC does the same. Names are compared with a port of `wxString::Matches`, which is not a
usual wildcard match (`a*?` matches `a`).

**Area and courtyard functions** (`intersectsArea`, `enclosedByArea`, `intersectsKeepout` and
the deprecated `insideArea`, `intersectsCourtyard` and its front and back forms) depend on
geometry, not on what an item is. They are answered once, before checking: for each call in
the rule file and each item, a layer mask of where it holds (bit 63: with no particular
layer). Items with equal masks share an *area class*, which is part of their interned
`RuleItem`, so the pair cache still works. Areas are found by name (wildcards) or uuid, board
zones before footprints' zones; footprints by reference or library id. As in KiCad, an
area's outline is shrunk by the DRC epsilon before items are tested against it (so a fill
along a keepout doesn't count), a zone is tested by its outline (by its fill for
`intersectsKeepout`), a footprint by its courtyard, and a courtyard is the closed outline its
graphics make (lines and arcs chained within 20 µm; an open chain is malformed and matches
nothing), shrunk by 5 µm.

## Creepage

**The engine** (`creep::shortest`, item 14 of [PLAN.md](PLAN.md)) finds the shortest path along the board's insulating surface
from a source conductor to a target: both outer faces, joined by the walls of the board edge,
cutouts, slots and unplated holes, round which the path must go on a face, with other
conductors crossed for free. It is exact rather than a raster. On a face the atoms are points
(outline and cutout corners) and circles (holes, slot ends), and the graph's edges are the
straight segments between them that are clear of every obstacle: point to point, the
tangents from a point to a circle, the four common tangents of two circles, perpendiculars
and end tangents to capsule conductors, and the arcs along each circle between its tangent
points. A wall is a developable band of the board's thickness T, so crossing it from
arclength s1 along its loop to s2 costs exactly sqrt(ds^2 + T^2); for each pair of ends (a
point, a circle left along a tangent, or a conductor) and pair of wall pieces, where the path
meets the wall is minimised by a grid and nested golden-section search (exact for point and
disc ends, whose cost is jointly convex), and the edge is kept if both face legs are clear.
A conductor's distance is the least over its pieces, which is not convex along the wall, so
for a conductor the search runs piece by piece (each core, and each stretch of the wall that
lies inside one of its polygons, is convex) over the pairs of pieces in the order of a lower
bound of each, and stops when no pair left can beat the best crossing whose legs are clear.
Conductors are group nodes, so one with copper on both faces joins them for free, and between
two conductors (or a point and a conductor) only the shortest clear straight link is kept:
crossing a conductor is free, so any other link between them can be swapped for it.
Dijkstra runs from the source and stops at the limit. What can't be on a path within the limit
is never built: cores further than the limit from every other conductor's box, atoms whose
lower bound (to the source or a bridge, and to the target or a bridge) is over it, wall pieces
no path can reach. Cores sit on a grid as wide as the limit, so every query sees only those
that can matter; big polygons get a banded point-in-polygon index. Barriers, outline edges
and obstacles sit on a grid too, so testing a straight step looks only at those near it. A
wall crossing whose end is a conductor sees only the conductor's cores that can be nearest to
that wall piece, and is skipped when the conductor's nearest core (from the grid) is out of
reach. Barriers (zero-width lines
a path may not cross, touch or turn round) model KiCad's blocking by track centre lines.
Approximations on a face only shorten a path. A tie keeps the predecessor settled first, so
the path is deterministic; a path is continuous, with a zero-length step where it crosses a
conductor. A `Network` builds the graph once for many conductors, each a node, and answers a
search between any two, the rest crossed for free, exactly as `shortest` would; asked for no
bridges, it ignores the rest, exactly as `shortest` with the two alone (KiCad's model). One
search from a conductor answers for many targets at once, each exactly as its own search.

**The check** (item 15, `Checker::creepage_checks` in `drc.cpp`) takes the custom rules'
creepage constraints and, for each pair of nets (no net included) and sheet, the most any rule
can ask (`ConstraintResolver::bound`: conditions that look only at nets are evaluated with
placeholder tracks, as KiCad does; one that looks at items might hold, so it counts; a
constraint with only a maximum leaves an earlier minimum standing).

Which pairs are searched differs by model. In KiCad's, other copper is passed by, so a pair
whose nets' boxes are further apart than the largest creepage is dropped. In the physical one
other copper is crossed for free and the direct gap bounds nothing: there the conductors
(each net, and each floating item) are grouped by chaining those whose boxes are within the
largest creepage of each other, and only pairs in one group are searched, since a path no
longer than that can't leave its group. The same groups decide which copper goes into a
network.

Sheets are each copper layer for KiCad's model (`--creepage-kicad`: the two nets' copper, the
body, the layer's straight track centre lines as barriers). In KiCad's model copper meets
copper, a round hole or a corner of the board's edge only by KiCad's own candidate connections
between its shapes (`kicad_creep.cpp`; `Surface::kicad`), not by the exact distance: an arc track is a `KicadArc` reached only that
way (so is a custom pad's stroked arc primitive, a `SHAPE_ARC` in KiCad), and a round-rect
pad is the shapes KiCad makes of it. The barriers do not block a step from one point of the
board's edge to another, because KiCad makes those steps once for all layers. A round hole or
cutout also has the polygon that KiCad's board outline gives it (`Obstacle::kicad_poly`): the
middle of a step is tested against that polygon, as in KiCad. The project setting
`max_error` controls the polygon tolerance. KiCad builds each slot end from three points and
rounds the centre of the resulting arc. Its centre can differ from the drill centre. When both
sides of a hole project onto a track, KiCad uses the first path length for both connections. For the physical model the sheets are
the two outer faces joined, each inner layer, and, when a rule names layers or looks at the
items (so the two faces can be asked different amounts), each outer face by itself as well.
Copper with no net is one more net in KiCad's model; in the physical one each such item is a
conductor of its own (a floating pad bridges where it is, and joins the faces only if it is
on both), and a net is measured to the nearest floating item it can reach.

Both models search through one `Network` per sheet and board outline, built at the largest
target it serves, with one search per net to all its partners there. In KiCad's model, where a
rule has a condition, the network is built at the largest creepage of all the rules, as in
KiCad: which connections KiCad draws depends on that limit. On a panel a pair is
searched within every outline that holds copper of both nets, the network holding only the
copper inside that outline; copper outside every outline is searched unbounded. The witness
items are the pieces the path starts and ends on (on the face it runs on; the lowest uuid of
equally near ones). The value that applies is resolved for them (or for placeholder tracks
when no rule is conditional) on the layer the path starts and ends on, or the larger of the
two for a path from one outer face to the other, and a finding needs the path shorter than
it, with one finding per item pair, as KiCad reports.

Creepage needs all the copper: the reader counts the graphics and visible text on copper
layers that it doesn't read (`Board::unread_copper`), and the creepage search does not use the
copper graphics that it does read (`Board::graphics`). The command line reports creepage as not
fully checked (exit 3) when a creepage rule is applied to a board that has any of these.

## Older file formats

The reader takes the formats of KiCad 6 to 9 as KiCad 10.0.9 does
(`pcb_io_kicad_sexpr_parser.cpp`). `tools/old_formats.py` compares KiCad's demo boards of those
versions with their upgraded copies. These are the differences from the format of KiCad 10:

- Net numbers and a net table (before KiCad 10). When a zone's `net_name` and its net number are
  different, the name applies.
- A `tstamp` for the id (KiCad 7 and older). KiCad 5 wrote a time of up to 8 hexadecimal digits,
  which becomes the end of the id.
- Teardrop values without their `(`, which KiCad 9 wrote in some files:
  `(curved_edges no)filter_ratio 0.9)`. The brackets then do not balance. The reader puts the `(`
  back and reads the text again, but only after the first read fails.
- Overbars in net names as `~NAME~` before 20210606. They become `~{NAME}`. KiCad 10.0.9 does not
  convert a zone's `net_name`: a zone on `~NAME~` then has a net of its own, and HyperDRC does the
  same.
- A zone fill without a layer is on the zone's first layer.

These parts of older files (KiCad 5, and the versions before the KiCad 6 release) are not read. Each
gives a note, and the board is not fully checked (exit 3):

- an arc given by its centre and an angle, on the outline, in a courtyard or in a custom pad;
- a fill that KiCad makes larger by half the zone's minimum width (a file before 20250210 without
  `(filled_areas_thickness no)`), and a fill made of segments;
- a copper layer that has only the name the user gave it;
- the rules in the board file (`net_class`, and the limits in `setup`), which KiCad then uses and
  not those of the project (`Board::unread_rules`).

## Robustness

- The input files are never written. The report is written to a temporary file and renamed
  into place; `--report` may not name the board or its project.
- Coordinates beyond ±1 km and negative sizes are rejected as corrupt input.
- The S-expression and JSON readers cap nesting depth (512 and 256).
- Randomised parity: `tools/parity_fuzz.py` generates small boards with geometry at the rules'
  thresholds and compares both checkers' findings, 200 fixed seeds and the previous failures in
  `tools/parity_seeds.json` on every pull request and 5,000 new ones nightly ([PLAN.md](PLAN.md), item 3). What it found is in the checker:
  KiCad's `Collide` reports a distance of 0 or below the threshold, and segments, circles and
  holes add their radius to the threshold while rectangles, polygons, fills and arcs are
  measured from their outline, so exactly touching shapes collide only when neither adds a
  radius (`collides` in `drc.cpp`); KiCad truncates the gap to whole nm, so under 1 nm is a
  short; it measures a turned pad's annular ring between rounded turned points
  (`kicad_rotated_distance`). Ties within a nanometre on turned geometry depend on KiCad's
  integer arithmetic: turned points are rounded to whole nm as `RotatePoint` rounds them
  (`rotate_board`), and between straight shapes (tracks, vias, round and oval pads, holes) the
  checker and the connectivity pass decide such a tie with KiCad's own `SEG` and circle
  collisions (`kicad_int.hpp`: the nearest point rounded through `rescale`, squared distances
  compared as integers). Turned polygons (rectangular and round-rect pads off the axes), arcs,
  curved board edges, hole to hole and creepage are not ported yet; the generator keeps those a
  few nm away from every tie.
- The same report on each platform: each `build-test` job in CI runs `tools/platform_reports.py
  write` on the fixture boards and on 200 generated boards, without KiCad. It checks each board in
  the default mode and in KiCad's mode, with 1 and with 8 threads. The `platform-reports` job then
  compares the reports of Linux x86-64, Windows x86-64 and macOS arm64 byte for byte. Only
  `seconds` and `threads` are removed. The bundle also has the exit codes and the SHA-256 of each
  input file, which show if the platforms read the same boards. A missing bundle, a missing report
  or a bundle from a different platform fails the job.
- KiCad does not measure an arc on the exact circle through its three points. It moves the centre
  to a multiple of 100 or 10 nm when that is inside its estimate of the rounding error, and it
  takes the radius from the start point. The copper can then be up to about 40 nm from the exact
  arc, thus HyperDRC uses the same circle (`kicad_arc.hpp`). An outline arc or a custom pad's arc
  whose mid point is far from its middle is the rest of the circle for KiCad, and for HyperDRC.
  Courtyards, zones and the arcs of
  polygons keep the exact circle.
- `parity_fuzz.py` lets KiCad fill the zones and save the board, and then compares the two
  checkers on the saved file. KiCad's report from the run that saves is not used: it is for the
  board in memory, where a pad of a turned footprint can be 1 nm from its place in the file.
- The unit tests mutate a valid board and rule file thousands of times; CI runs libFuzzer
  harnesses over the board reader and checker, the rule reader and evaluator, the polygon
  kernel and area tests, the creepage engine (determinism, the limit, continuous paths whose
  steps add up, the straight-gap lower bound, on both faces with walls), the ports of KiCad's
  integer, arc and pad geometry, the scan and the parallel reader of large files, and the whole
  suite under ASan/UBSan and TSan.
  The target of the board reader starts from a small board for each kind of item that
  `parity_fuzz.py` draws (`fuzz/corpus/generated-*`, made by `parity_fuzz.py corpus`). Half of its
  new inputs come from a mutator that deletes, copies or exchanges full S-expressions
  (`fuzz/sexpr_mutator.hpp`), because random bytes seldom get past the first token. CI keeps the
  inputs that add coverage in a cache, and the next run starts from them.
  Inputs a fuzz run once failed on are kept in `fuzz/corpus*` and replayed first on every run:
  `fuzz/corpus_geometry/near-straight-arc` is an arc whose centre is hundreds of metres away,
  where the witness points once missed the distance by 61 fm.
