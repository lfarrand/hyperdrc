# Polygon union for HyperDRC

Lee approved Clipper2 on 2026-12-24. Use the copy from KiCad 10.0.9 under the
[Boost Software License 1.0](../../../third_party/clipper2/LICENSE).
This report for [plan item 79](../../PLAN.md) includes the measurements from
2026-12-23 and 2026-12-24. We used an Apple M5 Max with macOS.

## Options

| Option | Result |
|---|---|
| Use KiCad's copy of Clipper2 | All measured unions on vme-wren matched KiCad. All 3,000 random unions matched KiCad for x86-64. This adds a library to the build. |
| Write a polygon union for HyperDRC | This avoids a dependency. To get the same points, the code must make the same calculations in the same order. We did not implement or measure this option. |
| Omit polygon union | This leaves 193 `connection_width` findings on vme-wren outside the scope of HyperDRC. It also prevents some checks of slivers and silk against the mask. |

Of the 1,417,275 points in the unions for individual nets, 52,319 (3.7%) were new
points. The calculation of each crossing and its conversion to whole nanometres
affect the result. Use the same source as KiCad and check it each time the KiCad
version changes.

## Checks that use polygon sets

We read the source at tag 10.0.9. The counts are KiCad's findings on 13 demo boards.

| Check | Item | Operation | Findings |
|---|---:|---|---:|
| `connection_width` | 18 | Union, then `Fracture` | 193, all on vme-wren |
| `copper_sliver` | 80 | Union | 0 |
| Silk against the mask with a positive mask web minimum | 82 | Union and offset | 0 |
| `solder_mask_bridge` | 20 | Compare pairs of items | 71 |
| `text_thickness` for TrueType fonts | 11 | Offset and union | 29 for all fonts combined |
| `physical_clearance` in one zone | 61 | Simplify the fill | No count |
| `annular_width` for pads with the same number | | Difference | No count |
| Items prohibited in an area (`disallow`) | | Fracture and offset | No count |

In `drc_test_provider_solder_mask.cpp`, only `testSilkToMaskClearance` reads the mask
union. `testMaskBridges` compares pairs of items. HyperDRC already checks annular
width and prohibited items. This test did not compare those two special cases.

## Measurements on vme-wren

The Python module `pcbnew` made the input polygons and both reference results.
For each net, the tool collected zones, tracks, flashed vias and flashed pads.
For a full layer, it used the same items with the tolerance for slivers.
The layer test excluded graphics and text. Item 83 covers the conversion of
HyperDRC curves to the polygons that KiCad uses.

| Input | Unions | Points | Area (mm²) | Same points in the same order |
|---|---:|---:|---:|---:|
| Each net on the top layer | 1,767 | 170,840 | 7,719.082 | 1,767 |
| Each net on each of the 12 layers | 7,483 | 1,417,275 | 240,657.074 | 7,483 |
| All copper on each of the 12 layers | 12 | 1,262,498 | 240,235.455 | 12 |

We used KiCad for ARM on all 12 layers. The x86-64 build under Rosetta gave an
identical file for the nets on the top layer. The area and the point count agreed
for both `BooleanAdd` and `Simplify`. The split before the union had no effect on this board.
On 2026-12-25 we repeated the comparison with the integrated code and the saved
KiCad results. All 7,483 net cases and all 12 layer cases matched for both
operations. The points came in the same order.

### Random crossings

The generator made 3,000 sets. Of the 177,505 result points, 123,739 were calculated
crossings. The table gives the number of unions that matched `BooleanAdd` in point
coordinates and order.

| Trial build | KiCad for x86-64 | KiCad for ARM |
|---|---:|---:|
| ARM, `-ffp-contract=off` | 3,000 | 2,997 |
| ARM, `-ffp-contract=on` | 2,997 | 3,000 |
| ARM, contraction off, upstream Clipper2 tag 2.0.1 | 3,000 | 2,997 |
| x86-64 | 3,000 | 2,997 |

The trial used only the union. Compared with `Simplify` on x86-64, 68 results had
different points (by at most 1.3 nm). Six more had a different order.
KiCad first splits outlines at narrow exterior connections. The integrated
`simplify` does this step. It matched all 3,000 saved x86-64 results, including
the order of all 177,318 points. The integrated union also matched all 3,000 results.

### Source and rounding

KiCad and the upstream tag `Clipper2_2.0.1` both report version 2.0.1. KiCad's
`clipper.engine.cpp` has an index for the nesting test. It omits the special case
for adjacent intersections in `FixSelfIntersects`. The upstream code gave the
same points on the seven layers tested (Top, L2GND, L3, L5, L8, L10 and Bottom)
and on the random sets with the same compiler settings.

Clipper2 truncates calculated coordinates to whole nanometres. A fused multiply-add
moved a coordinate by 1 nm in 705 of 2,000,000 crossings with one horizontal
edge and in zero of 2,000,000 general crossings. KiCad's ARM build uses six fused
multiply-add instructions in `AddNewIntersectNode`. Its x86-64 build gave the
results for separate operations. Three random sets differed by 1 nm between the
two KiCad builds. The seven tested layers gave the same points with both settings.
The trial found no comment about this effect in either copy of Clipper2.

Keep `-ffp-contract=off` for HyperDRC and Clipper2. The build supplies the
`<iterator>` header for libc++ 23. The repository contains the complete
`Clipper2Lib` directory. The build compiles the engine (3,337 lines, 59 kB in
the trial) and offset code (661 lines).

### Storage of output points

Each Clipper2 operation stores the points of its output rings in a
`std::deque`. Each new point keeps its address until the operation ends,
including when the ring splits. Clipper2 can remove a point from a ring
without releasing its storage. It clears the deque after it builds the
paths or tree and disposes of the records. Each checker thread uses its
own Clipper2 instance.

The comparison used the original paths and polygon trees on both large
demos, 20,000 random operations and 1,000 tests with horizontal joins.
The coordinates, their order and the parent of every hole agreed in
Release and with the address and undefined behaviour sanitizers.

### Edge order

HyperDRC changes how the KiCad 10.0.9 copy of
[Clipper2](../../../third_party/clipper2/Clipper2Lib/src/clipper.engine.cpp)
prepares each scan line.
Clipper2 calculates the x coordinate of each active edge at the next scan line.
The merge sort adds an intersection only when the right edge has a smaller
x coordinate than the left edge. Equal values keep their order.

If all the values are in order, HyperDRC keeps the coordinates and skips
the copy and the sort. It starts the next step at the first edge that ends
on this line. Earlier edges would only get the same coordinates again.
If no edge ends here, the checker can proceed to the next local minima.

At the first decrease in x, Clipper2 prepares the full list and uses the
original sort. Processing an intersection can put its x coordinate in
both edges. In this case the checker calculates the coordinates again
in the original order.

We compared the two versions on 5,000 random inputs for each of union,
intersection, difference and offset. We also compared every polygon result
on vme-wren and Jetson. The regions, holes and points had the same coordinates
and order in both versions. See the [Batch 7 instruction counts](../../BENCHMARKS.md#batch-7-items-18-80-and-83).

### Horizontal joins and hole ownership

HyperDRC also changes two containment searches in the KiCad 10.0.9 copy.
Both use the existing point tests and keep the order of the input.

For 32 or more horizontal joins, the checker divides each affected ring
into runs of at most 64 vertices. Each link that a join can replace ends
a run. A join changes the links after its first vertex and before its
second vertex. If a previous join changed the predecessor of the second
vertex, that predecessor already ends a run. The vertices within each
run thus stay together. For a horizontal ray, the test can skip to the
end of a run if all its vertices are strictly above or strictly below
the ray and the run does not contain the stopping point. A point at the
height of the ray still gets the original test.

When a contour splits, Clipper2 can search the resulting contours to find
the parent of a hole. For lists of 32 or more splits, HyperDRC records
one box per candidate after the first complete search. The box includes
all its nested splits. If the box cannot contain the hole's box, neither
the candidate nor any of its descendants can own the hole. The checker
uses the original search for unfinished contours, references to other
contours, new entries and trees that take more than 64 visits to bound.

### Scan lines

On 2026-12-30 we checked the vertices of the full `simplify` operation
against KiCad 10.0.9 on x86-64 Ubuntu. The order and coordinates agreed
for all 7,483 net sets and 12 layer sets on vme-wren and 3,000 random sets.

The first version of the cache processed separate groups with local
scan lines. This changed the vertices of 13 net sets and six layer sets.
The largest measured displacement was 1.12 nm. The first 281 boards gave
the same DRC findings with both methods. A smaller test exposed a missed
sliver.

The board `sliver_scanline` has three triangles. The third triangle adds
a scan line at 154681380 nm. At this height the rounded positions of two
edges of the other triangles change order. Their union then has six
vertices. KiCad checks this contour for slivers. With only five vertices
the check skipped it.

The sliver check now collects the heights before it separates the groups.
Between two local scan lines the distance in x between two straight edges
is linear. A rounded gap of 2 nm or more at both ends keeps the edges in
order. The checker also recognises vertical edges and edges with a common
end where rounding cannot reverse the order. In other cases it tests the
intermediate heights in descending order. It reuses the storage of an edge
after the edge leaves the active list.

Clipper2 already sorts local minima in descending order of height. The
scan takes the next height from that list or from the queue of active
edge tops, whichever is higher. At a tie it removes all edge tops at
that height and inserts all the local minima in the same step.

A verified plane can remove most of the copper from the union. The
checker keeps the original heights, including those of the removed
items. If the set has at least 4096 heights and verified planes supply
more than half of them, the checker divides the signed 32-bit range
into 4096 strips. It visits
each strip that overlaps the open interval between two local scan
lines, then sorts the distinct heights in that interval. If repeated
searches visit as many entries as a full pass, the next search sorts
the full list. Other sets use the full sort at the first search.
The full sort uses three stable radix passes for lists of 1024 entries or more.

We compared the rings from `simplify_cached` with KiCad 10.0.9 on the same
7,483 net sets, 12 layers and 3,000 random sets. All rings had the same
vertices. The sequence of rings or the starting point differed on 1,009
net sets, 12 layers and 108 random sets.

Seed 2027036206 showed that the scan lines also affect connection width.
In `connection_scanline` both layers have the same two straight tracks.
Only F.Cu has a distant arc on the same net. KiCad reports a 0.2000 mm
neck on B.Cu only. The connection width check now keeps the heights of
all components of each net on each layer before it joins the copper.

In `connection_scanline_via`, a separate via adds
a height at the joint of two tracks. With local scan lines the reported
width was 0.1500 mm. With the via it is 0.1529 mm, as in KiCad 10.0.9.

### Input order

We tried three other orders of the regions. On the top layer, 120 of 1,767 nets
gave different points and 40 gave a different point count. The copper moved
less than 1 nm. The other orders left the random results unchanged.

KiCad's `connection_width` stores items in a set of pointers. Memory addresses
can change their order. We did not observe this variation in the trial.
`copper_sliver` uses board order. Keep the order for each check.

## Speed

The table gives processor time for one thread on the M5 Max. The load average
was 60 to 410 on 18 cores. Repeat the measurements on the benchmark computer
before you use them for a speed decision.

| Unions of vme-wren | Time (ms) |
|---|---:|
| Each net on the top layer | 31 |
| Each net on the four ground layers | 480 |
| Each net on the two power layers | 1,270 |
| Each net on all 12 layers | 1,860 |
| All copper on each of the 12 layers | 2,380 |
| The slowest layer alone (L7PWR) | 808 |

A sample of the slowest layer showed most time in the nesting test
`Path2ContainsPath1` in `ProcessHorzJoins`. Make a union only for a net or layer
that a check needs. The [264 ms checker measurement](../../BENCHMARKS.md)
used a different computer and excludes polygon union.

## Repeat the comparison

Use Python with KiCad 10.0.9's `pcbnew` module. Use a copy of the board because
KiCad writes files in the board directory. Run these commands from the root of
the repository.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target polyset_compare
python3 tools/polyset/kicad_union.py board/vme-wren.kicad_pcb --nets nets.txt --layers layers.txt
python3 tools/polyset/kicad_union.py --random 3000 random.txt
build/polyset_compare nets.txt --repeat 5 --orders 3 --list
build/polyset_compare layers.txt --list
build/polyset_compare random.txt --list
```

The [CI job](../../../.github/workflows/ci.yml) compares the integrated code
with both KiCad operations. The tool measures only the union. It reports changes
in ring order separately. It fails if the rings differ or if no case has items,
input points and positive area for the union and both references.

The local measurements exclude Ubuntu CI, MSVC and `Fracture`. The C++ tests
include a round offset from KiCad. The board comparison covers union and
simplification only.
