# Architecture

HyperDRC is a C++20 library (`hd_core`) with a thin CLI (`hyperdrc`). Everything is in
namespace `hd`; units are nanometres held as `double` (KiCad's internal unit is the integer
nanometre, and every value read from a file is rounded to one).

```
 board.kicad_pcb ─► sexpr ─► board ─┐
                                    ├─► drc ─► report (text / JSON)
 board.kicad_pro ─► json ─► project ┘ (rules)
```

| File | Role |
|---|---|
| `sexpr.hpp/.cpp` | S-expression reader for KiCad files (quotes with `\"`/`\\` escapes, line numbers, depth cap). A *keep* filter skips unwanted top-level items with a paren scan instead of building them. |
| `board.hpp/.cpp` | The board model: copper stack (`F.Cu`, `In1.Cu`... `B.Cu`, ordered by name because KiCad 9 numbers layers out of order), nets (KiCad ≤ 9 net table or KiCad 10 names), tracks, exact arcs, vias, and Edge.Cuts graphics (lines, arcs, circles, rectangles, polygons with arcs). Footprints and zones are counted and skipped. |
| `json.hpp/.cpp` | Minimal JSON reader for project files. |
| `rules.hpp/.cpp`, `project.hpp/.cpp` | Design rules and how they are read from a `.kicad_pro`: constraints, net classes, assignments, patterns, priorities, diff pair gaps, severities. |
| `geometry.hpp/.cpp` | Exact distances between points, segments and circular arcs, with the closest points. |
| `drc.hpp/.cpp` | The checker. |
| `report.hpp/.cpp` | Text lines and the JSON report. |
| `cli.hpp/.cpp` | Options, project discovery, overrides, atomic report writing, exit codes. |

## Reading a board fast

On large boards the file, not the check, is the cost: 77% of the 85 MB Jetson demo is
footprints and 16% zones. `read_board` asks the S-expression reader to build only the
top-level items it uses (`version`, `layers`, `net`, `segment`, `arc`, `via`, `gr_*`); every
other top-level list is skipped by counting parentheses (respecting quoted strings and their
escapes, and counting lines so later line numbers stay right) and comes back as a stub holding
only its keyword, which is enough to count footprints and zones. That took the Jetson board
from 1.7 s to 0.27 s end to end. The file is read with one sized read.

## The checker

`run_drc` turns the board into *shapes*: each track or arc is a copper shape on one layer;
each via is a copper disc and a hole disc spanning its layers (a layer bitmask); each outline
piece is an edge shape on every layer. Every shape carries a net, a source item and a radius
(half the width, half the diameter, or 0 for an outline).

**Broad phase.** A uniform grid. Each shape's bounding box is grown by half of the largest
distance any rule can require, so two shapes that could violate a rule have overlapping boxes.
The cell size is about the mean box size (at least 50 µm), doubled until the cell count is
within 4 × shapes (at least 4096), so sparse or very long boards don't blow up memory. The grid is two flat arrays (CSR): cell starts
and shape indices. Each overlapping pair shares several cells; it is tested only in the cell
that holds the low corner of the boxes' overlap, so there is no global "seen" set and no
locking.

**Threads.** Cells are handed out in chunks (about eight per thread, at most 256 cells
each) from an atomic counter. Each thread appends to its own violation list. Exceptions are
carried back and rethrown.

**Narrow phase.** For each pair with a layer in common, the rule follows KiCad's DRC
(`drc_test_provider_copper_clearance` and friends):

| Pair | Skipped when | Rule | Finding |
|---|---|---|---|
| copper / copper | same net (no net included), same item, clearance 0 | net class clearance, or the diff pair gap within a pair | `tracks_crossing` (two straight tracks whose centre lines meet), `shorting_items` (overlap), else `clearance` |
| copper / hole | same net, the via's own hole | hole clearance (0 still catches a hole cutting copper) | `hole_clearance` |
| copper / outline | | copper to edge clearance (0 still catches copper crossing it) | `copper_edge_clearance` |
| hole / hole | layers don't overlap | hole to hole (0 = off) | `holes_co_located` (centres closer than the epsilon), else `hole_to_hole` |

A finding is raised when the gap (centre-line distance minus the two radii) is below
`max(0, rule - epsilon)`, where the epsilon is KiCad's `DRCEpsilon`, 0.5 µm. Distances are
exact for segments and arcs: point-arc, segment-arc and arc-arc distances are found from the
candidate points (ends, the projection of the centre, the line through both centres, and
intersections), and the unit tests cross-check them against dense sampling.

Single-item checks (track width, via diameter, via drill, annular ring) run on the board
directly; microvias are left out of the size checks.

**Post-processing.** The violations are sorted by (type group, item, item, then the smaller
actual) and duplicates of the same item pair are dropped, keeping the worst; `clearance`,
`shorting_items` and `tracks_crossing` are one group, so a pair gets one copper finding. A
`hole_clearance` finding is dropped for a pair that already has a copper finding, as KiCad
stops at the first. Types the project sets to `ignore` are dropped and the rest are given
their severity. The final order depends only on the input, so the output is identical for
any thread count (a test checks this against a brute-force all-pairs search).

## Net class resolution

`Rules::classes_of(net)` is the set of classes a net belongs to: its explicit assignments
plus every pattern that matches it (a pattern matches as a whole-name wildcard or as an
anchored regular expression, case-sensitively, like KiCad's net class matcher). The
clearance is that of the highest-priority class in the set that sets one (KiCad 9 composite
classes), else the Default class's, and never below the board minimum. The no-net "net" is
always Default. Regular expressions longer than 256 characters, and net names that long, are
matched as wildcards only, to keep a hostile project file from exhausting `std::regex`'s
recursion.

The diff pair override applies when a net's class is exactly one class (or Default) whose
diff pair gap is smaller than its clearance, and the two nets are partners by KiCad's naming
rule (the last character that isn't a digit or `_` is `+`/`-` or `P`/`N`).

## Robustness

- The input board and project are never written. The report is written to a temporary file
  and renamed into place; `--report` may not name the board or its project.
- Coordinates beyond ±1 km and negative sizes are rejected as corrupt input, so every later
  computation stays finite.
- The S-expression and JSON readers cap nesting depth (512 and 256) to reject hostile input
  instead of overflowing the stack.
- The unit tests mutate a valid board thousands of times; CI also runs a libFuzzer harness over
  the board reader, checker and project reader, and the whole suite under ASan/UBSan and TSan.
