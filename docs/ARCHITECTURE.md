# Architecture

HyperDRC is a C++20 library (`hd_core`) with a thin CLI (`hyperdrc`). Everything is in
namespace `hd`; most coordinates are nanometres held as `double` (KiCad's internal unit is the integer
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
| `board.hpp/.cpp` | The board model: copper stack, nets (KiCad ≤ 9 net table or KiCad 10 names), tracks, exact arcs, vias, Edge.Cuts graphics, footprints (placement, attributes, net ties, overrides, courtyard graphics), pads (shape, padstack layers, holes and slots, overrides) and zones (outline, fills, rule-area flags). |
| `input.hpp/.cpp` | The text of a board from a stream (`--input -`), given to the same `read_board` as the text of a file. |
| `pad.hpp/.cpp` | Pad copper and holes as exact shapes in board coordinates: circles and ovals as segments with a radius, rectangles, round-rects, chamfered rects, trapezoids and custom pads as polygons (with a radius where rounded). |
| `polygon.hpp/.cpp` | Polygons with holes (even-odd), with a grid index of edges and a banded point-in-polygon test for large ones; exact distances from points, segments, arcs and other polygons. |
| `polyset.hpp/.cpp` | `hd::PolySet` stores outlines and holes as signed 32-bit points in nm. The functions in `hd::polyset` use KiCad 10.0.9's Clipper2 for union, difference, intersection, offset and simplification. |
| `geometry.hpp/.cpp` | Exact distances between points, segments and circular arcs, with the closest points. |
| `kicad_int.hpp/.cpp` (internal) | KiCad 10.0.9's integer distances between segments, circles, polygons and arcs. An arc against a segment uses the last candidate that hits, stopping early on contact with the centre line. This can differ from the minimum distance even away from a tie. Against a circle or another arc, it compares the squared distance after it adjusts the nearest points for the arc widths. |
| `kicad_arc.hpp/.cpp` (internal) | KiCad's `CalcArcCenter` rounds the centre. The radius comes from the start point. The reader keeps all three points for large arcs and builds the chords of outline polygons. The checker divides Bezier edges into segments with the project tolerance. |
| `track_checks.hpp/.cpp` (internal) | What KiCad 10.0.9 measures for `track_angle` and `track_segment_length`: the joint of two tracks and its angle, a track's length, the polygon KiCad draws for a pad, and whether a point is in a pad. |
| `connectivity.hpp/.cpp` | KiCad's net propagation and flashing: which items touch, the nets tracks and vias take from the pads they touch, and on which layers vias and pads have copper (`remove_unused_layers`). |
| `areas.hpp/.cpp` (internal) | Courtyards from their graphics, and the area tests: overlap deeper than the DRC epsilon, enclosure, track keepouts. |
| `dru.hpp/.cpp` | Custom rules: the `.kicad_dru` reader, a flat program for each condition, and its evaluation with KiCad's semantics. |
| `rule_program.hpp` (internal) | The interface between the program and the board data in the constraint resolver. |
| `constraints.hpp/.cpp` | Which value of a constraint applies to an item or a pair (`DRC_ENGINE::EvalRules`): implicit rules, then custom rules in file order. |
| `margins.hpp/.cpp` (internal) | How far each kind of item's bounding box is grown, so that the broad phase misses no pair a rule can apply to. |
| `resolve_cache.hpp` (internal) | The cache of resolved constraints: a flat table with a hash map behind it. |
| `json.hpp/.cpp`, `rules.hpp/.cpp`, `project.hpp/.cpp` | The `.kicad_pro` reader: constraints, net classes, assignments, patterns, priorities, diff pair gaps, severities. |
| `checks.hpp/.cpp` | The table of checks: each finding type and the item kinds that its check reads. A selection of checks (`CheckSet`). |
| `drc.hpp/.cpp` | The checker. |
| `creepage.hpp/.cpp` | The creepage engine: the shortest path along both faces and the walls between two conductors, exact, by a tangent visibility graph and Dijkstra; a `Network` of many conductors for many searches. |
| `creepage_board.hpp/.cpp` (internal) | The board as the engine sees it: Edge.Cuts loops and unplated holes as the body, copper as pieces, curves chorded on the side that shortens a path. |
| `kicad_creep.hpp/.cpp` (internal) | KiCad 10.0.9's candidate connections between copper shapes (segments, circles, arcs), board-edge points and round holes, ported step for step for `--creepage-kicad`, quirks included. |
| `report.hpp/.cpp` | Text lines and the JSON report (with `--timing`, its `timing` object). The report goes to the file finding by finding; its text is never in memory as a whole. |
| `timing.hpp` | The stages of a run and a scoped timer. The reader, `run_drc` and the report each add their own stages; the CLI merges them for `--timing` and `-v`. |
| `cli.hpp/.cpp` | Options, project and rule file discovery, overrides, atomic report writing, exit codes. |

## Polygon sets

Each region has a closed outline and zero or more holes. The last edge joins the last
point to the first. The wrapper sets the direction of each ring and uses the non-zero
fill rule. It keeps the input order and puts islands before the outline around them.
`simplify` first splits an outline where two edges overlap and both sides are outside
the copper. `offset` sends each region to Clipper2 as a group. The wrapper throws an
exception if a result point is outside the coordinate range. The annular width check
uses the difference operation for overlapping pads with round drills or slots. See the [comparison with KiCad](research/polygon-union/README.md).

## Reading a board fast

On large boards the file, not the check, is the cost: 77% of the 85 MB Jetson demo is
footprints and 16% zone fills. The reader builds only what it uses: top-level `segment`,
`arc`, `via`, `gr_*`, `footprint` and `zone` items, and inside footprints only pads, zones,
Edge.Cuts and courtyard graphics and copper-layer items (others are skipped by counting
parentheses, respecting quoted strings and counting lines). The reader also skips each item
kind that no selected check reads (see [Select the checks](#select-the-checks)). A scan uses a
bit mask for each 64 bytes to find parentheses, quotes and newlines.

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
it builds ends where the scan says. If the text is malformed, the plain reader reads the file
from the start, and reports the error and its line. `tests/test_scan.cpp` and
`fuzz/fuzz_scan.cpp` hold the scan to a byte at a time reference, and the parallel reader to
the plain one.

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

## The checker

`run_drc` turns the board into *shapes*. Each is a *core* (a point or segment, an exact arc,
or a polygon) plus a radius, a copper-layer bitmask, a net, a source item and a kind: copper,
hole, a probe (the copper KiCad tests against the outline when that isn't one of the item's
copper shapes) or outline. Tracks and arcs are one copper shape; vias are a copper disc where
they are flashed, a bare-hole disc where not, and a hole; pads are one copper shape per part
of each distinct per-layer shape, plus a hole (round or a slot).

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
| copper / hole | same net, the item's own hole, a pad's unflashed layer | hole clearance (above 0), raised by a pad's or footprint's override when the other item is on a copper layer | `hole_clearance` |
| copper / outline | non-copper NPTH pads (no annular ring), connector pads and castellated pads; an NPTH slot counts as outline | copper to edge clearance; touching counts | `copper_edge_clearance` (one per via, pad or zone and layer) |
| hole / hole | layers don't overlap; two microvias; slots | hole to hole | `holes_co_located`, else `hole_to_hole` |

The effective limit is `max(0, rule - epsilon)`. KiCad's `DRCEpsilon` is 0.5 µm.
Near a tie the integer collision test decides. A segment against an arc can collide
at the limit. A full circle can use a different test even far from a tie. For a
radius of at least `INT_MAX / 2.0` nm the segment test uses the two chords that meet
at the midpoint. For a circle they form the diameter through the specified end.

For a large arc and a straight track, KiCad can report a short even if the gap
exceeds the clearance. It projects a track end onto a chord and measures the
distance from that point to the chord. The search boxes limit this test
(`src/kicad_track_box.hpp`, `large_arc_search`). Connectivity uses the boxes of
the two board items. The copper check uses the board item with the lower UUID
to query the box of the other track's shape. KiCad expands both boxes by the
board's largest clearance. This includes the 1 mm rule for barcodes even on
a board without barcodes.

**Zones.** Fills are as KiCad left them (no refill; a zone with no fill is reported as not
checked and makes the exit code 3). Each fill looks at the cells under it in both grids: items and
holes of other nets (and no-net items against a no-net pour) are clearance and hole clearance
findings, never shorts; the outline gets one finding per zone and layer. Pours of two nets are
compared only when their fills' boxes meet, by their edges; a teardrop is tested like a track.

**Single items.** Track width, via diameter, drill size (vias, and pad holes against the
minimum through hole: the narrow side against the minimum, the long side against the
maximum), annular ring (vias by formula; pads by formula for simple shapes, by KiCad's integer
polygon and nearest-point arithmetic for other single pads except custom pads).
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
The older sampling method still applies to a single custom pad. HyperDRC also
checks the length of each track and arc when a `track_segment_length` rule asks for it.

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

- **Nets.** A pad gives its net to the tracks that touch it, and rule conditions can see nets.
  Thus each current row has `reads::kNetItems`.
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

The KiCad rule compiler checks each function call with a stack of 100 values.
A call with more than 100 arguments invalidates the rule file.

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

In KiCad's model, `VECTOR2I::EuclideanNorm` gives a length in whole nm. For
example, two circles use the rounded distance between their centres. A track
uses its rounded length to select its side or end. Two tracks keep the square
root of the squared distance between the selected points in double precision.
The checker adds the step lengths in double precision and compares the sum
with the full creepage minimum.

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

The reader stores each backdrill and tertiary drill with its first and last layer in
stack order. For creepage, `creep_sheets` removes those layers if the bore covers
the via diameter or the full pad. The pad diameter includes its drill and the
outer polygons of all its copper shapes. The calculation supports circles,
rectangles and trapezoids. Other shapes and post-machining still need item 84.
All boards with machining get an incomplete report.

Creepage needs all the copper: the reader counts the graphics and visible text on copper
layers that it doesn't read (`Board::unread_copper`), and the command line reports creepage
as not fully checked (exit 3) when a creepage rule is applied to a board that has any.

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
  (`kicad_rotated_distance`). For the annular ring, KiCad rounds half the size
  of a rectangle or trapezoid before rotation. This includes rounded and chamfered
  corners. It truncates half the size of a circle or oval. See `annular_odd`.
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
  tolerance to make the chords of any remaining round corners. For two pours, the
  checker rounds the distance between the nearest points and uses the full clearance.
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
  changes the sequence of their items and cuts a track into two. The findings must stay the same,
  at the place that moved with the board. `ctest` runs 200 seeds, without KiCad. The head of the
  tool lists which findings stay in each transformation. The exceptions are counted and printed:
  equal nearest points, small changes for arcs (KiCad rounds the centre of an arc in board
  coordinates), and the length, angle and second finding of a track that was cut.
- The unit tests mutate a valid board and rule file thousands of times; CI runs libFuzzer
  harnesses over the board reader and checker, the rule reader and evaluator, the polygon
  kernel, polygon sets and area tests, the creepage engine (determinism, the limit, continuous paths whose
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
  where the witness points once missed the distance by 61 fm. `fuzz/corpus/quote-in-skipped-atom` has
  a quote inside an atom. The scan that skips text once took it for the start of a string.
- The board harness and the mutation test also compare one check alone, on the items that it reads,
  with the full run.
