# Architecture

HyperDRC is a C++20 library (`hd_core`) with a thin CLI (`hyperdrc`). Everything is in
namespace `hd`; most coordinates are nanometres held as `double` (KiCad's internal unit is the integer
nanometre, and every value read from a file is rounded to one).

```
 board.kicad_pcb ─► sexpr ─► board ──┐
 board.kicad_dru ─► dru (rules) ─────┼─► connectivity ─► drc ─► report (text / JSON)
 board.kicad_pro ─► json ─► project ─┤ (rules)
 board.net ───────► sexpr ─► netlist ┘ (only with --netlist)
```

| File | Role |
|---|---|
| `sexpr.hpp/.cpp` | S-expression reader for KiCad files (quotes with `\"`/`\\` escapes, line numbers, depth cap). A filter skips unwanted items with a paren scan instead of building them; large files are split across threads. |
| `scan.hpp/.cpp` (internal) | The scan: finds parentheses, quotes and newlines 64 bytes at a time (SSE2, NEON, or 8-byte words), and from them the extent and line of each top-level item, on one or more threads. |
| `file_text.hpp/.cpp` (internal) | A private copy of the board file, made with checks for a change to the file meanwhile. |
| `parallel.hpp` (internal) | Runs a few pieces of work on a thread each; the error of the lowest-numbered piece is thrown. |
| `board.hpp/.cpp` | The board model: copper stack, nets (KiCad ≤ 9 net table or KiCad 10 names), tracks, exact arcs, vias, Margin and Edge.Cuts graphics (including the sides and arcs of rounded rectangles), copper graphics, footprints (placement, attributes, fields, component classes, net ties, overrides, courtyard graphics), pads (shape, padstack layers, holes and slots, overrides) and zones (outline, fills, rule-area flags). |
| `item_kinds.hpp/.cpp` (internal) | The item kinds of a board file and of a footprint, each with one status (see *Item kinds* below). |
| `input.hpp/.cpp` | The text of a board from a stream (`--input -`), given to the same `read_board` as the text of a file. |
| `pad.hpp/.cpp` | Pad copper and holes as exact shapes in board coordinates: circles and ovals as segments with a radius, rectangles, round-rects, chamfered rects, trapezoids and custom pads as polygons (with a radius where rounded). |
| `kicad_poly.hpp/.cpp` (internal) | Polygons that KiCad 10.0.9 builds from pads and graphics, with their approximation error, and their union (hole-filling sweep over whole-nm corners). |
| `padstack.hpp/.cpp` (internal) | KiCad's pad definition checks (`PAD::CheckPad`) and net-tie drawn-copper checks (`FOOTPRINT::CheckNetTies`) on those polygons. |
| `outline.hpp/.cpp` (internal) | `invalid_outline`: KiCad 10.0.9's outline test (`testOutline`) and outline builder (`convert_shape_list_to_polygon.cpp`). |
| `kicad_shapes.hpp/.cpp` (internal) | Integer point, arc, curve and line-chain shape arithmetic used by `outline.cpp`. |
| `netlist.hpp/.cpp` | KiCad S-expression schematic netlist reader (`KICAD_NETLIST_PARSER`): symbols, fields, attributes, footprint filters and pins. |
| `schematic_parity.hpp/.cpp` (internal) | The seven schematic parity checks (`drc_test_provider_schematic_parity.cpp`) with KiCad's messages. |
| `kicad_text.hpp/.cpp` (internal) | KiCad name comparison helpers: Unicode case folding, `wxString::Matches` filters, library IDs, stacked pin numbers and old overbars. |
| `graphic.hpp/.cpp` | Copper graphics (line, rectangle, circle, arc, polygon, Bezier curve) as exact shapes in board coordinates: a stroke as segments and arcs with a radius, a fill as a polygon with the stroke's radius. KiCad uses the project's maximum error for curves and round corners. When it checks a filled round rectangle against a segment, it tests the corner arcs and the straight sides separately. |
| `machining.hpp/.cpp` | Backdrills, counterbores and countersinks: the stackup, the copper layers each bore reaches and its width there (KiCad 10.0.9's `MachiningKnockout` and `GetLayerDistance`, in whole nm). |
| `polygon.hpp/.cpp` | Polygons with holes (even-odd), with a grid index of edges and a banded point-in-polygon test for large ones; exact distances from points, segments, arcs and other polygons. |
| `polyset.hpp/.cpp` | `hd::PolySet` stores outlines and holes as signed 32-bit points in nm. The functions in `hd::polyset` use KiCad 10.0.9's Clipper2 for union, difference, intersection, offset and simplification. |
| `curve_utils.hpp` (internal) | Shared segment counts, radius correction and rounding for curve conversion in `polygon.cpp` and `polyset.cpp`. |
| `sliver.hpp/.cpp` (internal) | Make the copper polygons of each layer in KiCad order. Include stored zone fills and the per-layer diameter of a via. |
| `geometry.hpp/.cpp` | Exact distances between points, segments and circular arcs, with the closest points. |
| `kicad_int.hpp/.cpp` (internal) | KiCad 10.0.9's integer distances between segments, circles, polygons and arcs. An arc against a segment uses the last candidate that hits, stopping early on contact with the centre line. This can differ from the minimum distance even away from a tie. Against a circle or another arc, it compares the squared distance after it adjusts the nearest points for the arc widths. |
| `kicad_arc.hpp/.cpp` (internal) | KiCad's `CalcArcCenter` rounds the centre. The radius comes from the start point. The reader keeps all three points for large arcs and builds the chords of outline polygons. The checker divides Bezier edges into segments with the project tolerance. The reader divides rounded rectangles into sides and arcs. A fill or a rotation other than a multiple of 90 degrees makes the check incomplete for these rectangles. |
| `kicad_collide.hpp/.cpp` (internal) | Where KiCad 10.0.9 says that two shapes collide (`SHAPE::Collide` of circles, segments, rectangles and outlines), to the nanometre. |
| `kicad_marker.hpp/.cpp` (internal) | The markers that KiCad 10.0.9 makes for two items: the position and the order of the items. Used for exclusions and for the order of items in KiCad reports. |
| `kicad_arc_collide.hpp/.cpp` (internal) | KiCad 10.0.9's test of an arc against a circle, a segment, a rectangle on the axes and another arc, ported step for step. It is not the exact distance: KiCad connects an arc to a rectangle only where the arc's centre line crosses its outline, and its angle test loses the far end of some arcs. An arc that is a line to the nanometre is a segment there, as in KiCad. For a large arc against a segment, connectivity uses the two chords and the candidate points in `kicad_int.cpp` (`large_arc_links`). |
| `track_checks.hpp/.cpp` (internal) | What KiCad 10.0.9 measures for `track_angle` and `track_segment_length`: the joint of two tracks and its angle, a track's length, the polygon KiCad draws for a pad, and whether a point is in a pad. |
| `connectivity.hpp/.cpp` | KiCad's net propagation and flashing: which items touch, the nets tracks and vias take from the pads they touch, and on which layers vias and pads have copper (`remove_unused_layers`). Also the graph of what touches what (`CopperGraph`), with each island of each zone fill as a node, and `fromTo()` path selection between pads. |
| `length.hpp/.cpp` | Net and path length as KiCad 10.0.9 measures it: tracks, arcs, merged collinear tracks, clipped traces inside pads and vias, stackup via heights, pad-to-die lengths, and tuning-profile delay sums. |
| `diffpair.hpp/.cpp` (internal) | Differential pair coupling geometry (`coupled_tracks`), blocking tests, and uncoupled track/arc length sums (`uncoupled_length`). |
| `thermal.hpp/.cpp` (internal) | Pad outlines at half the thermal gap, fill crossings and manual spokes. |
| `dangling.hpp/.cpp` | Track ends and vias that connect to nothing (`TestTrackEndpointDangling`), from the graph. |
| `via_centre.hpp/.cpp` (internal) | Checks `track_not_centered_on_via` from connected `(track, via)` pairs (`Connectivity::track_vias`). |
| `courtyard.hpp/.cpp` (internal) | Builds footprint courtyards as KiCad 10.0.9 does (chaining graphics, finding gaps and self-intersections, 5 µm shrink, triangulated overlap test for 50 nm corners) for `courtyards_overlap`, `pth_inside_courtyard`, `npth_inside_courtyard`, `malformed_courtyard` and `missing_courtyard`. |
| `areas.hpp/.cpp` (internal) | Courtyards from their graphics, and the area tests: overlap deeper than the DRC epsilon, enclosure, track keepouts. |
| `dru.hpp/.cpp` | Custom rules: the `.kicad_dru` reader, a flat program for each condition, and its evaluation with KiCad's semantics. |
| `rule_program.hpp` (internal) | The interface between the program and the board data in the constraint resolver. |
| `constraints.hpp/.cpp` | Which value of a constraint applies to an item or a pair (`DRC_ENGINE::EvalRules`): implicit rules, then custom rules in file order. |
| `margins.hpp/.cpp` (internal) | How far each kind of item's bounding box is grown, so that the broad phase misses no pair a rule can apply to. |
| `resolve_cache.hpp` (internal) | The cache of resolved constraints: a flat table with a hash map behind it. |
| `json.hpp/.cpp`, `rules.hpp/.cpp`, `project.hpp/.cpp` | The `.kicad_pro` reader: constraints, net classes, assignments, patterns, priorities, diff pair gaps, tuning profiles and severities. |
| `checks.hpp/.cpp` | The table of checks: each finding type and the item kinds that its check reads. A selection of checks (`CheckSet`). |
| `exclusions.hpp/.cpp` | The `drc_exclusions` of the project: the text that KiCad writes for a marker, in both forms. |
| `outline_font.hpp/.cpp` | Optional KiCad 10.0.9 outline-font renderer (`-DHD_OUTLINE_FONTS=ON`): exact font file and Fontconfig matching, HarfBuzz shaping, FreeType decomposition at 1152 dpi, Bezier flattening, markup and `LinebreakText`. Compiles as a fail-closed stub with zero external dependencies when OFF. |
| `drc.hpp/.cpp` | The checker. |
| `connection_width.hpp/.cpp` (internal) | Find narrow copper connections in the polygons of each net and layer. |
| `zone_outline.hpp/.cpp` (internal) | Zone outlines that intersect: the area that an outline's rings make, whether two of them meet, and KiCad's chain of points for an outline's arc. |
| `creepage.hpp/.cpp` | The creepage engine: the shortest path along both faces and the walls between two conductors, exact, by a reflex-only bitangent visibility graph, cardinal-split exact circular-arc runs, overlapping-obstacle checks, and Dijkstra; a `Network` of many conductors for many searches. |
| `creepage_board.hpp/.cpp` (internal) | The board as the engine sees it: Edge.Cuts loops (classified by non-crossing containment, with overlapping polygonal cutouts merged for physical walls and malformed outer outlines flagged fail-closed) and unplated holes as the body, exact arc runs for physical boundaries, and copper as pieces. |
| `kicad_creep.hpp/.cpp` (internal) | KiCad 10.0.9's candidate connections between copper shapes (segments, circles, arcs), board-edge points and round holes, ported step for step for `--creepage-kicad`, quirks included. Also KiCad's functions for a minimum groove width: which grooves a step can cross, the connections between two shapes of the board's edge, and the way along a round wall. |
| `kicad_groove.hpp/.cpp` (internal) | KiCad 10.0.9's creepage graph for a board with a minimum groove width (`--creepage-kicad-groove`). |
| `poly_index.hpp` (internal) | A grid index of polygon edges, for tests of points against the board's outline. |
| `report.hpp/.cpp` | Text lines, the JSON report (with `--timing`, its `timing` object) and the SARIF report. Also reads an earlier JSON report and marks the findings that it has (`--baseline`). |
| `kicad_report.hpp/.cpp` | The findings as KiCad 10.0.9's own report, JSON or text (`--format kicad-json`, `kicad-report`): KiCad's texts for each finding and item, its order of the items and its list of ignored checks. |
| `timing.hpp` | The stages of a run and a scoped timer. The reader, `run_drc` and the report each add their own stages; the CLI merges them for `--timing` and `-v`. |
| `cli.hpp/.cpp` | Options, project and rule file discovery, overrides, the baseline, atomic report writing, exit codes. |

## Polygon sets

Each region has a closed outline and zero or more holes. The last edge joins the last
point to the first. The wrapper sets the direction of each ring and uses the non-zero
fill rule. It keeps the input order and puts islands before the outline around them.
`simplify` first splits an outline where two edges overlap and both sides are outside
the copper. The search compares edge boxes in horizontal strips. It tests
long edges separately and selects the first pair in outline order.
The full union keeps all contours in the same operation. A vertex on a
distant contour can add a scan line that affects rounding at a crossing.

The sliver check uses `simplify_cached` to process separate groups of copper
and reuse verified zone fills. It collects the scan lines of the full layer.
Each group of items has a span in one array of item indices. The checker
fills the spans in input order. A plane can join two or more groups.
The checker puts each final group at the index of its first input.
A plane entirely inside a hole of another plane can form a separate
group. The contours must not touch. A track that connects the two
planes puts them back in the same group. The width check keeps nested
planes together because the order of holes can change the cuts.
If a layer has several contours and several slivers, the checker runs
the full union to get the tips in contour order. Separate groups can
give the same tips in a different order, as on seed 104094224.

During fill verification, the checker can index a hole as one box.
The hole must have at most 128 vertices and span at most five strips.
Each edge must turn clockwise about the centre of the box. All edges
together must make exactly one turn. This proves that the edges cannot
cross each other. The checker also requires a lower bound of 16 nm
on the distance between nonadjacent edges. If it cannot prove this
bound, it checks the edges separately. The checker tests the edges against other
contours and the open parts of bridges. It tests a long edge and
a short entry in the first strip that contains both.
If two sides of an outer contour or a hole can pass KiCad's approximate
collinearity and overlap tests, the checker sends the fill to the
usual split and union procedure. A narrow tip can need a split even
when its sides do not touch. In `sliver_hole_tip`, the split removes
a tip from the hole wall. The island then has a separate outer contour.

For an item with at most 64 vertices and a hole with at most 128,
the checker first tests a disc that contains all vertices of the item.
The centre must be inside the hole. Each edge of the hole must be
strictly outside the disc. The checker compares squared distances
with integer arithmetic. If this test fails, even at a tangent, the
checker tests the actual edges and a point of the item. For larger
items and holes it goes directly to the edge and point tests.
For a short ring the checker tests the spans on x + y and x − y before
it walks the edges. It keeps ties and tests contact with integer arithmetic.
Clipper2 groups the bounds of 16 consecutive split subtrees. It skips a
group only if the combined bounds cannot contain the ring. It checks
partial groups and later additions in the original order.
Clipper2 takes the next local scan line from the sorted local minima
and the queue of active edge tops. It processes equal heights together.
The queue stores up to 64 distinct heights in order. Above that limit
it uses a heap for the rest of the sweep.
If two edges can change order between two local scan lines, the check also
tests the intervening scan lines from other groups. The order of the
contours can change. The connection width check uses `fracture_cached`
or `fracture` on each net. It keeps the scan lines of all copper on that
net and layer. If all the shapes reach Clipper in one group and no
outline splits, the local scan lines already include every height.
Otherwise the first possible crossing starts the search for extra heights.
If the set has at least 4096 heights and verified planes supply more
than half of them, the checker first sorts only the heights in the open
interval. Once the searches have visited as many entries as the list
contains, the checker sorts the full list. For other sets it uses the
full sort from the first search. See the
[comparison of the two methods](research/polygon-union/README.md#scan-lines).
`offset` sends each region to Clipper2 as a group. The wrapper throws an
exception if a result point is outside the coordinate range. The annular width check
uses the difference operation for overlapping pads with round drills or slots.
The copper sliver check uses the union of all nets on each layer. See the [comparison with KiCad](research/polygon-union/README.md).

### Curves for polygon sets

The functions in `hd::polyset` return vertices in KiCad 10.0.9 order, in whole nm.
Keep the exact arcs for pair checks. For a union, use the settings of the KiCad
provider that builds it.

| Check | Error (nm) | Side | Argument |
|---|---:|---|---|
| Connection width (18) | 5,000 | Outside | `connection_width` |
| Solder mask (20) | Board `max_error` | Outside | `CurveOptions{max_error, ErrorSide::Outside}` |
| Copper slivers (80) | 20,000 | Inside | `copper_sliver` |

- `circle` and `oval` round the segment count up to a multiple of eight. The first
  chord starts half a step from the axis. Pass 16 as the minimum for a pad. A circle
  repeats its first point at the end. An oval uses a polygon intersection to trim
  its width before rotation.
- `round_rect` rounds the half-size before the clearance adjustment. The outside
  chords intersect the straight edges. Each corner ends at the reflection of its
  first point about the diagonal.
- `arc_chain` gives the open path for `SHAPE_LINE_CHAIN::Append`. It uses the rounded
  arc centre and splits the error between the two sides. `stroke_arc` uses the height
  above the chord. It draws two end caps and reverses the side of the error for the
  inner arc. If an edge point exceeds the coordinate limit, KiCad clears the path
  and appends the two ends of the chord.
- `bezier` splits a cubic curve at its inflection points. It keeps double precision
  until the last step. `stroke_bezier` returns an oval for each segment.

For custom pads, `PAD::MergePrimitivesAsPolygon` uses the project error for
the anchor and primitives. For a filled polygon, the padstack check uses
the same merge in pad coordinates. It simplifies all primitives before
it adds the anchor. Rounding at a crossing can change the number of
outlines in either direction (see `pad_crossing_fills`).
The sliver and single-pad annular width checks
share `custom_pad_polygon`. If KiCad exchanges an arc's ends, it calculates
a new midpoint. It joins the primitives to the anchor and cuts each hole
to the outer edge before rotation. The cut splits the edge. Keep both
parts when measuring the annular width. A split point can also change
the angle at the next tip after the layer union. See `sliver_pad_arcs`,
`sliver_pad_holes`, `annular_pad_holes` and `annular_pad_rotation`.

The x86-64 comparison job runs `tests/kicad/curve_points.py` to check the 100
reference cases. The C++ tests read the same vertices without KiCad. In a separate
local comparison of 2,000 cases the x86-64 and ARM builds of KiCad 10.0.9 differed
on 19 cubic curves. A second split can change the number of points. The last two
cases in the file record x86-64 answers to such curves. Keep floating-point
contraction off on all platforms.

## Reading a board fast

Footprints occupy 77% of the 85 MB Jetson demo file. Zone fills occupy 16%.
The reader builds the top-level `segment`, `arc`, `via`, `gr_*`, `footprint`,
`group` and `zone` items that the selected checks use. Inside a footprint, it
reads pads, zones, fields, groups, text, outline, courtyard, surface and copper
items. It also reads drawings that custom rules can use. To skip other items,
the reader counts parentheses and lines and respects quoted strings. A scan
uses a bit mask for each 64 bytes to find parentheses, quotes and newlines.
See [Select the checks](#select-the-checks).
The filter and the parser both treat a quote as the start of a string only at the
start of a word. A word such as `footprint""L` stays an unknown item. On a board
without an outline, only `footprint` and `module` advance the footprint index when
the reader calculates drawing bounds.

The parser writes each atom directly into its node. It copies ordinary ASCII
strings in one operation. It decodes escapes and checks UTF-8 when necessary.
For a footprint, the reader checks the full text of each simple placement,
layer, UUID, surface-mount pad and solid line on a technical layer. If the
field has the expected form, the reader keeps its position in the file.
The loader reads the values directly from that text. An escape, a padstack,
a custom primitive or an unexpected field selects the full parser. This
keeps the same errors and line numbers. Each worker reuses a list for each
depth of the tree. It moves the completed lists into its own memory arena.
The loader releases the arenas after it has read the tree.

KiCad starts the front pad corner radius at one quarter of the shorter
side. The pad or its F.Cu padstack entry can override this ratio, including
with zero. The radius on the uncut corners can decide whether a slot
removes all copper (`padstack_front_radius`).

Before the scan, the board reader skips lines whose first non-blank character is
`#`, as KiCad 10.0.9 does. It keeps the newlines so that error messages refer to
the original lines. The comparison tool skips the same comments.

For a top-level zone, the reader keeps the text of each `filled_polygon`. The layer
name can be quoted or unquoted. Whitespace around the name does not change it.
The fixture `fill_layers` includes a comment that names a different layer.
The reader checks each opening parenthesis as it counts the `xy` entries. If
whitespace separates a parenthesis from `pts` or `xy`, the reader uses the tree
for that entire fill (`fill_points`). A fill with an arc remains unchecked.
On large boards, workers can read different fills at the same time. A fill inside
a footprint still uses the tree. The loader checks errors in file order and gives
each valid fill a slot on the board. It keeps the points and the two indexes
that identify the zone and the fill. It then releases the node tree,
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
it builds ends where the scan says. If the text is malformed, the plain reader reads the file
from the start, and reports the error and its line. `tests/test_scan.cpp` and
`fuzz/fuzz_scan.cpp` hold the scan to a byte at a time reference, and the parallel reader to
the plain one.

## Item kinds

`src/item_kinds.cpp` has a list of the keywords that KiCad 10.0.9 and 11.0.0-rc1 accept directly in
`(kicad_pcb ...)` and directly in `(footprint ...)`. The source is `parseBOARD_unchecked`,
`parseHeader` and `parseFOOTPRINT_unchecked` in `pcb_io_kicad_sexpr_parser.cpp` at those tags.
Each kind has one status:

- **Read:** HyperDRC reads what the checks need.
- **Not copper:** the item never has copper of its own. The reader skips it.
- **Noted:** HyperDRC reports missing copper geometry for these items on copper layers.
  It still checks text size and mirroring. A net chain or custom property gives a note on any layer.

<!-- item-kinds:begin (tests/python/test_docs.py compares this table with src/item_kinds.cpp) -->

| Status | On the board | In a footprint |
|---|---|---|
| Read | `gr_text`, `gr_text_box`, `segment`, `gr_line`, `gr_circle`, `gr_arc`, `gr_poly`, `gr_rect`, `gr_curve`, `via`, `arc`, `net`, `footprint`, `zone`, `version`, `general`, `layers`, `group`, `generated`, `module`, `setup`, `title_block`, `property` | `property`, `fp_text`, `fp_text_box`, `pad`, `fp_line`, `fp_circle`, `fp_arc`, `fp_poly`, `fp_rect`, `fp_curve`, `layer`, `uuid`, `at`, `attr`, `descr`, `solder_mask_margin`, `solder_paste_margin`, `solder_paste_margin_ratio`, `locked`, `solder_paste_ratio`, `tags`, `zone`, `zone_connect`, `clearance`, `net_tie_pad_groups`, `group`, `sheetname`, `component_classes`, `stackup`, `tstamp`, `transform` |
| Noted | `gr_ellipse`, `gr_ellipse_arc`, `net_chains`, `drill_chart`, `stackup_table`, `dimension`, `table`, `barcode`, `target` | `fp_ellipse`, `fp_ellipse_arc`, `custom_property`, `dimension`, `table`, `barcode` |
| Not copper | `constraint`, `grid_item`, `drill_map`, `image`, `point`, `generator`, `generator_version`, `paper`, `variants`, `embedded_fonts`, `embedded_files`, `net_class`, `page`, `host` | `height`, `constraint`, `embedded_fonts`, `path`, `sheetfile`, `model`, `image`, `point`, `duplicate_pad_numbers_are_jumpers`, `jumper_pad_groups`, `units`, `embedded_files`, `placed`, `private_layers`, `variant`, `version`, `generator`, `generator_version`, `tedit`, `autoplace_cost90`, `autoplace_cost180`, `thermal_width`, `thermal_gap` |

<!-- item-kinds:end -->

- `module`, `net_class`, `page`, `host`, `tstamp`, `tedit`, the two `autoplace_cost` kinds,
  `solder_paste_ratio`, `thermal_width` and `thermal_gap` are only in older files. KiCad 10
  reads them and does not write them. `transform` is only in files newer than KiCad 10.
- The reader checks outline and courtyard graphics. It reports unsupported KiCad 11 geometry.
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
each noted item on copper, scaled footprints and unchecked KiCad 11 fields. When it is not 0, a run without a
finding ends with exit code 3. Item 12 of [PLAN.md](PLAN.md) covers copper text geometry.
The list has only the direct children of
the board and of a footprint. It does not have the fields in a pad, a via or a zone.

## Text

The reader keeps visible text on every layer. It includes empty strings and knockout
text. KiCad restores visibility for board text. The size and mirror checks skip hidden
footprint fields. The reader keeps hidden fields for drawing rules and text variables.
The last visibility setting has priority.
Without an effects block, a new user field takes the initial layer style.
A built-in field keeps its original style. A dimension uses its nested text UUID if present. The position is the first dimension
point. For the missing outline marker, a horizontal aligned dimension with
outward arrows and outside text can set the board limits. The reader places
the label over the crossbar and measures the extension lines and arrows.
It calculates the metric value from the endpoints because the saved text
can be stale. The Edge.Cuts report uses the same dimension label, including
the unit format and the suppression of trailing zeroes (see
`outline_dimension` and `outline_dimension_above`).
KiCad visits cells of board tables only. Text uses the copper layer indices
followed by the other layers. This keeps the copper masks unchanged.

The first font size is the height. For a pen of 0 or 1 nm, KiCad divides the width by
5 for bold and 8 for normal text. It rounds to whole nm. The maximum pen size is one
quarter of the smaller dimension, rounded to whole nm. Project minima apply to both
silkscreen layers. The rule resolver applies the custom bounds in file order on each
layer. Area conditions need text geometry and keep the check incomplete.

The mirror checks apply to enabled front and back copper, mask, silkscreen and
fabrication layers. HyperDRC checks height and mirroring even if it cannot check
outline font thickness.

### Outline font thickness

KiCad 10.0.9 keeps the `render_cache` of a board text box if its text, angle, font,
offset and mirror state match. `parseRenderCache` sets the offset to zero and copies
the mirror state. `ResolveFont` attaches the font to the cache. Without an outline font
renderer, HyperDRC accepts a final cache with the same literal text and angle when each
line has no spaces. The angle comparison uses the value in the file. In
`glyph_angles`, 0 and 360 degrees give different cache keys. For lines with spaces,
`LinebreakText` needs font metrics to decide where to break the line. Without a renderer,
escapes, variables and missing glyphs keep a positive minimum incomplete.
`tools/bench.py` compares thickness for the supported boxes. With font options
it excludes only the items listed in `stats.text_thickness_unchecked_uuids`.
This keeps resolved items in scope even when a different font is missing.

Each cached polygon is one glyph. Its first point list is the outline. The other
lists are holes. A regenerated glyph (`OUTLINE_GLYPH`) can hold several outlines and holes
in one `PolySet` (for example `i` or `%`). For a positive minimum, `thin_glyph` follows
`DRC_TEST_PROVIDER_TEXT_DIMS`. It shrinks the glyph by half the minimum in whole
nanometres with square joins and simplifies it. A change in the total number of outlines
or holes is a finding. Otherwise it expands the result by the same distance and
unites the paths with positive winding. For nonzero original area, a change of
more than 10% is a finding. The first failing glyph gives one finding for the text item.
For this check KiCad uses Clipper's polygon tree exactly as returned. When every
vertex of a hole lies on the outline, Clipper can put that hole at the top level.
KiCad then sees a change in topology even at a 1 nm minimum, where the offset is
zero (`glyph_inscribed`). Other polygon operations still repair misplaced holes.

`parsePCB_TEXT` calls `SetVisible` on plain board text. Footprint placement sets the
text angle. Both operations clear the saved glyphs. In a test with KiCad 10.0.9,
changing the width in the cache changed the answer for a board text box only.
On macOS, KiCad selected Andale Mono Regular for FreeMono on `tinytapeout-demo`.
It reported two warnings for the multiline labels on the front silkscreen.

The default build (`-DHD_OUTLINE_FONTS=OFF`) does not link FreeType, HarfBuzz or
Fontconfig. It never loads system fonts or substitutes faces.

With `-DHD_OUTLINE_FONTS=ON`, `src/outline_font.cpp` renders outline fonts as KiCad
10.0.9 does.

- **Exact font files (`--font FACE=FILE`, `--font-file FILE`, `--font-dir DIR`).** Each
  option loads only the named files or directories into an isolated Fontconfig
  configuration (`FcConfigCreate`) with no system fonts. A missing, unreadable, corrupt or
  non-scalable font file fails the run with an error. For `--font-file` and `--font-dir`,
  matching considers every family name, including aliases in the same language.
  Cross-family substitution is rejected and the text item stays unchecked (fail closed).
  For `--font FACE=FILE`, an explicitly mapped substitute file is accepted with KiCad's
  family-prefix rule for synthetic styles.
- **System Fontconfig (`--fontconfig`).** This option enables system font matching
  and substitution (`FcInitLoadConfigAndFonts`). The result depends on the installed fonts.
- **Shaping and glyph geometry.** HarfBuzz shapes each text run. FreeType loads glyphs at
  1152 dpi with `faceSize = 1433` (and `917` for sub/superscripts), applies synthetic bold
  (`FT_Outline_Embolden`) or 12-degree synthetic italic when KiCad does, flattens quadratic
  and cubic Bezier curves with KiCad's error limit of 2.0, places, mirrors and rotates each
  contour point with integer truncation, and assigns holes by KiCad's `PointInside` ray
  test. Board text boxes and table cells run `LinebreakText` before checking whether a
  saved `render_cache` still matches. The renderer skips dimensions, leaders and
  text containing variable expressions. The separate variable check can resolve
  a reference or project variable even when glyph thickness stays unchecked.
- **Determinism.** Without font options, both builds use only verified saved glyphs. With font options, each `OutlineFontRenderer`
  owns its FreeType and Fontconfig handles and produces byte-identical reports at any
  thread count.

## KiCad 11 board fields

The reader uses the parser and writer at tag `11.0.0-rc1` (format `20261031`).
KiCad 10.0.9 is still the reference for the checks. The item table lists the
board and footprint keywords. This table gives the fields inside those items.

| Item or field | Reader action |
|---|---|
| Footprint placement | Apply `at` and `transform` in file order. An `at` without an angle keeps the current rotation. A `transform` starts at zero and takes the last `translate` and `rotate`. A missing scale or `(scale 1 1)` keeps the size. Report any other scale, repeated scale or repeated transform and skip that footprint's geometry. From `20260616`, place footprint zones in the footprint frame. |
| Footprint `fp_text_box` | Add the footprint rotation to the local angle and normalize the result to [0, 360) degrees. Custom rules and outline glyphs use that same board angle. The angle of `fp_text` is already in board coordinates. |
| `net_chains` | Count each `net_chain` once, including its `members` and `terminal_pad` fields. An empty list has no effect. |
| `generated` | Read membership and use the last `type`. Report `via_stack`, `via_stitch` (a guard zone with a nonempty `guarded_net_name`) and unknown types. The generator owns its settings, `templates` and `excluded_grid_cells`. Template vias do not enter the board's via list. |
| Zone `fill` | Report `(mode thieving)` or the `thieving` settings once per zone. Read its saved polygons. |
| Ellipses, elliptical arcs and `start_shape` or `end_shape` other than `none` | Report missing geometry on copper, silkscreen, solder mask, Edge.Cuts, Margin, footprint courtyards and custom pads, including padstack primitives. Track missing shapes for drawing and physical rules. |
| `drill_chart` and `stackup_table` | RC1 requires a documentation layer. Report a table once if it or a cell names copper (enabled or disabled), silkscreen, solder mask or `Edge.Cuts`. A missing table layer defaults to `F.Cu`. On documentation, silkscreen and mask layers the reader checks cell text even if it cannot check the table clearance. |
| Bold stroke text | From `20260826`, multiply an explicit base thickness by 1.6 before applying the size limit. |
| `non_component` pad | Read the pad as SMD and report the unsupported type. |
| `custom_property` | Report each property, including properties on documentation items. |
| Project `net_settings` | Report assignments in `net_chain_netclasses` and `net_chain_classes`. Set `Rules::incomplete` when reading the project. The CLI uses this flag to mark the report incomplete. |
| Editor and simulation settings | Skip sketch constraints, snapping grids, drill maps, `drill_symbol_profile`, stackup `dielectric_model` and `spec_frequency`, image opacity and rotation, plot `pngantialias` and `pngdpi`, the generator history `last_tuning_length`, the zone placement `link`, `sim_electrical_type`, `exclude_from_sim`, footprint height and extruded models. These fields add no copper to the saved board. |

A selected check still reports these unsupported fields. The reader uses raw
text to select skipped lists for inspection. It counts parsed fields only.
Before parsing, it looks for the suffix `m_property` once in the board text.
If that suffix is absent, no item can contain a `custom_property` keyword.
This test also works on input without a version header.

### Reader coverage with KiCad 10.0.9

The `text_box_rotation` fixture checks the board angle of four footprint
text boxes with height and disallow rules. Two boxes face 90 degrees and
each triggers both rules. The other two face zero degrees. The boxes use
footprint references and project text variables on separate lines. The board caption contains
`(custom_property X Y)` in quotes, so it must not count as a field.

On 2026-12-31, GCC 13.4.0 counted 2,687 of 33,999 lines in `src` that
the 382 compared boards did not run on `72b5ff0a`. With item 87 and the
new fixture, 383 boards left 2,783 of 34,179 lines unrun. Both Debug
builds included the test-only rule evaluator. The increase of 96 lines
comprised 83 more in `board.cpp`, 14 more in `project.cpp` and one fewer
in `dru.cpp`. The measured count sets the new limit, 41 above the previous
limit of 2,742.

The comparison did not run 100 changed lines in `board.cpp` and 14 in
`project.cpp`. KiCad 10.0.9 rejected test inputs with `transform`, net
chains, via stacks, via stitching, thieving fills, non-component pads,
custom properties, ellipses, elliptical arcs, line endings and generated
tables. It accepted the tuning pattern control. It cannot check KiCad 11
net chain assignments in a project. Unknown items and generators also
prevent a comparison. The comparison uses full boards, so it cannot test
the code that inspects skipped footprints with `--only`. The reader,
project and CLI tests cover these paths.

### List names added by the RC1 upgrade

The [local inventory](PLAN.md#87-read-the-boards-that-kicad-11-writes-done-2026-12-31)
compares the list names in each input set with those in its saved copies.
The 253 fixtures gained 43 names. Both demo sets gained the same seven names,
all in the fixture list. A new name in this comparison can also be a KiCad 10
default that a short fixture omitted.

| Context | Names added in the fixtures |
|---|---|
| Placement | `transform`, `translate`, `rotate`, `scale` |
| Stackup | `copper_finish`, `dielectric_constraints`, `dielectric_model`, `epsilon_r`, `loss_tangent`, `material`, `spec_frequency` |
| Plot | `pngantialias`, `pngdpi` |
| Zone fill | `hatch_border_algorithm`, `hatch_orientation` |
| Dimension and property | `arrow_direction`, `keep_text_aligned`, `unlocked` |
| Tuning pattern settings and history | `corner_radius_percent`, `initial_side`, `is_time_domain`, `last_diff_pair_gap`, `last_netname`, `last_status`, `last_track_width`, `last_tuning_length`, `max_amplitude`, `min_amplitude`, `min_spacing`, `origin`, `override_custom_rules`, `rounded`, `single_sided`, `target_delay`, `target_delay_max`, `target_delay_min`, `target_length`, `target_length_max`, `target_length_min`, `target_skew`, `target_skew_max`, `target_skew_min`, `tuning_mode` |

The reader applies placement as shown above. The other names add no separate
copper item. The checks use the saved tracks and zone fills. The reader test
loads all 43 names from [the inventory board](../fuzz/corpus/kicad11_inventory.kicad_pcb)
and checks the board again with each metadata field removed in turn.

## Copper text, silkscreen and solder mask

The reader uses the KiCad stroke font in `src/newstroke.inc`.
See `NOTICE` for the source and licence. Each stroke keeps the item
identity of its text. The pair checks use the placed strokes. The
checker keeps drawings on technical layers separate from copper.

For axis-aligned stroke-font knockout text, `Checker::knockout_material`
joins the stroke polygons, expands their bounding rectangle by KiCad's
margin and subtracts the strokes. Silkscreen checks and the edge check on
disabled copper use the resulting polygons, including their holes. A failed
polygon operation makes the check incomplete. See `silk_knockout`.

The silkscreen check compares items on each face with the board edge,
other silkscreen items and mask openings. The mask check applies local
margins and custom rules. A positive minimum web width can join adjacent
openings. The checker converts curves to polygons for this union and
uses the original shapes for pair checks. It counts incomplete faces
in `stats.mask_faces_unchecked`. The mask union uses the stored vertices
of graphic polygons. The reader converts each arc with `polyset::arc_chain`
before footprint placement. The mask check uses the same function for
arcs in the outline of a custom pad. For an unfilled rounded rectangle,
KiCad builds the corner chain with one fifth of the project error. The
mask union uses the arc unless only one chord remains (`silk_mask_round_rect`).

KiCad reports the first edge that clips a silk item. It indexes board
drawings before footprint drawings. A rounded rectangle starts with
the closing arc when it has one. KiCad indexes each Bézier chord
separately. The first chord within the copper edge search distance
selects the whole curve for the silk check. See `silk_curve_order` and
`silk_curve_footprint`. Compile the checker and its callers with floating-point
contraction off. A fused multiply-add can change a tie in the edge tree
and select an arc instead of the curve. The linker can use the copy of
the inline tree code from either the checker or its caller.

A `solder_mask_expansion` rule can use drawings on user layers to increase the
search distance. A `silk_clearance` rule can select fabrication lines. An
`assertion` can select graphics on user layers absent from the layer table.
The reader records these names even if a graphic has a local mask margin.
Each of these constraints sets `reads::kMaskRuleGraphics`. Without them, the CLI
can skip footprint lines on fabrication and user layers. It keeps local mask
margins and records when the board margin applies. The full library reader
keeps all lines.

KiCad filters silkscreen pairs by contact with the board only if the board
has an outline. A single chord of a small arc encloses no area. A rectangle
keeps all four sides even when its diagonal is below the join tolerance
(`silk_tiny_rect`). A closed
footprint contour with a pad outside it is a cutout. By itself it leaves
no board area. If another footprint supplies the board, the cutout still
removes material. A disjoint cutout adds no board material outside that
outline (`silk_external_cutout`). KiCad joins board edges up to 10 µm apart. A 5 µm gap
in the board still leaves a hole from the footprint. For a gap over 1 µm,
the outline builder checks the join. The end of a rotated arc can differ
by 2 nm between the outline and the collision shape. That difference can
leave the board open (`silk_arc_gap`). See `silk_tiny_arc`,
`silk_footprint_hole`, `silk_nested_fp` and `silk_joined_hole`.

For a tented via or a bare pad, the mask search starts at the nominal
item box. The via box extends 1 nm farther in positive x and y than
a pad box of the same size (`mask_pad_box`). KiCad grows this box and
the opening's box by the largest clearance. On a machined layer the collision test uses only the bore.
For a tertiary via drill, KiCad uses the primary drill diameter. A wide
bore can reach an opening outside the search. See `mask_bored_via`,
`mask_bored_pad` and `mask_tertiary_via`.

The mask bridge check uses `PCB_VIA::IsOnLayer` for openings and bare
copper. On a two-layer board, a via from F.Cu to a disabled inner layer
can include B.Cu in `GetLayerSet` for hole clearance. Its drill span
ends before B.Cu, so it cannot bridge a back opening (`mask_disabled_via`).

A silkscreen label can cross an edge between two letters. KiCad finds the
nearest point on the outline after it joins each cutout to the outline
with a horizontal line. If the point lies on this line, KiCad reports a
finding only if an actual edge passes through it (`silk_cutout_link`).
If the polygon build fails, KiCad skips the joins. A cutout can still
separate two letters, but KiCad searches only the outer contours for
the nearest edge (`silk_unjoined_cutout`). The board polygon uses the
project arc error. This can put the nearest chord outside the edge hit
tolerance. It can also make a contour cross itself even when the 50 µm
outline check succeeds. See `silk_arc_chord` and `silk_arc_build`.

For a filled circle inside a rectangular opening, KiCad measures the
distance to the nearest side.

An arc stroke can extend past the nearest side of a rectangular pad. KiCad
measures the distance back to that side. For a negative mask margin on a
rounded pad, the checker tests the inner rectangle and its four thick sides
separately. The rectangle test squares the limit. The side tests keep its sign.

KiCad 10.0.9 checks a pair of apertures once. The thread that first visits the
pair sets the order. Only the second footprint supplies the bridge exemption.
In a test with two such pairs, 12 runs on the same board gave four different
sets of findings. HyperDRC accepts the exemption on either aperture. For bare
copper against an aperture, only the aperture can supply it.

## Connectivity

Before checking, `compute_connectivity` repeats KiCad's `RecalculateRatsnest`: items whose
copper overlaps (strictly; cores meeting at a distance of 0 count) are connected, except two
items whose nets differ and that can't change net (pads, free vias). In each connected cluster
(zones excluded), if the pads agree on a net, tracks, vias and board graphics take it; with no pad, the net of
the cluster's first item with one, in the order KiCad builds its items (tracks and vias in
file order, then pads and board graphics, see `CN_CLUSTER::Add`), not the most common net. KiCad really takes the
item it holds first in a `std::set` of pointers, by heap address, so for such a cluster its
answer can change between runs; `Connectivity::ambiguous` counts them and the report notes
them. This is why KiCad never reports two touching tracks of different nets
when a pad settles them, and `--keep-nets` turns it off. It also decides flashing: a via or
pad with `remove_unused_layers` has copper only on layers where something of its net
connects (or a zone layer connection forces it), else its bare hole is its copper there.

The checker can search the grid cells and the filled islands in parallel. It uses at most
one worker per 1,024 indexed copper items and stays on the calling thread below 2,048.
Each worker reads the same grid and writes contacts to a list for its range. After the
workers finish, the checker adds contacts in the original search order. This preserves
the order of neighbours during net propagation. The lists hold at most 1,048,576 pairs
in total per search. If a range exceeds its share, the worker frees the partial list
immediately. After the workers finish, the checker repeats that range directly into
the graph. It frees each saved list as soon as it has added its contacts.

`Connectivity::graph` holds the result as a graph for the connectivity checks. Its nodes are
the tracks, vias, pads, board copper graphics and each island of each board zone fill
on each layer. Each graphic has one node. All its strokes and fills can connect it
to another item on the same layer. A graphic on a disabled layer stays in
the ratsnest as a separate node. A graphic can take a net from a pad. It cannot
make a via or pad keep copper on an unused layer. The graph excludes footprint
graphics and footprint zones, as KiCad does. It gives the neighbours, layers and cluster of
each node. One net can have several clusters. The rules for zones are KiCad's:

- An island connects to an item if it contains an anchor of the item or if their
  copper overlaps on the island's layer. A touch at a
  distance of 0 is not sufficient.
- The nets must be the same, except for items that can change net (tracks, board
  graphics and vias that are not free).
- Two islands of one zone never connect directly to each other. Islands of two zones connect
  when they have the same net and layer, and a corner of one is in the other.
  KiCad also accepts a corner just outside an edge if the nearest point on that
  edge rounds to the corner in both coordinates. The island test uses
  `kicad_int::nearest_point` on edges whose bounding boxes contain the corner.
- Zones do not take part in net propagation. But a via that connects only to zones takes the
  net of one of them, unless one of them has the via's own net.
- An SMD pad is known only on its first copper layer. A plated pad is known from front to back.

**Dangling items.** `find_dangling` reads the graph. A track end is connected when a zone, pad,
via, board graphic or another track is within half the track's width of it.
For a point on the sweep of another arc, KiCad truncates the radius to
whole nanometres before it rounds the radial gap. A gap equal to the
sum of the two half widths counts as contact (see `dangling_arc_radius`).
A track or graphic that reaches both ends counts once. KiCad selects the nearer end by
the distance to the graphic's position or to the other track's nearer end. A tie
selects the end of the track instead of its start. A via is connected when its
neighbours start on two different layers. `src/dangling.cpp` gives the details, with the names
of KiCad's functions.

**Missing connections.** `find_unconnected` uses the graph after net propagation.
A track or arc has an anchor at each end. A via or solid graphic has one at its centre.
Other graphics use the points from `PCB_SHAPE::GetConnectionPoints`. A line or
Bezier has two ends. An arc adds its midpoint. A circle has four quadrant points.
A rectangle or polygon uses its vertices. A pad uses its
copper centre for each padstack shape, including the rotated offset. KiCad 10.0.9
builds the board with `CN_LIST::Add(CN_ZONE_LAYER*)`. This adds no anchors to the
island. A fill can connect other anchors. A cluster of islands alone adds no edge.
A free pad keeps its own net for this check.

KiCad uses Kruskal's algorithm on a triangulation. HyperDRC starts with each copper
cluster connected. It uses a k-d tree and Boruvka's algorithm to select a minimum
spanning tree. The weight is the distance in whole nanometres, rounded to the nearest
integer. Coincident points in different clusters have weight one. HyperDRC uses a
fixed order for ties. As in `OptimizeRNEdges`, a nearby fill can supply the witness
after the tree is complete. HyperDRC keeps witnesses on the original net and uses the
closest polygon points for a zone pair. KiCad can show a different point or even a
zone of another net that touches an endpoint. These changes do not join clusters.

**Zone connections.** Each stored board fill needs a path to a non-free pad on
the same net. A track or via alone does not prevent an isolated island. The checker
uses the cluster after net propagation. It keeps each island as a separate finding.

For a thermal relief, the checker makes an outer polygon at half the gap. It
counts distinct integer intersections with each fill and divides by two before
it adds the counts. Spokes to a fill with just one connection count separately.
For ordinary pads, KiCad also checks connected track, arc and via ends. If only
the separate spokes remain, they count again. A custom pad with spoke vectors
uses their number and skips both steps. The gap rule sets the finding's severity.
For `min_resolved_spokes`, KiCad requires one unquoted number. It reads
the signed decimal integer before a point or exponent. HyperDRC uses the
same 64-bit conversion as Linux KiCad 10.0.9, then takes the low 32 bits
as a signed integer. In `thermals`, both `+4.5e+0` and `4294967300` set a minimum of four.
For a custom pad, KiCad joins the anchor and primitives at the project
tolerance before rotation. The thermal check expands the placed copper by
half the gap plus 20 µm, cuts any holes open and tests the first outline
(`thermal_pad_union`). A failed conversion leaves this check incomplete.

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
| copper / copper | same net (tracks and vias: no net too; pads: a nonzero net), same item, pads of one net tie or one logical pad (those within the larger clearance are shorts) | clearance from the rules, raised by a pad's or footprint's override when the other item is on a copper layer, a zone's own clearance; diff pair gap within a pair | `tracks_crossing` (checked first with KiCad integer segment intersection in UUID order within `m_DRCMaxClearance`), `shorting_items` (touching copper; two pads only when both have a net), else `clearance` (a `SHAPE_CIRCLE` strictly inside an axis-aligned `SHAPE_RECT` pad reports `clearance`, matching KiCad 10.0.9) |
| copper / hole | same net, the item's own hole, a pad's unflashed layer against another pad | hole clearance (above 0), raised by a pad's or footprint's override when the other item is on a copper layer | `hole_clearance` |
| copper / outline or Margin | non-copper NPTH pads (no annular ring), connector pads and castellated pads; an NPTH slot counts as outline | copper to edge clearance; touching counts | `copper_edge_clearance` (one per via, pad or zone and layer in each search) |
| hole / hole | layers don't overlap; two microvias; slots | hole to hole | `holes_co_located`, else `hole_to_hole` |

The effective limit is `max(0, rule - epsilon)`. KiCad's `DRCEpsilon` is 0.5 µm.
Near a tie the integer collision test decides. A segment against an arc can collide
at the limit. A full circle can use a different test even far from a tie. For a
radius of at least `INT_MAX / 2.0` nm the segment test uses the two chords that meet
at the midpoint. For a circle they form the diameter through the specified end.

Each stroked side of a pad uses the arc and segment test even inside the
clearance limit. The last candidate that hits can leave a gap where the
nearest candidate gives a short (see `arc_pad_stroke`).

An axis-aligned round rectangle has an inner rectangle and four strokes.
For each stroke, KiCad adds the corner radius to the effective clearance.
If a positive sweep exceeds 180 degrees and the gap between the arc ends
is less than this sum, KiCad tests a disc against that stroke. It still
tests the original arc against the inner rectangle. The smallest distance
from the tests that find a collision determines the finding. See
`arc_roundrect_tie` and `arc_roundrect_core`.

For a large arc and a straight track, KiCad can report a short even if the gap
exceeds the clearance. It projects a track end onto a chord and measures the
distance from that point to the chord. The search boxes limit this test
(`src/kicad_track_box.hpp`, `large_arc_search`). Connectivity uses the boxes of
the two board items. The copper check uses the board item with the lower UUID
to query the box of the other track's shape. KiCad expands both boxes by the
board's largest clearance. This includes the 1 mm rule for barcodes even on
a board without barcodes.

The same chord test applies to a large graphic arc against the sides of
a turned pad and its drill. Once KiCad finds the pad in the search, it
tests every side and the drill. A side can project onto a chord even
when it lies outside the arc's box. In `pad_chords`, only the copper of
P2 reaches the search box. P3 is outside it.

**Copper graphics.** A board graphic takes part in net propagation. A footprint graphic has no net.
KiCad thus tests a graphic against other copper also when no net is given on either side. When
the two items touch, the type depends on the item with the larger uuid: with a net it is a
short, without a net it is a clearance finding with a distance of 0. In a net-tie footprint, a
graphic that touches a pad of a group can touch copper of that pad's net (`is_net_tie`). KiCad
decides this at the closest point of the pair, and so does HyperDRC: the exempt pair competes
with the pair's other findings and is then dropped (`Violation::exempt`).

KiCad starts a clearance check between a via and a graphic from the via in both
UUID orders. It starts a check between a graphic and a pad from the graphic.
On a machined layer without a copper pad, this order matters. KiCad uses the
bore for the item that starts the search and the original drill hole for the
item that the search finds. See `graphic_bores`. The separate pad check
compares even an unflashed NPTH pad with a via drill when the hole clearance
is positive. The padstack shape can be smaller than the drill (`npth_via_clearance`).

With only a tertiary drill, KiCad uses the primary drill diameter on
the machined layer. In `bore_tertiary_ring`, the remaining copper is too
close to a track. HyperDRC marks the check incomplete. The parity
generator puts narrow bores between cells when all cells are in use.
This keeps the bore and its tracks together on crowded boards.

Against a circular pad, KiCad can reject the nearer end of an arc
after it rounds the angle. The clearance check tests the arc slice
even well inside the clearance limit (`arc_pad_slice`).

Against a segment, KiCad tests the straight sides and arcs of a filled polygon
or rounded rectangle separately. Connectivity accepts an arc hit at equality.
The clearance check asks for the distance and compares it again with a strict
limit. The polygon stroke still follows the chords (`graphic_chain_limits`).
For a filled rounded rectangle, the search box includes the rectangle corners.
The arc can extend past the chords of the fill (`graphic_tie_edges`).

A ring (the stroke of a circle, or an arc of more than half a circle whose ends are closer than
the clearance) is a special case, because KiCad does not measure it exactly
(`SHAPE_ARC::Collide`). KiCad measures tracks, lines and polygon sides from the ring's centre
line and does not subtract the ring's half width. It also takes the ring for a full disc, unless
both ends of the track are well inside it. `kicad_ring_gap` (`core_shape.hpp`) gives these
distances. Thus HyperDRC, like KiCad, does not report a track that is too near to a ring by less
than the ring's half width. A filled circle with a stroke, a graphic or a primitive of a custom
pad, is a disc and a ring in KiCad, so its stroke is measured in the same way.
The copper search tests the inner polygon of a round rectangle with zero
stroke width and each stroke separately. It also tests the pad's drill.
One hit at the search clearance admits the whole pair. See `ring_pad_search`.
The edge search uses the largest edge clearance first. A positive rule for
some other item can make the search miss a stroke that the zero-clearance
test would have reported. If any part reaches the edge in the search, KiCad
tests the whole item, including its stroke (`graphic_chain_limits`).

KiCad tests the start point of an arc against a closed polygon before it tests
the sides. A start point inside the polygon gives a distance of zero. For an
axis-aligned rectangular pad, KiCad tests only the sides. Pads R5 and R6 in
`copper_graphics` show the difference. When a stroke overlaps a side,
KiCad keeps the first such side in the rectangle outline. It moves the
arc point by half the stroke width and measures the distance again.
If the point goes past the side, the distance can be positive. See
`arc_rect_overlap`.

For a round pad or via, KiCad checks that each candidate point lies
within the arc sweep. The sum of the start angle and the sweep can round
below the angle of the end point. KiCad then rejects that point, even
if it is the closest one. HyperDRC applies this test to gaps inside
the clearance limit as well as at the limit. In `arc_circle_ends`, only
the pad near the start of the arc gives a clearance finding.

**Net-tie pad groups.** `check_net_tie` follows KiCad's `FOOTPRINT::CheckNetTies`. In a net-tie
footprint, the footprint's graphics that touch are one piece, and all pads that one piece joins
must be in one group. If not, the finding is a `shorting_items`. This check looks on the front,
the first inner and the back layer only. It includes `In1.Cu` even on two-layer boards,
where a through-hole pad can still have its inner annulus for this check.
KiCad names a graphic only if it hits the marker within 1 nm. For an arc,
the test uses the centre and ordered ends rotated with the footprint.
Fitting a circle through the three placed points can move the stroke
across the marker (`tie_arc_centre`).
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
KiCad builds its cache of tied graphics with an integer collision test.
A ring can overlap a rectangle and still miss it in this test. For a
pad pair KiCad checks the net code of the lower UUID pad against the
other footprint's tie groups, even when that code is zero (`ring_pad_search`).
For a track or via against a pad, KiCad tests both directions. A track,
via, pad or board graphic can use net code zero. A footprint graphic has
no net pointer. The hole clearance check requires a nonzero code for a
net-tie exemption. In `net_zero_ties`, the copper exemption leaves the
hole marker at T4 for the project's exclusion to match.
KiCad tests a net tie at the collision point of the closest parts.
For an arc against a segment, KiCad takes the point on the arc for the
last candidate that collides. It stops at the first candidate that touches
the stroke. For a polygon, it keeps the first side at the least distance.
For an arc or a ring against a circle or a rectangle, KiCad adjusts
the point on the arc for the stroke width. It then uses the midpoint
of the two nearest points, in whole nm. See `graphic_tie_positions`
and `net_tie_collisions`.
For a rectangle on the axes, the first side that the stroke overlaps takes
precedence, even if the centre line crosses a later side (`graphic_tie_edges`).
At the same integer distance, the first pair of parts in KiCad's compound
shape order decides the result. If that pair is exempt, the other parts of
the same items on that layer are exempt too. HyperDRC marks these findings
before it removes any of them. See `tie_compounds`.

For a filled polygon with a stroke, KiCad first expands the polygon.
It keeps only the parts with positive winding in that drawing
(`polyset::positive_offset`, `graphic_tie_edges`). Then `check_net_tie` combines
the drawings and zone fills on each layer with `polyset::simplify`.
KiCad checks the pads against each outer contour, including
pads inside a closed loop. In `drawn_net_ties`, a hollow rectangle and a ring each
join two pads inside the loop. Only the pairs in separate groups give shorts.
The first edge at the minimum whole-nanometre distance
from the pad midpoint determines the point of the short. The order from Clipper
matters when two edges are equally near. KiCad tests the drawings on all copper
layers at that point before it tries the zones. A finding names the drawing or
zone and both pads, or just the two pads when the hit test finds no item.
The report uses the index of the source drawing in the board's graphics list.

For old fills that KiCad expands, unread strokes or coordinates outside the
supported range, the report marks the check incomplete. If a library caller
adds groups after reading a footprint, the original net-tie strokes are absent.
In this case `net_tie_checks` uses the effective shapes. A loop of several
drawings, an unsupported zone fill or an ambiguous witness makes this check
incomplete.

KiCad 10.0.9 omits footprint zones from `BOARD::FillItemMap`. The JSON report can thus
name only the pad in a finding that also involves a footprint zone. The strict comparator
rejects that report. The separate `test_net_tie_zone` test checks the pad identifiers,
types and severities. It also checks the zone identifier in the HyperDRC report.
**Zones.** Fills are as KiCad left them (no refill; a zone with no fill is reported as not
checked and makes the exit code 3). Each fill looks at the cells under it in both grids: items and
holes of other nets (and no-net items against a no-net pour) are clearance and hole clearance
findings, never shorts; the outline gets one finding per zone and layer. Pours of two nets are
compared only when their fills' boxes meet, by their edges; a teardrop is tested like a track.

For a via with a padstack, connectivity and clearance use the pad diameter
on the layer under test. A bore can replace that pad. The via box and the
track endpoint test use the largest diameter across the stack. The box
rounds the radius up. The endpoint test rounds it down and includes the
boundary. KiCad checks diameter and annular width once per padstack entry.
The reader applies the fields in file order. The via size and the F.Cu
size set the same entry. Before the first mode, a layer sets the common
size. In `front_inner_back` mode, In1.Cu represents the inner layers.
The size rules also check entries for disabled copper layers. These
entries do not add any copper to the board.

The reader applies each drill field in file order. A new value replaces
only that field. When KiCad reads a layer pair or a via type, it clears
the size of each backdrill or tertiary drill with no enabled stop layer.
A through via gets the two outer layers when KiCad reads its layer pair.
See `via_drill_order`.

For a zero via drill, `PCB_VIA::GetDrillValue` uses the effective net class.
The checker works on a copy only if a via has a zero drill. It selects the
first assigned or matching class that gives the required field, in order of
priority and then name. An omitted field inherits from Default. Without a
Default entry, KiCad uses 0.3 mm for a via and 0.1 mm for a microvia.
A Default entry replaces those values. If that entry omits the field, KiCad
uses −1 nm. An explicit zero stays zero. The checker compares the signed
drill with the minimum, even if the minimum is zero. Integer division gives
a radius of zero in both cases. See `via_drill_limits`.

`netclass_bus.hpp` expands a bus pattern before the matcher tests each
member. An unassigned bus can inherit a common class from its members.
The limits are 4096 expanded patterns per project, 4096 members per net,
1024 bytes per expression, eight levels of groups and a maximum index of
2147483647. An expansion outside these limits makes the report incomplete.
See `via_bus_drill`.

The checker uses the file net for the first
connectivity pass. If propagation changes the drill, it repeats that pass
and checks that the new net still gives the same drill. See `via_class_drill`.

**Copper connection width** (`connection_width`). For each net and layer, the checker joins
the saved fills, tracks, flashed pads and flashed vias. It uses the polygons that KiCad
10.0.9 draws with the error on the outside. The maximum error for these polygons is
5 µm. The project error setting also applies to custom pad primitives.
For an arc primitive, KiCad can swap the ends and recompute the midpoint.
The checker draws the stroke with error outside for the copper union and
inside for the pad hit test. It joins the primitives in pad coordinates
before rotating the outline. A polygon primitive with an arc uses KiCad's chain of
points. See `connection_width_custom` and `connection_polygon_arc`.
For a custom pad rectangle, KiCad orders the two corners along each axis
before it draws the strokes. The order affects which vertices remain
after the union (`connection_rect_order` and `connection_rect_rotated`).
On each layer the checker saves the clipped outline of a straight track before
rotation and translation. It uses the rounded length and radius as the key.
It also saves the circle of a via by radius. It checks the coordinates again
after it puts each outline in position.
`polyset::fracture` simplifies the copper and joins each hole to the nearest edge on
the left. It tests the edges in insertion order, including the edges of earlier holes.
A distant arc can change the rounded positions of two edges at a track
joint. In `connection_scanline` the arc on F.Cu removes a 0.2000 mm neck.
The same tracks on B.Cu still have the neck.
A separate via on the same net can change the rounded vertex at a track
joint (`connection_scanline_via`).
If both neighbours of the bridge vertex lie below it and the next edge
is vertical, the checker lets Clipper choose the start of the hole.
The choice can change the cut and expose a third neck (see `connection_bridge` and
`connection_ring_bridge`).

`src/connection_width.cpp` tests the corners in outline order. A grid limits the search to
nearby corners. Each vertex links to the previous vertex in its grid bucket.
The search thus visits copies of a bridge point in descending index order.
For equal distances the checker uses KiCad's Morton order. It searches
up from the current corner first, then down. Both parts of the cut must extend far enough in x and y.
The checker excludes the two corners and their neighbours from later matches. It repeats
the search for each distinct minimum after it subtracts twice the sum of the DRC epsilon,
the project error and the 0.5 µm fill margin. It tests the midpoint against items of all
nets with the full minimum as the search radius. For arc tracks, `PCB_ARC::HitTest`
adds the two signed turns at the arc midpoint. If either turn exceeds half a circle,
the hit test can follow the other part of the circle. The applicable rule must have
that minimum. Copper graphics and text can select a rule at this step.
They add no copper to the union. KiCad searches the expanded boxes of
individual shapes. The polygon of a custom arc can extend past its box
(`neck_custom_arc`). For text, KiCad searches the stroke boxes and tests
the midpoint in the local coordinates of the label (`neck_copper_text`).
A microvia that starts on a disabled layer can retain a back pad in the
union even when the search tree omits it (`neck_disabled_via`).

When several pairs can select different rules, the check is incomplete
only if they can change the finding or its reported rule.
KiCad selects the first two contributors, with non-zone items first. It then
omits footprint zones from JSON. The comparison checks that the remaining
identifiers can come from that selection. It also checks the layer, the rule
and the two widths at the precision of the KiCad report. See `connection_zone_order`.

The width and sliver checks can each reuse geometry across layers that have
no tracks or copper drawings. Each zone must have the same layer membership
and the same fills, rings and points in the same order. The pads and vias must
have the same copper on both layers, including the flash state and via span.
The checker excludes padstacks with layer-specific shapes or diameters.
The two layers must also have the same sliver support. For width, the checker
finds the necks once and tests the items and rules again on each layer.
For slivers, it reports the tips or the incomplete check on each layer.

The width check can also skip a net on a different plane. For each via
and pad on the net, it keeps the layers with the same flash state as the
current layer. This includes items absent from the current layer. The
items stay in board order. A track or copper zone on the net excludes
that layer, as does a flashed item with layer-specific shapes or sizes.
The checker saves the matching layer mask only if it finished all the
width searches and found no neck. A neck counts even if the rule on that
layer hid it. The mask lasts for one check. It holds no polygon data.

The sliver check saves circles by radius on each layer. Vias and round
pads with zero offset have separate tables because their minimum segment
counts differ. The checker rounds each pad centre before translation.
It checks the range of each vertex after placement.

**Zones that intersect** (`zones_intersect`, the same-net branch of KiCad's `testZonesToZones`).
Two copper zones of one net and one priority, on a layer that both are on, must not overlap or
touch: KiCad cannot know which one to fill first. No net is one net here. The test uses the
outlines, not the fills, so it includes zones that are not filled. It does not use the clearance
rules. A teardrop is not a zone here. KiCad makes the union of the rings of each outline, cuts it
into triangles, and compares the triangles. `zone_outline.cpp` tests the rings directly.
- The outlines meet where an edge of one is at KiCad's integer distance 0 from an edge of the
  other, or where one is inside the other.
- A point is copper where its winding number is not 0. Ring 0 turns one way and the holes turn the
  other way. Thus a hole that goes outside ring 0 adds copper there, as in KiCad.
- An edge with no copper on either side does not count. Examples are a hole's edge along the
  outline, and a spike.
- An arc is KiCad's chain of points (at most 0.5 µm from the arc), not the exact arc.

Each shared enabled layer gives one finding, as in KiCad. KiCad's triangles are not always the
whole area: they leave out a corner up to 50 nm from the corner before it, and a triangle with a
side of less than 32 nm. Thus a neck of 31 nm between two large areas is not there for KiCad.
`ZoneOutline::detail` finds these outlines: two corners, or a corner and an edge, 50 nm apart or
less. It includes the corners that the union adds (where edges cross, and where a hole is joined to
the outline). For a small detail, a gap over 103 nm allows for 50 nm on each
outline and 3 nm for rounding and contact. A hit between KiCad's triangles
confirms an overlap. The union can also round a crossing to whole nm.
`same_in_kicad` tests if a move of 1 nm changes the answer. If the result
remains uncertain, HyperDRC counts the pair in `zone_pairs_unchecked` and
marks the check incomplete.

**Single items.** Track width, via diameter, drill size (vias, and pad holes against the
minimum through hole: the narrow side against the minimum, the long side against the
maximum), annular ring (vias by formula; pads by formula for simple shapes, by KiCad's integer
polygon and nearest-point arithmetic for other single pads).
KiCad checks each unique padstack entry. An active inner-layer rule
also applies to entries on disabled inner layers (`annular_disabled_layer`).
For a normal padstack, KiCad checks overlap on F.Cu. A pad with a centred
hole can use its own dimensions when the only other pad is on B.Cu. An
offset hole needs the polygon calculation. This combines the copper of all
pads with the same number in the footprint and subtracts the other drills.
See `annular_sides` and `annular_ovals`.
HyperDRC draws the pad under test with inward chords and the
other pads with outward chords, as KiCad does. It checks the nearest points of
each side against the centre segment of the slot. KiCad rounds the drill half
size to the nearest nm and truncates the copper radius of a circle. The test
board `annular_max` covers both rules and both directions of a drill offset.
The combined polygon calculation accepts circles, ovals, trapezoids and rectangles
with square, round or chamfered corners within 0.5 m of the origin.
Other shapes and coordinates outside this range make the report incomplete
when the check needs the combined outline.
HyperDRC also checks the length of each track and arc when a
`track_segment_length` rule asks for it.

**Matched length, skew and via count** (`DRC_TEST_PROVIDER_MATCHED_LENGTH`, `Checker::length_checks`).
Every track, arc, via and pad on copper is evaluated against `length`, `skew` and `via_count`
rules. The checker caches the result by constraint, rule item key and layer.
Each item enters the union set for the last matching parent rule of each constraint type,
grouped by propagated net. For `via_count`, each selected via counts as one only when
`use_height_for_length_calcs` is enabled in the project. For `length` and `skew`, `measure_length`
(`src/length.cpp`) merges collinear tracks, clips tracks inside pads and vias, adds stackup via
heights and pad-to-die lengths, and checks min/max bounds (`length_out_of_range`,
`skew_out_of_range` for groups or `within_diff_pairs`). Unsupported geometry increments
`DrcResult::net_lengths_unchecked` and marks the run incomplete; time-domain (`ps`/`fs`) length
and skew rules are marked not applied.
For these three constraints and both differential pair constraints, the
parser uses KiCad 10.0.9's Linux x86-64 conversion. It converts nonfinite
values and values outside the signed 64-bit range to the signed 32-bit
minimum. It limits other results to the signed 32-bit range.

**Differential pairs and tuning profiles** (`DRC_TEST_PROVIDER_DIFF_PAIR_COUPLING`,
`Checker::diff_pair_checks`). Tracks, arcs and vias of differential pairs (`+`/`-`, `P`/`N`,
with optional trailing digits and underscores) are grouped by pair and `diff_pair_uncoupled`
rule name. `coupled_tracks` (`src/diffpair.cpp`) matches parallel segments and concentric arcs
on the same layer; `gap_blocked` probes the broad phase (`BroadPhase`) for intervening copper
that blocks coupling. Gaps outside `diff_pair_gap` (from custom rules, tuning profiles or board
minimum) report `diff_pair_gap_out_of_range`; uncoupled length exceeding `diff_pair_uncoupled`
reports `diff_pair_uncoupled_length_too_long`. Project tuning profiles (`src/project.cpp`,
`src/rules.cpp`, `src/constraints.cpp`) generate `missing_tuning_profile` findings for named
classes whose profile is absent, and implicit track width, diff pair gap and clearance rules
ordered in KiCad 10.0.9's three buckets (`Default`, complete single netclasses, and composite
netclasses by full effective name including `,Default`).

**`fromTo()` paths** (`from_to` in `src/connectivity.cpp`). The search starts at pads
that match the second argument, as in KiCad's `LIBEVAL`. The pad patterns ignore case.
The search for a destination excludes zone islands. Exactly one other pad name
must match the first argument. The path search then includes zone islands.
If the search reaches the destination twice, it keeps the second path.
The checker records the selected items in `RuleItem::paths` before rule binding,
for both applied rule conditions and assertion expressions.
Unread board copper graphics keep the rule from being applied.

HyperDRC visits neighbours in graph order. KiCad 10.0.9 visits them in memory
address order. For each call, the checker compares the union of the selected
items across pad pairs. All islands of a zone count as one item.
The checker also tries reverse order. Only neighbours that enter the queue
together and can still add nodes can affect the search. All visits
and pad pairs in that component share one order. The components include
zone islands and contacts between different nets. Disconnected components
can use independent orders. A zone always selected by one component stays
selected even if a path in another component changes.
Each trial orders up to eight competing nodes. The search records which
siblings must come first and tries other choices in up to 24 trials per
component. If either limit stops the search, all reachable items in that
component are uncertain except the endpoints and zones that another
component always selects. A partial trial cannot prove a change.

The checker combines the items that differ from graph order across all
the orders that it tests. Items with the same list of changed or uncertain
calls share a flag. They can share a rule cache entry if their selected
paths and the other properties that rules read also match. On these items,
the checker bypasses cached expressions that contain `fromTo()` to see
which calls run. A rule condition or assertion must evaluate a changed
or uncertain call on that item before HyperDRC marks the report incomplete.
For example, a track width check does not read a via. A hole size check
does not read a pad without a drill.
Preparing the cache, checking possible margins and skipping a branch of
a condition do not count. If another path could select the item, the
margin includes the rule distance. This keeps the pair available for the
full check. An evaluated call on a changed or uncertain item gives
`ambiguous_paths: true` and exit code 3. The findings still use graph order.

The physical clearance checks can evaluate a path condition when they
measure a gap or query an area for a keepout. Either use can make the
report incomplete.

On `vme-wren`, this can change which items the length rule selects
on `/DDR4-PS.DM1`. The [length test](../tests/length/check.py) fixes the items on
each of three paths to test the length calculation separately from path selection.
Graph order reproduces the 34 printed lengths of one KiCad 10.0.9 run
and reverse order the 35 of another. A live run can mix these choices.
Even within one path on `/DDR4-PS.A13`, two bends on In9.Cu each offer
a 55 µm segment and an arc. Moving just one arc ahead of its segment
in a temporary board gives 17.6196 or 17.6197 mm. The test fixes each
selection for KiCad's exact limit check and requires exit 3 with the
original path condition. It checks each live length by rule, net and
bound against the printed values for that path. Only the test probe
can force reverse order.

**Copper slivers.** KiCad 10.0.9 uses a 20 µm chord error with the error inside the
copper. For custom pads, it first joins the primitives and anchor in the pad frame
with the project chord error. For an arc in a copper polygon, the reader uses the
1 µm error of KiCad's `SHAPE_LINE_CHAIN::Append`. The first and last points stay
on the arc. A hole through a pad makes the pad a candidate on
each layer. The check uses the saved fills of zones and skips rule areas.
It uses the same placed board and footprint graphics as the other copper
checks. KiCad treats hatched fills as solid here. For a rounded rectangle
without fill, it strokes each straight part and each corner arc once.
The sliver check uses the rotated bounds of stroke text. Text boxes
contribute their filled outline and any visible border. The connection width
check can share identical planes that have different text. One worker
checks all layers in each such group for slivers. It reuses the verified
zone fills but makes a separate union for each layer with text. This
keeps the scan lines and tips of each layer. See the `sliver_text` fixture.
Each worker makes a layer union and checks only its outer contours. The check omits
contours of five or fewer vertices. At each tip it skips steps under 800 nm on both
axes, tests whether the chord enters the polygon and compares the angle and chord
length with the limits. A tip must have an angle under 20 degrees and a chord longer
than 80 µm. KiCad also rejects angles too close to zero. These are the defaults in
`ADVANCED_CFG`. The project can change the severity or ignore the check.
The checker collects all tips in layer order after the item pair sort. It reports
the number of layers it could not check in `sliver_layers_unchecked`. The zones
timer includes this work.

**Track angles** (`DRC_TEST_PROVIDER_TRACK_ANGLE`, `Checker::track_angle_checks`). The
connectivity pass lists the pairs of tracks whose copper meets, only when a `track_angle` rule
exists. The joint is KiCad's `SEG::Intersect`, rounded to whole nm, and the angle is KiCad's
unclamped arc cosine of the dot product of two unit vectors. `track_checks.cpp` evaluates this
dot product without FMA (`-ffp-contract=off`) so HyperDRC matches KiCad 10.0.9 on x86-64
deterministically on every platform; ARM builds of KiCad contract `VECTOR2D::Dot` to FMA and can
differ across `|dot| == 1` on off-axis collinear tracks. Each direction has its own rounded joint
and angle. Each direction that fails
gives a finding with the tracks in that order. KiCad skips a joint in a pad, and finds the pad by the polygon it draws for it: chords
inside the round parts, by the project's `max_error`, and an even-odd ray test that has the left
and bottom edges inside. `track_checks.cpp` makes the same polygons. For a custom pad, KiCad
joins several polygons. HyperDRC decides such a pad by its exact shape, and counts a joint too
near its edge as not checked (`DrcResult::track_joints_unchecked`, exit 3).

**Disabled layers** (`testDisabledLayers` in `drc_test_provider_misc.cpp`). A file can hold
items on inner copper layers that the board does not use. The reader gives such a layer an index
after those of the enabled layers (`Board::disabled_layers`). KiCad gives one
`item_on_disabled_layer` finding for each track, for each via that is not a through via and has
such an end, and for each graphic, text, field, dimension, target, table, table cell and board
barcode (`Board::disabled_items`). It gives none for a pad, a zone, or the tables and barcodes of
a footprint. In the other checks:
- Assertions visit board and footprint copper graphics there. Both assertions and disabled-layer
  findings use the centre of a routed arc. Net-tie checks still see drawings on `In1.Cu`.
- Ordinary clearance checks find no other copper there. A track is still tested against the outline, the size rules
  and the rule areas, and so is a zone that is on no enabled layer.
- Edge clearance includes the border and glyphs of a turned stroke text
  box. KiCad uses the four extrema of its polygon to place the text
  (`disabled_turned_box`).
- Tracks and vias on disabled layers still have ratsnest anchors. A board zone
  fill on a disabled layer is outside the graph. KiCad reports each island as
  isolated copper.
- A via with such an end has pads on the layers between its ends only. KiCad counts
  layers from the first end, so its layer set (`Via::layers`) can extend past the
  second end or stop short of it. Hole tests and rules use that set. Connection
  width asks `FlashLayer` on every enabled layer. A pad outside the set can form
  a neck even when the copper index omits the via (`connection_via_span`).
- A board zone loses its disabled layers if it has an enabled one. A footprint zone keeps them.
- `(layer inner)` and name patterns include these layers. A rule that names no enabled layer does
  nothing. A keepout that names none bars the tracks on its layers and nothing else.

**Rule areas and custom disallow rules** (`DRC_TEST_PROVIDER_DISALLOW`). A track crossing a
keepout that bars tracks is a finding for every such keepout. Every other item (vias by kind,
pads, copper pours, teardrops as tracks, footprints by their courtyard) is barred by the last
keepout that bars its kind, shares a layer with it and overlaps it by at least the DRC
epsilon (a footprint's own keepout never bars that footprint), unless a custom `disallow`
rule matching it comes later. The `vias` of a keepout are through vias only; `via` in a `disallow`
rule is every kind of via (KiCad 10.0.9).

A `disallow text` or `disallow graphic` rule can also select technical layers.
The reader keeps the extra drawings when the rule file can use them.
The checker tests the item layer and its mask opening. For area conditions,
`text_strokes.hpp` supplies strokes for plain ASCII text. If a condition needs
unavailable geometry, the report marks the check incomplete.

**Text variables.** `text_vars.cpp` uses the board properties, project variables,
title block and footprint fields. The field lookup also serves `getField()`.
A drawing UUID takes precedence over a footprint reference. The reader keeps
drawing IDs when legacy `%V` or `%R` text or a self-referencing revision can
get a UUID from the project.
The checker reads the original marker text for `generic_warning` and
`generic_error`. It checks the displayed text for `unresolved_variable`.
The variable check and the font renderer use the same decoder for KiCad
escape sequences. The `text_stacked_pins` board tests escaped text and
references to pads that share a symbol pin.
KiCad 10.0.9 initializes the template and design block paths at startup.
Only the symbol, footprint, 3D model and third-party paths fall back across
versions. HyperDRC checks whether an environment name resolves without
putting its value in the finding.
The missing outline marker measures the displayed text, including the pen
bounds of a marker that expands to an empty string. For multiline stroke
text, KiCad takes the widest line, the first line's height including its
overbar, and the total interline distance. Scripts change the size and
baseline of their glyphs (`outline_markup`). For a horizontal aligned
dimension with an outside label and outward arrows, the marker includes
the calculated label position, extension lines and arrowheads
(`outline_dimension` and `outline_dimension_label`). Dynamic values whose
spelling is unavailable leave the check incomplete.
The default drawing sheet has no item UUID. KiCad uses that sheet when a
project names a missing file. For sheet paths, KiCad expands project text
variables before environment variables, including `${KIPRJMOD}`. A leading
`${...}` or `$(...)` makes a relative result depend on the working directory.
Other paths also get a project directory lookup. HyperDRC checks for the
file when loading the project. An available custom sheet or an indeterminate
lookup leaves the check incomplete and suppresses the default sheet.
Custom rule files use one expansion
per line before the parser reads the tokens.

**Physical clearance.** The checker builds a grid for each selected layer.
It uses the largest unconditional physical minimum for the initial search.
If there is none, it includes conditional limits and the implicit barcode limit.
It checks both drill directions for a pair. The first layer with a finding
takes precedence. The report uses `clearance` and `hole_clearance`.
For a positive body clearance, KiCad orders the pair by UUID. Otherwise the
item on the layer comes before a drill that only pierces it. When both items
are on the layer, KiCad visits tracks and vias in file order, then board
drawings, then each footprint's pads and graphics. If a zone fill cannot
be simplified, the physical check is incomplete.
The physical provider uses canonical layer numbers for technical shapes.
The drawing checks use the board's layer table, which also has the display names.
If a project exclusion names a physical finding, the checker cannot confirm
the marker position. It keeps the finding active.

**The outline** (`outline.cpp`). The reader keeps every `Edge.Cuts` graphic (`Board::outline`,
separate from the clearance edges) and every text item on that layer (`Board::edge_texts`).
`check_outline` chains graphics whose ends are at most 10 µm apart in KiCad's order and
reports missing, open, too-small, or self-crossing outlines (`invalid_outline`). When nested contours cross, the outline build subtracts the union of the cutouts
and adds the islands back. Silk uses the joined board contours when the creepage build
leaves loose ends. The board joins ends up to 10 µm apart and drops all contours if any
chain stays open. An outline needing intersection tests beyond 0.5 m is marked incomplete
(exit 3 if there are no findings). A single circle needs only its radius and coordinate
bounds checked. Each text item on `Edge.Cuts` gives `text_on_edge_cuts`. KiCad can report a
self-intersection without naming an item. The comparison checks the position with two null
UUIDs in the exclusion. For two nearby edges of one footprint, HyperDRC uses drawing order.
This matches the order within one leaf of KiCad's R-tree. Edges in different leaves can
have a different order.

Before KiCad 6, `gr_arc` and `fp_arc` could specify a centre, a start point and
an angle. The reader uses `std::fmod` to reduce a finite angle before rotation.
It swaps the ends for a negative angle, as in KiCad's `SetArcAngleAndEnd`.
It keeps the placed arc for edge clearance and custom rules. Equal ends give
a full circle, which can have zero radius. The edge search tests rings at the
largest edge clearance before it applies the rule for the pair.

When the middle point rounds onto the chord, `SHAPE_ARC::ConvertToPolyline`
uses only the two ends. The outline check can then trace the chord without
calculating a circle centre. The size check and rule assertions still see an
arc. For a self-intersection marker, KiCad uses the box of the three rounded
points if the calculated radius is at least half the maximum signed 32-bit
integer. Sorting a chord can reverse its ends and leave the intersection
without an owner. The nearest-pair search for that marker uses a segment
when the effective arc's rounded midpoint lies on the chord between distinct
ends. The range limits for curved arcs still apply. See
`legacy_edge_arc_probe`, `legacy_edge_chords`, `legacy_edge_off_axis`, `legacy_edge_arcs` and
`outline_old` in `tests/kicad`.

When no outline exists, KiCad centres its marker on the board bounding box. The reader
then collects non-copper drawing extents, revisiting footprint graphics omitted by the
fast parser. If a footprint has no Value field, KiCad adds a visible empty
field at the footprint origin. The reader includes its rotated box in the
drawing extents. `board_centre` combines them with copper, footprints, zones and text using
the CLI's default layer visibility. `check_kicad.py --clusters` checks the result against
`pcbnew` because the CLI's JSON gives only the board origin.

**Pad definitions, net ties and footprints** (`padstack.cpp`, `drc.cpp`). Each pad is checked
layer by layer against KiCad's `PAD::CheckPad` rules (`padstack`, `padstack_invalid`,
`through_hole_pad_without_hole`), using KiCad's polygons (`kicad_poly.cpp`) for hole-in-copper
and custom-pad single-polygon checks. For a filled polygon in a custom pad,
the checker simplifies the primitives in pad coordinates before it adds
the anchor. Rounding at a crossing can join or separate a lobe
(`pad_polygon_lobes`). KiCad rounds both half sizes of a drill
before it rotates the slot. The copper left after subtraction and the annular
width use the same effective drill (`pad_chords`). An island with all its vertices on the boundary of a
hole does not add an outline. For a complex pad with no overlapping pad of the same number, the
checker measures the annular ring in board coordinates. It uses KiCad's integer distances
between the copper polygon and the drill or slot. If the calculation exceeds the size or work
limit, the checker counts the pad as unchecked. KiCad skips `CheckPads` entirely when
both `padstack` and `through_hole_pad_without_hole` are ignored. Its project settings
omit `padstack_invalid`, `assertion_failure`, `via_diameter`, `generic_error` and
`generic_warning` from the list of editable severities.

For the paste check, KiCad takes the bounding box of the whole custom pad.
The box of a stroked arc extends 1 nm past the rounded half width on each
side (`pad_arc_paste`). For a circular stroke, KiCad rotates and rounds both
ends of the diameter before it calculates the centre and radius. In
`pad_ring_paste` the radius rounds to 600000 nm. Rotating the centre
directly gives 599999 nm and loses the last 2 nm of paste on P1.

For annular width, KiCad checks each padstack entry,
including entries on disabled inner layers. A rule must match at least one
enabled layer to apply. On a four-layer board, an `inner` rule can thus check
an entry on In7.Cu. A rule for In7.Cu alone cannot (`annular_disabled`).

The checker joins the copper graphics of a net tie to find shorts across ungrouped pads.
It truncates the intersections of sloping sides to whole nm before it projects the midpoint
of the pads onto the outline. A change of 1 nm can change which graphic KiCad names.
Footprint checks verify net-tie pad numbers (`footprint`) and
declared SMD/through-hole attributes (`footprint_type_mismatch`, off by default). Two pads of
one logical pad on different nets are checked up to the board's largest clearance (at least
1 mm, `Checker::logical_pads`). Any shape over 1 m, unread net-tie copper, or sub-nanometre
pad copper margin is counted as not checked (exit 3).

**Schematic parity** (`netlist.cpp`, `schematic_parity.cpp`). The board reader loads footprint
values and fields only when `--netlist` is given (`ReadFields::Yes`). Parity checks compare
the board's footprints, fields, attributes, filters and file-level pad nets against the netlist
and emit KiCad's exact messages in `Violation::message`.

**Post-processing.** A short or a track crossing suppresses a clearance finding for the
same pair only on the layers where it occurs. A via can short on an inner layer and fail
clearance at its bare hole on an outer layer. The checker keeps one finding of each type
for the pair. KiCad reports a pair on each layer, with the severity of the rule for that layer. For such
a pair, HyperDRC keeps an error before a warning (`most_severe` for two items with several common
layers, and the sort for the fills of a zone). A `hole_clearance` finding is dropped for a pair with a copper finding (unless
`--all-track-errors`). Types set to `ignore` are dropped; a custom rule's severity wins over
the board's for a finding that has a rule. A short uses the board severity. If the board
ignores shorts, KiCad and HyperDRC test ordinary copper contacts for clearance. The track
check runs if copper clearance or hole clearance is enabled. The crossing test also needs
copper clearance or shorts. Types that were not selected are dropped last. The output is
identical for any thread count.

**Large reports.** `--max-per-type N` (`DrcOptions::max_per_type`) keeps the first N findings of
each type after the sort and counts the others (`DrcResult::removed`). The creepage check
gives the most findings, so it applies the limit while it runs: it holds at most about 2N
findings. It also judges each search when the search ends, and keeps a path only if it is a
finding. The other checks hold all their findings until the sort, because the sort drops
duplicates. The `timing` object comes before the findings and contains the time to format
them. Thus, with `--timing` or `-v`, the report is formatted two times: one time for the clock,
with no output, and one time for the file.

## Select the checks

One table, `all_checks()` in `src/checks.cpp`, has one row for each finding type. A row gives
the type and the item kinds that can change a finding of that type (`reads::` in
`checks.hpp`). Three parts of the program use the table:

- **The command line.** `--only` and `--skip` make a `CheckSet`. `--help`, the error for an
  unknown type and the `checks` object of the report take their types from the table.
- **The reader.** `read_board(text, times, threads, what)` builds only the item kinds in `what`.
  `keep_item` and `keep_in_footprint` in `board.cpp` give the item kinds that each keyword can
  hold. `Board::read` records what was read.
- **The checker.** `Parts` in `drc.cpp` gives the parts of the checker that a selection needs.
  The other parts do not run.

The findings of a selected type are the same as in a full run. Thus a row also has the items that
change a finding indirectly:

- **Nets.** A board graphic on a copper layer can connect a pad to a track. A rule
  can use the net that the track gets through this connection. Thus `reads::kNetItems`
  includes both copper graphics and zone fills, even for a single check such
  as `track_width`. A fill can supply the net reported for a via. A footprint
  zone can join pads that are in different net-tie groups.
- **Text.** Text checks need `reads::kText`. Creepage uses this flag for board
  text boxes and to count unread text on copper.
- **Other types.** `clearance`, `shorting_items` and `tracks_crossing` are found together, because
  the worst finding of a pair decides its type. `hole_clearance` is dropped for a pair that has a
  copper finding, so its row has the items that `clearance` reads.
- **Custom rules.** A condition with a courtyard function needs the courtyards, whatever the
  check. `rule_reads` finds these conditions before the board is read.

Types that were not selected are removed at the end, after they had their effect on the selected
types. The checker fails closed. `run_drc` throws when the board was read without an item kind that
a selected check needs, and when a finding has a type that is not in the table.

### Add a check

Do these steps in one change. Steps 1 and 2 are always necessary.

1. Add the type to `vt::` in `include/hd/drc.hpp`. Use KiCad's name.
2. Add one row to the table in `src/checks.cpp`, in alphabetical order. Give each item kind that
   can change a finding of the type, the indirect ones above included. If you are not sure, use
   `reads::kAll`: a missing kind loses findings, but an unnecessary kind only costs time.
3. If the check reads a new item kind (silkscreen, for example):
   1. Add a constant to `reads::` in `checks.hpp` and increase the bit count in `kAll`.
   2. Add the keywords to `keep_item` or `keep_in_footprint` in `board.cpp`. Put the test for the
      kind at each place that builds the item.
   3. Add the kind to the reader test in `tests/test_checks.cpp`.
4. Add a member to `Parts` in `drc.cpp` and run the new code only when it is true. If the check
   uses pairs of shapes, add the member to `Parts::pairs()` or `Parts::zones()`.
5. If the new check can remove or change a finding of a different type, add its items to the row of
   that type. Also add the type to the `Parts` member of that type.
6. Add the type to `TYPES` in `tools/bench.py`. A test compares it with the table.
7. Add an item that breaks the rule to `full_board()` in `tests/test_checks.cpp`. The tests then
   compare the type alone with the full run.
8. Do the parity steps of the brief (`AGENTS.md`, "Gates"): `checked_uuids`, a fixture board
   and the generator.

Two changes that each add a check touch the same lines only when their rows are adjacent. Keep both
rows. No list of types in the command line, the report or the help needs an edit.

**Exclusions.** KiCad keeps an excluded finding as a text: the type, the position of its marker in
whole nm, and the uuids of its first and second item. A finding is excluded only if its own text is
equal (`BOARD::ResolveDRCExclusions`). HyperDRC's `pos` is the nearest point, which is often not
KiCad's marker, so `ExclusionPass` calculates the markers for the items that the exclusions name.
A project without exclusions skips this step.
For copper touching a footprint graphic, KiCad orders the items by UUID.
If the graphic comes second, its null net pointer makes the marker a clearance.
A pad on net 0 still has a net pointer. With `--all-track-errors`, a graphic
and a drilled pad can have separate copper and hole markers. Each needs its own
exclusion.
For a hole clearance between two drilled items, the checker also uses the first marker
to get KiCad's item order. KiCad lists the copper first. The smallest gap can be in
the other direction.
One finding here can be two or more markers in KiCad (a pair on two layers, a copper and a hole
finding): it is excluded if each of them is. KiCad stops at the first outline piece that is too
near an item, in the order of its search tree, thus each of those must be excluded. If HyperDRC
cannot know a position, or which of two outline pieces KiCad takes, the finding keeps its place in
the count (`Violation::kUnconfirmed`). The [user guide](USER_GUIDE.md#4a-findings-that-you-excluded-in-kicad)
lists the limits.

For `unconnected_items` KiCad consumes a marker by source position alone.
For two single anchors, `RN_NET::compute` starts with the smaller X, then Y.
`ExclusionPass` checks that no other anchor or duplicate marker competes
for that source. For tracks on post-machined layers, KiCad tests both
ends against the original item in order and otherwise marks the midpoint.
A second possible neighbour can change the item ID in memory order.

For a courtyard gap between lines, `Gaps::middle` applies the two half
widths to the nearest points in sequence before rounding their midpoint.
For a zero-clearance courtyard overlap, `courtyard_marker` needs KiCad's
first triangle collision. Only this calculation uses Clipper2 to shrink
and simplify the contours in order. A rectangular pad keepout also needs
the triangle order after simplification. A small rectangular fill uses
the saved vertices. HyperDRC checks the gap and rejects a tie at different
points because the zone search tree can visit either triangle first.

KiCad places a custom disallow marker at the position of a copper graphic on the board.
When rotating a footprint, first divide π by 180. Then multiply the angle
in degrees by that factor, as in KiCad 10.0.9 `EDA_ANGLE::AsRadians`.
Multiplying the angle by π first can move the marker by 1 nm. In
`straight_graphics`, the marker at 7,796 nm matches and the one at 7,795 nm does not.
Near a half nanometre, different math libraries can put a footprint
graphic at two adjacent coordinates. HyperDRC uses a second double to
keep the residual of the sine and cosine series. It uses the nearest
double for placement. If the adjacent value on the other side of the
series result can move the marker, HyperDRC keeps the finding active.
A three-point footprint arc uses the placed centre for the disallow marker.
KiCad places a size or mirror marker at the anchor
of the text. A dimension uses its first point and the nested text ID.
A table cell uses its own ID and its box anchor.

For clearance between a straight track and a routed or drawn three-point arc,
`arc_segment_marker` uses the copper geometry. The track must run away from
the circle. In the disc test, KiCad marks the near end of the track. In the
arc test, the projections of the centre and both arc ends must all give
that track end. The far end must miss. KiCad then marks the point on the
arc and truncates the board coordinates to whole nm. HyperDRC also checks
the gap. If a tie can move an arc end, the clearance stays active.
The disallow marker still uses the centre. A shallow arc can have a centre
more than 1 m away. The integer products are bounded by coordinate differences.
For a nearly closed arc the disc test squares the inner radius even if negative.
For graphics and custom pads, `MarkerFinder::parts` keeps the order of
the effective shapes, including the filled area before its strokes and the
pad anchor before its primitives. Chamfered pads use `pad_polygon` with the
project tolerance.

A copper drawing can change the shortest path or its endpoints. On a board
with one, HyperDRC keeps a creepage finding active. For a direct path between two round pads on
other boards, `MarkerFinder::creepage` checks for other copper on
either net, a track across the path or a possible path along the board edge. It checks the
distance and both endpoints with KiCad's circle calculation. KiCad searches in net code order
and reads the path back from the destination. That pad is the first item in the marker.
`Board::declared_nets` keeps the order of the numbered net table. The reader adds the declared nets to
`Board::nets` in that order before it reads the items. Without the table, HyperDRC keeps the finding active.

For creepage exclusions, `ExclusionPass` also checks whether another pair of round pads
can give the same direct path length. It indexes the markers that agree with the project
to 1 nm and have the same item order. If the nets, layer and distance match a path for
a different pair, HyperDRC marks the exclusion as unconfirmed. It keeps the finding active.

**What counts.** The steps have a fixed order: exclusions, count by severity
(`DrcResult::by_severity`, where an excluded finding is an `exclusion`), baseline, selection.
`select_severities` removes the severities that are not asked for. With a baseline the CLI calls it
after `mark_known`. If it came first, the entry of a removed finding could make a new finding with
the same items known. `counted` tells if a finding is a violation: an excluded finding is one only
if exclusions are asked for. `Violation::known` is a separate field. The exit code comes from the
counts by severity, less the known findings.

## Rules

`Rules::classes_of(net)` is a net's set of classes: explicit assignments plus every matching
pattern (whole-name wildcard or anchored regular expression, case-sensitive). The clearance is
that of the highest-priority class that sets one, else Default's, never below the board
minimum. The diff pair gap comes from the highest-priority class that sets one, else Default's.
When it is smaller than the clearance, it replaces the clearance between partners. Of two
classes with the same priority, the first by name comes first. `Rules::values_for` finds the
two values with one search for the classes. Rule
conditions see the classes in KiCad's order (`Rules::classes_by_priority`): by priority, then
name, and Default last when the others leave one of KiCad's parameters unset.

`netclass_bus.hpp` expands a bus pattern before the matcher tests each
member. An unassigned bus can inherit a common class from its members.
The limits are 4096 expanded patterns per project, 4096 members per net,
1024 bytes per expression, eight levels of groups and a maximum index of
2147483647. An expansion outside these limits makes the report incomplete.

KiCad adds anchors to a regular expression without grouping its alternatives.
The match must start at the first character. The recursive matcher accepts
up to 256 Unicode characters in each regex and net name. Above this limit,
HyperDRC still checks literal names and successful wildcard matches.
It also checks anchored literals, literal alternatives and one repetition
with `+`. The repetition can have a literal prefix. It repeats one character
or one group of literal characters. A final set such as `[12]` can select
one digit. The matcher reserves this digit before it checks the repetition.
It compares UTF-8 text in place. The work is linear in the combined length
of the pattern and name. No recursion or extra buffers are necessary.
If no method can decide the match, the report is incomplete. See `long_net_patterns`.
The matcher distinguishes octal escapes from backreferences. It decodes
octal and hexadecimal escapes before it assigns one value to each non-ASCII
character in code point order. It keeps ASCII metacharacters escaped.
This preserves character ranges on systems with 16-bit wide characters. See `netclass_patterns`.

KiCad adds anchors to a regular expression without grouping its alternatives.
The match must start at the first character. The recursive matcher accepts
up to 256 Unicode characters in each regex and net name. Above this limit,
HyperDRC still checks literal names and successful wildcard matches.
It also checks anchored literals, literal alternatives and one repetition
with `+`. The repetition can have a literal prefix. It repeats one character
or one group of literal characters. A final set such as `[12]` can select
one digit. The matcher reserves this digit before it checks the repetition.
It compares UTF-8 text in place. The work is linear in the combined length
of the pattern and name. No recursion or extra buffers are necessary.
If no method can decide the match, the report is incomplete. See `long_net_patterns`.
For an ASCII pattern with no `|`, the matcher records the length of the
initial literal text that both forms require. A quantifier can make the
last character of this text optional. HyperDRC checks the required text
before it tries the wildcard and regular expression.
The matcher distinguishes octal escapes from backreferences. It decodes
octal and hexadecimal escapes before it assigns one value to each non-ASCII
character in code point order. It keeps ASCII metacharacters escaped.
This preserves character ranges on systems with 16-bit wide characters. See `netclass_patterns`.

**Custom rules.** The reader compiles each condition once. It checks the full expression
before it folds constant operations. The program has a flat array of instructions, with a
stack for values. A branch skips the right operand when the left operand decides `&&` or
`||`. Each instruction records which items and test layer its expression uses. The margin
calculation uses this information when it knows only one item.

As in KiCad, `||` binds more tightly than `&&`. String equality ignores case (also for Latin,
Greek and Cyrillic letters) and uses a wildcard match when the right literal contains `*` or
`?`. An absent property is undefined.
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
The list has 263 entries. The evaluator answers 145 entries with 119 distinct
names. Each of the other 118 entries gives a reason.

**Rule file comparison.** `tools/rule_parity.py` writes a front track and a back
track. A control rule on the back track shows that KiCad accepted the file.
The front track tests rule selection, severity, exclusion and the width limit.
If KiCad rejects the file, both tracks must fail the board minimum of 0.25 mm.
The comparison reads the findings because KiCad can return success after a
rule syntax error.

A condition that needs the original item sets `uses_source`. The checker then keeps
a separate cache entry for each item. Edge clearance searches Edge.Cuts and
Margin independently. It uses zero line width for Edge.Cuts and the original
stroke for Margin. The last explicit width wins, whether it appears directly
on the graphic or in a stroke. In a Margin circle test, KiCad drops the
stroke against straight tracks and fill edges, and keeps it against vias
and arc tracks. This applies to both filled and unfilled circles. The reader
marks Margin pieces so neither the outline nor the creepage graph uses them.
See `margin_edges` for the two searches and
`graphic_negative_width` for the legacy stroke defaults.
For an unfilled rectangle or polygon, each side supplies its own endpoints.
An assertion uses the original graphic. A footprint rectangle has a signed width,
which can be −1 nm. Before rotation, KiCad limits the corner radius to half the shorter
side, rounded down to whole nm. If the angle is not a multiple of 90 degrees, KiCad
converts the rectangle to a polygon. The polygon has zero width and height. Its endpoint
properties still give the original footprint coordinates, and its corner radius stays the
same. A polygon's position is its first vertex after placement. If an arc closes the
outline, KiCad starts at that arc. It keeps the first vertex if two arcs share it or if
the closing arc reduces to a straight line. This also applies to a rounded rectangle that
becomes a polygon. Rules, assertions, reports and exclusion markers all use that vertex,
and assertion markers use the original graphic's position even when clearance checks
split the graphic into pieces.
For a graphic arc, KiCad selects the start and end before it places the footprint.
The reader keeps that order for rules and rotates the arc centre separately.
KiCad builds the copper from the placed centre, the selected start and the
angle to the selected end. A routed arc keeps its three points in file order.
The old format gives the centre, start and signed angle. A negative angle
exchanges the endpoints. The reader uses the placed endpoints to find the
sweep. Equal angles give a full ring. The rule sees an arc even if the
rounded stroke is straight. For a segment against a nearly closed arc,
KiCad uses the disc test only if the signed sweep exceeds 180 degrees.
A property lookup can use the parent footprint when the item lacks the property.
An absent optional value is `null` and stops this lookup. A property on
neither item is undefined. The reader keeps overrides in board units and angles
in degrees. A pin type also matches the name that the schematic editor shows.

KiCad 10.0.9 reads `Thermal_Relief_Gap` and `Thermal_Relief_Spoke_Width`
as optional integers on pads and zones. A zone stores each as an integer.
Reading either property on a zone stops that evaluation of the condition
and returns false. KiCad can still try the items in the opposite order.
A branch that the condition skips has no effect. See `thermal_properties`.
The KiCad rule compiler checks each function call with a stack of 100 values.
A call with more than 100 arguments invalidates the rule file.

**Groups and sheets.** The reader puts each item in its group once it has read the whole board,
as KiCad does: a group names its members by id, and they can come after it in the file. An item
is in one group at most, and a group can be in a group. The reader appends each `members` list.
The last `id` or `uuid` identifies a plain group. For a generated group the first field gives
the identifier. `memberOfGroup()` (or its old name `memberOf()`) looks at the item's own group,
or at its footprint's group if it has none, and then at each group around that one. A pad that
is in a group inside its footprint is thus not in the footprint's group. `memberOfSheet()` and
`memberOfSheetOrChildren()` compare the sheet path of the item's footprint; an item that is not
in a footprint is in no sheet. The group is part of the interned `RuleItem` only if a rule asks
for it. KiCad refuses the whole rule file if one of these functions has no name to look for,
and HyperDRC does the same. Names are compared with a port of `wxString::Matches`, which is not
a usual wildcard match (`a*?` matches `a`).

**Fields of footprints.** The reader keeps the fields of each footprint as KiCad has them
(`Loader::read_field`): Reference, Value, Datasheet and Description, which each footprint has, and
then the others in the order of the file. If a name occurs again, the last text counts. Most fields
are in lists that the parser skips, so the reader takes the name and the text from the raw text
(`leading_atoms`) and builds no tree. Some properties are not fields to KiCad, such as `Footprint`,
and `Sheetname` in files before version 20230620. Hidden `fp_text user` is a field to KiCad 10.
`getField()` gives the text as KiCad loads it (for board versions before 20210606, legacy `~...~`
overbars convert to `~{...}` when `(effects ...)` is present). It is an empty string for each item
that is not a footprint, not an undefined value, so `!=` can be true.

**Component classes.** A footprint has the classes of the board file
(`Footprint::component_classes`) and those that the project assigns (`ClassAssignments`).
`project.cpp` writes each assignment as the rule condition that KiCad makes of it, and compiles
it with `ConditionFor::Assignment`. `BoardWorld` evaluates the assignments one time for each
footprint if a condition or an assertion uses component classes. `A.ComponentClass`
can match one class or the full name. `A.Component_Class` reads the full name as a field.
KiCad applies no assignment at all when
one of them does not compile, so one assignment that HyperDRC can't read makes all of them
unknown, and the rules that use component classes are not applied.

**Area and courtyard functions** (`intersectsArea`, `enclosedByArea`, `intersectsKeepout`,
`intersectsCourtyard` and its front and back forms, and their deprecated `inside...` names) depend on
geometry, not on what an item is. They are answered once, before checking: for each call in
the rule file and each item, a layer mask of where it holds (bit 63: with no particular
layer). Items with equal masks share an *area class*, which is part of their interned
`RuleItem`, so the pair cache still works. Areas are found by name (wildcards) or uuid, board
zones before footprints' zones; footprints by reference or library id. As in KiCad, an
area's outline is shrunk by the DRC epsilon before items are tested against it (so a fill
along a keepout doesn't count), a zone is tested by its outline (by its fill for
`intersectsKeepout`), a footprint by its courtyard, and a courtyard is the closed outline its
graphics make (lines and arcs chained within 20 µm; an open chain is malformed and matches
nothing), shrunk by 5 µm. The front courtyard is the footprint's own front: `B.CrtYd` for a
footprint on the back.

For `enclosedByArea`, KiCad subtracts the area outline from the via
polygon on the layer under test. It draws that polygon outside the
circle with the project arc error. A corner can cross a sloping edge
even when the circle fits (`area_via_corner`).

With `'A'` or `'B'` as the argument, the area is the zone of the pair (any zone, not only a rule
area) and the courtyard is that of the footprint under test; an item of another kind gives
false. These answers are also found before checking, against each zone whose box meets the
item's, and the ones that hold are kept in the area class with the zone they are for. The zone
is then part of its own `RuleItem`.

KiCad 10.0.9 uses one cache entry for both intersection tests on the same area,
item and layer. In the Ubuntu package that CI uses, assertions run before
copper clearance and keepouts. An assertion condition and its test can each
store an answer. A condition that fails skips the test. On
`zone_query_assertion` the test sees the pour outline cross the area, so
KiCad reports both the failed assertion and a keepout violation.
When a clearance condition tests a zone outline against an area, a later keepout
test can use that result even if the fill stops at the boundary. The checker
repeats the condition for nearby copper items to find those queries. For pours
on different nets, KiCad tests the condition if the boxes of the fills on the
layer meet. Each box includes all islands of the pour. The checker keeps the
operand order and records only the zones that the condition actually tests.
See `zone_query_track`, `zone_query_both` and `zone_query_twopours`.

A custom rule can also call both functions. The first call sets the answer
for that pour, area and layer, even if the answer is false or the rest of
the condition fails. A name and a UUID can select the same area. A call
skipped by a short circuit sets no answer. The checker evaluates these
queries before the parallel checks and stores the results in the pour's
area class. An implicit keepout can supply the answer for a later custom
disallow rule. On `zone_query_mixed`, both KiCad packages report clearance
errors on `either`, `different` and `reverse_both`. The two other tracks
pass the 0.12 mm rule.

On `zone_query_order`, the Ubuntu package uses the custom rule and marks
the zone origin. The macOS package reports the collision with the keepout
`right` instead. Before it accepts an exclusion at the origin for a rule
that uses geometry, HyperDRC checks the disallow rules again with a fresh
cache. It tests the keepouts first. If no active custom rule selects the
origin in this order, the finding stays active with an unconfirmed exclusion.
Without a matching project marker, a rule with severity `exclusion` must
exclude the finding in both orders. See `zone_query_severity`. Each
disallow query tests all layers common to the pour and its target.
On `zone_query_layers`, one fill enters the first keepout. The fill on
another layer enters the second. Both tests are true.

The same cache also receives queries from the hole and physical clearance
checks. Copper clearance and copper hole clearance skip items on the same
nonzero net as the zone. Physical clearance has no such exclusion. Both hole
checks require a drill. KiCad also tests each zone alone for physical
clearance, even when the project disables clearance between items.
HyperDRC uses these conditions for keepouts and checks physical distances
on each selected layer. See `zone_query_holes` and `physical_zones`.

KiCad also queries zones when it checks connections to pads, measures
a creepage path or finds an edge within the largest edge clearance.
On Ubuntu 10.0.9, KiCad checks thermal rules, assertions, clearance,
creepage and disallow in that order. Assertion conditions and tests can
store the answer even when the rule has severity ignore (see
`zone_query_mask_assertion`). The checker uses this order before it binds the area
classes. For edges it tests the fill first, then evaluates the rule
without a layer. See `zone_query_providers`.

When the outline and fill answers can differ, the checker follows the
pad overrides and the connection and spoke rules in order. A solid
connection skips the minimum. A zero minimum skips the gap. For a
creepage condition on a shared area, a separate path search supplies
the actual witnesses without adding findings or counters. A nearby
item alone cannot prime the cache. On `zone_query_paths`, both KiCad
packages report one missing spoke on the second pad and a 2.7 mm path
at the first pour.

Selecting only `items_not_allowed` still reads the outline and text.
If a filled pour, a keepout and an area condition require thermal, assertion
or creepage queries, the checker collects the same queries as a full run.
It reports only selected findings. A project severity of `ignore` prevents
that provider from making the query. The `--no-creepage` option also
disables creepage queries.

KiCad 10.0.9 checks tracks in parallel (`testTrackClearances`). When eligible
tracks near a pour can seed different cached answers for a shared area and
layer, HyperDRC enumerates the distinct cached answer states produced by
permutations of up to five active tracks (up to 16 distinct non-board states
across the board) and checks whether any changes a reported finding or
incomplete flag. If more active tracks or states exist, or if any state changes
the final report, HyperDRC sets `ambiguous_zone_queries` and marks the check
incomplete; HyperDRC still reports the findings in board order. Boards where
every reachable cache state leaves the findings unchanged stay complete (see
`zone_query_tracks`). Parallel races involving vias, footprints or graphics are
outside this track-order check.

The two KiCad 10.0.9 packages can give different results on the same
files. On Ubuntu x86-64, the 12 combinations of track, via or plated pad
with the four clearance rules gave 10 `items_not_allowed` findings.
The combined `zone_query_holes` board gave seven. The macOS package
gave none on those 13 boards. HyperDRC follows the Ubuntu package on
all platforms.

The `zone_query_track` board keeps the 0.1205 mm gap from seed 104063293
in pull request #49. On Ubuntu, KiCad applies the 0.12 mm clearance in
rule `q` and reports a keepout error. On macOS, KiCad applies the 0.2 mm
clearance of the default net class. It reports a clearance error and
no keepout error. Without rule `q`, both packages give the macOS result.
In all cases, KiCad also reports an isolated fill and an unconnected
track end.

## Creepage

**The engine** (`creep::shortest`, item 14 of [PLAN.md](PLAN.md)) finds the shortest path along the board's insulating surface
from a source conductor to a target: both outer faces, joined by the walls of the board edge,
cutouts, slots and unplated holes, round which the path must go on a face, with other
conductors crossed for free. It is exact rather than a raster. On a face the atoms are points
(outline and cutout corners) and circles (holes, slot ends), and the graph's edges are the
straight segments between them that are clear of every obstacle: point to point, the
tangents from a point to a circle, the four common tangents of two circles, perpendiculars
and end tangents to capsule conductors, and the arcs along each circle between its tangent
points. The physical model computes both tangent points from one projection
onto the line from the circle centre to the external point. Separate angle
calculations can make opposite paths around a hole differ by one unit in
the last place on only one platform.

A wall is a developable band of the board's thickness T, so crossing it from
arclength s1 along its loop to s2 costs exactly sqrt(ds^2 + T^2); for each pair of ends (a
point, a circle left along a tangent, or a conductor) and pair of wall pieces, where the path
meets the wall is minimised by nested golden-section search. Both face legs must be
clear. At overlapping boundaries, the search also checks the path along the wall.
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
and obstacles sit on a grid too. For up to 16 entries in the physical model, the engine
tests their boxes directly. Both faces share the same obstacles, so each wall piece reuses
the ranges visible from a corner at the same position over the same interval. A
wall crossing first tests the cores of each conductor that can be nearest to the wall
piece. If the nearest copper is blocked, it tests all cores within reach. On circular
walls the search follows the direction of the boundary. At a convex outer corner the
copper can approach the wall from inside the circle. Barriers (zero-width lines
a path may not cross, touch or turn round) model KiCad's blocking by track centre lines.
Approximations on a face only shorten a path. A tie keeps the predecessor settled first, so
the path is deterministic; a path is continuous, with a zero-length step where it crosses a
conductor. A `Network` builds the graph once for many conductors, each a node, and answers a
search between any two, the rest crossed for free, exactly as `shortest` would; asked for no
bridges, it ignores the rest, exactly as `shortest` with the two alone (KiCad's model). One
search from a conductor answers for many targets at once, each exactly as its own search.

The physical model joins overlapping polygonal cutouts before it builds the
wall graph. Each directed side has the void on its left. A clockwise
boundary encloses board material. Each island gets an outline two levels
below its parent. The checker moves the cutouts and drills inside the island
to its own list. This keeps a path on an island separate from a path on
the surrounding board. For a single polygonal board with a cutout that
crosses the outline, the union includes the exterior of the board. This
clips the walls at the outline. The malformed outline still makes the
check incomplete. KiCad's models use the individual cutouts.

A smooth join between a side and a circular arc cannot turn a path on
one face. A path can reach that join across the wall and continue along
the arc. The graph connects the wall directly to the arc at the join.
Where two tangent arcs of different radii meet, a link of length zero
connects them on each face.
The test reference `shortest_unpruned` keeps all boundary vertices and
circular arcs. It also skips the local tangent test. Both searches use
the same visibility tests and wall lengths.

**The check** (item 15, `Checker::creepage_checks` in `drc.cpp`) takes the custom rules'
creepage constraints and, for each pair of nets (no net included) and sheet, the most any rule
can ask (`ConstraintResolver::bound`: conditions that look only at nets are evaluated with
placeholder tracks, as KiCad does; one that looks at items might hold, so it counts; a
constraint with only a maximum leaves an earlier minimum standing).

Which pairs are searched differs by model. In KiCad's, other copper is passed by, so a pair
whose nets' boxes are further apart than the largest creepage is dropped. KiCad uses
connectivity to get these boxes before it selects a layer. Board graphics, pads, tracks
and vias on disabled copper layers can extend a box. They add no path on those layers.
A via still extends its net's box when two bores remove all its copper.
KiCad then skips the via when it adds path endpoints (`creep_bored_via`).
A pad with a ring before backdrilling also extends the box, even when
the bore removes the entire ring (`creep_bored_pad`).
An unplated hole without a ring can supply a path endpoint but does not extend its net's
box (see `creep_disabled`). KiCad tests every distinct padstack shape for the ring.
Even a circle on an unused layer can exclude the pad from the box when its diameter
is at most the drill width (`creep_groove_padstack`). In the physical model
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
pad is the shapes KiCad makes of it. A plated pad on a layer without a flash
contributes its drill as a segment. Even a round drill can give a path of
0 mm to an overlapping track this way (`creep_unflashed_hole`). The barriers do not block a step from one point of the
board's edge to another, because KiCad makes those steps once for all layers. A round hole or
cutout also has the polygon that KiCad's board outline gives it (`Obstacle::kicad_poly`): the
middle of a step is tested against that polygon, as in KiCad. The project setting
`max_error` controls the polygon tolerance. KiCad builds each slot end from three points and
rounds the centre of the resulting arc. Its centre can differ from the drill centre. When both
sides of a hole project onto a track, KiCad uses the first path length for both connections.

With a minimum groove width, KiCad's shortest path is not a path round obstacles: a step can cross
the board's edge. Then `GrooveNetwork` (`kicad_groove.cpp`) takes the place of `creep::Network`. It
makes KiCad's own graph. The nodes are the points on each shape of the edge. The connections
between two shapes of the edge are made once for the board (`GrooveEdge`), and those from the copper
once for each net. A step is permitted when KiCad's `PATH_CONNECTION::isValid` permits it: the
crossings with the edge are sorted from the largest y to the smallest, and each second gap between
them must be narrow enough. KiCad also sorts by x, but its test for that is never true, and the port
keeps this. Above 16 crossings, equal heights can change partners in the Linux build of
KiCad 10.0.9. `order_crossings` reproduces that partition order on every platform
(`creep_groove_crossings`). When the partition depth reaches its limit, heap sort
pairs the crossings (`creep_groove_slots`, 22 slots between custom pads).
The square of the width is a 32-bit `int` that overflows. KiCad for Linux and KiCad for
macOS extend it to 64 bits in different ways (`GrooveSquare`). When the two values are different,
the search runs once for each.

KiCad compares the bounding boxes of the nets before it checks a pair
for creepage. A fully backdrilled via extends its net's box even if it
contributes no copper to a path (`creep_bored_box`).

In the groove graph, KiCad tests a copper arc against its own outer
circle and end caps for a round hole. The hole position and radius do
not enter this step. For a curved edge, KiCad filters the connections
by the edge angles. If fewer than two remain, it also tests both ends
of the edge. See `creep_groove_arc_wall` and `creep_groove_guard`.

For a positive physical groove width, `Grooves` in `creepage.cpp` makes a separate map
for straight steps on each face. A narrow slot or cutout has no barrier on that map. At a
V-groove whose included angle is less than 80 degrees, the two ends of the insulating link
are possible turns. Corners of 80 degrees or more stay unbridged. The cost of a step
includes the distance across the link. The graph uses the original wall loops to change
face. Thus a link cannot create a wall or remove one. The reader identifies slots with two
semicircular ends before it makes chords. It also checks the right angle at
the original middle point of each arc before KiCad rounds its centre.
The dot product retains the rounding error of the multiplication. At a
radius of 100 mm, an offset of 1 nm along the diameter changes this
product by only 1 nm².
The project tolerance can hide a change of width along a Bezier edge. The
physical groove check requires both control points on the segment between
the ends before it converts the curve to straight lines. For a
positive physical width, the diameter and the distance between the end centres
of a drill come from the full dimensions. The KiCad model retains its integer
half sizes. If the angle between integer vectors is too close to 80 degrees to
decide, the physical check is incomplete. The check reports skewed parallelograms,
non-perpendicular U-slots, overlapping triangle cuts, and other profiles it cannot measure
as incomplete.

For the physical model the sheets are
the two outer faces joined, each inner layer, and, when a rule names layers or looks at the
items (so the two faces can be asked different amounts), each outer face by itself as well.
KiCad's model groups all copper with no net into one net. The physical model
measures the path to the nearest floating conductor. A plated through-hole
pad connects the two faces. For a floating pad with an unplated hole, each
face has a separate conductor. A path along the hole wall includes the
board thickness. See `creep_floating_npth`.

KiCad 10.0.9 includes Bezier edges in the board polygon for the midpoint test
with its 100 nm tolerance. Neither `TransformEdgeToCreepShapes` nor
`SegmentIntersectsBoard` uses a Bezier. Only its neighbours can supply corners
at its ends. A step can therefore cross the curve if its midpoint is on the
board (`creep_bezier`). The physical model follows the curve's chords.

In KiCad's model, `VECTOR2I::EuclideanNorm` gives a length in whole nm. For
example, two circles use the rounded distance between their centres. A track
uses its rounded length to select its side or end. Two tracks keep the square
root of the squared distance between the selected points in double precision.
The checker adds the step lengths in double precision and compares the sum
with the full creepage minimum.

The physical model and the standard KiCad model use one `Network` per
sheet and board outline. Each network
uses the largest target that applies to it. One search from each net finds
the paths to all its partners. In KiCad's model, if a rule has a condition,
the network uses the largest creepage of all the rules. This limit determines
which connections KiCad makes.

On a panel, each closed loop at an even depth encloses board material.
Each loop at an odd depth is a cutout. A cutout belongs to the enclosing
outline one level above it. The chords of a board inside the cutout can
extend across the cutout boundary by up to 100 nm. The depth check keeps
that cutout off the inner board. The physical model and the standard
KiCad model assign copper and unplated drills to the innermost board
that contains them. See `creep_nested_panel`.
Each network searches only pairs with copper from both nets on that board.
The search outside all panel outlines has no outer boundary.
With a positive groove width, `--creepage-kicad-groove` uses one graph
for the panel. It subtracts unplated drills from the whole panel.

The witness items are the pieces at each end of the path on the applicable
face. For equal distances, the lowest UUID wins. The checker resolves the
rule for these items, or for placeholder tracks if no rule has a condition.
For a path between faces, it uses the larger of the two limits. The checker
reports one finding per item pair if the path is shorter than the limit.

The reader calculates the layers and cut diameters for backdrills, tertiary
drills, counterbores and countersinks. In KiCad's creepage model, `creep_sheets`
omits a via or pad on a layer where the bore removes all its copper. The pad
diameter includes its drill and the outer polygons of all its copper shapes.
For circles, rectangles and trapezoids the checker uses the integer diameter.
For other shapes it uses bounds. If the bounds cannot decide whether the
bore removes the pad, the report is incomplete. The physical model marks
creepage incomplete when nearby copper could give a path down a bore to
the remaining plating.

On an inner layer where a plated pad has only its drill, KiCad represents
a round drill as a segment of zero length. A track that overlaps it can
give a path of length zero (`creep_bare_drill`). A backdrill uses a circle.

The physical model uses copper drawings and stroke text as conductors.
The KiCad model uses connected drawings on the board. A rectangular
board text box can supply a border and saved glyphs without holes.
A box does not extend the net bounds in the KiCad model. Unread copper
makes a positive creepage check incomplete.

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

- an arc given by its centre and an angle in a courtyard or a custom pad;
- a fill that KiCad makes larger by half the zone's minimum width (a file before 20250210 without
  `(filled_areas_thickness no)`), and a fill made of segments;
- a copper layer that has only the name the user gave it;
- the rules in the board file (`net_class`, and the limits in `setup`), which KiCad then uses and
  not those of the project (`Board::unread_rules`).

## Robustness

- Code that edits a `Board` in memory can remove a parent footprint or group.
  An out-of-range parent supplies no inherited properties. A length that needs
  the missing footprint's side stays unchecked. Invalid net indices, pad ranges,
  pad shape indices, outline indices and enabled layer counts stop `run_drc`
  with `std::invalid_argument`. Rebuild connectivity and findings after edits.
  An index still in range can refer to a different item.

- The input files are never written. The report is written to a temporary file and renamed
  into place; `--report` may not name the board or its project.
- Coordinates beyond ±1 km and negative sizes are rejected as corrupt input.
- The S-expression and JSON readers cap nesting depth (512 and 256).
- KiCad 10.0.9 can stop with a segmentation fault during the physical check
  of a rotated footprint rectangle with zero height (seed 104084135).
  For footprint rectangles with zero width or height, the generator keeps
  the copper test and omits the additional physical rule.
- When a groove rule adds a creepage check, the generator draws custom pad
  primitives with the same limits as for other creepage rules. It uses a filled
  circle with no stroke for a ring and a line between the endpoints of an arc
  (`creep_groove_custom`). This keeps the test within the curved wall limits.
- Randomised parity: `tools/parity_fuzz.py` generates small boards with geometry at the rules'
  thresholds and compares both checkers' findings, 200 fixed seeds and the previous failures in
  `tools/parity_seeds.json` on every pull request and 5,000 new ones nightly ([PLAN.md](PLAN.md), item 3). What it found is in the checker:
  KiCad's `Collide` reports a distance of 0 or below the threshold, and segments, circles and
  holes add their radius to the threshold while rectangles, polygons, fills and arcs are
  measured from their outline, so exactly touching shapes collide only when neither adds a
  radius (`collides` in `drc.cpp`); KiCad truncates the gap to whole nm, so under 1 nm is a
  short; it measures a turned pad's annular ring between rounded turned points
  (`kicad_rotated_distance`). For the annular ring, KiCad rounds half the size
  of a rectangle or trapezoid before rotation. This includes rounded and chamfered
  corners. It truncates half the size of a circle or oval. See `annular_odd`.
  The pad and its F.Cu padstack entry set the same corner ratio in file order.
  For a chamfered pad, the other corners keep a radius of one quarter of
  the short side unless the file gives a ratio, including zero (`annular_front_ratio`).
  Ties within a nanometre on turned geometry depend on KiCad's
  integer arithmetic: turned points are rounded to whole nm as `RotatePoint` rounds them
  (`rotate_board`), and between straight shapes (tracks, vias, round and oval pads, holes) the
  checker and the connectivity pass decide such a tie with KiCad's own `SEG` and circle
  collisions (`kicad_int.hpp`: the nearest point rounded through `rescale`, squared distances
  compared as integers). Two simple polygons use the four squared point distances.
  A segment or axis-aligned rectangle against a simple polygon uses rounded projections.
  A round rectangle has a stroke on each side of its inner rectangle. If the inner
  rectangle has zero width or height, KiCad skips consecutive duplicate corners.
  It then reads the points in a cycle to make four strokes. A stroke of zero
  length uses the point distance test. See `roundrect_ties`. A chamfered pad
  has one polygon. For clearance and connectivity, `pad_outlines` uses the project
  tolerance to make the chords of any remaining round corners. The dangling track
  check uses `kicad_poly::pad` with the same project tolerance. For two pours,
  the checker rounds the distance between the nearest points and uses the full clearance.
  For two round drills, the checker compares the squared centre distance with
  the squared epsilon first. For hole spacing it rounds the centre distance
  to whole nm and subtracts the two truncated radii. It compares the result
  with the minimum less the epsilon. The generator tests these limits at all angles.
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
  Before it places a graphic, the reader uses KiCad's `IsStraightArc` test for tracks,
  Edge.Cuts, courtyard graphics and custom pad primitives. Collinear points or a centre
  outside the coordinate range give a segment unless the ends coincide. Other courtyard
  arcs, zone arcs and arcs in polygons keep the exact circle.
- `parity_fuzz.py` lets KiCad fill the zones and save the board, and then compares the two
  checkers on the saved file. KiCad's report from the run that saves is not used: it is for the
  board in memory, where a pad of a turned footprint can be 1 nm from its place in the file.
- Tests by transformation: `tools/metamorphic.py` moves, turns and mirrors the generated boards,
  changes the sequence of their items and cuts a track into two. The suite keeps the original
  boards and project files. Random project exclusions belong to full parity. Generating them
  again from a new item order changes the project and can change a severity (seeds 17 and 93).
  The findings must stay the same,
  at the place that moved with the board. `ctest` runs 200 seeds, without KiCad. The head of the
  tool lists which findings stay in each transformation. The exceptions are counted and printed:
  equal nearest points, small changes for arcs (KiCad rounds the centre of an arc in board
  coordinates), and the length, angle and second finding of a track that was cut.
- The unit tests mutate a valid board and rule file thousands of times; CI runs libFuzzer
  harnesses over the board reader and checker, the rule reader and evaluator, the polygon
  kernel, polygon sets and area tests, courtyard contours, distances and overlaps, the creepage engine (determinism, the limit, continuous paths whose
  steps add up, the straight-gap lower bound, both faces with walls and the union of polygonal
  cutouts), KiCad's standard creepage model and the model with a minimum groove width
  (`fuzz_kicad_groove`), the ports of KiCad's integer, arc and pad geometry, the scan and the
  parallel reader of large files. CI also runs the whole suite under ASan/UBSan and TSan.
  The target of the board reader starts from a small board for each kind of item that
  `parity_fuzz.py` draws (`fuzz/corpus/generated-*`, made by `parity_fuzz.py corpus`). Half of its
  new inputs come from a mutator that deletes, copies or exchanges full S-expressions
  (`fuzz/sexpr_mutator.hpp`), because random bytes seldom get past the first token. CI keeps the
  inputs that add coverage in a cache, and the next run starts from them.
  Inputs a fuzz run once failed on are kept in `fuzz/corpus*` and replayed first on every run:
  `fuzz/corpus_geometry/near-straight-arc` is an arc whose centre is hundreds of metres away,
  where the witness points once missed the distance by 61 fm. `fuzz/corpus/quote-in-skipped-atom` has
  a quote inside an atom. The scan that skips text once took it for the start of a string.
- The board harness and the mutation test also compare one check alone, on the items that it reads,
  with the full run.
