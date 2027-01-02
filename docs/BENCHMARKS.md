# Benchmarks

## Pass 5 PR #72 review fixes on 2027-01-02

On ub-5 we measured the three review fixes on top of `6923a3b` (pass 4 +
PR #34 CSV tests):

- Require no leading whitespace between `(` and the child keyword before
  taking `fast_skip_` in `src/sexpr.cpp`, and fall back to
  `parse_sexpr_at` in `Loader::read_field` (`src/board.cpp`) if a skipped
  property ever fails `SimpleFields`.
- Compare against `best_tie_sq = nextafter(dist, +inf)^2` with a
  `max(dist + 1.0, dist * (1.0 + 1e-12))` box margin in
  `closest_segment_polygon` (`src/polygon.cpp`) so IEEE-754 `double`
  `sqrt` ties always select the lowest edge index as `3826c8b` does.
- Replace `Path32View`'s `const int32_t*` cross-member indexing with a
  typed `Path32View<Pt>` template in `clipper.engine.h` and
  `src/polyset.cpp` (`constexpr`-verified, zero C++20 UB).

We used GCC 13.4.0, glibc 2.43 and Callgrind 3.26.0 on Ubuntu 26.04
x86-64. Each Release build used one thread for the checker,
`--all-track-errors` and `--creepage-kicad`, with outline fonts off.
All three input hashes matched the unchanged budget at `95afe2b`.

| Board | Instructions at `6923a3b` | Instructions after | Change | Change from budget | Gate |
|---|---:|---:|---:|---:|---|
| video | 544,611,383 | 544,178,537 | −0.08% | −25.42% | Pass |
| vme-wren | 6,597,924,995 | 6,601,658,190 | +0.06% | +0.54% | Pass |
| jetson-agx-thor-baseboard | 5,267,129,378 | 5,265,668,060 | −0.03% | −13.44% | Pass |

**All three demo boards remain under the unchanged `95afe2b` 2% Callgrind
gate.** `vme-wren` is 96,065,265 instructions below the limit of
6,697,723,455. The budget self-test detected a +5.02% slowdown added to
video.

Verification on native Ubuntu with KiCad 10.0.9:

- All 1,570 Release CTest cases passed (`-DHD_WERROR=ON`).
- Scalar `-DHD_NO_SIMD -DHD_WERROR=ON` build compiled cleanly, passed
  `[sexpr],[board],[scan],[polygon],[polyset]`, and matched SSE2 output
  byte-for-byte on `vme-wren` at 1 and 8 threads.
- ASan/UBSan (`Debug`, `-DHD_WERROR=ON`, 102,753 assertions in 434 cases)
  and TSan (102,231 assertions in 434 cases, plus `vme-wren` at 8 threads
  race-free and byte-identical to Release 1-thread) all passed.
- On 501 public boards (13 demos and 488 fixtures), KiCad 10.0.9 and
  HyperDRC matched 11,505 findings with 0 missed, 0 extra, and 0
  severity differences (580 beyond KiCad's limits), and `check_report.py`
  matched 9,500 findings with 0 differences. Live KiCad 10.0.9 also
  matched `items_not_allowed` on the leading-whitespace
  `( property "Value" "10k" ...)` disallow repro.
- All 200 fixed seeds (198 ok, 2 `kicad_varies`) and 313 saved seeds
  (308 ok, 5 `kicad_varies`) passed with 0 failures.
- GCC 13 compared coverage stayed at 2,727 uncovered lines of 37,827
  (baseline 2,760), and `gcovr` changed-line coverage reached 18/18
  (100.00%).

## Pass 4 optimization across parsing, zones, geometry, and Clipper2 on 2027-01-02

On ub-5 we measured pass 4 on top of `6fa0d35`. All three demo boards
now pass the original 2% Callgrind gate from `95afe2b` without changing
`tools/perf_budget.json`, `tools/parity_fuzz_ignore.json`, or any check.

We used GCC 13.4.0, glibc 2.43 and Callgrind 3.26.0 on Ubuntu 26.04
x86-64. Each Release build used one thread for the checker,
`--all-track-errors` and `--creepage-kicad`, with outline fonts off.
All three input hashes matched the original budget at `95afe2b`.

| Board | Instructions at `6fa0d35` | Instructions after | Change | Change from budget | Gate |
|---|---:|---:|---:|---:|---|
| video | 602,157,909 | 544,626,433 | −9.55% | −25.36% | Pass |
| vme-wren | 7,488,384,962 | 6,597,961,348 | −11.89% | +0.48% | Pass |
| jetson-agx-thor-baseboard | 5,785,567,647 | 5,267,047,914 | −8.96% | −13.42% | Pass |

**vme-wren now passes the original 2% gate.** The count fell by
890,423,614 instructions from `6fa0d35` and is 99,762,107 below the
limit of 6,697,723,455. The budget self-test detected a +5.02% slowdown
added to video.

The table gives millions of instructions on vme-wren, including calls.
Rows can include other rows.

| Function on vme-wren | `95afe2b` | `6fa0d35` | Pass 4 | Change from `6fa0d35` |
|---|---:|---:|---:|---:|
| `load_board` | 1,901.4 | 1,908.3 | 1,545.5 | −362.8 |
| `parse_board_tree` | 829.4 | 792.9 | 550.3 | −242.6 |
| `keep_nested` | 250.4 | 259.2 | 78.4 | −180.8 |
| `Reader::skip_list` | 166.4 | 168.8 | 128.5 | −40.3 |
| `Loader::read_footprint` | 283.7 | 322.2 | 285.0 | −37.2 |
| `Loader::read_fill` | 211.2 | 211.4 | 198.6 | −12.8 |
| `Polygon::Polygon` | 257.9 | 266.4 | 217.9 | −48.5 |
| `Polygon::edges_near` | 153.4 | 167.9 | 14.7 | −153.2 |
| `closest_segment_polygon` | 489.4 | 513.0 | 403.1 | −110.0 |
| `compute_connectivity` | 335.6 | 337.0 | 227.5 | −109.5 |
| `Checker::test_zone` | 578.7 | 561.6 | 399.7 | −161.9 |
| `copper_slivers` | — | 1,760.0 | 1,650.5 | −109.5 |
| `connection_width` | 2,074.5 | 1,552.2 | 1,461.6 | −90.7 |
| `simplify_components` | — | 2,258.4 | 2,086.0 | −172.4 |
| `ClipperBase::ExecuteInternal` | 425.5 | 865.2 | 820.9 | −44.3 |

The main changes preserve exact results:

- In `src/board.cpp` and `src/sexpr.cpp`, fast-skip standard hidden
  KiCad 8/9 footprint properties in one pass, allocate skipped list
  placeholders in the parser arena, advance quote-free deep chunks in
  `skip_list` in bulk, scan quoted atoms with SSE2, decode standard
  fill coordinates with SWAR, and filter footprint field lookups with
  a 64-bit mask.
- In `src/drc.cpp` and `src/connectivity.cpp`, iterate per-layer item
  and shape lists directly for large zone fills, avoid division on
  interior cell checks in `Grid` and `BoxGrid`, compute `span_mask`
  with bit shifts, and construct bored hole shapes only when needed.
- In `src/polygon.cpp`, scan grid cells directly in
  `closest_segment_polygon` with exact lowest-edge tie-breaking and
  dynamic box shrinking, shrink `Span` to 16-bit bin indices, and skip
  out-of-range edges in `Polygon::contains`.
- In `third_party/clipper2` and `src/polyset.cpp`, pool `OutRec` and
  `Active` nodes in deques, store `LocalMinima` by value, import 32-bit
  rings without copies, reuse a thread-local `Clipper64`, skip
  separated scanline intervals, fuse collinearity/area/box checks in
  `try_unfracture`, scan `fracture_cached` bins right-to-left with
  exact first-edge tie-breaking, and simplify `strictly_convex` and
  `slivers` pre-checks.

Verification on native Ubuntu with KiCad 10.0.9:

- All 1,565 Release CTest cases passed.
- On 501 public boards (13 demos and 488 fixtures), KiCad 10.0.9 and
  HyperDRC matched 11,505 findings with zero missed findings, zero
  extra findings, and zero severity differences (580 findings beyond
  KiCad's limits).
- All 200 fixed seeds and 313 saved seeds passed (1 fixed and 4 saved
  had KiCad repeat-run variation matching HyperDRC).
- All 13 demos and seed 104094224 gave identical reports at 1 and 8
  threads in default and KiCad modes, and matched `ba28f27` across
  `platform_reports` modes and full-union contours/holes.
- C++ coverage reached 96.4% overall and 100.0% across all 725 changed
  executable lines in `src/`. Python coverage reached 99%. Compared
  coverage fell from 2,734 to 2,727 uncovered lines against the
  unchanged baseline of 2,760.

## Copper sliver checks after the hole correction on 2027-01-01

On ub-5 we compared the corrected checker at `ba28f27` with the next
change. The correction keeps a sliver where a narrow tip on a hole
meets a copper island. It also restores the order of multiple tips.
The correction increased the count on vme-wren by 118.2 million
instructions from the signed build of `0f0d60b`.

We used GCC 13.4.0, glibc 2.43 and Callgrind 3.26.0 on Ubuntu 26.04
x86-64. Each Release build used one thread, `--all-track-errors`
and `--creepage-kicad`, with outline fonts off. All three input hashes
matched the original budget at `95afe2b`.

| Board | Instructions at `ba28f27` | Instructions after | Change | Change from budget |
|---|---:|---:|---:|---:|
| video | 603,395,817 | 602,157,944 | −0.21% | −17.47% |
| vme-wren | 7,743,847,272 | 7,488,384,968 | −3.30% | +14.04% |
| jetson-agx-thor-baseboard | 5,888,594,771 | 5,785,567,624 | −1.75% | −4.90% |

**vme-wren still fails the 2% gate.** The change saved 255,462,304
instructions. The count exceeds the limit of 6,697,723,455 by
790,661,513. The full check at `95afe2b` used 6,224,085,577 instructions
on this host. That version had no copper sliver check.

The table gives millions of instructions, including calls. Rows can
include other rows. The sliver and width checks share verified fills.
At `95afe2b` the width check called `simplify_cached`. Now it calls
`simplify_components` through `fracture_cached`.

| Function on vme-wren | `95afe2b` | `ba28f27` | After |
|---|---:|---:|---:|
| `copper_slivers` | — | 1,930.5 | 1,760.0 |
| `layer_copper` | — | 1,821.4 | 1,681.0 |
| `simplify_cached` | 1,218.6 | 1,619.8 | 1,504.5 |
| `slivers` | — | 95.5 | 65.4 |
| `connection_width` | 2,074.5 | 1,563.9 | 1,552.2 |
| `simplify_components` | — | 2,384.9 | 2,258.4 |
| `simplify_raw` | 663.8 | 1,342.8 | 1,320.8 |
| `combine_impl` | 622.5 | 1,261.6 | 1,239.6 |
| `ClipperBase::ExecuteInternal` | 425.5 | 886.5 | 865.2 |
| `ScanLines::Between` | 35.0 | 131.2 | 109.9 |
| `closest_segments` | 185.1 | 224.4 | 208.3 |
| `wildcard_match` | 83.9 | 83.9 | 26.5 |

Two costs rose slightly from `ba28f27`. The count for
`Clipper64::BuildTree64` rose from 164.60 to 164.96 million.
The count for `ActivePlane::inside_hole` rose from 84.55 to 85.23
million. We did not change either function.

The checker now stores the item indices in one array and uses the
first source index to keep groups in order. The strip index requires
at least 4096 heights. Verified planes must supply more than half of
them. The checker keeps every scan line. The tip search reuses the
two edge vectors. The checker also writes rounded fill points into
a buffer of known size. For point shapes it avoids a second identical
projection. In a net class pattern it can search directly for the first
literal ASCII character after a star.

We recorded the inputs of all 11,420 calls to `simplify_raw`. Only
650 calls repeated the same outlines and holes in the same order and
at the same coordinates. They accounted for 15,102 of 1,248,070 input
vertices. Even equal inputs can have different external scan lines.
We did not reuse these unions. The width and sliver checks use
different approximations of curves and different input order.

In a separate profile with `--skip copper_sliver` the full board used
6,209,998,661 instructions. The width check then used 2,033,908,835
because it had to verify the fills. Adding slivers cost 1,278,386,307
instructions. The limit allows 487,724,794 for that work. All gate
measurements include slivers.

On the shared host we timed the zone stage ten times per build and
thread count. We reversed the order after each pair of runs. With all
checks on, the median fell from 510 to 498 ms with one thread and from
280 to 270 ms with eight. With only slivers on, it fell from 191 to
177 ms with one thread and from 196 to 181 ms with eight.

The full union and the grouped union agreed on all outer contours and
hole shapes for the 62 demo layers, 1,161 supported fixture layers and
2,016 generated layers. We sorted the contours for comparison and
kept vertex order. A hole on video and holes on six generated layers
started at a different vertex. All 50,024 outer contours and 22,079
holes on vme-wren matched from the first vertex. Both methods left
the same seven fixture layers unchecked.

Only seed 104094224 gave a different order of tips before the full
union restored the report order. All 2,002 Linux reports for the
488 fixtures and 513 seeds matched `ba28f27` after removal of the run
fields. We tested the default and KiCad modes at one and eight threads.
The 13 demo reports also matched in both modes.

Across all 1,014 boards, the grouped union also matched `ba28f27`
byte for byte, including the order and starting vertices of all
159,392 outlines and 38,172 holes.

On 501 public boards, KiCad 10.0.9 and HyperDRC matched 11,505 findings,
including 34 slivers. There were no missed or extra findings and no
differences in severity in scope. KiCad's limits prevented comparison
of 580 more findings. Reports remained incomplete on 50 fixtures and
five demos. All 200 fixed and 313 saved seeds passed. Seven saved
seeds needed KiCad reruns.

## Copper sliver checks after the second change on 2027-01-01

We compared the second change with `61c6fa0` on ub-5. We used the
same Release build options, tools and public boards as in the first
test below. All three input hashes matched the original budget.

| Board | Instructions at `61c6fa0` | Instructions after | Change | Change from budget |
|---|---:|---:|---:|---:|
| video | 603,394,447 | 603,385,584 | −0.0015% | −17.30% |
| vme-wren | 7,860,192,227 | 7,625,465,828 | −2.99% | +16.13% |
| jetson-agx-thor-baseboard | 5,903,335,962 | 5,873,404,812 | −0.51% | −3.45% |

**vme-wren still fails the 2% gate.** The count fell by 234,726,399
instructions. It exceeds the limit of 6,697,723,455 by 927,742,373.
The two changes together reduced the count by 13.41% from `3826c8b`.

We timed the zone stage on the shared host. We ran each build ten
times per thread count and reversed the order after each pair.
With all checks on, the median fell from 459 to 440 ms with one
thread and from 255 to 251 ms with eight threads. With only the
sliver check on, it fell from 174 to 157 ms with one thread and
from 179 to 161 ms with eight threads.

The checker now tests a disc around a small copper item before it
compares the edges of the item with the edges of a hole. During fill
verification, it can also index a small hole as one box. The two
functions below include calls from the sliver and width checks.

| Function on vme-wren | Instructions at `61c6fa0` | Instructions after |
|---|---:|---:|
| `ActivePlane::inside_hole` | 225,167,655 | 84,548,610 |
| `try_unfracture` | 399,853,344 | 308,057,226 |

The sliver check used 1,812,399,813 instructions, including
1,501,649,234 in `simplify_cached`. The cost of the two functions in
the table is less than the remaining excess. A change to these two
functions alone cannot bring the full check below the limit.

We compared all 62 copper layers of the 13 demos with the full union.
On RoyalBlue54L-Feather, the first change kept two vertices at a narrow
tip that the full union removed. The second change sends possible
exterior waists on the outer contour through the usual split test.
All 90,284 outer contours now match in vertex order and coordinates
after we sort the contours. All 36,767 holes match in shape and direction.
One hole on video starts two vertices later. The sliver check uses
only the outer contours. On vme-wren all 50,024 outer contours and
22,079 holes match, including the first vertex of each ring.

On the 487 fixtures, the two union methods agreed on all 1,159 layers
that they could process. Seven layers remained unchecked. All demo
layers ran. The reports still marked 50 fixtures and five demos
incomplete. On vme-wren the reason was an ambiguous `fromTo()` path.

KiCad 10.0.9 and HyperDRC matched 11,502 findings, including 33 copper
slivers. There were no missed or extra findings and no differences in
severity in scope. KiCad's limits prevented comparison of 580 more
findings. All 200 fixed seeds and 313 saved seeds passed. Five saved
seeds needed KiCad reruns. The 1,374 Linux reports matched `61c6fa0`.
The demo reports also matched with one and eight threads in both modes.
These comparisons exclude the run fields.

## Copper sliver checks on 2027-01-01

We restored the instruction budgets from `95afe2b` and kept the 2% limit.
We compared the change with `3826c8b` on ub-5, Ubuntu 26.04 x86-64.
Both Release builds used GCC 13.4.0, glibc 2.43 and Callgrind 3.26.0.
We disabled outline fonts and used one thread, `--all-track-errors` and
`--creepage-kicad`. All three input hashes matched the budget.
The original budget used GCC 13.3.0, glibc 2.39 and Callgrind 3.22.0.

| Board | Instructions before | Instructions after | Change | Change from budget |
|---|---:|---:|---:|---:|
| video | 603,389,852 | 603,394,447 | +0.0008% | −17.30% |
| vme-wren | 8,806,053,269 | 7,860,192,227 | −10.74% | +19.70% |
| jetson-agx-thor-baseboard | 6,024,994,195 | 5,903,335,962 | −2.02% | −2.96% |

**vme-wren still fails the gate.** The limit is 6,697,723,455 instructions.
The full check used 1,162,468,772 more. The count for `copper_slivers`,
including its calls, fell from 2,991,229,611 to 2,046,705,324. Of the
remaining count, 1,735,915,357 instructions went to `simplify_cached`.
This includes checks of zone fills that the connection width check reuses.

To measure that shared work, we ran a separate profile with
`--skip copper_sliver`. The connection width check then used
2,035,006,457 instructions, up from 1,563,759,413. The full board
without slivers used 6,284,819,890 instructions. This left 412,903,565
instructions for slivers under the limit. The measured cost of adding
slivers was 1,575,372,337 instructions. The gate uses all checks.

We also timed the zone stage on the shared host. We ran each build
ten times per thread count and reversed the order after each pair.
With all checks on, the median fell from 607 to 424 ms with one thread
and from 339 to 231 ms with eight threads. With only `copper_sliver`
on and one thread, the median fell from 349 to 165 ms.

The sliver check now separates copper islands inside plane holes. It keeps
the scan lines of all groups on a layer. Layers with identical fills and
different text reuse the verified planes. Each layer with text still has
its own union. On all 12 layers of vme-wren, the 50,024 outer contours
matched the full union in HyperDRC. We sorted the contours for this test
and compared all 899,759 vertices in order within each contour.

With KiCad 10.0.9, the 487 fixtures and 13 demos matched 11,502 findings,
including 33 copper slivers. There were no missed or extra findings and
no severity differences in scope. KiCad stopped before we could compare
580 more findings. HyperDRC marked 50 fixture reports and five demo reports
incomplete. On vme-wren, the report identified an ambiguous `fromTo()`
path. The sliver check ran on all 12 layers.
The reports matched the parent with one and eight threads in
both modes after removal of the run fields. All 200 fixed seeds and
313 saved seeds passed. Eight seeds required KiCad reruns.

## Car 5 polygon sweep on 2027-01-01

We measured four Release builds on ub-5 with Ubuntu 26.04 x86-64,
GCC 13.4.0, glibc 2.43 and Callgrind 3.26.0. We disabled outline fonts
and used one thread, `--all-track-errors` and `--creepage-kicad`.
The three input hashes matched the instruction budgets.

| Board | `0855b543` | `8e6858ac` | `5db15a75` | New instructions | Change from `0855b543` | Change from `5db15a75` | Change from budget |
|---|---:|---:|---:|---:|---:|---:|---:|
| video | 599,407,602 | 600,704,580 | 600,717,157 | 600,717,401 | +0.219% | +244 instructions | -17.669% |
| vme-wren | 8,851,999,378 | 8,980,045,864 | 8,981,079,736 | 8,786,639,981 | -0.738% | -2.165% | -1.447% |
| jetson-agx-thor-baseboard | 5,965,252,505 | 6,079,415,934 | 6,080,935,814 | 5,927,367,216 | -0.635% | -2.525% | -2.568% |

From `0855b543` to `5db15a75`, `fracture_cached` added 112.5 million instructions
on Jetson and 118.5 million on vme-wren. The connection width check
started to share scan lines across each net. In the full profiles,
collecting and sorting heights in `layer_scanlines` added 67.9 million
and 80.3 million instructions. The sweep in `ClipperBase::ExecuteInternal`
added 44.4 million and 38.1 million. These counts include calls from
each function. Video did not use this sweep.

We kept all shared heights and delayed the sort until the first possible
crossing. The sweep now reads the sorted local minima directly. It queues
only edge tops. The queue held up to 41 distinct heights on Jetson and
42 on vme-wren. We tested the change to a heap above 64 heights with
up to 128 distinct heights.

The normalized reports matched `5db15a75` on 461 fixtures and 13 demos
in both the default and KiCad modes with one and eight threads. Union
and simplification matched KiCad 10.0.9 in vertex order and coordinates
on 7,483 net sets, 12 layers and 3,000 random sets. The 474 boards
left 2,760 of 37,134 source lines untested. The limit stayed at 2,760.

KiCad and HyperDRC matched 9,097 findings on the fixtures and 2,329
on the demos. There were no missed findings, extra findings or severity
differences in scope. KiCad stopped before we could compare 580 more
findings. HyperDRC marked 51 fixture reports and five demo reports
incomplete. All 200 fixed seeds and 262 saved seeds matched. Four
saved seeds required KiCad reruns.

## Car 5 third parity run on 2027-01-01

We compared `8e6858ac` with the fixes on Ubuntu 26.04 x86-64. Both
Release builds used GCC 13.4.0, glibc 2.43 and Callgrind 3.26.0.
We disabled outline fonts and used one thread, `--all-track-errors`
and `--creepage-kicad`. All three input hashes matched the budget.

| Board | Parent instructions | After fixes | Change | Change from budget |
|---|---:|---:|---:|---:|
| video | 600,773,144 | 600,796,782 | +0.004% | -17.659% |
| vme-wren | 8,979,968,454 | 8,981,031,879 | +0.012% | +0.734% |
| jetson-agx-thor-baseboard | 6,079,592,629 | 6,080,102,007 | +0.008% | -0.057% |

All three counts increased. Each stayed within the existing 2% limit.
The 461 fixtures and 13 demos left 2,760 of 37,125 source lines
untested with GCC 13.4.0. The previous limit was 2,763.

KiCad 10.0.9 and HyperDRC matched 9,097 findings on the fixtures and
2,329 on the demos. There were no missed findings, extra findings or
severity differences in scope. KiCad stopped before we could compare
580 more findings. HyperDRC marked 51 fixture reports and five demo
reports incomplete. The report check matched 9,427 entries.

We ran seeds 2027040100 through 2027045099 in five batches of 1,000.
The parent had 4,952 direct matches, 38 matches after KiCad reruns and
10 differences in 1,796.74 s. The final build had 4,961 direct matches
and 39 matches after KiCad reruns in 1,784.78 s. Both runs used 12 jobs.

An earlier silkscreen sample included 445 seeds in this range.
We also ran 2027047574 through 2027048018. With those 445 seeds in
place of the repeated ones, the parent had 10 differences. The final
build had 4,959 direct matches and 41 matches after KiCad reruns.

## Car 5 second parity run on 2027-01-01

We compared `0855b543` with the fixes on Ubuntu 26.04 x86-64. Both
Release builds used GCC 13.4.0, glibc 2.43 and Callgrind 3.26.0. We
disabled outline fonts and used one thread, `--all-track-errors` and
`--creepage-kicad`. All three input hashes matched the budget.

| Board | Parent instructions | After fixes | Change | Change from budget |
|---|---:|---:|---:|---:|
| video | 599,408,405 | 600,696,133 | +0.215% | -17.672% |
| vme-wren | 8,852,445,127 | 8,980,223,728 | +1.443% | +0.725% |
| jetson-agx-thor-baseboard | 5,965,246,086 | 6,079,424,299 | +1.914% | -0.068% |

The connection width check now collects scan lines across each net on
a layer. A trial build also repeated the polygon union for every hole
with a vertical left side at the bridge and more than one local top.
That build took 8,287,593,349 instructions on Jetson. The final check
repeats that union when the bridge ends at a pointed local top.
All three boards stayed within the existing 2% limit.

KiCad 10.0.9 and HyperDRC matched 9,061 findings on 451 fixtures
and 2,329 on 13 demos. There were no missed findings, extra findings
or severity differences in scope. KiCad stopped before we could compare
580 more findings. Both builds marked the same 51 fixture reports and
five demo reports incomplete. The report check matched 9,395 entries.
The 464 boards left 2,763 of 37,053 source lines untested with GCC
13.4.0. The previous limit was 2,769.

## Car 5 parity fixes on 2027-01-01

We measured the original Car 5 commit `e1f6e5bc` and the parity fixes
on the same Ubuntu 26.04 x86-64 host. Both Release builds used GCC
13.4.0, glibc 2.43 and Callgrind 3.26.0. We switched outline fonts off
and used one thread, `--all-track-errors` and `--creepage-kicad`.
The input hashes matched the budget on all three boards.

| Board | Original instructions | After fixes | Change | Change from budget |
|---|---:|---:|---:|---:|
| video | 599,038,461 | 599,436,813 | +0.066% | -17.845% |
| vme-wren | 8,851,263,251 | 8,851,992,479 | +0.008% | -0.714% |
| jetson-agx-thor-baseboard | 5,961,969,950 | 5,965,835,232 | +0.065% | -1.935% |

All three instruction counts increased. Each stayed below its budget.
We kept the budgets and the 2% limit.

## Copper text and surface checks with routing on 2027-01-01

We compared the combined changes with `f46a21f7` on Ubuntu 26.04 x86-64.
Both Release builds used GCC 13.4.0, glibc 2.43 and Callgrind 3.26.0.
We switched outline fonts off. We used one thread, `--all-track-errors`
and `--creepage-kicad`. All three input hashes matched the budget.

| Board | Parent instructions | Combined instructions | Change | Budget | Change from budget |
|---|---:|---:|---:|---:|---:|
| video | 584,626,754 | 599,246,332 | +2.501% | 729,641,082 | -17.871% |
| vme-wren | 6,230,885,400 | 8,851,681,916 | +42.061% | 8,915,611,326 | -0.717% |
| jetson-agx-thor-baseboard | 5,974,846,741 | 5,961,774,587 | -0.219% | 6,083,579,883 | -2.002% |

The sliver check now runs on all 12 copper layers of vme-wren.
With `--skip copper_sliver`, the combined build used 6,257,134,228
instructions. The check added 2,594,547,688 instructions.
We kept the [budget from the previous measurement](#copper-text-silkscreen-and-solder-mask-on-2026-12-31)
and the 2% limit.

On the original `bore_routes` fixture, KiCad 10.0.9 reported 6.2837 mm
or 6.2838 mm for the same arc. The matched length check sorts the pads
by memory address. Each pad cuts the arc that the previous cut left.
We added a 1 mm straight segment at J2. Only U2 now cuts the arc.
KiCad reported 7.2837 mm in both pad orders and in 18 runs with different
folder names or memory settings. The 14 findings stayed the same.

KiCad 10.0.9 and HyperDRC matched 8,972 findings on 428 fixtures
and 2,329 on 13 demos. We found no missed findings, extra findings
or severity differences in scope. KiCad stopped before we could
compare 580 more findings. The report check matched 9,309 entries.
The 441 boards left 2,769 of 36,884 source lines untested with GCC
13.4.0. The previous limit was 2,783.

## Three nightly parity fixes on 2027-01-01

We compared the changes for seeds 104097207, 104099124 and 104099818
with `f0370026` on Ubuntu 26.04 x86-64. Both Release builds used GCC 13.4.0
with outline fonts off. Callgrind 3.26.0 counted one run per board with
glibc 2.43 and `--threads 1 --all-track-errors --creepage-kicad`.
All three input hashes matched the unchanged budget.

| Board | Parent instructions | New instructions | Change | From parent | From budget |
|---|---:|---:|---:|---:|---:|
| video | 581,530,715 | 581,208,806 | −321,909 | −0.055% | −20.343% |
| vme-wren | 6,224,936,247 | 6,224,180,242 | −756,005 | −0.012% | −5.212% |
| jetson-agx-thor-baseboard | 5,911,471,928 | 5,910,933,065 | −538,863 | −0.009% | −2.838% |

KiCad 10.0.9 and HyperDRC agreed on 7,281 findings on 393 fixtures
and 1,507 on 13 demos. No severity differed. KiCad's limits left
233 more findings outside the comparison. Each new fixture failed on
the parent and passed after the fix.

All three corrected seeds matched on the first run. All 200 fixed seeds
and 218 saved seeds matched. Two fixed seeds and three saved seeds
needed a repeat run of KiCad.

## Night 4 follow-up on 2027-01-01

We repeated the Callgrind test below on the same machine. We rebuilt
`bcf6566d` for this comparison. All three input hashes matched the budget.

| Board | Parent instructions | New instructions | Change | From parent | From budget |
|---|---:|---:|---:|---:|---:|
| video | 586,084,872 | 581,092,900 | −4,991,972 | −0.852% | −20.359% |
| vme-wren | 6,229,704,092 | 6,218,012,735 | −11,691,357 | −0.188% | −5.306% |
| jetson-agx-thor-baseboard | 5,918,620,058 | 5,909,286,269 | −9,333,789 | −0.158% | −2.865% |

The dangling track check tests a straight track or via directly.
When two straight tracks share an end, the distance there is zero.
The checker skips the distance calculation for that end.

KiCad 10.0.9 gave the same answer for each affected warning in 30 runs
on each original board and 30 runs on each reduced board. The new boards
`dangling_arc_radius` and `pad_ring_paste` test both sides of the limits.

All 2,000 seeds from 2027045100 through 2027047099 matched. Of these,
1,982 matched on the first run and 18 matched on a repeat run of KiCad.
Both corrected seeds matched on the first run. All 200 fixed seeds and
215 saved seeds matched. One saved seed (2027039364) needed a repeat.

The checkers agreed on 7,275 findings on 390 fixtures and 1,507 findings
on 13 demos. KiCad's reporting limits left 233 more findings outside
the comparison. No finding in scope had a different severity.

## Night 4 parity on 2027-01-01

We measured three Release builds on Ubuntu 26.04 x86-64 with GCC 13.4.0,
glibc 2.43 and Callgrind 3.26.0. We disabled outline fonts and used
`--threads 1 --all-track-errors --creepage-kicad`. All three input hashes
matched the budget. The last two columns compare the final instruction
count with Night 3 and with the unchanged budget.

| Board | Night 3 (`dea91a7b`) | First Night 4 build (`0068d135`) | Final Night 4 build | From Night 3 | From budget |
|---|---:|---:|---:|---:|---:|
| video | 586,381,146 | 585,007,460 | 586,095,700 | −0.049% | −19.673% |
| vme-wren | 6,236,707,444 | 6,392,923,106 | 6,229,781,811 | −0.111% | −5.126% |
| jetson-agx-thor-baseboard | 5,977,273,722 | 6,115,594,329 | 5,918,972,099 | −0.975% | −2.706% |

The first Night 4 build added 154,665,226 instructions in `fracture_cached`
on vme-wren and 137,236,491 on Jetson, including calls. The connection
width check collected and sorted all vertex heights for each net and layer.
The increase in `layer_scanlines` was 115,971,891 and 92,906,177 instructions.
The scan loop in Clipper2 also checked the intervals between local heights.

The final build sorts heights only when an edge can change order.
For a large plane with few crossings it searches strips of heights.
Clipper2 reads the sorted list of local minima directly. The plane check
reuses the bin of each vertex for the next edge. The polygon index uses
narrower horizontal bands on large fills.

KiCad 10.0.9 matched 7,269 findings on 388 fixtures in the worktree and
1,507 on 13 demos. Its limits left 233 more findings beyond comparison.
On the old `bore_routes` board, clipping the arc at both pads gave 6.2838 mm
or 6.2837 mm. A 1 mm straight section at J2 leaves only U2 on the arc.
KiCad printed 7.2837 mm in all 45 tests with different paths and allocator
settings. All 14 findings in scope matched. KiCad can still name a different
second item for the same length finding.

The first and final Night 4 builds gave the same HyperDRC findings on
all 401 boards and all 2,000 seeds from 2027045100 through 2027047099.
KiCad matched 1,977 seeds on the first run and 21 more on a repeat run.
Two differences also occurred on Night 3. Seed 2027045308 gave one extra
`track_dangling` warning on a pair of arcs and a via. Seed 2027046725 gave
one extra `padstack` warning for the solder paste margin of a custom pad.

## Routing on 2026-12-31

We compared Car 4b with `72b5ff0a` on Ubuntu 26.04 x86-64. We used
GCC 13.4.0, glibc 2.43 and Callgrind 3.26.0 for both Release builds.
We disabled tests and outline fonts for these counts. Each run used one
checker thread, `--all-track-errors` and `--creepage-kicad`. All input
hashes matched the budget. We kept the budget and its 2% limit.

| Board | Main (`72b5ff0a`) | Car 4b | Change | Change from budget |
|---|---:|---:|---:|---:|
| video | 587,424,012 | 586,390,846 | −0.176% | −19.633% |
| vme-wren | 6,259,793,926 | 6,230,521,718 | −0.468% | −5.115% |
| jetson-agx-thor-baseboard | 5,974,415,613 | 5,972,592,152 | −0.031% | −1.824% |

KiCad 10.0.9 and HyperDRC matched 7,218 findings on 370 fixtures and
1,507 on 13 demos. We checked 16 schematics. We found no missed findings,
extra findings or severity differences in scope. KiCad stopped before
we could compare 233 more findings. The report check matched 7,309
entries. The cluster check matched 1,601 copper clusters on split nets.

The two builds gave the same 383 reports with the default options.
Of these, 333 were complete. The `from_to` fixture now reports an
uncertain path. The new `from_to_cap` fixture keeps the finding on
the independent route. On `vme-wren`, all 34 printed lengths matched
verified paths. The paths for A3, A7 and BA1 differed from graph order.
The demo also had 28 gap findings and six uncoupled length findings.
The length probe matched all 35 printed lengths in reverse order.
It checked both mixed paths on A13. It checked all three DM1 paths
at the demo limits, the exact length and offsets of 1 nm on each side.
See [path selection](#path-selection-on-vme-wren) for the DM1 limit.

The live comparison adds temporary exclusions to check edge markers.
With `--kicad-reports`, the comparison lacks the list of exclusions
that it added. Replay gave 78 severity differences on 18 fixtures on
both builds and on the parent. We ran those fixtures again with KiCad.
All three runs matched 437 findings with no differences.

On the 37 open hardware boards and five KiCad QA boards, both versions
of HyperDRC gave the same reports after we removed the run fields.
The same 13 open hardware boards had incomplete checks. KiCad 10.0.9
matched 4,911 open hardware findings and 11 QA findings on Car 4b.
On `ulx3s`, one more finding matched on the parent run. One fewer
exceeded KiCad's limits. Neither run had a missed finding, an extra
finding or a severity difference in scope.

With `--fontconfig`, all 13 demos and 42 corpus boards kept the same
routing findings, path warnings and counts of unchecked routes.
All 1,140 reports from `tools/platform_reports.py` agreed with one and
eight threads after we removed the run fields.

## KiCad 11 reader on Ubuntu (item 87), 2026-12-31

Callgrind 3.26.0 counted one run of each Release build on Ubuntu 26.04
x86-64 with GCC 13.4.0, glibc 2.43 and outline fonts off. The checker used
one thread, `--all-track-errors` and `--creepage-kicad`. The reader could
use all four processors. All three input hashes matched the budget, which
used GCC 13.3.0, glibc 2.39 and Callgrind 3.22.0.

| Demo | Main (`72b5ff0a`) | Item 87 | Change from main | Change from budget |
|---|---:|---:|---:|---:|
| `video` | 587,407,262 | 587,338,406 | −0.012% | −19.503% |
| `vme-wren` | 6,259,763,136 | 6,264,163,466 | +0.070% | −4.603% |
| `jetson-agx-thor-baseboard` | 5,974,236,056 | 5,978,052,068 | +0.064% | −1.735% |

The reader checks the board text once before searching individual items
for custom properties. The fast segment reader still handles ordinary
tracks. It leaves extra fields to the full parser.

KiCad 10.0.9 and HyperDRC matched 8,724 findings on 370 fixtures and 13
demos, including 16 schematic comparisons. There were no misses, extras
or severity differences in scope. KiCad's limits prevented comparison of
233 further findings. The cluster check covered 1,601 copper clusters
on split nets. The report check found no differences in 7,309 entries
on the final run. It compared one more entry on an earlier run because
KiCad named a different witness for `track_on_post_machined_layer` on
`backdrill`. Both runs matched the same findings.

With outline fonts enabled and `--fontconfig`, KiCad 10.0.9 and HyperDRC
matched 105 findings on ten text fixtures and the Tiny Tapeout demo. The
rotated text boxes gave two height warnings and two disallow errors in
both builds.

The 37 open-hardware boards and five KiCad QA boards gave the same comparison
counts and completeness on both revisions. The check was complete on 24
open-hardware boards and all five QA boards. The old-format comparison
found no differences on 63 boards.

All 200 fixed and 167 saved geometry seeds ran. KiCad varied on fixed seeds
11 and 89 and saved seed 104061006. In each case one of KiCad's own runs
matched HyperDRC. The other 364 seeds matched on the first run. All 200 rule
seeds matched, with 100 rules accepted and 100 rejected.

## KiCad 11 reader on macOS (item 87), 2026-12-27

On macOS, we compared Release builds of `8cc2bb4b` and the item 87 changes
on KiCad 10.0.9's `video` demo. We used one thread, the project settings,
`--all-track-errors --creepage-kicad --timing` and a JSON report. We ran one
warm-up per build, then 31 pairs. We alternated which build ran first.

Median process CPU time (user plus system) rose from 50.961 to 51.555 ms
(+1.17%). Median elapsed time in the report rose from 218.554 to 230.659 ms
(+5.54%). Other builds and tests shared the machine. These measurements
include scheduling and load effects.

## Copper text, silkscreen and solder mask on 2026-12-31

We ran Callgrind 3.26.0 on `ub-5` (Ubuntu 26.04 x86-64, glibc 2.43).
All three Release builds used GCC 13.4.0 with outline fonts off. Each run
used one checker thread, `--all-track-errors` and `--creepage-kicad`.
The KiCad 10.0.9 input hashes matched the budget. The old counts used
GCC 13.3.0, glibc 2.39 and Callgrind 3.22.0 on Ubuntu 24.04.

| Board | Parent (`72b5ff0a`) | Before optimisation (`9b5c77fc`) | After optimisation | From parent | From before | From old budget |
|---|---:|---:|---:|---:|---:|---:|
| video | 587,297,318 | 612,545,817 | 606,917,748 | +3.341% | −0.919% | −16.820% |
| vme-wren | 6,260,057,516 | 9,700,866,684 | 8,915,611,326 | +42.421% | −8.095% | +35.776% |
| jetson-agx-thor-baseboard | 5,974,299,883 | 6,121,804,396 | 5,984,326,605 | +0.168% | −2.246% | −1.631% |

We used `--skip` to omit five checks from the optimised build. We then
enabled one more check in each run, in the order below. Each change includes
the work that the check first requires. The three silk checks share work.
Small changes include run variation. The negative change on vme-wren
does not show a saving from that check.

| Checks enabled | vme-wren instructions | Change | Jetson instructions | Change |
|---|---:|---:|---:|---:|
| All except the five below | 6,121,401,649 | — | 4,599,510,257 | — |
| Add `solder_mask_bridge` | 6,272,198,145 | +150,796,496 | 4,650,418,355 | +50,908,098 |
| Add `silk_overlap` | 6,321,102,185 | +48,904,040 | 4,728,006,101 | +77,587,746 |
| Add `silk_edge_clearance` | 6,321,362,002 | +259,817 | 4,728,153,709 | +147,608 |
| Add `silk_over_copper` | 6,321,030,774 | −331,228 | 4,728,418,279 | +264,570 |
| Add `copper_sliver` | 8,915,611,326 | +2,594,580,552 | 5,984,326,605 | +1,255,908,326 |

The parent skipped slivers on all 12 layers of vme-wren. Each layer has
copper text. The text adds a box around the strokes. Its presence also
requires a union of all copper on each layer. The labels differ between
layers. In this revision the width check could reuse identical planes.
It joined copper per net with different curve tolerances and local scan lines.

An earlier run of `9b5c77fc` took 9,700,592,292 instructions with slivers
and 6,380,397,865 without them. The difference was 3,320,194,427.
In the new profile of that revision, `callgrind_annotate` attributed
3,816,911,381 instructions to `copper_slivers`. This included
3,707,819,325 in `layer_copper` and 95,475,619 in the tip search.
The width check reused verified planes. Its count fell from 2,050,657,403
on the parent to 1,552,793,536. This shared work explains why the cost of
enabling slivers is smaller than the inclusive count.

The checker now rejects disjoint diagonal spans before it walks a ring.
Clipper2 can exclude 16 split subtrees with one bounds test. The checker
also removes repeated scan heights before it sorts them and reuses circles
when via and pad sizes alternate. On vme-wren the inclusive count for
`layer_scanlines` fell from 179,348,600 to 100,190,325. The count for
`circle_polygon` fell from 201,249,646 to 32,786,670. The full sliver
check fell to 3,090,106,249. These counts overlap.

Jetson already ran the sliver check on the parent. In `9b5c77fc` the silk
and mask checks took 80,287,940 and 52,207,558 instructions. The changes
to the polygon operations cut the sliver count from 1,659,612,157 to
1,564,182,330. Both boards also use fewer conversions for grid searches
and store the width search links with the vertices.

At that time, only vme-wren exceeded the limit. With all four new silk
and mask checks and no slivers it stayed below 6,566,395,545 instructions.
The 12 layer unions took the full run above the 2% limit. That revision
set the budget to the measured 8,915,611,326 instructions. We later
[restored the original budget](#copper-sliver-checks-on-2027-01-01).

KiCad 10.0.9 and HyperDRC matched 11,288 findings on 425 fixtures and
13 demos. There were no missed findings, extras or severity differences
in scope. KiCad's limits prevented comparison of 580 more findings.
HyperDRC reported 387 boards as complete. Jetson still has mask text
with variables and knockout text on the silkscreen. On vme-wren the
path for `fromTo()` can change with the search order.
The report check matched 9,297 entries. The cluster check matched 2,186
clusters on split nets. We checked the 438 boards and 200 generated
boards in both default and KiCad modes. All 1,276 reports agreed at
one and eight threads after removal of the run fields.

## Text and physical clearances on 2026-12-31

On Ubuntu 26.04 x86-64, Callgrind 3.26.0 counted one run per board with
GCC 13.4.0, glibc 2.43 and outline fonts off. Both Release builds used one
checker thread, `--all-track-errors` and `--creepage-kicad`. The input files
matched the budget. The budget used GCC 13.3.0, glibc 2.39 and Callgrind 3.22.0.
All three counts passed the unchanged 2% limit.

| Board | Main (`7eece9db`) | With items 11, 56, 61 and 69 to 71 | Change | Change from budget |
|---|---:|---:|---:|---:|
| video | 598,707,390 | 587,396,937 | −1.889% | −19.495% |
| vme-wren | 6,384,651,280 | 6,259,804,492 | −1.955% | −4.669% |
| jetson-agx-thor-baseboard | 6,046,279,046 | 5,974,107,180 | −1.194% | −1.799% |

On Jetson, `c522061d` took 6,103,905,837 instructions. Four searches for
text markers accounted for most of the increase over `7eece9db`. Scanning
once per marker character saved 17.4 million instructions in `memchr`.
Decoding UUIDs a byte at a time saved 39.4 million in the parser and
`isxdigit`. Reading fills took 69.9 million fewer instructions. On
little-endian machines the reader checks and combines eight digits together
for coordinates such as `12.345678` and `123.456789`. Signs, exponents and
other precisions still use the scalar reader.

KiCad 10.0.9 and HyperDRC matched 8,720 findings on 369 fixtures and 13 demos,
including 16 schematic comparisons. There were no missed findings, extra
findings or severity differences in scope. KiCad's limits prevented comparison
of 233 more findings. The report check matched 7,307 entries and the cluster
check matched 1,601 copper clusters on split nets. All 1,138 reports agreed
at one and eight threads after removal of the run fields.

All 307 previously complete reports stayed complete on the 340 public boards
from `7eece9db`. The default build reported 334 of the 382 boards as complete.
On the separate public corpus, all 37 open hardware and five KiCad QA boards
matched in scope (4,911 and 11 findings). The same 13 open hardware boards
were incomplete on both revisions. The keyboard now matches 512 findings.
The comparison counts a via near both Margin and Edge.Cuts once per search.
The 63 KiCad 6 to 9 demos had no differences from their upgraded copies
with their own rules or the strict rules.
With `--fontconfig`, the optional build matched KiCad on 61 findings across
nine text and glyph fixtures and 40 on `tinytapeout-demo`. Fontconfig selected
DejaVu Sans Mono Bold for the missing FreeMono font.

## Copper graphics, zone outlines and necks on 2026-12-31

On Ubuntu 26.04 x86-64, Callgrind 3.26.0 counted instructions for one
Release run per board and build. Both builds used GCC 13.4.0, one checker
thread, `--all-track-errors` and `--creepage-kicad`. The budgets did not change.

| Board | Before the fixes (`dabcf628`) | With the fixes | Change | Change from budget |
|---|---:|---:|---:|---:|
| video | 597,641,266 | 598,822,530 | +0.198% | −17.93% |
| vme-wren | 6,383,100,031 | 6,384,179,451 | +0.017% | −2.77% |
| jetson-agx-thor-baseboard | 6,047,375,945 | 6,046,077,421 | −0.021% | −0.62% |

KiCad 10.0.9 and HyperDRC matched 8,367 findings on 327 fixtures and 13 demos,
including 15 schematic checks. There were no missed findings, extra findings
or severity differences. KiCad's limits prevented comparison of 233 more
findings. The report check matched 6,983 entries in this run. The cluster
check matched 1,554 copper clusters on split nets.
The 1,054 reports at one and eight threads agreed after removal of the run fields.

## Open-hardware corpus, 2026-12-30

On Ubuntu 26.04 x86-64 with KiCad 10.0.9, all 37 boards had zero missed
findings, extras and severity differences in the compared scope. HyperDRC
reported complete checks on 24 boards and incomplete checks on 13.

- On `sensor-watch`, KiCad excludes the copper clearance between a pad and
  a footprint polygon. The hole clearance stays active.
- On `ulx3s`, KiCad reached both 499 clearances and 199 hole clearances.
  It skipped its copper graphic pass. HyperDRC reported four pad-to-graphic
  shorts beyond those limits. Both checkers reported the two track-to-graphic
  shorts.
- On `zynq-som`, the nearest point on a fill edge rounds to a vertex of the
  adjacent fill. The two fills connect.

Callgrind 3.26.0 counted the following instructions with GCC 15.2.0 Release
builds on the same machine. The new build includes the footprint keyword
fix. The budget uses a different toolchain. We did not compare elapsed
times because other jobs shared the machine.

| Demo | Base `5f07aab4` | New build | Change |
|---|---:|---:|---:|
| video | 638,272,585 | 637,024,791 | −0.20% |
| vme-wren | 6,095,483,854 | 6,080,945,810 | −0.24% |
| jetson-agx-thor-baseboard | 5,166,320,916 | 5,158,357,129 | −0.15% |

## Group I, items 26 and 27, net-zero ties on 2026-12-30

Callgrind 3.26.0 counted one Release run per board with one checker thread
on Ubuntu 26.04 x86-64 and GCC 15.2.0. Each count changed by less than
0.002%. The budget stayed the same.

| Board | Instructions at `201bcb6a` | With the net-tie fixes | Change | Change from budget |
|---|---:|---:|---:|---:|
| video | 638,564,260 | 638,575,647 | +0.0018% | -12.48% |
| vme-wren | 6,097,028,560 | 6,097,052,773 | +0.0004% | -7.15% |
| jetson-agx-thor-baseboard | 5,167,438,610 | 5,167,434,231 | -0.0001% | -15.06% |

KiCad 10.0.9 and HyperDRC matched 7,617 findings on 13 demos and
261 fixtures, including 15 schematic checks. There were no missed or
extra findings and no severity differences. KiCad's limits prevented
comparison of 233 more findings. The report check matched 6,286 entries.
The cluster check matched 1,493 copper clusters on split nets.

## Group I, items 26 and 27, seven further fixes on 2026-12-30

The same Ubuntu 26.04 x86-64 host used GCC 15.2.0 and Callgrind 3.26.0
for one Release run per board with one thread. The instruction counts
increased by less than 0.05% on each board. The budget did not change.

| Board | Instructions at `478fa778` | With the seven fixes | Change | Change from budget |
|---|---:|---:|---:|---:|
| video | 638,272,583 | 638,570,834 | +0.047% | -12.48% |
| vme-wren | 6,095,072,165 | 6,097,044,388 | +0.032% | -7.15% |
| jetson-agx-thor-baseboard | 5,165,886,769 | 5,167,434,159 | +0.030% | -15.06% |

KiCad 10.0.9 and HyperDRC matched 7,610 findings on 13 demos and
260 fixtures, including 15 schematic checks. There were no missed
findings, extra findings or differences in severity. KiCad's limits
prevented comparison of 233 more findings. The final run matched
6,281 report entries and 1,490 copper clusters on split nets.

## Group I, items 26 and 27 on 2026-12-30

We used Callgrind 3.26.0 on Ubuntu 26.04 x86-64. We built both revisions
with GCC 15.2.0 in Release mode. Each count is for one run with one thread
on the KiCad 10.0.9 demo files. The change was less than 0.01% on each board.

| Board | Instructions at `6bf05a31` | With the three fixes | Change from budget |
|---|---:|---:|---:|
| video | 638,275,332 | 638,272,583 | -12.52% |
| vme-wren | 6,095,565,647 | 6,095,072,165 | -7.18% |
| jetson-agx-thor-baseboard | 5,166,352,576 | 5,165,886,769 | -15.08% |

The budget uses GCC 13.3.0, Valgrind 3.22.0 and glibc 2.39.
The local system uses glibc 2.43. We kept the budget unchanged.

KiCad 10.0.9 and HyperDRC matched 7,601 findings on 13 demos and
258 fixtures. There were no missed findings, extra findings or differences
in severity. KiCad's limits prevented comparison of 233 more findings.
The report check matched 6,271 findings. The cluster check matched 1,490
copper clusters on split nets.

## Batch 5 with legacy board arcs and nested boards on 2026-12-30

On Ubuntu 26.04 x86-64, HyperDRC and KiCad 10.0.9 matched 7,879 findings
on 291 fixtures and 13 demo boards. There were no missed findings, extra
findings or severity differences. Another 233 findings exceeded KiCad's
report limits. The report comparison checked 6,511 findings. The reports
at one and eight threads matched in all 982 comparisons.

Callgrind 3.26.0 counted instructions in one run per board and build
with GCC 15.2.0 in Release mode. Each run used one checker thread,
`--all-track-errors` and `--creepage-kicad`. The budgets did not change.

| Board | Base `35abc87a` | Combined build | Change |
|---|---:|---:|---:|
| video | 638,322,422 | 638,458,839 | +0.021% |
| vme-wren | 6,096,235,480 | 6,095,590,866 | -0.011% |
| jetson-agx-thor-baseboard | 5,165,183,672 | 5,163,741,724 | -0.028% |

## Arc and polygon limits on Batch 5 (items 26 and 27)

On 2026-12-27, we compared the port with `d1b274fe` on macOS arm64.
We used Release builds and ran each board three times per build. We changed
the order of the builds after each pair. The table gives median CPU time in
ms (user and system time) with `--threads 1 --all-track-errors --creepage-kicad`.
Other builds ran at the same time. On each board, the ranges of the two
sets of times overlap.

| Board | Batch 5 | With the port | Change |
|---|---:|---:|---:|
| video | 58.271 | 59.432 | +1.99% |
| vme-wren | 491.165 | 491.350 | +0.04% |
| jetson-agx-thor-baseboard | 380.859 | 393.022 | +3.19% |

The two new boards matched all 12 findings with KiCad 10.0.9 on macOS
and Ubuntu. The comparison with saved KiCad reports for 13 demo boards
matched 1,129 findings. Another 211 were above KiCad's reporting limit.
The saved reports had no netlists. This comparison did not check schematic
parity.

## Batch 5 groove regressions on 2026-12-28

On Ubuntu 26.04 x86-64 with GCC 15.2, we alternated 12 Release runs with
`f1065f1` on the same busy host. With one checker thread, median user CPU
time for the nine `creep_groove*` boards together in KiCad groove mode went
from 20.47 to 20.27 ms. On a circular board of radius 1 mm with two tracks
on opposite faces and a 30 µm groove width, retaining the exact rim reduced
it from 467.64 to 34.35 ms. The corrected distance is 0.437950 mm, below
the 0.437953 mm minimum.

The three physical overrides on `creep_slot` and `creep_notch` already
ran on `f1065f1`. Removing them for a control run raised the number of
uncovered source lines from 3,464 to 3,482 (11 in the CLI and 7 in physical
creepage). With the fixes and `creep_groove_crossings` the count was 3,490.
Adding `creep_groove_vee` exercised 46 more lines and left 3,444 of 26,987
uncovered on 262 boards. The GCC 13.3 baseline of 1,930 applied to that branch.

## Physical creepage on panels and unplated pads, 2026-12-30

We compared the first build for items 126 and 127 (`617a53f`) with `5f07aab` on
macOS arm64. Each of 12 runs used one thread on the 55 existing fixtures
with a creepage rule. We alternated the order of the two builds. The median
of the total time for the physical creepage stage increased from 327.25 ms
to 327.46 ms (0.06%). Other jobs ran on the Mac during the test. The
difference was smaller than the variation between runs.

On `creep_floating_npth`, the path between opposite faces increased from
0.5 mm to 2.1 mm. The 1.6 mm hole wall accounts for the difference.
On `creep_nested_panel`, both models found the 4 mm path that the base
build missed. KiCad 10.0.9 also reported 4 mm.

We compared the macOS build with reports from Ubuntu x86-64 KiCad
10.0.9 on 13 demos and 259 fixtures. All 7,597 findings in scope matched,
with no misses, extras or severity differences. KiCad's limits left 233
more findings outside the comparison. With macOS KiCad, both builds had
two misses and 17 extra findings on `vme-wren` and five `zone_query`
fixtures. The KiCad-model reports from both builds were identical on
all 311 existing boards after removal of the run time and thread count.

After review, we limited each cutout to its direct parent. In 12 runs on
all 57 fixtures with a creepage rule, the median total time for physical
creepage changed from 326.36 ms to 325.67 ms (0.21% less). Both Release
builds used one thread. Both models gave the same reports as `617a53f` on
313 boards at one and eight threads, after removal of the run time and
thread count. The new unit test covers a 50 nm gap that these boards lack.

## Batch 4 review fixes, 2026-12-29

The Release build with the review fixes on `c352493` matched 7,511 findings
from KiCad 10.0.9 on 13 demos and 244 fixtures in Linux x86-64 Docker.
There were no missed, extra or severity differences. KiCad's limits left
233 further findings beyond comparison. HyperDRC confirmed 71 exclusions
and kept ten findings active with unconfirmed exclusions. These include the
new assertion and pad definition cases. The run checked 15 schematics,
1,486 split-net clusters, 6,182 report findings and 14 severity runs.
The run did not measure a speed change against the base commit.

## Batch 4 after PR #58, 2026-12-29

We tested `10f45f9` on top of `e53e08c` with GCC 13.3.0 in Release mode on
Ubuntu 24.04 x86-64 in Docker on Apple silicon. KiCad 10.0.9 and HyperDRC
matched 7,502 findings on 13 demos and 240 fixtures, including 15 schematic
comparisons. There were no missed findings, extras or severity differences.
KiCad's limits left 233 findings out of the comparison. HyperDRC kept eight
findings active because it could not confirm their exclusion positions.
The report check matched 6,175 findings, all 14 severity runs agreed, and
the connectivity check matched 1,488 copper clusters on split nets.

All 200 fixed seeds and 126 regression seeds ran. KiCad matched HyperDRC
on a repeat run for two fixed seeds and five regression seeds. The rest
matched on the first run, including the four regressions from PR #58.
Other jobs shared the machine, so we did not compare elapsed times.

## Project exclusions on 2026-12-29

KiCad 10.0.9 on Linux x86-64 and HyperDRC matched 6,506 findings on
225 fixtures and 13 demos, with zero missed, extra or severity differences.
Another 233 findings were beyond KiCad's limits. The report comparison
checked 5,332 descriptions and item positions with zero differences.
The split-net comparison checked 1,321 clusters.

HyperDRC confirmed 106 exclusions across 27 types. The comparison counts
105 in its exclusion column and handles the missing connection separately.
Seven findings stayed active with an unconfirmed exclusion. KiCad on this
host excluded six of them. They include two rotation ties on
`straight_graphics`, one creepage tie and three zone query order cases.
KiCad also kept the seventh finding active on `zone_query_marker`.
The three new fixtures confirmed 35 exclusions. Moving the stored markers
by 1 nm in X left all findings active in both checkers.

Callgrind counted instructions with one checker thread on Linux x86-64
using GCC 15.2.0 Release builds. The budgets are unchanged.

| Board | Base `e53e08c` | With the markers | Change |
|---|---:|---:|---:|
| video | 625,167,536 | 625,184,231 | +0.003% |
| vme-wren | 6,192,202,435 | 6,189,215,007 | −0.048% |
| jetson-agx-thor-baseboard | 5,176,290,587 | 5,175,673,436 | −0.012% |

## Public board comparison on 2026-12-28

At `e53e08c`, [the KiCad 10.0.9 job](https://github.com/lfarrand/hyperdrc/actions/runs/52282440586/job/161685784029)
matched 6,466 findings across 222 fixtures and 13 demos. There were no
missed or extra findings or severity differences. KiCad's limits left 233
more findings unconfirmed. The job checked 1,319 copper clusters on split
nets. All 200 fixed seeds agreed. Of 111 saved seeds, 109 agreed on the
first comparison. KiCad gave different missing connections on two seeds
(`104026356` and `104064375`). In both cases one of its reports agreed.

We repeated the comparison on Ubuntu 26.04.1 with native KiCad 10.0.9 on
2026-12-28 and 29. Release builds with tests enabled and disabled matched
the same 5,354 findings on fixtures and 1,112 on demos. KiCad's Python
module confirmed all 1,319 clusters. Each type below had zero missed or
extra findings and zero severity differences.

| Item | Finding type | Fixtures | Demos | Matched |
|---|---|---:|---:|---:|
| 7 | `track_dangling` | 1,387 | 2 | 1,389 |
| 7 | `via_dangling` | 570 | 98 | 668 |
| 8 | `unconnected_items` | 1,139 | 1 | 1,140 |
| 9 | `isolated_copper` | 135 | 1 | 136 |
| 9 | `starved_thermal` | 12 | 2 | 14 |
| 13 | `courtyards_overlap` | 22 | 46 | 68 |
| 13 | `pth_inside_courtyard` | 6 | 2 | 8 |
| 13 | `npth_inside_courtyard` | 1 | 2 | 3 |
| 13 | `malformed_courtyard` | 15 | 0 | 15 |
| 13 | `missing_courtyard` | 2 | 0 | 2 |
| 84 | `track_on_post_machined_layer` | 48 | 0 | 48 |
| 85 | `track_not_centered_on_via` | 25 | 0 | 25 |

On `kicad_limits`, KiCad stopped at 199 dangling vias. The other 11 are
in the count beyond the limit. On `via_centre`, both tools flagged the
same 12 tracks and named different vias for one of them.

The `courtyards` fixture checks the `courtyard_clearance` constraint.
At a 0.500 mm minimum, both tools reported 0.410 mm on the front under
the `near` rule (warning) and 0.210 mm on the back under `back` (error).
The two `thin_courtyards` fixtures exercise the triangulation used by
custom rule conditions.

On `backdrill` the two tools agreed on 15 machined-layer findings and
15 creepage findings. The full report remains incomplete for seven nearby
pairs outside KiCad's bore checks. On `creep_backdrill` both found the two
0.9 mm paths. On `npth_via_clearance` KiCad reports the same two pairs on
five layers each. The fixture pins all ten findings and `bench.py` counts
the two distinct pairs.

The separate report-format check found one difference in 5,293 findings.
On `diff_uncoupled_no_gap`, native KiCad listed two tracks in the opposite
order for one uncoupled length. All 15 findings on that fixture passed the
format check with KiCad 10.0.9 in the Ubuntu 24.04 image.

### Intel Core i7-10710U thread sweep on 2026-12-29

We ran `tools/thread_sweep.py` with `--demos --threads 1,2,4,6,8,12 --repeats 5`
at `e53e08c` on six cores with 12 logical CPUs. The Release build used
GCC 15.2.0 on Ubuntu 26.04.1 with tests disabled and warnings treated
as errors. The table gives median wall times in ms.
The reports agreed across all 30 runs per board after removing run-specific
fields. The one-minute load average went from 1.45 to 1.54. An earlier
sweep on 2026-12-28 ran under load (19.49 to 26.49) and is excluded here.

| Board and stage | 1 thread | 2 | 4 | 6 | 8 | 12 |
|---|---:|---:|---:|---:|---:|---:|
| jetson-agx-thor-baseboard total | 733.511 | 541.519 | 473.885 | 452.834 | 437.753 | 435.270 |
| Jetson `connectivity` | 76.180 | 47.870 | 31.923 | 29.055 | 26.977 | 26.487 |
| Jetson `build_board` | 65.511 | 68.146 | 73.207 | 70.644 | 71.965 | 70.213 |
| vme-wren total | 975.418 | 812.333 | 657.776 | 594.922 | 559.957 | 534.180 |
| vme-wren `connectivity` | 73.037 | 44.601 | 37.660 | 30.902 | 29.175 | 25.180 |
| vme-wren `build_board` | 103.406 | 106.111 | 106.449 | 110.103 | 110.952 | 112.399 |

At eight threads connectivity sped up by 2.82× on Jetson and 2.50× on
vme-wren. Parsing took 24.7% and 25.4% but sped up by 2.35× and 1.99%.
Only `build_board` exceeded 15% without scaling (16.4% and 19.8%).
`Loader::load` walks top-level items on one thread. The parallel work
on fills is timed separately. Item 34 remains open for board construction.

## Creepage on public fixtures

On 2026-12-28 we ran the Release checker from `e53e08c` with GCC 15.2 on
Ubuntu 26.04 x86-64 against KiCad 10.0.9. The comparison used
`--creepage-kicad` and the same 1 µm tolerance for every distance, including
zero. Across all 48 fixtures with a creepage rule, 580 findings matched,
including 109 for creepage. There were no misses, extras or severity differences.

We also ran both models with one and four threads. On every fixture the
creepage findings agreed across thread counts and with `--only creepage`.

| Model | Net pairs | Searches | Creepage findings | Complete reports |
|---|---:|---:|---:|---:|
| KiCad | 217 | 171 | 109 | 47 of 48 |
| Physical | 218 | 284 | 120 | 46 of 48 |

The full report for `backdrill` flags copper near machined holes in both
models. Physical creepage also flags possible paths down bores on that board
and on `creep_backdrill`. Only KiCad's model is compared with KiCad.

## Private creepage checks on 2027-01-01

The [private job on 1d407de](https://github.com/lfarrand/hyperdrc/actions/runs/53146504391/job/164575957683)
completed all four checks. Every custom rule applied. Both rows for the
pinned snapshot agree with the sharded KiCad reference count of zero.

| Snapshot | Model | Rules | Pairs | Searches | Findings | Creepage (s) | Run (s) | Peak (MB) |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| Pinned | KiCad | 33 | 6,668 | 53,000 | 0 | 30.15 | 30.64 | 262 |
| Pinned | Physical | 33 | 43,365 | 323,452 | 0 | 122.33 | 122.82 | 318 |
| Live | KiCad | 31 | 6,673 | 53,060 | 0 | 32.76 | 33.29 | 282 |
| Live | Physical | 31 | 43,365 | 323,452 | 0 | 114.93 | 115.47 | 333 |

These measurements come from GitHub Actions. The raster lower-bound comparison
and the two-core benchmark VM measurements remain open. The target on that VM
is under 5 s.

## Physical creepage at a blocked corner on 2026-12-28

We replayed the 114-byte `fuzz_creepage` input `6525b9a5` on macOS arm64
with Apple Clang 21, Release. A repeated corner lies on two point barriers.
The solver used to probe the same blocked intervals for each crossing to
the other face. It now reuses the ranges visible from each corner and
tests boxes directly on small surfaces.

We alternated five runs of each build. The table gives median process CPU
time (user plus system) in ms. Other builds ran throughout.

| Case | `e53e08c` | With changes |
|---|---:|---:|
| Narrow board unit test, one search and one network | 804 | 58 |
| Full input through the Release fuzz harness, without sanitizers | 2,480 | 165 |

On the 44 existing `tests/kicad/*creep*.kicad_pcb` boards with `--threads 1 --timing`,
median total elapsed time in the physical creepage stage fell from 159.4 to
106.4 ms over five runs. System load made individual timings variable.
The sum of median whole-process instruction counts from five runs per board
with macOS `/usr/bin/time -l` fell 12.0%. Four counts rose, on `creep_round`
(0.50%), `creep_arcs` (0.83%), `creep_rounded_slot` (1.01%) and
`creep_joined_slots` (1.08%). These counts are separate from the CI budgets.
After removing run details, the reports matched between builds on all 44
boards in each model.

The new `creep_wall_visibility` board places two pads on opposite faces with
two staggered slots between them. Both builds measured 7.296074 mm in the
physical model. KiCad checks each face separately and found no creepage
violation. In KiCad's model, the macOS build matched 331 findings on all
45 boards against KiCad 10.0.9 reports from Linux. There were no missed or
extra findings or severity differences. The existing unconfirmed exclusion
on `exclusion_creepage_tie` remained. We did not run the private board.

## Four nightly parity fixes on 2026-12-28

We compared `79650246` with the fixes for four seeds from run 52239740761.
Callgrind counted one checker thread on Ubuntu 24.04 for x86-64 in Docker
on Apple silicon. Both Release builds used GCC 13.3.0. The instruction
budgets stayed unchanged.

| Board | Base instructions | With fixes | Change from base | Change from budget |
|---|---:|---:|---:|---:|
| video | 674,518,914 | 676,163,305 | +0.24% | −7.33% |
| vme-wren | 6,659,052,689 | 6,669,274,946 | +0.15% | +1.57% |
| jetson-agx-thor-baseboard | 5,397,579,352 | 5,402,103,925 | +0.08% | −11.20% |

On macOS the three boards gave identical findings before and after the fixes.
Testing unflashed NPTH pads against via drills added eight shapes and 18 pairs
on vme-wren and 33 shapes and 75 pairs on Jetson. In 15 alternating runs
per build, median check times changed from 20.3 to 20.1 ms on video, 221.1 to
232.8 ms on vme-wren and 144.0 to 151.2 ms on Jetson. Other jobs ran throughout
(one-minute load average 9.05 to 14.78 on 12 logical CPUs), so the timings
cannot isolate the cost of the changes.

## Batch 4 on the Batch 3 branch, 2026-12-28

We ran the Release build of `6280474` with GCC 13.3.0 on Ubuntu 24.04 x86-64
in Docker on Apple silicon. KiCad 10.0.9 and HyperDRC matched 7,496 findings
on 13 demos and 238 fixtures, with zero missed, extra or severity differences.
KiCad's limits prevented comparison of 233 more findings. HyperDRC kept eight
findings active because it could not confirm the position of an exclusion.
The run included 15 schematic comparisons and five shorts in `drawn_net_ties`.
The JSON report check matched 6,170 findings. All 14 severity runs agreed,
and the connectivity check matched 1,486 clusters on split nets.

All 200 fixed seeds and 122 regression seeds ran. Two fixed seeds and six
regression seeds matched a different result from KiCad on a repeat run.
There were no remaining differences. Other jobs shared the machine, so
we did not use the elapsed times to compare speed.

## Combined Batch 2 checks (PRs #35, #47, #31 and #37) on 2026-12-27

We built the combined Release binary (`42269e9e`) on Ubuntu 24.04.5 for x86-64
in Docker on Apple silicon with GCC 13.3.0, glibc 2.39 and `-DHD_WERROR=ON`.
The binary matched 557 findings across the three saved Ubuntu KiCad 10.0.9 demo
reports with zero missed, extra or severity differences. Callgrind 3.22.0
counted instructions once per board with one checker thread. All three counts
passed the unchanged `tools/perf_budget.json` limits, and the self-test
detected an injected +5.02% slowdown on `video`.

| Board | Instructions | Budget | Change from budget | Result |
|---|---:|---:|---:|---|
| video | 664,796,292 | 729,641,082 | −8.89% | ok |
| vme-wren | 6,569,466,931 | 6,566,395,545 | +0.05% | ok |
| jetson-agx-thor-baseboard | 4,391,086,688 | 6,083,579,883 | −27.82% | ok |
## Long net class patterns

We compared the Release build of tree `57420a41` with the same source
and the iterative matcher. We used the same demo inputs on Ubuntu 24.04
for x86-64 in Docker on Apple silicon. Callgrind 3.22.0 counted instructions
once per board with GCC 13.3.0 and glibc 2.39. All three counts passed the
existing budget. These counts do not measure elapsed time.

| Board | Base | With the matcher | Change from base | Change from budget |
|---|---:|---:|---:|---:|
| video | 664,015,863 | 664,060,810 | +0.007% | −8.99% |
| vme-wren | 6,554,193,436 | 6,554,136,591 | −0.001% | −0.19% |
| jetson-agx-thor-baseboard | 4,394,036,373 | 4,394,918,210 | +0.020% | −27.76% |

## Path order on small graphs on 2026-12-27

We checked all 120 node orders on each of 1,024 graphs with two pads and
three tracks. The selected items varied on 490 graphs. Graph order and
reverse order agreed on 36 of these. On another 177 graphs the two orders
found only some of the items that changed.

On a board with two pads and three tracks, KiCad 10.0.9 reported a track
width below the minimum in four of 24 runs on the same file. The other
20 runs gave no track width finding. HyperDRC keeps the result in graph
order and returns 3. The report says that the check is incomplete.

The Release builds of `a6263f79` and `606af3b3` each matched 4,852 findings
on 145 fixtures and 13 demos. KiCad stopped before 233 more findings.
Only the path warning on vme-wren changed after removal of the time and
thread fields. The alternate report still gave one missed length finding.

We alternated six pairs of runs with one thread on a shared macOS arm64
host. Median process CPU time rose from 47.98 to 49.31 ms on video
(+2.79%) and from 412.28 to 413.46 ms on vme-wren (+0.29%). It fell from
287.84 to 287.11 ms on Jetson (−0.25%). Median instruction counts rose by
0.16%, 0.46% and 0.20% respectively. The times include process startup.

## Path conditions and clearances on 2026-12-27

We compared the Release builds of `25f56c00` and `625877e7` on the same
145 fixtures and 13 demos. The reports agreed after we removed the times
and thread count. Each build matched 4,848 findings in the saved KiCad
10.0.9 reports. A further 233 findings exceeded KiCad's limits. The
alternate report for vme-wren still gave one missed length finding.

On 28 boards with two routes, the Ubuntu package reported nine keepout
findings after physical area queries. HyperDRC reported those nine and
marked the checks incomplete. The macOS package gave none of the nine.
Both packages also reported two physical clearances on one board with
no area query. HyperDRC does not check those distances.

We alternated six pairs of runs with one thread on a shared macOS arm64
host. Median process CPU time fell from 45.60 to 45.23 ms on video
(−0.82%) and from 408.96 to 400.14 ms on vme-wren (−2.16%). It rose from
279.73 to 288.66 ms on Jetson (+3.19%). Median instruction counts changed
by −0.12%, −0.12% and +0.15% respectively. These times include startup.


## Rotation ties on footprint graphics

On 2026-12-27 the macOS arm64 Release build matched 5,596 findings on 180
fixtures and 13 demos with the same zone and path choices as below.
KiCad 10.0.9 capped 233 more findings. All 4,477 descriptions and item
positions in the report comparison agreed. The comparison counted 66
matched exclusions. The native reports confirmed 69 markers, including
one length marker and two thermal markers outside that count.
It kept five named findings active. Two were on `large_arc`, one was a
creepage tie and two were rotation ties on `straight_graphics`.

Linux amd64 and macOS arm64 gave identical native reports on 27 additional
boards with 7,064 findings after removal of the run fields. The guard is
conservative. On 22 boards with many odd radii, it kept 125 more findings
active than the previous build. KiCad accepted their exclusions. Neither
build of HyperDRC with the guard excluded a finding that KiCad kept active.

With GCC 13.3, glibc 2.39 and Valgrind 3.22 on Ubuntu amd64 under emulation,
Callgrind counted 645,383,668 instructions on `video`, 6,389,847,192 on
`vme-wren` and 4,381,865,352 on `jetson-agx-thor-baseboard`. These were
11.55%, 2.69% and 27.97% below the budgets. The previous build with the
same arc checks used 645,379,715, 6,389,847,399 and 4,381,867,715. We
did not change a budget.

## Zone queries and selection

On 2026-12-27 we compared the macOS arm64 Release build with 180 test
boards and 13 public demos. We regenerated KiCad 10.0.9 reports for all
14 test boards with new or changed inputs. The other reports used identical
board, project and rule files.

The five `zone_query_*` boards depend on which check KiCad runs first.
Using the Ubuntu 24.04 reports for those five, all 5,582 findings in scope
matched, including severity. KiCad stopped before we could compare another
233 findings. All 4,463 descriptions and item positions compared by
`check_report.py` agreed. Using the macOS reports for those same boards,
HyperDRC missed one clearance finding and reported 17 extra findings.
Neither comparison changed the scope. Both used the 34-length report for
`vme-wren`. The [35-length reports](#path-selection-on-vme-wren) still
fail the same comparison.

The first two line markers in `straight_graphics` check the rounded
coordinate and a stale coordinate 1 nm away. A third line checks a
rotation tie. In a separate test at 3.38113823989054 degrees, KiCad
10.0.9 rotated a point 2 mm from the origin to an X offset of 117,955 nm
on Ubuntu amd64 and 117,956 nm on macOS arm64. HyperDRC reports
117,955 nm and keeps either marker active with a warning.

Six alternating pairs on the same Mac measured the effect of changing
the rotation. The median total CPU time for the 13 demos rose from
938.80 to 941.02 ms (+0.24%). The median sum of the internal run times
rose from 500.36 to 522.25 ms (+4.37%). The range was 422 to 889 ms.

An earlier comparison used the Release build before the geometry changes (`b470802c`)
with the build after them. We ran all 13 demos with one thread and reversed
the order after each pair. The median total CPU time over six runs rose
from 1,029.39 to 1,031.14 ms (+0.17%). The median sum of the internal run
times rose from 915.87 to 951.91 ms (+3.94%). Other jobs ran on this Mac.
The elapsed times ranged from 483 to 1,431 ms.

## Routing, reports and all 31 checks on macOS

On 2026-12-27 the arm64 Release build matched 4,312 findings on 169 test
boards and 1,062 on 13 demos. There were no missed findings, extras or
severity differences in scope. KiCad 10.0.9 stopped before we could compare
233 further findings. We reused KiCad reports only where the board, project
and rule files were unchanged. All 4,255 descriptions compared by
`check_report.py` matched. HyperDRC confirmed 61 exclusions and left one
tied creepage finding active. In each creepage model the summary accepted
169 complete reports and rejected 13 incomplete reports.

We ran each of the six orders of three Release builds on the 13 demos.
The table gives the median and range of the total process CPU time with
one thread, in milliseconds. Other jobs ran on this Mac during the test.

| Build | Median | Range |
|---|---:|---:|
| Before routing (`00f3df91`) | 867.4 | 846.2 to 894.1 |
| Routing and report descriptions | 932.7 | 901.6 to 993.7 |
| With profile identities and route and thermal markers | 928.9 | 905.7 to 947.7 |

The last build used 7.1% more CPU time than the first. The instruction
budget is measured separately on Linux.

## Annular widths, class assignments and exclusions on macOS

On 2026-12-27 the Release build at `00f3df91` matched 1,429 findings on 128
test boards and 890 on 13 demo boards. KiCad 10.0.9 and HyperDRC had no
missed findings, extra findings or differences in severity. KiCad stopped
before we could compare 222 more findings. The KiCad JSON comparison matched
2,321 descriptions. All 14 severity and exit code comparisons matched.

HyperDRC confirmed 51 exclusions. It kept one creepage error active on
`exclusion_creepage_tie` because two paths have the same length. On
`class_exclusions`, all eight saved markers matched. Moving the graphic and
text markers by 1 nm in the test made those two findings active again.

We repeated the six orders of the three builds on the 13 demos with
`00f3df91` as the third build. Each process used one thread. The table gives
the median and range of the sums in milliseconds.

| Build | CPU median | CPU range | Check median | Check range |
|---|---:|---:|---:|---:|
| `4a97e949` | 748.3 | 725.3 to 783.5 | 407.4 | 362.2 to 630.7 |
| `4a2d3ecb` | 847.1 | 800.6 to 862.3 | 410.7 | 356.3 to 469.3 |
| `00f3df91` | 843.0 | 834.1 to 871.5 | 391.4 | 346.5 to 462.1 |

Median CPU time rose 13.2% from the first build to the second. It fell
0.5% from the second to the third. In the latter comparison the largest
relative increase was on StickHub (11.4 to 12.1 ms, 5.8%). On vme-wren
the median rose from 374.8 to 381.0 ms (1.6%).

## CPU time for the combined checks on macOS

On 2026-12-27 we ran three Release builds with one thread on the same 13 demo
boards. We ran each build once in each of the six possible orders. Each row
gives the median sum for the 13 boards in milliseconds and the range of the
six sums. CPU time is the user and system time of the HyperDRC processes,
including input and output. Check time is the elapsed time from `seconds`
in the reports.

| Build | CPU median | CPU range | Check median | Check range |
|---|---:|---:|---:|---:|
| `4a97e949` | 825.6 | 798.0 to 840.8 | 948.7 | 517.1 to 1,223.4 |
| `4a2d3ecb` | 930.3 | 919.0 to 949.8 | 743.7 | 540.4 to 1,108.6 |
| `88932556` | 941.2 | 907.3 to 960.2 | 676.7 | 615.1 to 877.9 |

The arc, graphics, text and property changes increased median CPU time by
12.7%. On vme-wren it rose from 337.8 to 406.4 ms (20.3%). The next build,
with saved glyphs, reports, classes and rule areas, took 1.2% more CPU time
across the 13 boards. Its range overlaps that of the second build. Other jobs
used the machine. The elapsed times varied too much to show this distinction.

## Reports, rule areas and classes on macOS

On 2026-12-27 the Release build at `2cde4483` matched 1,383 findings on 121 test
boards and 890 on the 13 demo boards with KiCad 10.0.9. There were no missed
findings, extra findings or differences in severity. KiCad stopped before we
could compare 222 more findings. HyperDRC confirmed 42 exclusions and kept one
finding active because it could not confirm the marker. The separate comparison
of KiCad JSON reports matched 2,275 descriptions. All 14 comparisons of severity
options and exit codes matched.

We alternated five runs of each build with one thread on the 13 demo boards.
The median sum of the check times rose from 724 ms at `4a2d3ecb` to 896 ms
at `2cde4483` (23.8%). The largest increase in milliseconds was on
jetson-agx-thor-baseboard, from 224 to 341 ms (52.0%). The largest relative
increase was on tinytapeout-demo, from 10.1 to 20.1 ms (98.5%). Other jobs
used the Mac. The sums ranged from 480 to 1,071 ms and from 651 to 1,108 ms.
These measurements do not establish a repeatable slowdown.

## Combined checks on macOS

On 2026-12-27 the Release build at `f78c33c0` matched 1,204 findings on 111 test
boards and 890 on 13 demo boards. We used KiCad 10.0.9 reports for the same boards,
projects and rule files. There were no missed findings, extra findings or differences
in severity. KiCad stopped before we could compare 222 more findings.

We ran each build five times on the 13 demo boards, with one thread. We changed the
order of the builds on each run. The median sum of the reported check times rose
from 891 ms at `4a97e949` to 1,027 ms at `f78c33c0` (15.3%). The first build
had the stdin and corpus checks. The second also had the latest arc search, copper
graphics, text and property checks. Other jobs used the machine. The totals ranged
from 729 to 1,259 ms and from 468 to 1,440 ms respectively. An idle machine is
necessary to tell how much of the change is repeatable.

## Zone queries and keepouts on 2026-12-27

We ran the Release build with one checker thread on Ubuntu 24.04 for x86-64
in Docker on an Apple silicon Mac. KiCad 10.0.9 matched 3,626 findings on
139 fixtures and 1,062 on the 13 demos. There were no missed or extra
findings or severity differences. KiCad stopped at its limits before we
could compare 233 more findings. The five new boards contributed 44 matches.
See [the architecture notes](ARCHITECTURE.md) for the difference between
the Ubuntu and macOS packages.

Callgrind 3.22.0 counted instructions once per board with GCC 13.3.0 and
glibc 2.39. The base and the build with the keepout correction used the same
demo inputs. All counts passed the existing gate. These small differences
between builds do not establish a change in elapsed time.

| Board | Base `5c76b401` | With the correction | Change from base | Change from budget |
|---|---:|---:|---:|---:|
| video | 645,528,932 | 642,589,798 | −0.46% | −11.93% |
| vme-wren | 6,435,186,897 | 6,413,853,660 | −0.33% | −2.32% |
| jetson-agx-thor-baseboard | 4,281,668,003 | 4,273,629,665 | −0.19% | −29.75% |

## Group L with net-class patterns

The matcher checks the initial text that both the wildcard and regular
expression require. It skips that check for alternatives and non-ASCII
patterns. This matters on `vme-wren`, which has 72 net-class patterns.

The x86-64 Linux test used the same boards and tools as the via padstack
test below. Before the prefix check, tree `670e3a2b` exceeded the instruction
budget on `vme-wren` by 3.50%. Net-class lookup used 105.8 million more
instructions than on `914315ee`. The whole run used 104.7 million more.
The prefix check saved 358.6 million instructions on this board.

| Board | Before (`670e3a2b`) | With prefix check (`8ccb796b`) | Change from budget |
|---|---:|---:|---:|
| video | 692,919,430 | 692,948,252 | −5.03% |
| vme-wren | 6,796,241,875 | 6,437,611,548 | −1.96% |
| jetson-agx-thor-baseboard | 4,619,833,425 | 4,619,846,162 | −24.06% |

All three boards passed the 2% gate. The self-test detected the deliberate
5.01% increase on video. With netlists, the same three boards matched
698 KiCad findings before and after the change.

On macOS the Release build from tree `97a21059` matched 5,035 findings on
165 fixtures and 1,301 on 13 demos with KiCad 10.0.9. We used saved reports
for unchanged boards and 15 netlists. There were no missed or extra
findings or severity differences. KiCad's limits prevented comparison
of 233 more findings. Both summary checks counted 163 complete and
15 incomplete reports. All 17 original nightly boards were complete
and matched 1,917 findings. Three needed a KiCad rerun.

We repeated the five-demo test below for ten alternating pairs. Median
process CPU time rose from 150.86 ms on `0f51f0b6` to 175.00 ms on
`97a21059` (+16.0%). The median change within a pair was +24.47 ms.
The largest change in elapsed time was for connectivity. Its median
rose from 7.81 to 24.58 ms. Other jobs ran on the same host.

## Group L with copper graphics and via padstacks

On 2026-12-27 the Release build from tree `914315ee` matched 4,977 findings on
160 fixtures and 1,301 on 13 demos. We used KiCad 10.0.9, with saved reports
for unchanged boards and 15 netlists for schematic parity. There were
no missed or extra findings or severity differences. KiCad's limits
prevented comparison of 233 more findings. The two summary checks agreed
on 158 complete and 15 incomplete reports.

HyperDRC checked all 101 custom rules on the 17 original nightly boards.
All reports were complete and 1,917 findings matched. On three boards,
copper of different nets touched in a group with no pad. We kept each
HyperDRC report fixed and ran KiCad again to get a matching report.
All 116 pinned seeds matched. Of these, 11 needed a KiCad rerun.

In a separate test without a netlist, two of three KiCad reports for
`vme-wren` had one more length finding on `/DDR4-PS.DM1`. KiCad measured
32.0021 mm against a 32 mm limit. HyperDRC missed that finding. The
nine probe paths and 34 fixed demo paths matched at the limit and 1 nm
on either side.

### Process CPU time on macOS

We repeated the five-demo test in the section on routing, courtyards
and machining. We alternated the order for ten pairs of runs. Median
process CPU time rose from 162.59 ms at `0f51f0b6` to 192.17 ms
with routing, courtyards, machining, graphics and via padstacks
(+18.2%). The median change within a pair was +26.04 ms.

Across the five boards, median elapsed time for connectivity rose
from 8.97 to 27.42 ms. This stage includes the links
between copper items and the checks for missing connections.
Other jobs ran on the same host.

### Linux instruction counts

We used one checker thread in an x86-64 Ubuntu 24.04 container with
GCC 13.3.0, Valgrind 3.22.0 and glibc 2.39. Callgrind ran without
netlists. With netlists the same three demos matched 698 findings.

| Board | Instructions | Budget | Change |
|---|---:|---:|---:|
| video | 691,652,190 | 729,641,082 | −5.21% |
| vme-wren | 6,691,516,944 | 6,566,395,545 | +1.91% |
| jetson-agx-thor-baseboard | 4,618,373,476 | 6,083,579,883 | −24.08% |

All three counts passed the 2% gate. The self-test detected the
deliberate +5.02% increase on video.

## Copper graphics, route checks, courtyards and machining

We compared the combined Release build at `ec3cce92` with each parent on
macOS (Apple M5 Max). We ran each build ten times with one thread,
`--creepage-kicad` and `--all-track-errors`. We reversed the order after
each pair. The table gives median process CPU time in ms, including file
input and output. Other jobs ran on the host during these two tests.

| Board | Parent | Added checks | Parent CPU | Combined CPU | Change |
|---|---|---|---:|---:|---:|
| vme-wren | `4353103f` | Courtyards and machining | 412.34 | 419.06 | +1.6% |
| jetson-agx-thor-baseboard | `4353103f` | Courtyards and machining | 295.45 | 302.78 | +2.5% |
| vme-wren | `b4d07cde` | Copper graphics | 345.55 | 408.95 | +18.3% |
| jetson-agx-thor-baseboard | `b4d07cde` | Copper graphics | 256.66 | 284.77 | +11.0% |

## Group L with routing, courtyards and machining

On 2026-12-27 the combined Release build matched 3,975 findings on 141 fixtures
and 1,223 on 13 demos. There were no missed or extra findings or differences
in severity. KiCad's limits prevented comparison of 233 more findings.
We used saved KiCad 10.0.9 reports for unchanged inputs. We ran KiCad again
on `from_to` after adding two assertions.

Six fixtures reported incomplete checks. KiCad rejects the rules in
`group_number`, `group_property`, `rule_stack` and `from_to_missing`.
The `assertions` board has unfilled zones. On `backdrill`, seven pairs
are too close to a bore where KiCad does not check all the remaining copper.
The `vme-wren` demo has copper graphics and text that can affect
differential pair gaps and uncoupled lengths.

All 17 original nightly boards had complete reports. All 101 custom rules
applied. The comparison matched 1,871 findings. For three boards with
touching copper of different nets, we kept the HyperDRC report and reran
only KiCad until one of its reports matched in full.

### Process CPU time on macOS

We compared the Release build at `0f51f0b6` with the combined checker at
`ca094d15`. The checker source stayed the same at `a23f89d9`. We used video,
CM5_MINIMA_3, RoyalBlue54L-Feather, One-Air-Max and tinytapeout-demo.
Each run checked the same five boards and netlists with one thread,
`--all-track-errors`, `--creepage-kicad` and `--timing`. We summed user
and system CPU time for the five processes and reversed the build order
after each pair. Other jobs ran on the host.

The second build adds routing, courtyard and machining checks. The
increase varied between the two series.

| Pairs | Before (median ms) | Combined (median ms) | Change |
|---:|---:|---:|---:|
| 5 | 166.0 | 185.9 | +12.0% |
| 10 | 165.7 | 193.6 | +16.8% |

To locate the increase, we ran nine more sets. We rotated the order of
the two builds and a copy of the combined checker with process CPU timers
around individual checks. Median times were 166.2, 191.5 and 190.2 ms,
respectively. The median difference within a pair was 25.9 ms. The timed
copy gave the same exit codes and report data as the combined checker
on all 45 board runs, apart from the run fields.

The new connectivity work took 17.7 ms across the five boards. The
largest part was finding which items and fill islands touch (12.9 ms).
The checker needs those links to find missing connections, isolated
copper and starved thermals. Courtyard checks took 4.5 ms, differential
pair checks 2.1 ms and dangling track and via checks 1.5 ms. These are
medians from the timed copy.

### Linux instruction counts

We ran `tools/bench_history.py` on `a23f89d9` in an x86-64 Ubuntu 24.04
container on the Mac. GCC 13.3.0, Valgrind 3.22.0, glibc 2.39 and the
three sets of KiCad 10.0.9 input files matched the budget. Callgrind
ran one board at a time with one checker thread and no netlist.

| Board | Instructions | Budget | Change |
|---|---:|---:|---:|
| video | 643,473,190 | 729,641,082 | −11.81% |
| vme-wren | 5,458,806,616 | 6,566,395,545 | −16.87% |
| jetson-agx-thor-baseboard | 4,201,588,733 | 6,083,579,883 | −30.94% |

All three counts passed the 2% gate. The self-test detected the deliberate
5.02% increase on video. The Linux comparison with the saved KiCad reports
and netlists matched 688 findings with no misses, extras or severity changes.
## KiCad 10.0.9 comparison for items 13, 84 and 85

On 2026-12-27 we added the large arc searches and the `bore_routes` board.
The Release build matched 3,138 findings on 123 fixtures and 1,034 on 13
demos. There were no missed or extra findings or differences in severity.
KiCad's limits prevented comparison of 233 more findings.

We measured median process CPU time in ms on macOS with one thread. We
reversed the build order after each run. Other jobs ran on the same host.
The last column skips bore checks on intact layers and skips the search
for holes and crossings in a single rectangular courtyard.

| Board | Runs per build | Before item 84 (`45733b71`) | Combined checks (`608690d9`) | With these changes |
|---|---:|---:|---:|---:|
| vme-wren | 10 | 375.3 | 380.2 | 377.6 |
| jetson-agx-thor-baseboard | 10 | 277.5 | 288.7 | 289.0 |
| vme-wren with stage timers | 12 | 364.9 | 371.7 | 365.4 |
| jetson-agx-thor-baseboard with stage timers | 12 | 273.7 | 281.7 | 283.4 |

In the first series the changes reduced the increase on vme-wren from
1.3% to 0.6%. On Jetson the increase went from 4.0% to 4.2%. Neither
series showed a reduction on Jetson.

### Earlier comparison without the large arc search changes

On 2026-12-27, the Release build with courtyard and machining checks matched
3,093 findings on 121 fixtures and 1,034 on the 13 demos. We used saved
KiCad 10.0.9 reports. There were no missed or extra findings or severity
differences. The reporting limits prevented comparison of 233 more findings.

We ran each build four times on macOS with two threads and reversed the order
after each pair. Median process CPU time on vme-wren increased from 382.7 ms
at `76f94a7` to 392.1 ms (+2.4%). On jetson-agx-thor-baseboard it increased
from 302.3 ms to 315.8 ms (+4.5%). Other jobs ran on the same host.

## KiCad 10.0.9 comparison for items 64 and 72 to 78

On 2026-12-27, the Release build with these checks matched 2,664 findings on
116 fixtures and 984 on the 13 demos. We used saved KiCad 10.0.9 reports.
There were no missed or extra findings or severity differences. KiCad stopped
before we could compare 233 more findings.

We ran each build four times on macOS, with two threads. We reversed the order
after each pair of runs. Median process CPU time on vme-wren increased from
366.2 ms at `868b3c0` to 392.7 ms (+7.2%). On jetson-agx-thor-baseboard it
increased from 311.0 ms to 315.3 ms (+1.4%). Other jobs ran on the same host.

### Path selection on vme-wren

KiCad 10.0.9 can give 34 or 35 length findings on the same board. On
2026-12-27 we compared the Release build with one new report and three
saved reports on macOS. The board, project and rule files were identical.
The new report and one saved report had 34 length findings. All 171 findings
in scope matched. The other two reports had 35 length findings. Each failed
the strict comparison with one missed finding on `/DDR4-PS.DM1`. Neither
had an extra finding or a difference in severity.

The rule `length_DDR_Byte1` uses `fromTo()` and permits 31 to 32 mm. HyperDRC
selects a path of 31.904442 mm. KiCad reported 32.0021 mm in the two failures.
Two different paths give this value at the precision in the report.

The [length test](../tests/length/check.py) selects the same items for both
programs in a temporary copy of the net. They agreed on all three paths
(31.904442, 32.002112 and 32.002059 mm) at the demo limits, at the exact
length and at limits 1 nm above and below it. These 12 checks test the
measurements. The comparison on the original board still tests path selection
and fails on any missed finding.

On 2026-12-27 a reduced copy of the net with a closed board outline and a
0.1 mm minimum drill gave the length finding in three of 12 KiCad runs.
The other nine had no findings. HyperDRC now marks the check incomplete
and returns 3 on that copy. The two search orders select different items.
The report keeps the findings from graph order.

Before and after this change, 139 fixtures and 13 demos matched 4,799
findings from saved KiCad 10.0.9 reports. A further 233 exceeded KiCad's
limits. The alternate report with 35 length findings still gave one miss.
Only the note on vme-wren changed in the 152 reports after we removed
timing and thread fields.

We alternated two Release builds with tests enabled for ten pairs on a
shared macOS arm64 host. Both used one thread. Compared with tree
`1e984ba2`, median process CPU time decreased from 417.83 to 414.59 ms
on vme-wren (−0.78%), from 301.83 to 300.38 ms on Jetson (−0.48%)
and from 47.32 to 46.15 ms on video (−2.47%). The measurements include
process startup. Other jobs ran on the same host.

A further KiCad 10.0.9 run on macOS gave 35 length findings. In 29,
the rule, net and printed length matched graph order. Five lengths differed
on the paths from IC13 to IC5 (A3, A7, A13, BA1 and WEN). KiCad also
reported DM1 at 32.0021 mm. The length probe reproduced all 35 printed
lengths in reverse neighbour order. The strict comparison checks the rule,
net, bound and number of witnesses. It counts the missing DM1 finding
but cannot show the other five differences. HyperDRC now returns 3 on
the original board and keeps the findings in graph order.

On 2026-12-27, KiCad 10.0.9 on Ubuntu x86-64 gave 34 length findings
on the original vme-wren board. All 34 printed lengths matched graph order.
The 254 fixtures and 13 demos gave 7,835 matching findings in scope, with
no misses, extras or differences in severity. A further 233 findings were
beyond KiCad's limits. This run used fresh reports and netlists from the
same KiCad installation. It did not test synthetic exclusions.

On 2026-12-28, seven runs of KiCad 10.0.9 on the unchanged demo in Ubuntu
24.04 x86-64 Docker gave 34 length findings each. We varied the allocator
settings. Between 30 and 34 printed lengths per run matched graph order.
With `GLIBC_TUNABLES=glibc.malloc.tcache_count=0:glibc.malloc.mxfast=0`,
31 matched. A3, A7 and BA1 matched reverse order. All seven reports
passed the length test against the verified values for each rule and net.
A separate run of `bench.py` with schematic parity matched 426 findings
in scope with zero misses, extras or severity differences. It also matched
31 of 34 printed lengths in graph order. A3, A13 and BA1 matched reverse
order in that run.

On a copy with just the A13 copper and the two endpoint pads, KiCad also
printed 17.6196 and 17.6197 mm with `fromTo()`. The two bends on In9.Cu
can select a segment at one bend and an arc at the other. Fixing those
selections gave 17.619646 and 17.619667 mm at the exact limits. Graph
order on the original board selects both segments (17.588287 mm). Reverse
order selects both arcs (17.651026 mm). All four exceed 17.5 mm.
HyperDRC returned 3 on both copies with the path condition.

For the changes to path selection and rule checks, we ran
`tools/bench.py --no-kicad` with one thread on a shared macOS arm64 host.
We alternated the order of two Release builds in four pairs. The median
elapsed time on vme-wren decreased from 7.514 s at `8cc2bb4b` to 7.426 s
(1.18%). The host was busy. These times do not establish a speed gain.

### Routing checks on Ubuntu x86-64 on 2026-12-30

With the routing changes on `5f07aab`, KiCad 10.0.9 and HyperDRC agreed
on 7,599 findings on 258 fixtures and 13 demos. There were no missed or
extra findings and no severity differences. Another 233 findings exceeded
KiCad's limits. On vme-wren, 32 of 34 printed lengths matched graph order.
A7 and WEN matched reverse order. All 34 matched verified paths.

The report check found one difference in 6,268 findings. On
`diff_uncoupled_min_clr`, KiCad listed the two D+ tracks in reverse file
order for one uncoupled length. The same difference occurred on `5f07aab`.
KiCad reads each polarity from a set of pointers in
`drc_test_provider_diff_pair_coupling.cpp`. We ran KiCad again on this
fixture with `GLIBC_TUNABLES=glibc.malloc.tcache_count=0:glibc.malloc.mxfast=0`.
Only the date and the order of these two items changed. With this second
report, all 6,268 findings passed the same report check.

Callgrind 3.26.0 counted instructions with one checker thread. Both
Release builds used GCC 15.2.0. On vme-wren, `copper_path` used 9.56
million instructions, up from 2.24 million. All three boards stayed
below their budgets. The budgets use GCC 13.3.0 and Callgrind 3.22.0.

| Board | Base `5f07aab` | With the routing changes | Change |
|---|---:|---:|---:|
| video | 638,314,643 | 638,356,888 | +0.007% |
| vme-wren | 6,094,872,804 | 6,193,787,367 | +1.623% |
| jetson-agx-thor-baseboard | 5,165,610,244 | 5,165,386,165 | −0.004% |

### Routing cache and assertions on 2026-12-30

Items with the same uncertain calls can now share rule keys. The
checker can still use cached expressions without `fromTo()` on those
items. The length, skew and via count checks reuse the resolved rule
for each item key and layer. Assertions record ambiguous calls in
both the rule condition and the assertion expression.

On Ubuntu x86-64 with GCC 13.4.0, glibc 2.43 and Callgrind 3.26.0,
the Release build used 133,709,368 fewer instructions on vme-wren than
`814cc5f` (6,570,273,429 instructions). Each run used one checker thread.
The input hashes matched the budget. The budget uses GCC 13.3.0,
glibc 2.39 and Callgrind 3.22.0.

| Board | Base `5f07aab` | Revised | Change from base | Budget | Change from budget |
|---|---:|---:|---:|---:|---:|
| video | 681,879,705 | 680,869,052 | −0.148% | 729,641,082 | −6.684% |
| vme-wren | 6,471,073,118 | 6,436,564,061 | −0.533% | 6,566,395,545 | −1.977% |
| jetson-agx-thor-baseboard | 5,426,426,139 | 5,419,092,040 | −0.135% | 6,083,579,883 | −10.923% |

With GCC 15.2.0 on the same host, vme-wren used 6,076,783,491
instructions against 6,096,325,027 on `5f07aab`, a decrease of 0.321%.

## KiCad 10.0.9 comparison for item 25

On 2026-12-25, `tools/bench.py` compared HyperDRC with KiCad 10.0.9 on macOS.
The 76 test boards gave 660 matching findings and the 13 demos gave 812.
There were no missed or extra findings and no differences in severity.
KiCad stopped at its limits before we could compare 222 more findings.

We compared the Release build at `1771e2a0` with the item 25 changes. We used
four threads and changed the order of the two builds on each run. The table
gives median times in milliseconds. Elapsed time is `timing.total` from six runs
per build. CPU time is the sum of user and system time for the HyperDRC process
from ten more runs per build.

| Board | Elapsed before | Elapsed after | Change | CPU before | CPU after | Change |
|---|---:|---:|---:|---:|---:|---:|
| creep_arc_ends | 3.741 | 8.167 | +118.3% | 3.800 | 3.866 | +1.7% |
| straight_graphics | 2.345 | 3.031 | +29.3% | 3.309 | 3.317 | +0.3% |
| literal_classes | 15.010 | 19.326 | +28.8% | 3.211 | 3.282 | +2.2% |
| RoyalBlue54L-Feather | 1362.941 | 1423.040 | +4.4% | 41.592 | 40.492 | −2.6% |
| vme-wren | 13593.129 | 13427.553 | −1.2% | 517.143 | 522.368 | +1.0% |

Other jobs used the same machine. For example, elapsed time for the base build
on RoyalBlue54L-Feather ranged from 43 to 1,961 ms. These measurements do not
establish a repeatable change in speed. The three small boards test cases where
the result or the calculation changed.

## hyperdrc against KiCad's DRC

KiCad's bundled demos (kicad-source-mirror `7c0933d`, file format 20241229) and the MPS
Switching Cell board (`lfarrand/mps-switching-cell` at `05f48ec`; 12 copper layers, 26 custom
rules), each checked with the rules in its own project and custom rules file. Measured on
2026-11-17 on a 2-core Intel Xeon 2.1 GHz cloud VM, both checkers on the same machine:
hyperdrc a Release build (GCC 13, `-O3`, 2 threads), best of three runs; KiCad 10.0.8
`kicad-cli pcb drc --severity-all --all-track-errors`, one run (the MPS board with its
creepage constraints taken out, `tools/bench.py --no-creepage`: KiCad's creepage check runs
out of memory on it). Times are wall clock for the whole command: reading the files,
checking, writing the report. *Check* is hyperdrc's checker alone.

| Board | File (MB) | Tracks + arcs | Vias | Pads | Zones | hyperdrc (ms) | Check (ms) | KiCad (s) | Speed-up |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| ecc83-pp | 0.2 | 59 | 0 | 33 | 1 | 4 | 0.5 | 0.68 | 170x |
| pic_programmer | 0.6 | 370 | 6 | 247 | 1 | 11 | 2.6 | 0.86 | 78x |
| interf_u | 0.6 | 731 | 84 | 379 | 1 | 11 | 2.7 | 0.76 | 69x |
| StickHub | 1.1 | 1,293 | 87 | 278 | 5 | 19 | 6.0 | 0.83 | 44x |
| complex_hierarchy | 0.9 | 364 | 0 | 165 | 166 | 15 | 5.9 | 0.88 | 59x |
| kit-dev-coldfire-xilinx_5213 | 2.8 | 2,935 | 253 | 825 | 3 | 47 | 12.4 | 1.34 | 29x |
| tinytapeout-demo | 4.5 | 2,143 | 405 | 757 | 2 | 63 | 12.5 | 5.04 | 80x |
| CM5_MINIMA_3 | 3.4 | 2,084 | 444 | 633 | 14 | 55 | 20.7 | 3.44 | 63x |
| RoyalBlue54L-Feather | 3.5 | 943 | 183 | 428 | 269 | 58 | 28.1 | 2.02 | 35x |
| One-Air-Max | 2.4 | 1,654 | 410 | 655 | 37 | 39 | 12.2 | 3.28 | 84x |
| video | 5.8 | 7,932 | 808 | 2,118 | 2 | 103 | 20.8 | 2.57 | 25x |
| jetson-agx-thor-baseboard | 84.8 | 22,151 | 3,235 | 4,862 | 131 | 660 | 219 | 48.2 | 73x |
| vme-wren | 69.6 | 26,650 | 4,374 | 6,883 | 128 | 797 | 264 | 114.2 | 143x |
| MPS_Switching_Cell | 19.9 | 7,066 | 1,497 | 1,649 | 85 | 788 | 557 | 64.7 | 82x |

*Zones* counts copper pours and rule areas, the footprints' own included.

## Findings before the text checks

*Both*, *missed* and *extra* count findings in the scope of
[`tools/bench.py`](../tools/bench.py). The [roadmap](ROADMAP.md) lists all
57 checked types. The comparison uses the type and item UUIDs. UUIDs are
case-insensitive. For track angles the comparison keeps both directions and
the number of occurrences. It checks the angle at the precision that KiCad
prints. For outline findings, it also checks the position where KiCad can
record an exclusion. It checks messages for pad and footprint definitions
and schematic parity.

For `track_not_centered_on_via`, KiCad can name any touching via, depending
on heap order. The comparison matches by track and counts different via
names under `other_via`.

For `isolated_copper`, the KiCad JSON gives the zone UUID for each island.
The comparison keeps repeated occurrences. For `starved_thermal`, it checks
the zone and pad UUIDs, the layer and the counts that KiCad gives. These are the required
and actual spoke counts or the number of spokes to an isolated island.

For `unconnected_items`, KiCad reports the edges of its ratsnest in a separate list.
It can select different items when distances are equal. The comparison checks each
edge against the clusters of its net. It rejects cycles and compares the count and
severity per net. A zone can stand for more than one island. For a pair of zones the
comparison also checks which clusters they touch. At 499 edges the comparison checks
the reported part of the tree. The CLI does not list the full cluster membership.
On fixtures and demos, `check_kicad.py --clusters bench.json bench-out` also
uses KiCad's Python module. It checks the net and the full list of item UUIDs
for every reported cluster. It checks the total edge count before KiCad's limit.
This run compared filled board rectangles for missing connections only.

The demo rows are from 2026-12-25 against KiCad 10.0.9. The MPS_Switching_Cell row is from
2026-11-17 against KiCad 10.0.8, before the four types of 2026-12-24 were in scope.

For zone intersections, the comparison counts each occurrence for a pair. KiCad can
omit the layer. Each HyperDRC layer must be enabled, common to both zones and
unique for the pair. KiCad can omit the identifier of each footprint zone. Match
full pairs first. A finding with one identifier must match that board zone and a
footprint zone. A finding without identifiers requires two footprint zones.
This checks the count. It cannot confirm an identifier or layer that KiCad omits.

| Board | Both | Missed | Extra | Beyond KiCad's limit |
|---|---:|---:|---:|---:|
| ecc83-pp, pic_programmer, StickHub, complex_hierarchy, kit-dev-coldfire-xilinx_5213, video, MPS_Switching_Cell | 0 | 0 | 0 | 0 |
| interf_u | 1 | 0 | 0 | 0 |
| CM5_MINIMA_3 | 7 | 0 | 0 | 0 |
| tinytapeout-demo | 17 | 0 | 0 | 0 |
| vme-wren | 93 | 0 | 0 | 0 |
| RoyalBlue54L-Feather | 227 | 0 | 0 | 0 |
| One-Air-Max | 213 | 0 | 0 | 211 |
| jetson-agx-thor-baseboard | 357 | 0 | 0 | 0 |

## Item 11 on macOS

On 2026-12-25, the Release build matched 858 findings on 75 fixtures and 890 on
13 demo boards. KiCad 10.0.9 produced the reference reports on the same Mac.
The checks in scope had no missed findings, extra findings or severity differences.
The counts include 118 text findings. KiCad stopped before it could confirm 222
other findings. The test did not include the private board.

This run compared height and mirroring for all text UUIDs. It compared thickness
for the stroke font. It listed outline font thickness and text geometry findings
in the ledger. KiCad 10.0.9 reported two such thickness findings on
`tinytapeout-demo` on macOS. If both limits fail for one text item, the
comparison counts both findings.

The timing test used `bench.run_hyperdrc` with one thread and alternated the two Release builds.
The table gives the median CPU time of the child process in six runs per build.
Other tests ran on the same Mac. Wall times varied too much for a speed comparison.

The first series preceded the fixes for default field styles and visibility.
The second series includes those fixes. The base for both was `a3b8c67`.
| Board | First change | Second base, ms | Second with item 11, ms | Second change |
|---|---:|---:|---:|---:|
| text_dims | −2.3% | 3.316 | 3.462 | +4.4% |
| CM5_MINIMA_3 | +3.4% | 41.663 | 42.745 | +2.6% |
| tinytapeout-demo | +12.0% | 44.589 | 51.481 | +15.5% |

### Saved outline glyphs

On 2026-12-27, the Release build matched 1,088 findings on 101 fixtures and 890
on 13 demos against KiCad 10.0.9 on macOS. There were no missed findings, extra
findings or severity differences in scope. KiCad stopped before it could confirm
222 other findings. The five new text boxes in `text_dims` gave three warnings
and two passes. Four text items on `tinytapeout-demo` still need a font to check
their thickness. The ledger includes the two warnings that KiCad gave for them.

We alternated the Release build at `03c449a9` and the build with the glyph check.
The table gives median CPU time in milliseconds for 12 runs per build with one
thread. Other jobs ran on the same Mac. The small differences can include noise.

| Board | Before | With saved glyphs | Change |
|---|---:|---:|---:|
| copper_graphics | 4.612 | 4.515 | −2.1% |
| text_dims | 3.241 | 3.325 | +2.6% |
| CM5_MINIMA_3 | 31.026 | 30.810 | −0.7% |
| tinytapeout-demo | 31.191 | 31.463 | +0.9% |

### Optional outline fonts

On 2026-12-27, we compared the port of item 11 with KiCad 10.0.9 on macOS.
The default build matched 44 findings on six fixtures and 39 on
`tinytapeout-demo`. With exact font files, the optional build matched 49 and
41 respectively. Neither run had a missed finding, an extra finding or a
severity difference in scope. The fixtures were `text_dims`, `text_properties`,
`glyph_stroke`, `glyph_angles`, `arc_short_and_glyphs` and `creep_copper_text`.
We used Arial for `glyph_angles`. We mapped FreeMono to Andale Mono and
Liberation Mono to Courier New on the demo board. System Fontconfig also
gave 41 matches on that board.

We alternated three Release builds with Apple Clang 21 on the same Mac.
Each used one thread, `--all-track-errors` and `--creepage-kicad`. We gave
no font options to any build. The reports agreed after we removed the run
fields. The table gives median process CPU time in ms for 11 runs after
one warm-up per build. It includes startup. Other builds ran at the same
time, so small differences can include noise.

| Board | Batch 7 (`8cc2bb4b`) | Fonts OFF | Change | Fonts ON | Change |
|---|---:|---:|---:|---:|---:|
| text_dims | 2.889 | 3.046 | +5.4% | 7.902 | +173.5% |
| tinytapeout-demo | 63.618 | 64.031 | +0.6% | 70.712 | +11.2% |

### Outline fonts and physical rules on Ubuntu

On 2026-12-30, we tested items 11, 56, 61 and 69 to 71 on Ubuntu x86-64
with KiCad 10.0.9. The optional build with `--fontconfig` matched 64 findings
on nine fixtures and 40 on `tinytapeout-demo`. There were no missed findings,
extra findings or severity differences in scope. KiCad reported one outline
font thickness warning on the demo board. HyperDRC matched it. The default
build listed four text items with unchecked thickness on this board.

We used GCC 13.4.0, Release builds and Callgrind 3.26.0. Each run used one
thread, `--all-track-errors` and `--creepage-kicad`. The table gives instruction
counts with outline fonts off. The last column compares the combined build
with the instruction budget. The limit is 2% above the budget.

| Board | Main (`5f07aab`) | Combined | Change | From budget |
|---|---:|---:|---:|---:|
| video | 681,972,393 | 685,678,685 | +0.543% | −6.025% |
| vme-wren | 6,471,173,638 | 6,587,158,753 | +1.792% | +0.316% |
| jetson-agx-thor-baseboard | 5,426,384,550 | 5,471,332,742 | +0.828% | −10.064% |

The reader now keeps extra drawing UUIDs only when it needs them for rules
or text references. It skips variables in 3D model paths. Before this change,
the combined build at `b3581e8` used 6,693,078,607 instructions on `vme-wren`.
The new count is 1.58% lower. We did not change the budgets.

After the review fixes, the reader also checks for legacy text codes and
a revision supplied by the project. With the same build options, Callgrind
counted 686,874,686 instructions on `video` (+0.174% from the combined build
above), 6,602,781,795 on `vme-wren` (+0.237%) and 5,488,801,443 on
`jetson-agx-thor-baseboard` (+0.319%). The count on `vme-wren` was 0.55%
above its budget. All three passed the 2% gate.

## Copper graphics, text and routing on Linux

On 2026-12-27, we ran `tools/bench_history.py` on the KiCad 10.0.9 demo files.
We used Ubuntu 24.04 for x86-64 in Docker on an Apple silicon Mac. The Release
build used GCC 13.3.0 and glibc 2.39. Callgrind 3.22.0 counted instructions
for the full command with `--threads 1`. The tools and input files matched the
budget. We ran each board once per build.

The base was `7fec60f3` with routing and pad checks. The build at `4353103f`
added copper graphics, text and the associated rule checks. At `75a44250`,
the geometry code reserves space for up to nine pieces of a rounded rectangle.
The last two columns compare this last build with the base and the budget.
| Board | `7fec60f3` | `4353103f` | `75a44250` | Change from base | Change from budget |
|---|---:|---:|---:|---:|---:|
| video | 588,477,743 | 632,816,398 | 632,822,331 | +7.54% | −13.27% |
| vme-wren | 5,171,739,747 | 6,332,425,635 | 6,332,425,622 | +22.44% | −3.56% |
| jetson-agx-thor-baseboard | 3,792,760,936 | 4,199,029,874 | 4,199,029,946 | +10.71% | −30.98% |

All three boards passed the unchanged 2% gate. The largest increase was on
vme-wren. Between `7fec60f3` and `4353103f`, the instruction count rose by
1,161 million. Of these, 1,084 million were in `load_board`, including 840
million in `parse_board_tree`. The reader now builds the nodes for footprint
fields on all layers before it checks their visibility. A later visibility
setting can make a hidden field visible.

On macOS, the strict comparison at `4353103f` with KiCad 10.0.9 matched 3,552 findings on
132 fixtures and 1,062 on 13 demos. No findings in scope were missing, extra
or different in severity. KiCad stopped before it could confirm 233 more
findings. The two outline font warnings on `tinytapeout-demo` remain outside
the comparison, as described above.

## Saved zone fills (items 5 and 6)

On 2026-12-27 we used the same Linux setup, demo files and command as above.
At `b95a2e78` the reader handled whitespace and comments in fill layers.
At `5c76b401` it also checked every vertex before reading the coordinates.
This prevents the reader from dropping a point when whitespace follows the
opening parenthesis. If a vertex has this spacing or is an arc, the reader
parses the whole fill as a tree.

On vme-wren, Callgrind attributed 47 million more instructions to
`string_view::substr` and `string_view::compare` at `5c76b401`.
At `6504b82c` the reader uses the opening parenthesis it already found.
It checks that enough bytes remain and then checks the two letters of `xy`
and the separator. The table gives instruction counts for the full command.
Both increases are relative to `b95a2e78`.

| Board | `b95a2e78` | `5c76b401` | Increase | `6504b82c` | Increase | Change from `5c76b401` |
|---|---:|---:|---:|---:|---:|---:|
| video | 633,398,451 | 645,528,932 | +1.915% | 637,372,367 | +0.627% | −1.264% |
| vme-wren | 6,339,311,064 | 6,435,186,897 | +1.512% | 6,370,653,165 | +0.494% | −1.003% |
| jetson-agx-thor-baseboard | 4,207,545,526 | 4,281,668,003 | +1.762% | 4,230,708,560 | +0.551% | −1.190% |

The change removed 67% to 69% of the added instructions. All counts passed
the unchanged gate. The new vme-wren count was 2.98% below its budget.

On macOS we alternated the last two builds for six runs each. The table
gives median elapsed times in milliseconds. The 18-core Mac had a one-minute
load average of 32 at the start and 27 at the end. The total for video with
eight threads ranged from 31 to 391 ms at `5c76b401`. The times vary too
much to infer a repeatable speed change.

| Board | Threads | Read fills before | Read fills after | Total before | Total after |
|---|---:|---:|---:|---:|---:|
| video | 1 | 8.48 | 10.02 | 45.22 | 72.73 |
| video | 8 | 5.36 | 4.69 | 33.74 | 32.36 |
| vme-wren | 1 | 60.90 | 60.23 | 551.21 | 656.04 |
| vme-wren | 8 | 39.23 | 17.99 | 636.28 | 483.74 |
| jetson-agx-thor-baseboard | 1 | 36.24 | 36.56 | 533.64 | 447.63 |
| jetson-agx-thor-baseboard | 8 | 10.36 | 7.55 | 270.74 | 227.04 |

On macOS, both builds gave identical exit codes and report bytes on 134
fixtures and 13 demos with one and eight threads, after removing `seconds`,
`threads` and `timing`. On Linux, the same check passed on the three boards
above. On each system, both builds also gave identical results and error
messages on 54 tests of whitespace, comments, arcs and malformed input.

The saved KiCad 10.0.9 reports matched 3,582 fixture findings and 1,062 demo
findings. No findings in scope were missing, extra or different in severity.
KiCad stopped before it could confirm 233 more findings.
## Item 69 on macOS

On 2026-12-25, the Release build matched 984 findings on 77 test boards and 890
on 13 demos. KiCad 10.0.9 supplied the reference reports on the same Mac.
There were no missed findings, extra findings or severity differences in scope.
KiCad stopped before it could confirm 222 more findings.

The table compares the build after items 10, 86 and 11 (`b6024c7`) with item 69.
The test alternated the two Release builds with one thread. Each time is the
median CPU time of the child process in six runs. Other tests ran on the Mac.

| Board | Base, ms | With item 69, ms | Change |
|---|---:|---:|---:|
| text_dims | 3.198 | 3.109 | −2.8% |
| CM5_MINIMA_3 | 42.896 | 44.126 | +2.9% |
| tinytapeout-demo | 54.283 | 55.525 | +2.3% |

### Footprint rectangle properties

On 2026-12-27 the new `rule_rect_properties` fixture gave three missed
findings at `bdd0a9f8`. After the correction all three matched KiCad 10.0.9.
The 135 fixtures and 13 demos gave 4,647 matches on the saved reports,
with no differences in scope. KiCad stopped before we could compare 233
more findings. This test used the 34-length report for vme-wren.

On macOS arm64, we alternated the two Release builds with tests enabled,
one thread and six runs per build. The vme-wren median elapsed time rose
from 526.0 to 676.7 ms (+28.7%). The one-minute load average rose from
31 to 39 on 18 logical CPUs. The minimum instruction count changed by
−0.01% on vme-wren and +0.07% on Jetson. In a separate six-run comparison,
median process CPU time fell from 425.8 to 421.6 ms on vme-wren and from
306.7 to 302.1 ms on Jetson. The elapsed times under load do not establish
a repeatable change in speed.

Two more cases in `rule_rect_properties` check the upper limit on the
corner radius. Both matched after the reader applied the limit before
rotation. In six alternating pairs on macOS arm64 with one thread, median
process CPU time fell from 434.1 to 432.5 ms on vme-wren and from 311.6 to
308.9 ms on Jetson.

### Graphic arc properties

On 2026-12-27, the Release build with the rectangle and arc corrections
matched 3,617 findings on 138 fixtures and 1,062 on 13 demos. The comparison
used six new and 145 saved KiCad 10.0.9 reports, including the 34-length
report for vme-wren. There were no misses, extras or severity differences.
KiCad stopped before we could compare 233 more findings.

We measured the arc corrections separately on a shared macOS arm64 host.
Both builds included the first rectangle correction. Each used one thread.
After two warm-up pairs, we measured 20 pairs in both orders. The table
gives median times in milliseconds.

| Board | CPU before | CPU after | Change | Elapsed before | Elapsed after | Change |
|---|---:|---:|---:|---:|---:|---:|
| video | 47.464 | 47.386 | −0.16% | 50.646 | 50.787 | +0.28% |
| vme-wren | 404.340 | 412.259 | +1.96% | 502.842 | 553.766 | +10.13% |
| jetson-agx-thor-baseboard | 286.414 | 280.154 | −2.19% | 325.298 | 306.268 | −5.85% |

### Legacy arcs on Edge.Cuts

On 2026-12-27, KiCad 10.0.9 on macOS reported four outline errors and
eight assertion failures on the original Batch 4 probe. The Batch 5 base
(`d1b274fe`) missed all 12. The updated reader and outline check matched
all 12. The four fixtures `legacy_edge_arc_probe`, `legacy_edge_arcs`,
`legacy_edge_chords` and `outline_old` matched 106 findings in total,
with no misses, extra findings or severity differences.

We compared one-thread Release builds on a busy macOS arm64 host. We used
ten existing fixtures (`outline_cross`, `outline_faults`, `outline_curve`,
`edge_areas`, `filled_edge_cuts`, `rule_edge_properties`, `bezier_edge`,
`rule_arc_legacy`, `legacy_arc_copper` and `round_edge_via`). In six pairs
of runs with alternating order, the median sum of the internal elapsed
times from `tools/bench.py` increased from 2.564 to 4.293 ms (+67.4%).
The new build ranged from 2.085 to 309.744 ms. To measure CPU time, we
called `run_cli` in one process with the report in memory. Each run
included one warm-up and ten measured passes. In 12 pairs with alternating
order, median CPU time per pass changed from 3.146 to 3.139 ms (−0.2%).

### Legacy arc copper

On 2026-12-27, the `legacy_arc_copper` fixture matched 14 clearance errors
and 29 dangling track warnings. The corrected build matched 3,660 findings
on 139 fixtures and 1,062 on 13 demos. We used eight new and 144 saved
KiCad 10.0.9 reports, including the 34-length report for vme-wren. There
were no misses, extras or severity differences. KiCad stopped before we
could compare 233 more findings. The two 35-length reports still gave
one miss each on `/DDR4-PS.DM1`.

We measured the legacy arc and signed sweep changes together, with the
arc property changes in both builds. The Release builds used one thread
on a shared macOS arm64 host. After two warm-up pairs, we measured 20
pairs in both orders.

| Board | Median CPU before (ms) | Median CPU after (ms) | CPU change | Elapsed change |
|---|---:|---:|---:|---:|
| video | 44.480 | 44.872 | +0.88% | +0.94% |
| vme-wren | 422.817 | 421.693 | −0.27% | +1.32% |
| jetson-agx-thor-baseboard | 296.023 | 297.142 | +0.38% | −9.89% |

### Three-point graphic arcs

On 2026-12-27, the extended `arc_ties` fixture matched 117 findings in a
new KiCad 10.0.9 report. The previous build gave two extra clearances.
The 139 fixtures matched 3,737 findings. The 13 demos matched 1,062.
We used saved reports for the other boards, including the vme-wren report
with 34 length findings. There were no misses, extras or severity differences
in this comparison. KiCad limits prevented comparison of 233 more findings.

Both builds include the signed sweep test. The second build also uses the
ordered start for graphic copper. We used one thread on a shared macOS
arm64 host and Release builds. After two warm-up pairs, we measured 20
pairs with each build first in ten pairs.

| Board | Median CPU before (ms) | Median CPU after (ms) | CPU change | Elapsed change |
|---|---:|---:|---:|---:|
| video | 44.605 | 45.076 | +1.06% | −0.71% |
| vme-wren | 380.006 | 389.520 | +2.50% | +11.36% |
| jetson-agx-thor-baseboard | 281.310 | 281.669 | +0.13% | −5.06% |

## Test boards

The test boards in `tests/kicad` include the following cases.

- `arc_rect_overlap` checks a circular stroke that goes past a pad edge.
  KiCad measures the distance from the adjusted point to the edge.
- `tie_compounds` checks that the contact of a polygon's closing side
  exempts the whole drawing when another drawing reaches a pad hole.
- `graphic_tie_positions` checks the point that exempts a pad and a footprint drawing
  from a clearance violation. The cases cover an arc, a ring and both UUID orders for a line near an oval or a rounded rectangle.
- `netclass_patterns` checks clearance for regular expressions with alternatives,
  octal and hexadecimal escapes, a character range and a backreference.
  One name has 180 characters in 270 UTF-8 bytes. Another has 256 characters.
- `long_net_patterns` checks seven matches and eight controls with explicit
  via drills. It includes long Unicode names, an anchored literal, alternatives,
  repeated text, a group pattern and buses with and without a shared class.
- `via_stack_centre` checks connections to a via with different diameters
  on different layers. `via_stack_layers` also checks clearance, diameter
  and annular width. Its wide tracks end on the largest radius or 1 nm
  outside it. `via_stack_order` changes the order of size, layer and mode
  fields for the same via.
- `via_class_drill` checks zero and explicit drills, overlapping classes,
  microvias, hole spacing and a via that takes the net of a pad.
- `via_bus_drill` checks ranges, group members, escaped names, overlapping
  assignments and a separate drill size for microvias.
- `via_drill_limits` checks missing and zero class sizes against drill
  minimums of 0 nm and 1 nm.
- `via_drill_order` checks repeated drill fields and a through via on a
  two-layer board after removal of an inner layer.
- `fill_layers` checks the layer of a stored zone fill. The five cases use
  a quoted name, line breaks, spaces, an escape and a comment that names
  another layer. Each fill gives one clearance finding on F.Cu.
- `fill_points` checks that each vertex stays in the fill when whitespace or
  a comment separates an opening parenthesis from `pts` or `xy`.
- `graphic_bores` checks clearance between a via and a graphic in both UUID
  orders. It also checks connections on each side of a backdrill stop layer,
  a layer rule for graphics and copper that remains around a narrow bore.
- `flex_edges` puts tracks on each side of a board near two curves. One
  curve has one inflection. The other has two. Only the front tracks fail.
- `area_courtyards` compares a footprint's pads and graphics against a rule area
  and a courtyard. It also tests the area UUID, a pour and thin tracks.
- `rounded_slots` checks slots and circles drawn as rounded rectangles on
  Edge.Cuts and F.Cu.
- `glyph_stroke` checks when a narrow crossbar splits a saved letter H.
- `area_hairlines` compares the polygons of 1 nm and 2 nm tracks for `enclosedByArea`.
- `edge_markers` checks which point on a via rim KiCad uses for an exclusion.
- `assembly_rules` tests footprint overrides and units in pad numbers.
- `arc_rect_limits` tests clearance from an arc to a rectangular pad at the limit
  and 1 nm either side. `creep_arc_notch` puts a notch between an arc and a pad.
- `length_terminals` tests pad delays, an arc clipped at either end and a via
  inside a pad. `legacy_net_ties` and `legacy_module` test older net ties, arcs
  and hole severity settings. `user_layer_zones` tests the first and last user layers.
- `legacy_nets`, `legacy_teardrop` and `copper_curves` added eight findings in the Group S comparison.
  They test overbars in net names, a missing opening bracket in KiCad 9
  and Bezier strokes in graphics and a custom pad. With GCC 13.3 on Ubuntu
  24.04, the Debug coverage build with tests enabled left 2,516 of 15,430
  lines untested on 131 boards and 13 demos, down from 2,623 before adding
  these three boards.
- `rule_properties` has one rule for each answered property name. It tests
  119 rules, including a pad with no clearance override on a footprint that
  has one. The zones have no fill. The rules test the zone settings.
- `class_assertions` checks a footprint with two classes. The full class name
  includes both names in order. The pad uses the name of its footprint.
- `rule_edge_properties` checks nine clearance findings on the sides of
  an outline rectangle. Four assertions check a width of −1 nm, a rotated
  rectangle, a corner radius at its limit and the order of arc endpoints.
- KiCad's limit for each type of finding, vias over vias, touching arcs and co-located holes
- Custom rules, pad shapes, pad rules, holes, zone fills, keepouts, area rules and via types
- The operators and functions of a rule’s condition, and nets with incomplete or several classes
- Arc centres, turned pads, ties at pad and zone edges, net assignment, severity of shorts,
  severity of a pair on several layers and hole spacing at a limit
- Outline faults, text on Edge.Cuts, disabled copper layers and microvia classes
- Pad definitions, net ties, footprint types and schematic parity
- Text height, effective pen width, mirroring, layer conditions and custom limits
- Track angles in each direction, segment lengths, group membership and sheet membership
- Assertions on tracks and vias selected by `fromTo()`
- Courtyards (overlaps, PTH/NPTH holes inside courtyards, malformed and missing courtyards,
  and custom `courtyard_clearance` rules), backdrills and post-machined layers
  (`track_on_post_machined_layer`), and tracks not centred on a via (`track_not_centered_on_via`)
- Net lengths, path lengths, skew, via counts, differential pairs and tuning profiles
- Dangling tracks and vias: each place where a track can end, blind and buried vias, and vias
  that only zones connect
- Missing connections on split planes, stacked pads, free pads and inner layers
- Isolated fills on outer and inner layers, thermal spokes, overrides and a manual spoke
- Copper graphics: each shape, net ties, groups and sheets; circles in custom pads; layer names with escapes
- 39 creepage cases, including ties, rotated slots and four project tolerances for curved walls

On 2026-12-27, the PR #56 build matched 895 findings on the 108 test
boards and 812 on the 13 public demos. There were no missed findings, extra findings or
severity differences on these boards. KiCad's limits prevented comparison of 222 further
findings (11 on `kicad_limits`, 211 on `One-Air-Max`). This macOS test used fresh KiCad
10.0.9 reports on both the test boards and the demos. It did not include the private board.
The `custom_rules` test deliberately uses an unsupported `fromTo` rule. HyperDRC reported
that check as incomplete.

On 2026-12-24, the combined build for items 52, 53 and 65 matched 650 findings on the 69 test
boards and 812 on the 13 public demos. The 650 matches include all eight findings on

- DRC exclusions in the project, with and without comments, at KiCad's marker and 1 nm away,
  for tracks, vias, pads and holes. Two boards test creepage exclusions. One has a direct
  path between two pads. The other has two paths of equal length to different pads.
- `class_exclusions` checks saved markers for a footprint class set by a field, a pad,
  a graphic, mirrored text, a track and three vias.
- One finding of each severity, for the `--severity` options
- 41 other creepage boards, including ties, rotated and rounded slots and four project tolerances for curved walls

### Summary checks with all 20 types

On 2026-12-27, we combined `ab131b71` and `279253cb` on macOS arm64.
We compared the Release build with saved KiCad 10.0.9 reports. We checked
the board, project and rule files against the inputs for each report.
The 128 test boards gave 1,429 matches. The 13 public demos gave 890.
There were no missed findings, extra findings or differences in severity.
KiCad stopped at its limits before we could compare 222 more findings.

HyperDRC confirmed 51 exclusions. On `exclusion_creepage_tie` it left one
finding active. Both summary commands accepted 128 complete reports per
model and rejected 13 incomplete reports. This test used only public boards.

We also measured CPU time with one thread on the Mac. Each build ran twice
before the measurements. The test used 32 pairs in random order, with each
build first in 16 pairs. The table gives the two medians and their relative
change. The last column gives the median relative change within each pair.

| Board | `ab131b71` (ms) | Combined (ms) | Change | Within pairs |
|---|---:|---:|---:|---:|
| video | 44.288 | 44.505 | +0.49% | +1.12% |
| One-Air-Max | 23.673 | 23.843 | +0.72% | -0.47% |
| vme-wren | 386.691 | 387.191 | +0.13% | -0.13% |
| jetson-agx-thor-baseboard | 284.839 | 283.935 | -0.32% | +0.11% |

### Odd pad sizes and moved markers

On 2026-12-27, the macOS arm64 Release build at `6e1b00f5` matched 952 findings
on 110 test boards and 812 on 13 public demos. There were no missed findings,
extra findings or differences in severity. KiCad 10.0.9 stopped at its limits
before we could compare 222 more findings. We checked the inputs for 122 saved
reports and ran KiCad on `annular_odd`. Its four findings each exceeded the
maximum width by 1 nm. On a separate board with 180 pads, all 76 annular width
findings matched.

HyperDRC confirmed 43 exclusions. The equal paths on `exclusion_creepage_tie`
gave the only unconfirmed exclusion. We added the first pad from `annular_odd`
to a copy of that board. Both checkers excluded its ring at the original position
and counted it after a move of 1 nm. With the first report as the baseline,
HyperDRC counted one new error and kept the known creepage warning unconfirmed.

We compared `26880dc0` and `6e1b00f5` on One-Air-Max with one checker thread.
Each series used two warm-up runs per build and 32 pairs in random order.
Each build ran first in 16 pairs. The first increase in median CPU time did
not repeat.

| Series | Base CPU (ms) | New CPU (ms) | Change | Median change within pairs | Elapsed time change |
|---|---:|---:|---:|---:|---:|
| 1 | 20.153 | 20.558 | +2.01% | +0.62% | +0.48% |
| 2 | 20.352 | 20.303 | −0.24% | −0.19% | +0.17% |

### Annular widths and creepage exclusions

On 2026-12-27, the macOS arm64 Release build at `362d875c` matched 948 findings
on 109 test boards and 812 on 13 public demos. We checked the files for the
boards, projects and rules before we used 121 saved KiCad 10.0.9 reports.
We ran KiCad for the new board `exclusion_creepage_tie`. There were no missed
findings, extra findings or differences in severity. KiCad stopped at its limits
before we could compare 222 more findings.

HyperDRC confirmed 43 exclusions, including all 15 on `exclusions`. On the new
board, KiCad can select either of two 3 mm paths. The project excludes both
markers. HyperDRC kept the finding active and marked the exclusion as
unconfirmed. This was the only unconfirmed exclusion in the comparison.

We compared `b0c87ec5` and `362d875c` on One-Air-Max with one checker thread.
After two warm-up runs per build, we ran 32 pairs in random order. Each build
ran first in 16 pairs. The median process CPU time rose from 21.428 to 21.788 ms
(+1.68%). The median elapsed time rose from 25.522 to 25.658 ms (+0.53%).
The median CPU change within each pair was −0.55%. The middle half of the
changes ranged from −2.73% to +1.57%.

### Combined checks for groups M, R and S

On 2026-12-27 the macOS arm64 Release build at `cd201913` matched 942 findings
on 109 test boards and 812 on 13 public demos. There were no missed findings,
extra findings or differences in severity. KiCad 10.0.9 stopped at its limits
before we could compare 222 more findings. We ran KiCad again for the three
exclusion boards. We checked the inputs and reused the other 119 reports.

HyperDRC confirmed 43 exclusions. On `exclusion_creepage_tie`, KiCad can select
either of two 3 mm paths. The project excludes both markers. HyperDRC kept this
one finding active and marked the exclusion as unconfirmed.

We compared `977483ba` and `cd201913` on One-Air-Max. Each series used one checker
thread, two warm-ups and 32 pairs in random order. Each build ran first in 16
pairs. The table gives median process CPU time and the median change within
each pair. Other jobs used the same machine.

| Series | Base CPU (ms) | Combined CPU (ms) | Paired change |
|---|---:|---:|---:|
| 1 | 21.258 | 21.279 | -0.18% |
| 2 | 20.995 | 20.853 | +1.04% |

On 2026-12-27, `tools/bench.py` compared the local build at `f63a65c9` with KiCad
10.0.9 on macOS arm64. The 104 test boards and 13 public demos gave 1,726
matches. There were no missed findings, extra findings or differences in severity.
KiCad stopped at its limits before we could compare 222 more findings.
HyperDRC confirmed all 43 exclusions in the comparison. The board `exclusions`
had 15 excluded findings and six active findings. The KiCad report comparison
found no differences in the fields it checks.

We used 116 saved KiCad reports after we checked that the board, project and
custom rule files were identical. We ran KiCad again for `large_arc_search`.

We measured One-Air-Max with Release builds and one checker thread. The table
gives median CPU time for the process, including user and system time.
Each run of `bench.run_hyperdrc` wrote the default JSON report.
The first series alternated the order of the two builds after one warm-up.
Each repeat series used two warm-ups and 32 pairs in random order, with
each build first in 16 pairs.

| Base | Combined build | Pairs | Base CPU (ms) | Combined CPU (ms) | Change |
|---|---|---:|---:|---:|---:|
| `d1eaa161` | `dbc4250f` | 7 | 21.468 | 22.946 | +6.88% |
| `d1eaa161` | `dbc4250f` | 32 | 20.651 | 20.779 | +0.62% |
| `a661eeff` | `f63a65c9` | 32 | 20.572 | 20.741 | +0.82% |

For the last series the median change within each pair was +0.96%. The middle
half of the changes ranged from −1.63% to +3.75%. The median elapsed time
for board construction rose from 1.339 to 1.505 ms. Other jobs ran on the
same machine. The 6.88% increase did not repeat.

### Earlier comparisons

On 2026-12-25, the Group S build matched 701 findings on 73 test boards and 812 on
13 public demos. The macOS test used fresh KiCad 10.0.9 reports for the test boards
and saved 10.0.9 reports for the demos. There were no missed findings, extra findings
or severity differences. KiCad's limits prevented comparison of 222 more findings.
HyperDRC confirmed 42 exclusions. It kept one more finding active on `exclusions`
because it could not confirm the marker position. The report comparison found no
differences in the descriptions or item order that it checks.

The table compares the Group S Release build with `1771e2a0` on the same Mac.
Each value is the median of ten runs after one warm-up. The builds alternated
with one checker thread and the default JSON format (`bench.run_hyperdrc`).
The machine ran other builds at the same time. CPU time includes user and system
time for the child process. Elapsed times varied widely with the load.

| Demo | Base CPU (ms) | Group S CPU (ms) | CPU change | Base elapsed (ms) | Group S elapsed (ms) |
|---|---:|---:|---:|---:|---:|
| video | 66.52 | 68.98 | +3.70% | 1440 | 1463 |
| RoyalBlue54L-Feather | 39.22 | 39.80 | +1.49% | 827 | 1106 |
| One-Air-Max | 27.27 | 26.47 | −2.96% | 568 | 1028 |

On 2026-12-25, this build matched 694 findings on the 72 test
boards and 812 on the 13 public demos. The 694 matches include all eight findings on
`hole_spacing_limit`. There were no missed findings, extra findings or severity differences
on these boards. KiCad's limits prevented comparison of 222 further findings. This
macOS test used fresh KiCad 10.0.9 reports on the test boards and saved 10.0.9 reports on
the demos. It did not include the private board. At that time, the `custom_rules` test
used a `fromTo` rule that HyperDRC could not apply. HyperDRC reported that check as incomplete.

With item 7, on the same date, HyperDRC matched 1,365 findings on the 65 test boards (753 of
them dangling tracks and vias) and 912 on the 13 public demos (100 of them dangling). There
were no missed findings, extra findings or severity differences. KiCad's limits prevented
comparison of 233 further findings. All reports were from KiCad 10.0.9 on macOS. This test did
not include the private board.

On 2026-12-25 the build with items 7 and 8 matched 1,985 findings on 71 test
boards and 913 on 13 demos. This includes 523 missing connections. The Python
check verified all 593 clusters on split nets. There were no missed or extra
findings and all severities agreed. KiCad's limits prevented comparison of 233
more findings. This run used fresh KiCad 10.0.9 reports on macOS. It excluded
the private board.

On 2026-12-25 the build with items 7 to 9 matched 2,056 findings on 73 test boards
and 916 on 13 demos. The totals include 59 isolated fills and 9 starved thermal
reliefs. There were no misses, extras or severity differences. The limits prevented
comparison of 233 other findings. The Python check verified 599 clusters. This
local run used KiCad 10.0.9 reports on macOS and excluded the private board.

The median CPU time in three alternating runs with one thread changed from
523 to 516 ms on vme-wren and from 488 to 479 ms on the Jetson board after
item 9. These small differences are within the spread of the measurements.
The host was busy. These are process CPU times, including file input and output.

On 2026-12-25, the Group L build (items 54, 55, 57, 58, 59, 60, 62 and 63) matched 1,134
findings on all 82 test boards in `tests/kicad` and 1,001 findings on all 13 public demos
(schematic parity included), for 2,135 matched findings in total. There were 0 missed
findings, 0 extra findings and 0 severity differences on these boards. KiCad's limits
prevented comparison of 222 further findings (11 on `kicad_limits`, 211 on `One-Air-Max`).
This macOS test ran live `kicad-cli` 10.0.9 on every test board and every demo board. It
did not include the private MPS board. The `custom_rules` test deliberately uses an
unsupported `fromTo` rule, so HyperDRC reports that check as incomplete.

On 2026-12-27 we added two trapezoid pads with odd drill diameters to `pad_holes`.
KiCad 10.0.9 reported one more annular width error. We compared the corrected Group L
build with saved KiCad reports for the same boards. The 82 test boards matched 1,135 findings
and the 13 demos matched 1,001. No findings were missed or extra, and all severities
agreed. All 15 original Group L nightly boards also matched (764 findings).

After we combined Group L with the changes in #30, the 111 test boards matched
1,264 findings and the 13 demos matched 1,001. We used saved KiCad 10.0.9 reports
for the same inputs. There were no missed or extra findings and no differences in
severity. KiCad's limits prevented comparison of 222 more findings. Six fixtures
reported incomplete checks. Three have rule files that KiCad rejects (`group_number`,
`group_property`, `rule_stack`). The others use `fromTo` (`custom_rules`), unfilled
zones (`assertions`) or machining (`creep_backdrill`).

We also checked the original 15 Group L boards and two boards from #30 (seeds
104061373 and 104064934). All 17 reports were complete. HyperDRC applied all 101
rules and matched all 890 findings.

In a separate test, 230 pairs of pads on different nets overlapped. HyperDRC reported
230 shorts. In five runs, KiCad 10.0.9 reported 199 shorts and 29 to 31 clearances with
a gap of zero. The number depends on when each thread checks the limit. The comparison
counts 199 matches and 31 pairs beyond the limit. The table gives the number of these
pairs that KiCad reported as clearances. The JSON field `clearances_after_short_limit`
lists their UUIDs. The comparison reads the pad number, type and footprint reference
from the board. It checks the full pad description with the displayed net name.
A missing identity or an ambiguous net name leaves the clearance unmatched. The test generates this board in a temporary directory.

For a track and a copper text box, the comparison asks KiCad to confirm
the short with a point on the original track. It accepts JSON distances
in exponent form only when they represent whole nanometres. The CI test
includes 210 contacts with 1 nm of overlap. A missing confirmation leaves
the clearance unmatched.

On each pull request the CI job compares 200 generated boards and then checks the seeds
in `tools/parity_seeds.json`. The nightly job compares
5,000 more. The random tests require a complete HyperDRC report. Each finding in scope
and its severity must agree with a KiCad result on the same file.

Notes:

- **One-Air-Max**: hyperdrc reports all 410 vias whose 0.4 mm drill is under the project's
  0.508 mm minimum through hole; KiCad stops after 199 findings of a type (499 for
  clearances), so 211 are *beyond KiCad's limit*, not extra.
- **Dangling tracks and vias** are 100 of the demo findings: 98 `via_dangling` (92 on vme-wren,
  3 on CM5_MINIMA_3, 3 on tinytapeout-demo) and 2 `track_dangling` (vme-wren and
  tinytapeout-demo).
- **vme-wren** and **MPS_Switching_Cell**: their custom rules relax clearances in areas (under
  the FPGA and DDR on vme-wren) and between named nets; with the rules applied neither has a
  clearance finding. Before custom rules and area functions were applied, hyperdrc reported
  1,280 and 360 findings there that KiCad waives.
- **jetson-agx-thor-baseboard**: the 357 clearance findings are tracks and vias against its
  zone fills; its 34 footprint keepouts bar copper pours and footprints, and nothing breaks
  them.

## Items 21 to 23 on macOS

On 2026-12-24 we compared this change with `8f79e40` on the same Mac. Both were Release
builds. We used `tools/bench.py --no-kicad` with four HyperDRC threads. The table gives
the median of six runs per build in milliseconds from `timing.total`. We alternated the
order of the two builds. The first series ran during other tests. The second series ran
after those tests.

| Board | Before, busy | After, busy | Before, second series | After, second series |
|---|---:|---:|---:|---:|
| RoyalBlue54L-Feather | 31.033 | 28.699 | 23.043 | 22.708 |
| vme-wren | 681.542 | 708.128 | 245.671 | 247.870 |
| jetson-agx-thor-baseboard | 638.465 | 640.229 | 210.110 | 205.577 |
| creep_round_walls | 0.964 | 0.888 | 0.692 | 0.703 |
| creep_slot_limits | 1.124 | 1.120 | 0.880 | 0.883 |

The vme-wren time increased by 3.9% in the first series and 0.9% in the second.
The Jetson time increased by 0.3% in the first series and decreased by 2.2% in the second.
In the second series the two small boards took 0.011 and 0.003 ms longer. The earlier
build missed three findings on `creep_slot_limits`.

After the corrections for ignored shorts and small slots, we repeated the six runs with
the same baseline and settings. The times below are the medians in milliseconds.

| Board | Before | After | Change |
|---|---:|---:|---:|
| RoyalBlue54L-Feather | 24.457 | 23.923 | −2.2% |
| vme-wren | 250.683 | 258.731 | +3.2% |
| jetson-agx-thor-baseboard | 210.987 | 214.129 | +1.5% |
| creep_round_walls | 0.735 | 0.727 | −1.0% |
| creep_slot_limits | 0.874 | 0.917 | +5.0% |

After the arc checks started to report incomplete geometry, we ran the same test again.
The median for `creep_slot_limits` increased from 0.848 to 0.903 ms (+6.5%).
For `creep_round_walls` it increased from 0.709 to 0.710 ms (+0.2% before rounding).
The other medians decreased by 1.4% on RoyalBlue, 2.6% on vme-wren and 0.1% on Jetson.

We repeated the six runs after the full-circle change. Other builds ran on this Mac
during the test. The table gives the medians in milliseconds. These measurements
include the effect of the other work on the Mac.

| Board | Before | After | Change |
|---|---:|---:|---:|
| RoyalBlue54L-Feather | 23.977 | 24.218 | +1.0% |
| vme-wren | 284.629 | 262.255 | −7.9% |
| jetson-agx-thor-baseboard | 222.241 | 225.824 | +1.6% |
| creep_round_walls | 0.745 | 0.793 | +6.4% |
| creep_slot_limits | 0.955 | 1.010 | +5.8% |

## Schematic parity

The seven schematic parity types on the 13 demo boards, all of which have a schematic. Compared
on 2026-12-24 with KiCad 10.0.9 (`kicad-cli pcb drc --schematic-parity`, macOS, arm64) by type,
items and full message:

| Board | Both | Missed | Extra | Types |
|---|---:|---:|---:|---|
| jetson-agx-thor-baseboard | 113 | 0 | 0 | `footprint_symbol_field_mismatch` 113 |
| interf_u | 22 | 0 | 0 | `footprint_symbol_mismatch` 22 |
| vme-wren | 21 | 0 | 0 | `net_conflict` 19, `extra_footprint` 1, `footprint_symbol_field_mismatch` 1 |
| ecc83-pp | 6 | 0 | 0 | `footprint_symbol_mismatch` 6 |
| CM5_MINIMA_3 | 5 | 0 | 0 | `net_conflict` 4, `extra_footprint` 1 |
| One-Air-Max | 4 | 0 | 0 | `footprint_symbol_mismatch` 2, `net_conflict` 1, `footprint_symbol_field_mismatch` 1 |
| tinytapeout-demo | 1 | 0 | 0 | `footprint_symbol_field_mismatch` 1 |
| pic_programmer, StickHub, complex_hierarchy, kit-dev-coldfire-xilinx_5213, video, RoyalBlue54L-Feather | 0 | 0 | 0 | |

Some projects set types to *ignore*; neither checker reports those. The fixture
`schematic_parity` has findings of all seven types (30), and `schematic_parity_old` is a board
file from before KiCad 6 (4). Both match exactly.

The cost, as the processor time of a whole run with one thread (macOS, arm64, smallest of 3 runs on
vme-wren and of 5 on jetson). Other work was running on the computer, so these are not wall times:

| Board | Netlist | Before item 60 | Without `--netlist` | With `--netlist` |
|---|---:|---:|---:|---:|
| vme-wren | 9.8 MB | 0.53 s | 0.54 s | 0.76 s |
| jetson-agx-thor-baseboard | 3.1 MB | 0.48 s | 0.48 s | 0.53 s |

Almost all of the added time is the reading of the netlist and of the footprints' fields. The time that
`kicad-cli` needs to write the netlist is not included.

## Item 26 on macOS

On 2026-12-25 we compared the arc changes with `1771e2a0` on the same Mac.
Both builds used Release settings. We ran each build five times and alternated
the order. Other builds ran at the same time. The median wall time for the two
boards together in `tools/bench.py --no-kicad` increased from 4.073 s to 4.188 s
(+2.8%). The individual runs varied from 3.0 s to 5.1 s.

After review we measured CPU time with one thread to reduce the effect of the
other builds. The table gives the median user and system time combined, in ms,
for five runs of each build with `--threads 1 --all-track-errors --creepage-kicad`.

| Board | Before | After | Change |
|---|---:|---:|---:|
| vme-wren | 516.362 | 530.105 | +2.7% |
| jetson-agx-thor-baseboard | 460.698 | 476.961 | +3.5% |

## Item 27 on macOS

On 2026-12-25 we compared the polygon changes with the item 26 build on the same
Mac. Both builds used Release settings. We alternated the order of the builds
for five runs of each with `--threads 1 --all-track-errors --creepage-kicad`.
The table gives median CPU time in ms (user and system time combined). Other
builds ran at the same time. The differences are small compared with the variation
between runs.

| Board | Item 26 | Item 27 | Change |
|---|---:|---:|---:|
| vme-wren | 529.460 | 523.647 | -1.1% |
| jetson-agx-thor-baseboard | 473.151 | 463.174 | -2.1% |

The comparison used saved KiCad 10.0.9 reports for 13 demos and 80 test boards.
We ran KiCad 10.0.9 on the two new boards. On `polygon_ties` and `zone_ties`
together, the item 26 build missed one finding and gave seven extra findings.
The item 27 build matched all 11. In total, it matched 812 findings on the demos
and 678 on the 82 test boards. There were no missed or extra findings and no
severity differences. KiCad's reporting limits prevented comparison of 222
further findings. We did not run the private board.

### Hole spacing and creepage

On 2026-12-25 the item 28 build matched 812 findings on 13 demos and 692
on 84 test boards. There were no missed or extra findings and no severity
differences. KiCad's limits prevented comparison of 222 other findings.
We used saved KiCad 10.0.9 reports and ran KiCad on the two new boards.
The item 27 build gave five extra findings on `hole_ties` and three on
`creep_ties`. The item 28 build matched all 14 findings on these boards.
The physical model gave the same reports as before on all 36 creepage
boards after removal of the run details. We did not run the private board.

We alternated the item 27 and item 28 Release builds on the same Mac.
Each build ran five times with `--threads 1 --all-track-errors --creepage-kicad`.
The table gives median CPU time in ms. Both increases were smaller than the
variation between runs. Other builds ran at the same time.

| Board | Item 27 | Item 28 | Change |
|---|---:|---:|---:|
| vme-wren | 515.692 | 520.154 | +0.9% |
| jetson-agx-thor-baseboard | 473.420 | 476.361 | +0.6% |

## Batch 7 (items 18, 80 and 83)

### Batch 7 after the custom pad and arc fixes, 2026-12-31

We built the parent and Batch 7 with GCC 13.4.0 in Release mode on Ubuntu
26.04 x86-64. Callgrind 3.26.0 counted one run per KiCad 10.0.9 demo with
one checker thread. The input hashes matched `tools/perf_budget.json`.
The budget uses GCC 13.3.0 and Callgrind 3.22.0.

| Board | Parent `91b89f44` | Batch 7 | Change from parent | Change from budget |
|---|---:|---:|---:|---:|
| video | 681,470,547 | 597,552,397 | −12.31% | −18.10% |
| vme-wren | 6,463,784,204 | 6,383,063,029 | −1.25% | −2.79% |
| jetson-agx-thor-baseboard | 5,411,504,788 | 6,047,547,064 | +11.75% | −0.59% |

Jetson used 636,042,276 more instructions than the parent. Its count was
36,032,819 instructions below the budget before the 2% allowance. Other
jobs shared the machine, so we did not compare elapsed times.

On the 13 demos and 320 fixtures, 8,332 findings matched. There were no
missed or extra findings and no severity differences. KiCad's limits
prevented comparison of 233 more findings. The report check matched
6,947 entries. An earlier run matched 6,946. KiCad named a different
item for one `track_on_post_machined_layer` finding on `backdrill`.
All 1,040 Linux reports for the fixtures and 200 generated boards were
identical with one and eight threads after removal of the run details.

The seven seeds that failed on 2026-12-31 and their reduced boards matched
KiCad 10.0.9. On the first run, 199 of the 200 fixed seeds and 161 of
the 166 saved seeds matched. For seeds 104090000 to 104090499, 498 of
500 matched on the first run. For each of the other eight seeds, KiCad
gave different results on repeated runs. One of those results matched
the original HyperDRC report in each case.

The 333 boards left 2,721 of 32,400 lines of `src` untested with GCC 13.4.0.
The baseline is 2,742 lines with GCC 13.3.0. The tests covered 32,908 of
34,066 C++ lines (96.60%) and 14,477 of 14,569 Python statements (99.37%).
For the changes from `91b89f44`, the tests covered 4,292 of 4,471 C++ lines
and 658 of 660 Python statements.

### Batch 7 before the custom pad and arc fixes, 2026-12-31

We built both revisions with GCC 13.4.0 in Release mode on Ubuntu 26.04
x86-64. Callgrind 3.26.0 counted one run per KiCad 10.0.9 demo with one
checker thread. The input files matched the hashes in `tools/perf_budget.json`.
The budget uses GCC 13.3.0 and Callgrind 3.22.0.

| Board | Parent `91b89f44` | Batch 7 | Change from parent | Change from budget |
|---|---:|---:|---:|---:|
| video | 681,499,997 | 599,064,782 | −12.10% | −17.90% |
| vme-wren | 6,463,810,836 | 6,383,822,382 | −1.24% | −2.78% |
| jetson-agx-thor-baseboard | 5,411,408,766 | 6,047,764,742 | +11.76% | −0.59% |

Jetson used 636,355,976 more instructions than the parent. The count was
157,486,738 instructions below the 2% failure threshold. The budgets did
not change. On Jetson the Clipper2 function `ExecuteInternal` used
376,594,867 instructions and `copper_necks` used 334,554,185. These are
counts in the functions themselves, excluding calls.

The 13 demos and 314 fixtures matched 8,305 findings with no missed or
extra findings and no severity differences. KiCad’s limits prevented
comparison of 233 more findings. The report check matched 6,921 entries.
The 327 boards left 2,724 lines of `src` untested with GCC 13.4.0.

### Before the rebase, 2026-12-30

On 2026-12-30, we ran Callgrind on x86-64 Ubuntu 24.04 with GCC 13.3.0,
Valgrind 3.22.0 and KiCad 10.0.9 demo boards. The counts include the new
checks and the changes to the board reader and polygon operations.
The differences below use the budgets in `tools/perf_budget.json`.

| Board | Instructions | Difference from budget |
|---|---:|---:|
| video | 620,682,723 | −14.93% |
| vme-wren | 6,514,752,297 | −0.79% |
| jetson-agx-thor-baseboard | 6,200,623,216 | +1.92% |

On Jetson, a single union of all copper on each layer used 8,531,419,603
instructions in the trial build. The final build shares scan lines between
copper groups, reuses edge storage and reads consecutive footprint lines
in one pass. It used 6,843,429 more instructions than the first Batch 7 build
on Jetson (+0.11%). The budgets did not change.

On native Ubuntu x86-64, the 13 demos and 272 fixtures gave 7,987 matched
findings. There were no missed findings, extra findings or severity
differences. The report comparison checked 6,642 findings. The 285 boards
left 2,727 lines of `src` untested with GCC 13.4.0. The baseline is 2,742
lines with GCC 13.3.0. The compiler version can affect this count.

The report check uses the HyperDRC report as a baseline for `neck_graphics`,
`curved_slivers` and `zone_footprints`. It compares the number, severity and
exclusion status of the new types in SARIF with KiCad. Each result must have
the state `unchanged`. The coverage check runs the same commands.

## Polygon sets (item 79)

The [polygon union report](research/polygon-union/README.md) gives the processor times
and the point and area comparisons with KiCad 10.0.9. The connection width and copper sliver checks use this module.

On 2026-12-25 we ran `tools/bench.py --no-kicad` on vme-wren on a busy M5 Max.
For three runs of each Apple Clang 21 Release build, median wall time was 14.614 s
at `1771e2a0` and 11.337 s with the module. The two CLI executables were byte-identical.
The spread from 9.915 s to 17.043 s shows the variation under load. These measurements
give no evidence of a change in checker speed.

## Item 99 on macOS

On 2026-12-25 we compared the Release builds before and after item 99 on the same Mac.
The base included item 98 on commit `1771e2a`. The table gives the median time of the
physical creepage stage in milliseconds. We ran each build 11 times with one thread
and alternated the order. Only `creep_groove` sets a minimum groove width. The earlier
physical model reported an incomplete check there.

| Board | Before | After | Change |
|---|---:|---:|---:|
| creep_groove | 789.099 | 636.567 | −19.3% |
| creep_slot | 1.002 | 0.969 | −3.3% |
| creep_npth_slot | 0.849 | 0.865 | +1.9% |

We also ran `tools/bench.py --no-kicad` three times per build on the 70 fixtures.
This tool selects the KiCad model. For each board we took the median internal time.
The median of those 70 times increased from 2.968 to 4.676 ms (+57.5%).
Other builds ran on the Mac. The median across boards for individual runs of the
same base varied from 1.482 to 8.298 ms. These times cannot isolate the cost of the
change.

## What KiCad finds that HyperDRC doesn't check

Every KiCad finding outside the comparison's scope (a type hyperdrc doesn't check, an item it
doesn't read or a schematic parity finding) is counted per board by `tools/bench.py` (`ledger`
in its JSON, by type and severity) and summed by family in a table under the comparison, so
the `kicad-compare` job's summary and artifact carry it on every run. From run 44312242400 on
`6d4ceb6` (KiCad 10.0.8, 13 demo boards and 11 fixture boards). KiCad stops at 199 findings
per type per board (499 for `clearance` and `unconnected_items`), so a count that includes a
board at the limit is a floor, marked ≥. This table predates the checks for
`via_dangling`, `track_dangling`, `unconnected_items`, `isolated_copper`,
`starved_thermal`, `zones_intersect` and `connection_width`. The rows
"Zone outlines" and "Neck width" below refer to the earlier run.

| Family | KiCad types (count) | Total | Boards |
|---|---|---:|---:|
| Library parity | `lib_footprint_issues` ≥1,139, `lib_footprint_mismatch` 1 | ≥1,140 | 13 |
| Silkscreen | `silk_overlap` ≥450, `silk_edge_clearance` 210, `silk_over_copper` 91 | ≥751 | 7 |
| Connectivity | `via_dangling` ≥321, `unconnected_items` 257, `track_dangling` 52, `isolated_copper` 10, `starved_thermal` 2 | ≥642 | 14 |
| Neck width | `connection_width` 193 | 193 | 1 |
| Text | `text_height` 39, `text_thickness` 28, `nonmirrored_text_on_back_layer` 16 | 83 | 5 |
| Solder mask | `solder_mask_bridge` 79 | 79 | 5 |
| Length and pairs | `length_out_of_range` 34, `diff_pair_gap_out_of_range` 28, `diff_pair_uncoupled_length_too_long` 6 | 68 | 1 |
| Courtyards | `courtyards_overlap` 47, `npth_inside_courtyard` 2, `pth_inside_courtyard` 2 | 51 | 6 |
| Padstack and footprint | `padstack_invalid` 24, `padstack` 13, `footprint_type_mismatch` 1 | 38 | 5 |
| Zone outlines | `zones_intersect` 14 | 14 | 3 |
| Other | `clearance` 2 | 2 | 1 |

It agrees with the count made by hand for [PLAN.md](PLAN.md) section 1.1 and adds two
`clearance` findings on One-Air-Max that the hand count missed: F2's pads against a copper
segment drawn inside that footprint on B.Cu, a footprint graphic on a copper layer. HyperDRC
finds these two since item 10 (2026-12-24).
This table is from before item 58 (2026-12-24). HyperDRC now checks `padstack`,
`padstack_invalid` and `through_hole_pad_without_hole`, so new tables do not count them, and the
family is `Footprint`.

## Stage times

`hyperdrc --timing` puts the time of each stage in the report, and `tools/bench.py` carries
them into its JSON (`hyperdrc_timing`). Measured on 2026-11-18 in a 2-core Intel Xeon 2.1 GHz
cloud container (not the benchmark VM above, and noisier: totals vary by about 10% from run to
run), the 10.0.8 demo files, 2 threads, `--all-track-errors`, the run with the lowest total of
five. Milliseconds:

| Stage | jetson-agx-thor-baseboard | vme-wren |
|---|---:|---:|
| map_file | 65.0 | 58.3 |
| scan | 94.2 | 117.7 |
| parse | 196.0 | 258.3 |
| build_board | 47.6 | 64.4 |
| read_fills | 105.5 | 151.2 |
| read_rules | 2.7 | 3.9 |
| *reading* | *511.0* | *653.8* |
| connectivity | 44.1 | 49.0 |
| area_classes | 0.0 | 9.6 |
| build_shapes | 16.6 | 45.5 |
| broad_phase | 2.5 | 3.2 |
| narrow_phase | 92.2 | 61.0 |
| zones | 113.5 | 178.1 |
| single_item_checks | 11.4 | 2.8 |
| keepouts | 8.0 | 2.3 |
| sort | 0.4 | 0.0 |
| *checking (`seconds`)* | *288.6* | *351.5* |
| write | 2.1 | 0.1 |
| **total** | **803.2** | **1008.3** |

Reading is about two thirds of the run on both, as the Callgrind profile in
[PLAN.md](PLAN.md) found; the serial `scan` alone is 12% of Jetson's run and 12% of vme-wren's.
The stages add up to the total within 0.3%. The timers themselves cost nothing measurable:
under Callgrind, video.kicad_pcb on one thread executes 731.96 million instructions against
731.81 million before (+0.02%), and the best of 30 interleaved Jetson runs is 0.768 s against
0.769 s.

### The reader of item 5, before and after

Measured on 2026-12-23 and 2026-12-24 on macOS 27.3 (18 cores, Apple clang 21, Release), with the
10.0.9 demo files. *Before* is commit `415a7b9`. **The host was very busy: the load average was
250 to 350.** Thus this section gives no wall times for the full run. It gives the instructions
that the whole process executed and its peak memory footprint (`/usr/bin/time -l`, the run with
the fewest instructions of three). The load of other programs changes these numbers very little.
They show the work that is saved, not the time.

| Board | Threads | Instructions before (10⁹) | After (10⁹) | Change | Peak footprint before (MB) | After (MB) |
|---|---:|---:|---:|---:|---:|---:|
| jetson-agx-thor-baseboard | 1 | 5.84 | 4.52 | -23% | 310 | 305 |
| jetson-agx-thor-baseboard | 2 | 5.84 | 4.96 | -15% | 310 | 311 |
| jetson-agx-thor-baseboard | 8 | 5.91 | 4.99 | -16% | 307 | 309 |
| vme-wren | 1 | 6.57 | 5.51 | -16% | 301 | 303 |
| vme-wren | 2 | 6.59 | 5.75 | -13% | 302 | 305 |
| vme-wren | 8 | 6.59 | 5.77 | -12% | 299 | 302 |

The footprint is almost the same, because the parser reads a private copy of the file, as before.
With more than one thread, the scan is a second pass over the items that are built, so the count
is higher than with one thread.

The private copy has a cost. An earlier version of this reader (commit `6dcc305`) mapped the file
and did not copy it. Its footprint was 225 to 235 MB, but a program that made the file shorter
during the run could stop HyperDRC with a bus error. The `map_file` stage on macOS, the best of
12 runs at a load average of about 150, in milliseconds:

| Board | Before | Mapped (`6dcc305`) | Two reads, compared (now) |
|---|---:|---:|---:|
| jetson-agx-thor-baseboard | 24 | 1.2 | 17.1 |
| vme-wren | 20 | 0.9 | 19.9 |

The second read is about 7 to 10 ms of this. It is there to find a change to the file that keeps
the size and the time of change.

The processor time of the scan alone, in one part, on the same busy host (the best of 15 runs, 5
for *before*):
20.5 ms against 50.9 ms on Jetson, and 12.9 ms against 43.2 ms on vme-wren.

**Still to measure, on an unloaded machine:** the stage times before and after, and the scan in 1
to 16 parts. The tables above this section, and the 0.66 s for Jetson, are from before this
change. The commands:

```bash
git worktree add ../hyperdrc-before 415a7b9
cmake -S ../hyperdrc-before -B build-before -DCMAKE_BUILD_TYPE=Release -DHD_BUILD_TESTS=OFF && cmake --build build-before
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
python3 tools/stage_compare.py --before build-before/hyperdrc --after build/hyperdrc \
  --repeat 15 --threads 1,2,4,8 --json stages.json jetson-agx-thor-baseboard.kicad_pcb vme-wren.kicad_pcb
HD_SCAN_BOARD=jetson-agx-thor-baseboard.kicad_pcb build/tests/hd_tests "[scan-benchmark]"
```

`tools/stage_compare.py` runs the two builds in turn, prints the load average, and fails if a
report differs.

## The record of each commit, and the instruction budget

The tables above were measured by hand. The `kicad-compare` job also measures each commit, with
`tools/bench_history.py`:

1. `record` counts the instructions that hyperdrc executes on three demo boards, under
   Callgrind. It writes `perf.json`: the counts, the stage times of each compared board (from
   `bench.json`), the commit, the machine and the tools. The file is in the job's artifact.
   Callgrind's profiles are there too (`perf-out/`). Open one with `callgrind_annotate`.
2. `check` compares the counts with `tools/perf_budget.json`. The job fails when a count is more
   than 2% above its budget. It also fails when it cannot compare: a board is missing, or its
   files are not the ones that the budget was measured on.
3. `self-test` counts `video` again with 5% more instructions, put in on purpose
   (`tools/perf_slowdown.c`). The job fails when the gate does not find them.

An instruction count is not a time. It does not show cache misses, or a processor that waits.
Measure times with `tools/bench.py`.

The first budget, for `415a7b9` with the 10.0.9 demo files (GCC 13.3.0, Valgrind 3.22, glibc
2.39, the versions of Ubuntu 24.04). Two runs each, in millions of instructions:

| Board | First run | Second run (the budget) | Difference |
|---|---:|---:|---:|
| video | 730.2 | 729.6 | 0.07% |
| vme-wren | 6,566.7 | 6,566.4 | 0.005% |
| jetson-agx-thor-baseboard | 6,083.5 | 6,083.6 | 0.001% |

These counts are from an x86-64 Ubuntu 24.04 container that ran under emulation on an Apple M5
Max, with much other work on the machine at the same time. They are not from the GitHub runner.
The load has no effect that these runs show on the counts, but no time from that session is
valid, and none is given here. An earlier count on an x86-64 machine agrees: `video` had 731.96
million instructions on 2026-11-18 (see *Stage times*), 0.3% from the budget.

The checker runs on one thread in this measurement. The reader uses each processor, up to 8,
and does not read `--threads`. On `video` (arm64), its counts for 2, 4 and 8 processors were
656.1, 656.8 and 656.0 million: a spread of 0.13%. One processor gave 596.5 million, because the
reader then has no threads. `record` thus stops on a machine with one processor.

**To change the budget:**

- Find the cause first. Compare the profile of the commit with the profile of `main`.
- Do not increase a budget to make the job green.
- Get `perf.json` from the artifact of the `kicad-compare` job. Then run
  `python3 tools/bench_history.py update --record perf.json --cause "the measured cause"`.
  The tool refuses an increase without a cause.
- Give the same cause, with its number, in the description of the pull request.
- Decrease the budget when a commit makes a count more than 2% smaller. The table in the job's
  summary says so. If you do not, a later slowdown can stay below the old budget.
- A new KiCad version can change the demo boards, and a new compiler can move a count with no
  change here. `check` names both. Measure the budget again, and give that as the cause.

### The reader of item 6

On 2026-12-25 we used the 10.0.9 demos on macOS 27.3 (18 cores, Apple Clang 21,
Release). The base was `1771e2a0` with the approved item 5 patch. Before this change,
we sampled the reader alone on Jetson with one thread. Of 6,110 samples, 3,576 were
in the parser. The samples included calls to grow node vectors. Polygon index
construction accounted for 400 samples at the top of the stack. This profile covers
file input and board construction. It excludes the checker.

We ran each build three times for each thread count. We reversed the order on the
second run. We used `--timing --all-track-errors` and wrote the report to standard
output. The one-minute load average was 339 to 379. **The machine was too busy to
measure the minimum time on an idle system.** The tables give local results only.
The targets of 500 ms for Jetson and 600 ms for vme-wren still need a test on the
benchmark machine.

The first table gives the lowest instruction count and the lowest peak memory
footprint from `/usr/bin/time -l`. We took each minimum separately. Instructions
are in billions and memory is in MB.

| Board | Threads | Instructions before | After | Change | Memory before | After |
|---|---:|---:|---:|---:|---:|---:|
| video | 1 | 0.689 | 0.588 | -14.65% | 53.2 | 48.4 |
| video | 8 | 0.729 | 0.622 | -14.61% | 55.7 | 52.5 |
| vme-wren | 1 | 5.606 | 5.132 | -8.45% | 301.7 | 254.2 |
| vme-wren | 8 | 5.856 | 5.364 | -8.40% | 302.1 | 268.6 |
| Jetson | 1 | 4.614 | 3.930 | -14.82% | 313.2 | 229.5 |
| Jetson | 8 | 5.092 | 4.423 | -13.14% | 312.1 | 237.5 |

Each cell below gives the time before and after the change, in ms. The stages
come from the run with the lowest `timing.total` for each build. Reading includes
file input and the scan. The last column gives the median total of the three runs.

| Board | Threads | Parse | Build board | Read fills | All reading | Best total | Median total |
|---|---:|---:|---:|---:|---:|---:|---:|
| video | 1 | 254.67 → 29.86 | 10.78 → 191.53 | 560.08 → 214.32 | 828.86 → 437.54 | 1375.16 → 722.33 | 1836.40 → 2236.45 |
| video | 8 | 23.61 → 32.60 | 113.32 → 5.04 | 257.66 → 37.58 | 409.33 → 95.18 | 551.70 → 430.02 | 829.78 → 628.64 |
| vme-wren | 1 | 3489.69 → 2122.72 | 1571.37 → 1340.42 | 5583.71 → 5189.99 | 10708.14 → 8909.42 | 18636.92 → 16458.91 | 19343.01 → 16867.81 |
| vme-wren | 8 | 915.71 → 633.83 | 1391.87 → 829.31 | 2449.07 → 651.59 | 4843.68 → 2322.50 | 6424.40 → 5742.67 | 9231.91 → 7461.60 |
| Jetson | 1 | 2714.44 → 2021.12 | 535.79 → 651.66 | 1966.78 → 2487.86 | 5236.39 → 5315.86 | 14166.24 → 13791.23 | 18912.95 → 15840.96 |
| Jetson | 8 | 1009.77 → 628.39 | 1305.46 → 393.53 | 2056.79 → 647.12 | 5021.61 → 2026.66 | 6479.35 → 3401.54 | 6486.82 → 5613.93 |

With one thread, the median total for video increased by 21.78%. On Jetson with
one thread, reading took 79.48 ms longer in the fastest full runs. With eight threads,
the median totals decreased by 24.24% on video, 19.18% on vme-wren and 13.46% on
Jetson. The load makes the size of each time change uncertain.

The item 5 and item 6 reports were identical on 69 test boards and 19 demos with
one and eight threads after removal of `seconds`, `threads` and `timing`. The exit
codes also matched. The comparison with KiCad 10.0.9 used new reports for the 69
test boards and saved reports for the 13 demos in the comparison suite. It matched
650 and 812 findings respectively. There were no missed findings, extra findings
or differences in severity.

### Peak resident memory (item 35)

On Linux and macOS, `tools/bench.py` gets the peak resident set size (RSS) of each
HyperDRC process from `wait4`. This excludes KiCad and earlier boards. The table
uses decimal MB. The JSON field `hyperdrc_peak_rss_bytes` gives bytes. A dash in the
table and `null` in JSON mean that the value is unavailable. The optional limit
applies to each board. The benchmark fails if a peak exceeds the limit or a value
is unavailable. The limit does not stop a running process.

To check the Jetson demo with a limit of 339 MB, use this command in the source
directory. Set `JETSON` to the path of the board file.

```sh
python3 tools/bench.py --hyperdrc build/hyperdrc --no-kicad --max-peak-rss-mb 339 \
    --json peak.json "$JETSON" -- --threads 8
```

On 2026-12-25 we compared item 6 with item 35 on the KiCad 10.0.9 demos. We used
macOS 27.3, 18 cores, Apple Clang 21, Release and eight threads. We ran each build
seven times with `--all-track-errors --creepage-kicad --timing`. We alternated the
order of the two builds. The table gives the median of each measurement.
The times are `timing.total` in ms.

| Board | File (bytes) | Peak RSS before (bytes) | Peak RSS after (bytes) | RSS change | Time before | Time after | Time change |
|---|---:|---:|---:|---:|---:|---:|---:|
| video | 5,818,113 | 55,050,240 | 47,136,768 | −14.38% | 499.030 | 62.939 | −87.39% |
| vme-wren | 69,638,531 | 272,138,240 | 200,556,544 | −26.30% | 3,273.244 | 3,890.821 | +18.87% |
| Jetson | 84,806,775 | 238,190,592 | 192,544,768 | −19.16% | 2,358.272 | 2,925.088 | +24.04% |

The target on Jetson is four times the file size (339,227,100 bytes). The largest
peak in the seven runs of item 35 was 195,411,968 bytes, or 2.30 times the file size.
The RSS values here and the peak memory footprint in the item 6 table are different
system measurements.

**The one-minute load average was 241 to 263.** The times varied widely. For
example, video took 29.909 to 1,055.367 ms with item 35. The slower runs on Jetson
and vme-wren need a repeat on an idle machine. In a separate test, the lowest
instruction counts in three runs with `/usr/bin/time -l` decreased by 0.10% on
video, 1.14% on vme-wren and 0.81% on Jetson.

After a change to handle a mapping at address zero, we repeated the comparison
three times. The load average was 314 to 324. The medians again show less memory
on all three boards. On Jetson the time change reversed.

| Board | Peak RSS before (bytes) | Peak RSS after (bytes) | Time before (ms) | Time after (ms) | Time change |
|---|---:|---:|---:|---:|---:|
| video | 55,312,384 | 47,316,992 | 853.894 | 114.853 | −86.55% |
| vme-wren | 271,368,192 | 203,030,528 | 5,157.171 | 6,306.331 | +22.28% |
| Jetson | 237,371,392 | 192,462,848 | 4,207.944 | 3,556.265 | −15.49% |

We also measured the storage of the item 6 reader on Jetson with one thread.
The three largest arrays or groups of arrays were the file copy (84,806,775 bytes),
the node arrays (74,604,320 bytes) and the polygon edge arrays (17,174,368 bytes).
We counted the capacity of the arrays in bytes. This excludes the allocator's
overhead. The tree had 928,322 nodes, including the root.
The polygon indexes used a further 6,411,836 bytes. Item 35 reserves space for
tracks and vias before it reads them. It releases the tree and file copy before
it builds the edges and indexes of zone fills.

The item 6 and item 35 reports and exit codes agreed on 69 test boards and 19
demos with one and eight threads. We removed only `seconds`, `threads` and `timing`
before the byte comparison. We compared the results with saved KiCad 10.0.9 reports
for the 69 test boards and 13 demos. We matched 650 and 812 findings respectively,
with no misses, extra findings or severity differences. KiCad's limits prevented
comparison of 222 more findings. All 82 runs passed the 339 MB limit.

### Item 30. Keep the item 5 scanner

On 2026-12-25 we measured the reader at `c616a647` (items 5 and 31) on an 18-core
Arm Mac with macOS 27.3, Apple Clang 21 and Release builds (NEON). We used the
KiCad 10.0.9 demos (`video`, `vme-wren` and `jetson-agx-thor-baseboard`). The
one-minute load average was 8.66 at the start and 38.13 at the end. A single
thread skips the scan stage.

**Scan share of read time.** For each of 15 runs of `load_board` we divided
`scan` by the sum of `map_file`, `scan`, `parse`, `build_board` and `read_fills`
(in milliseconds). The best column gives the run with the lowest read time.

| Board | Threads | Median read (ms) | Median scan (ms) | Median share | Best read (ms) | Scan in best (ms) | Best share |
|---|---:|---:|---:|---:|---:|---:|---:|
| video | 8 | 17.82 | 0.49 | 2.72% | 15.79 | 0.39 | 2.46% |
| vme-wren | 8 | 118.17 | 2.97 | 2.62% | 105.53 | 2.95 | 2.79% |
| jetson-agx-thor-baseboard | 2 | 217.09 | 11.09 | 9.00% | 101.83 | 9.83 | 9.65% |
| jetson-agx-thor-baseboard | 4 | 249.19 | 6.69 | 6.13% | 92.07 | 5.67 | 6.15% |
| jetson-agx-thor-baseboard | 8 | 97.52 | 4.69 | 4.34% | 88.11 | 3.19 | 3.62% |

On Jetson with eight threads (the default on this Mac), the median scan share
was **4.34%** and the share in the best run was **3.62%**. At two, four and
eight threads, both the median share and the best-run share on Jetson were below
the 10% limit in the plan.

We kept the production code unchanged. We also measured two separate NEON
bit-mask prototypes. Each prototype removed escaped quotes and used `vmull_p64`
to calculate the prefix XOR of the remaining quotes. Each tracked depth only on
parentheses outside strings. Both kept the same chunk boundaries and join code.
The **six-mask prototype** made separate masks for `(`, `)`, `"`, `\`, `\n` and
white space, and skipped blocks of white space alone. The **five-mask prototype**
loaded each 64-byte block one time into four NEON registers and made masks for
`(`, `)`, `"`, `\` and `\n` with no white-space mask. All runs gave the same
top-level element offsets and line numbers as the item 5 scanner.

We rotated the order of the three versions after each run. CPU time is process
time across all threads (in milliseconds).

**Scan only.** We loaded each file into memory first and timed the call that
finds the top-level elements. Each column gives the median of 15 runs per
version and thread count. One thread here means a direct call with one chunk.

| Board | Threads | CPU, item 5 | CPU, 6-mask | CPU, 5-mask | Elapsed, item 5 | Elapsed, 6-mask | Elapsed, 5-mask |
|---|---:|---:|---:|---:|---:|---:|---:|
| video | 1 | 1.384 | 1.315 | 1.044 | 1.384 | 1.337 | 1.045 |
| video | 8 | 1.688 | 1.639 | 1.339 | 0.467 | 0.470 | 0.409 |
| vme-wren | 1 | 12.942 | 11.523 | 8.686 | 12.977 | 11.687 | 8.717 |
| vme-wren | 8 | 13.409 | 13.717 | 10.525 | 3.075 | 2.490 | 3.324 |
| jetson-agx-thor-baseboard | 1 | 20.411 | 13.818 | 11.286 | 20.659 | 14.265 | 11.342 |
| jetson-agx-thor-baseboard | 8 | 20.324 | 16.013 | 12.883 | 2.908 | 2.468 | 1.984 |

**Full reader.** We measured `load_board` with eight threads for 15 runs per
version. We rotated the order of the three versions after each run. Elapsed time
is the sum of the five reader stages in each run. It excludes the DRC.

| Board | CPU med (item 5 / 6-mask / 5-mask) | Elapsed med (item 5 / 6-mask / 5-mask) | Elapsed best (item 5 / 6-mask / 5-mask) | Scan med (item 5 / 6-mask / 5-mask) |
|---|---:|---:|---:|---:|
| video | 33.22 / 32.64 / 33.45 | 19.34 / 20.26 / 20.04 | 18.08 / 17.61 / 17.44 | 0.55 / 0.59 / 0.51 |
| vme-wren | 172.08 / 174.55 / 182.43 | 175.64 / 170.46 / 190.15 | 108.32 / 109.12 / 108.09 | 2.77 / 2.35 / 1.94 |
| jetson-agx-thor-baseboard | 177.56 / 170.86 / 172.69 | 105.67 / 120.04 / 107.65 | 89.59 / 86.88 / 90.15 | 3.16 / 2.60 / 2.24 |

In isolation, the five-mask prototype decreased scan CPU time by 20.7% to 44.7%.
It decreased Jetson eight-thread scan elapsed time from 2.908 ms to 1.984 ms
(-31.8%). In the full reader, scan is only 2.6% to 4.3% of read time. The
five-mask prototype saved less than 1 ms on `jetson-agx-thor-baseboard` (3.16 ms
to 2.24 ms) and on `vme-wren` (2.77 ms to 1.94 ms). That saving is less than 1%
of the full read time. Neither prototype beat the item 5 scanner across the
three boards in median or best full-read time. We keep the item 5 scanner.

### Item 31. Coordinate conversion

On 2026-12-25, the item 5 reader spent 134 of 1,561 CPU samples (8.6%) in
`parse_number` on Jetson. This exceeds the 5% limit in the plan. We set a flag
during each call and sampled it with `ITIMER_PROF` at 1 ms intervals while one
thread loaded the board repeatedly. The timing runs below had no sampling code.

We used the KiCad 10.0.9 demos, macOS 27.3 on Arm, and Apple Clang 21 in Release mode.
The baseline was `1771e2a` with the approved item 5 patch (local commit `675e890`).
We measured one call to `load_board(path, nullptr, 1)` per process. This includes the
file checks and the construction of the board. It excludes the DRC and the destruction
of the board. We used `std::clock` for process CPU time and `proc_pid_rusage` for
instruction counts. Each column gives the median of six runs. We changed the order
of the two builds after each pair.

| Board | CPU ms before | CPU ms after | Change | Million instructions before | Million instructions after |
|---|---:|---:|---:|---:|---:|
| video | 34.80 | 29.72 | -14.6% | 521.0 | 431.4 |
| vme-wren | 230.01 | 200.25 | -12.9% | 3382.6 | 2752.4 |
| jetson-agx-thor-baseboard | 209.88 | 191.64 | -8.7% | 3067.2 | 2684.2 |

The 18-core host had a load average above 250. Elapsed times varied widely.
In the single run for report comparison, the one-thread Jetson read increased from
5.45 s to 7.56 s (+38.7%). The eight-thread read decreased from 3.61 s to 2.96 s.
Use an idle host to measure the change in elapsed time.

`tools/stage_compare.py --threads 1,8 --repeat 1` gave identical exit codes and reports
for both builds on 69 fixtures and 13 demos after removal of the run fields. A separate
comparison with `strtod` checked 7,146,980 numeric atoms in these boards and the four
board files in `fuzz/corpus`. All conversions agreed.

## Memory of large reports

A creepage rule on each pair of nets of a dense board gives the largest reports. Measured on
2026-12-23 and 2026-12-24 with the KiCad 10.0.9 demo files, 2 threads, one run each, on an
18-core Apple computer with 128 GB of memory. The values are the peak memory footprint of the
process (`/usr/bin/time -l`). Other work ran on the computer at the same time (load average 230
to 380). Thus the table gives no wall times. The processor time of the user mode is in brackets.

| Board and rules | Options | Findings | Before item 37 | After | After, `--max-per-type 199` |
|---|---|---:|---:|---:|---:|
| Jetson, 0.5 mm on each pair and 2 mm on `SYS_VIN_HV` | none | 900,103 | 2,198 MB (10.0 s) | 1,191 MB (8.9 s) | 703 MB (4.3 s) |
| | `--timing` | 900,103 | 3,278 MB (9.5 s) | 1,083 MB (13.2 s) | not measured |
| `video`, 1 mm on each pair | none | 250,671 | 399 MB (2.0 s) | 251 MB (1.8 s) | 123 MB (0.5 s) |
| | `--timing` | 250,671 | 985 MB (1.8 s) | 255 MB (2.8 s) | not measured |

- The same Jetson run with `--no-creepage` uses 310 MB.
- Before item 37, the checker kept the path of each search until the last search, and `--timing`
  kept two copies of the report text (687 MB each on Jetson).
- With `--timing` or `-v`, HyperDRC now formats the report two times. This is slower for a very
  large report. For a usual run it is not important: with `--timing`, the Jetson demo with its
  own rules executes 5,890.5 million instructions against 5,879.0 million before (+0.2%), and
  vme-wren 6,585.8 million against 6,593.5 million (median of three runs, one thread).
- The reports before and after are byte-identical without `seconds`, `threads` and `timing`.

## One check alone

`--only` lets the reader and the checker skip work (item 38 of [PLAN.md](PLAN.md)). Measured on
2026-12-24 on jetson-agx-thor-baseboard (the KiCad 10.0.9 demo file, 84.8 MB). *Before* is
`415a7b9`, the commit before item 38 and before item 10. The three commands ran in turn, 16 times
each, with `--threads 2 -q`, on an Apple M5 Max (18 cores, macOS 27.3, Apple clang 21, Release).

| Run | Instructions, least (millions) | CPU time, least (ms) | CPU time, median (ms) | Peak memory (MB) |
|---|---:|---:|---:|---:|
| Before, all checks | 5,817 | 465 | 481 | 305 |
| Item 38, all checks | 5,941 | 468 | 479 | 305 |
| Item 38, `--only clearance` | 5,564 | 423 | 444 | 301 |

- A run with `--only clearance` is not slower than the run before item 10: it executes 4% fewer
  instructions and uses 8% less CPU time (median).
- A run with all checks executes 2.1% more instructions than before. A part of this is the test in
  the scan that a quote is at the start of a token. The difference in CPU time is in the noise
  (0.6% more for the least time, 0.4% less for the median).
- Other work used the machine at the same time (load average about 210). Thus the wall times (medians
  1.6 s to 1.8 s) are not a measure of speed. Do not compare them with the other tables.
- The saving is small because `clearance` needs almost all the items that are read today. It will
  increase when the reader reads silkscreen, text and other items that `clearance` does not use.
  Measure again when item 10 is merged.

### Connectivity with zones (item 7)

Item 7 of [PLAN.md](PLAN.md) adds the zone fills to the connectivity pass and adds the
`dangling` stage. The table above is older than this change. These numbers are from 2026-12-24
on an Apple M5 Max, before (`d48a0c7`) and after. The other work on the computer was very high
(a load average of 230 to 240 on 18 cores), so wall times are not useful here. The table gives
the CPU time of one thread (the lowest of 20 runs; `dangling`: the lowest wall time of
6 runs) and the instructions of the full command with `--threads 1` (the lowest of 4 runs):

| | jetson-agx-thor-baseboard | vme-wren |
|---|---:|---:|
| connectivity, before (ms) | 19.1 | 26.0 |
| connectivity, after (ms) | 46.6 | 43.5 |
| dangling (ms) | 3.1 | 5.0 |
| full command, before (million instructions) | 5,890 | 6,628 |
| full command, after (million instructions) | 5,951 (+1.0%) | 6,499 (-2.0%) |

The pass is on one thread, so a run with many threads gets 20 to 30 ms longer on these boards.
The point-in-polygon test now skips the edges fully above or below the point first. That saves
most of the added work in the full command, because the zone checks use the same test.

### Missing connections (item 8)

On 2026-12-25, the median CPU time of the full command on one thread changed
from 527.4 to 512.7 ms on vme-wren (2.8% faster) and from 489.9 to 494.9 ms on
Jetson (1.0% slower). These are three runs of each Release build on macOS with
`bench.run_hyperdrc`, alternating the order of item 7 alone and items 7 and 8.
The machine was busy. The Jetson times overlap, so the change may be measurement noise.

## KiCad's own load and save

The action plugin saves the board before every check, so a check from KiCad's editor costs a
save plus hyperdrc's run. `tools/kicad_io_timing.py` times `pcbnew.LoadBoard` and
`pcbnew.SaveBoard` on the demo boards (best of three, into a temporary folder), in the
`kicad-compare` job (`kicad-io.json` in its artifact).

From run 44312242400 (`kicad-io.json`), on the GitHub Actions runner, not the benchmark VM:

| Board | File (MB) | KiCad load (s) | KiCad save (s) |
|---|---:|---:|---:|
| jetson-agx-thor-baseboard | 84.8 | 6.51 | 3.04 |
| vme-wren | 69.6 | 17.39 | 2.29 |
| video | 5.8 | 0.96 | 0.28 |
| tinytapeout-demo | 4.5 | 0.67 | 0.21 |

The save the plugin forces costs 2 to 3 s on the large boards, more than twice hyperdrc's whole
run on the same runner (0.85 s Jetson, 0.93 s vme-wren). vme-wren takes longer to load than
the larger Jetson file; this is not investigated here. The other demo boards are in the
artifact.

## Where the time goes

On the large boards the file is most of the cost: the Jetson board's 85 MB are 77% footprints
and 16% zone fills. hyperdrc builds only what it checks and reads fill coordinates with a
number-stream fast path; files of 4 MiB and more are split across threads (the 2-core VM gained
little from that before item 5). The checker itself uses multithreaded uniform grids. At the time
of the table above, most of the check on the MPS board was custom rule evaluation: its rules
require up to 8 mm between some nets, and the broad phase paired every shape with everything within
8 mm (1.6 million pairs). The next section gives the effect of the per-item margins.

The 0.6 s target for the Jetson board set in the plan for items 4 to 10 is missed on this VM:
0.66 s, against 0.27 s when only tracks, vias and the outline were read.

## Pairs tested with per-item margins

Item 4 of [PLAN.md](PLAN.md) gives each kind of item its own margin in the broad phase. This
table compares `415a7b9` (before) with that change. Measured on 2026-12-24 on an Apple M5 Max
(Apple clang 21, Release), KiCad 10.0.9's demo files, `--threads 1 --all-track-errors
--creepage-kicad`. The reports are identical on all 19 demo boards and all 39 boards of
`tests/kicad`, with one and with more threads.

| Board | Pairs, before | Pairs, after | Instructions, before (million) | Instructions, after (million) | After / before |
|---|---:|---:|---:|---:|---:|
| generated high voltage board | 1,553,080 | 33,959 | 1,873 | 307 | 0.16 |
| jetson-agx-thor-baseboard | 829,305 | 220,935 | 5,838 | 5,408 | 0.93 |
| vme-wren | 619,547 | 316,315 | 6,570 | 6,396 | 0.97 |
| CM5_MINIMA_3 | 104,264 | 17,283 | 503 | 426 | 0.85 |
| video | 47,912 | 44,752 | 781 | 783 | 1.00 |
| tinytapeout-demo | 19,121 | 13,159 | 525 | 525 | 1.00 |
| kit-dev-coldfire-xilinx_5213 | 18,988 | 16,836 | 324 | 325 | 1.01 |
| StickHub | 15,904 | 12,193 | 149 | 149 | 1.00 |
| One-Air-Max | 12,359 | 9,851 | 307 | 305 | 1.00 |
| RoyalBlue54L-Feather | 9,479 | 7,753 | 539 | 539 | 1.00 |

The instructions are those of the whole process, reading included. On the boards with few pairs
the difference is within the variation between runs (up to about 3%). The generated board is a
stand-in for the MPS board: 7,000 tracks, 12 copper layers and a net class that needs 8 mm. Its
numbers are not those of the MPS board.

**There are no times here.** Other work ran on the computer (load average 70 to 390 with 18
logical CPUs), so the times were not usable. The pair count of the MPS board and its check
time are not measured yet. The `mps-board` job prints both numbers.

## Item 32. Compile rule conditions once

On 2026-12-25 we compared the local item 4 build (`f4f8247`, its patch on
`1771e2a`) with item 32. Both builds used Apple Clang 21 in Release mode.
We used one checker thread, `--all-track-errors` and `--creepage-kicad`.
Each build ran five times. The order changed after each pair of runs.

On the Jetson demo, the share of checker samples in rule evaluation and constraint
resolution decreased from 14.0% (3,299 of 23,517) to 7.1% (1,049 of 14,712).
We used macOS `sample` at 1 ms intervals during five runs per build. We counted
main-thread samples in `run_drc` with a frame for condition evaluation, partial
evaluation, board preparation for conditions or constraint resolution. Each sample
counts once. These are wall-clock samples on a busy Mac. The Callgrind percentages
in section 1.2 of the plan use instructions across the full command on a different machine.

We measured CPU time and instructions for the check in a separate set of five runs
per build. A local test program read the process counters with `proc_pid_rusage`
before and after `run_drc`. We converted the sum of user and system time to ms
with `mach_timebase_info`. The table gives the medians. CPU time increased by
0.14% on vme-wren and by 2.22% on the board with four rules. It decreased by
2.21% on Jetson and by 17.90% on the board with 28 rules.

| Board | CPU before (ms) | CPU after (ms) | Before (million instructions) | After (million instructions) |
|---|---:|---:|---:|---:|
| video | 18.46 | 18.46 | 155.87 | 155.42 |
| vme-wren | 190.65 | 190.91 | 2,041.77 | 2,058.63 |
| Jetson | 124.53 | 121.78 | 1,121.53 | 1,077.65 |
| Generated high voltage, 4 rules | 9.87 | 10.09 | 90.16 | 76.58 |
| Generated high voltage, 28 rules | 22.97 | 18.86 | 356.18 | 193.96 |

We also ran `tools/compare_builds.py`. The table below gives median elapsed check
time from `seconds` and the smallest instruction count for the full command from
`/usr/bin/time -l`. The one-minute load average was 303 at the start and 327 at
the end on 18 logical CPUs. **The elapsed times include long waits for the CPU.**
For example, the median elapsed time on vme-wren increased by 13.0%.

| Board | Before (ms) | After (ms) | Before (million instructions) | After (million instructions) |
|---|---:|---:|---:|---:|
| video | 472.9 | 400.5 | 779.8 | 779.2 |
| vme-wren | 6,037.3 | 6,822.8 | 6,482.9 | 6,473.5 |
| Jetson | 2,593.2 | 2,498.5 | 5,473.7 | 5,438.7 |
| Generated high voltage, 4 rules | 168.8 | 109.5 | 323.5 | 310.0 |
| Generated high voltage, 28 rules | 284.0 | 253.4 | 672.7 | 509.2 |

For the last two rows we used `tools/compare_builds.py --write-high-voltage`.
For the last row we added 24 clearance rules with a 0.2 mm minimum. Each rule
used `A.NetName == 'SIGn*' && B.NetClass == 'Default'` with one integer from 1 to 24
in place of `n`. Both boards are public test data. We did not run the private board.

We compared the JSON reports from item 4 with one thread and item 32 with one
and eight threads. All 69 fixtures and 13 public demos gave identical bytes after
removal of `seconds` and `threads`. We ran without `--timing` and kept the pair counts.
The saved KiCad 10.0.9 reports gave 650 matches on fixtures and 812 on demos, with
no missed findings, extra findings or severity differences. KiCad's limits prevented
comparison of 222 more findings.

## Thread scaling on an 18-core Apple M5 Max (item 34)

Item 34 of [PLAN.md](PLAN.md) adds `tools/thread_sweep.py`. It runs `hyperdrc --timing`
across a list of thread counts and checks that reports agree after removing the run-specific
fields. Reading and Checking sum the stage medians in each group. Checking includes
`dangling` and `courtyards`. Formatting the report (`write`) counts toward the total only.
The sweep stops if it encounters a timing stage it cannot classify.

The tool lists every stage whose median exceeds 15% of the median total at eight threads,
before rounding for display. This list is independent of the configurable scaling flags.
In JSON, `over_15_pct_at_8_threads` is empty if no stage exceeds the limit and `null` if
the sweep skipped eight threads or the median total was zero.

Measured on 2026-12-25 on an Apple M5 Max (18 cores, Apple Clang 21, Release) at commit
`6771b35` with `--threads 1,2,4,8,12,16,18 --repeats 3 --all-track-errors` on the KiCad
10.0.9 demo files. **The host was busy during the sweep: the load average was 141.29,
113.87, 129.56 before the run and 101.53, 107.20, 125.68 after.** Wall times and stage
medians include time waiting for the CPU. This sweep was before item 6. Repeat it on
an idle host with item 6 before closing item 34.

### jetson-agx-thor-baseboard (84.8 MB)

| Threads | Total median (ms) | Wall median (ms) | Speedup (vs T=1) | Reading (ms) | Checking (ms) |
|---:|---:|---:|---:|---:|---:|
| 1 | 2774.0 | 2933.1 | 1.00x | 1779.4 | 1119.3 |
| 2 | 2020.9 | 2074.2 | 1.37x | 1289.2 | 474.1 |
| 4 | 1963.9 | 2045.8 | 1.41x | 1055.3 | 694.7 |
| 8 | 1445.1 | 1509.2 | 1.92x | 1197.6 | 154.2 |
| 12 | 1043.9 | 1060.1 | 2.66x | 583.9 | 382.4 |
| 16 | 932.4 | 1140.6 | 2.98x | 495.4 | 180.4 |
| 18 | 970.0 | 986.7 | 2.86x | 293.3 | 310.3 |

| Stage | T=1 ms (%) | T=2 ms (%) | T=4 ms (%) | T=8 ms (%) | T=12 ms (%) | T=16 ms (%) | T=18 ms (%) | Speedup (T=8) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `map_file` | 42.2 (1.5%) | 18.0 (0.9%) | 67.3 (3.4%) | 27.0 (1.9%) | 19.2 (1.8%) | 18.7 (2.0%) | 19.3 (2.0%) | 1.56x |
| `scan` | 0.0 (0.0%) | 19.6 (1.0%) | 45.0 (2.3%) | 15.2 (1.1%) | 6.6 (0.6%) | 5.3 (0.6%) | 4.5 (0.5%) | - |
| `parse` | 1115.7 (40.2%) | 623.6 (30.9%) | 355.1 (18.1%) | 144.0 (10.0%) | 79.6 (7.6%) | 189.2 (20.3%) | 88.3 (9.1%) | 7.75x |
| `build_board` | 104.1 (3.8%) | 136.7 (6.8%) | 105.6 (5.4%) | 403.6 (27.9%) | 93.0 (8.9%) | 161.7 (17.3%) | 60.8 (6.3%) | 0.26x |
| `read_fills` | 516.6 (18.6%) | 490.5 (24.3%) | 481.6 (24.5%) | 607.1 (42.0%) | 384.8 (36.9%) | 119.9 (12.9%) | 119.7 (12.3%) | 0.85x |
| `connectivity` | 121.8 (4.4%) | 347.3 (17.2%) | 215.0 (10.9%) | 87.4 (6.0%) | 294.6 (28.2%) | 82.1 (8.8%) | 234.7 (24.2%) | 1.39x |
| `build_shapes` | 42.9 (1.5%) | 7.2 (0.4%) | 99.6 (5.1%) | 8.0 (0.6%) | 25.6 (2.4%) | 11.7 (1.3%) | 18.8 (1.9%) | 5.35x |
| `broad_phase` | 2.6 (0.1%) | 2.0 (0.1%) | 45.5 (2.3%) | 2.1 (0.1%) | 2.1 (0.2%) | 1.9 (0.2%) | 2.0 (0.2%) | 1.27x |
| `narrow_phase` | 342.1 (12.3%) | 18.4 (0.9%) | 39.7 (2.0%) | 22.4 (1.5%) | 6.5 (0.6%) | 13.5 (1.4%) | 7.1 (0.7%) | 15.29x |
| `zones` | 516.2 (18.6%) | 82.5 (4.1%) | 280.1 (14.3%) | 23.4 (1.6%) | 41.6 (4.0%) | 40.5 (4.3%) | 35.3 (3.6%) | 22.03x |
| `single_item_checks` | 89.6 (3.2%) | 4.5 (0.2%) | 8.5 (0.4%) | 6.5 (0.5%) | 4.5 (0.4%) | 25.0 (2.7%) | 8.4 (0.9%) | 13.74x |
| `keepouts` | 3.9 (0.1%) | 12.0 (0.6%) | 6.2 (0.3%) | 4.3 (0.3%) | 7.5 (0.7%) | 5.5 (0.6%) | 3.9 (0.4%) | 0.92x |

### vme-wren (69.6 MB)

| Threads | Total median (ms) | Wall median (ms) | Speedup (vs T=1) | Reading (ms) | Checking (ms) |
|---:|---:|---:|---:|---:|---:|
| 1 | 2669.4 | 2691.4 | 1.00x | 1444.3 | 1291.7 |
| 2 | 1665.1 | 1678.7 | 1.60x | 898.4 | 495.2 |
| 4 | 1389.2 | 1412.1 | 1.92x | 1094.6 | 308.6 |
| 8 | 1696.6 | 1712.3 | 1.57x | 887.4 | 797.2 |
| 12 | 1957.4 | 1973.2 | 1.36x | 1297.5 | 494.1 |
| 16 | 1647.2 | 1661.6 | 1.62x | 889.9 | 637.4 |
| 18 | 1586.3 | 1600.7 | 1.68x | 1058.2 | 325.5 |

| Stage | T=1 ms (%) | T=2 ms (%) | T=4 ms (%) | T=8 ms (%) | T=12 ms (%) | T=16 ms (%) | T=18 ms (%) | Speedup (T=8) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `map_file` | 15.3 (0.6%) | 16.1 (1.0%) | 24.8 (1.8%) | 15.3 (0.9%) | 16.3 (0.8%) | 15.2 (0.9%) | 15.2 (1.0%) | 1.00x |
| `scan` | 0.0 (0.0%) | 12.8 (0.8%) | 9.5 (0.7%) | 4.0 (0.2%) | 5.1 (0.3%) | 5.4 (0.3%) | 3.8 (0.2%) | - |
| `parse` | 426.9 (16.0%) | 342.8 (20.6%) | 265.2 (19.1%) | 130.4 (7.7%) | 319.2 (16.3%) | 58.2 (3.5%) | 49.2 (3.1%) | 3.27x |
| `build_board` | 570.7 (21.4%) | 29.8 (1.8%) | 62.1 (4.5%) | 87.4 (5.2%) | 430.8 (22.0%) | 147.7 (9.0%) | 95.0 (6.0%) | 6.53x |
| `read_fills` | 429.8 (16.1%) | 495.3 (29.7%) | 731.4 (52.7%) | 648.7 (38.2%) | 524.5 (26.8%) | 661.6 (40.2%) | 893.2 (56.3%) | 0.66x |
| `connectivity` | 286.6 (10.7%) | 297.0 (17.8%) | 211.8 (15.2%) | 381.6 (22.5%) | 265.1 (13.5%) | 158.3 (9.6%) | 182.9 (11.5%) | 0.75x |
| `area_classes` | 7.5 (0.3%) | 7.4 (0.4%) | 7.5 (0.5%) | 33.3 (2.0%) | 23.4 (1.2%) | 87.5 (5.3%) | 7.5 (0.5%) | 0.23x |
| `build_shapes` | 107.5 (4.0%) | 74.2 (4.5%) | 24.1 (1.7%) | 193.6 (11.4%) | 120.9 (6.2%) | 267.0 (16.2%) | 99.2 (6.3%) | 0.56x |
| `broad_phase` | 2.9 (0.1%) | 3.4 (0.2%) | 2.9 (0.2%) | 72.9 (4.3%) | 7.9 (0.4%) | 47.2 (2.9%) | 3.0 (0.2%) | 0.04x |
| `narrow_phase` | 53.0 (2.0%) | 14.1 (0.8%) | 16.0 (1.2%) | 39.0 (2.3%) | 12.3 (0.6%) | 29.1 (1.8%) | 3.3 (0.2%) | 1.36x |
| `zones` | 830.7 (31.1%) | 94.1 (5.6%) | 42.8 (3.1%) | 71.3 (4.2%) | 61.2 (3.1%) | 31.1 (1.9%) | 26.1 (1.6%) | 11.65x |
| `single_item_checks` | 1.6 (0.1%) | 3.3 (0.2%) | 1.6 (0.1%) | 1.6 (0.1%) | 1.6 (0.1%) | 1.6 (0.1%) | 1.6 (0.1%) | 0.98x |
| `keepouts` | 1.8 (0.1%) | 1.7 (0.1%) | 1.9 (0.1%) | 3.8 (0.2%) | 1.8 (0.1%) | 15.5 (0.9%) | 1.8 (0.1%) | 0.46x |

### Causes of stages that do not scale at `6771b35`

The parallel stages (`parse` in `src/sexpr.cpp` / `src/sexpr_parallel.hpp`, `narrow_phase`
in `src/drc.cpp:run_drc` and `zones` in `src/drc.cpp:run_drc`) scale strongly across
threads. The remaining stages do not scale on `6771b35` for the following reasons:

- `read_fills` (42.0% on Jetson, 38.2% on vme-wren at 8 threads): `Loader::read_zone` in
  `src/board.cpp` parses `(filled_polygon ...)` coordinate streams and builds `Polygon`
  edge grids serially on one thread. Item 6 (PR #32) already parallelizes this stage.
- `build_board` (27.9% on Jetson, 5.2% on vme-wren at 8 threads): `Loader::load` in
  `src/board.cpp` walks top-level `SNode` children serially on one thread to build tracks,
  vias, footprints, pads and zones. Item 6 runs work on zone fills in parallel.
  The top-level loop in `Loader::load` still runs on one thread.
- `connectivity` (6.0% on Jetson, 22.5% on vme-wren at 8 threads): `compute_connectivity`
  in `src/connectivity.cpp` (called via `Checker::timed_connectivity` in `src/drc.cpp`)
  runs contact grid construction, union-find propagation and copper flashing on one thread.
  The sweep does not show how much the host load changed the 22.5% share. Measure
  each stage again at eight threads to check the 15% limit in item 34.
- `build_shapes` (0.6% on Jetson, 11.4% on vme-wren), `area_classes` (2.0% on vme-wren)
  and `broad_phase` (0.1% on Jetson, 4.3% on vme-wren): `Checker::build_shapes`,
  `Checker::Checker` area evaluation and `Grid::Grid` in `src/drc.cpp` run on one thread.
- `map_file` (`FileText` in `src/file_text.cpp` and `load_board` in `src/board.cpp`),
  `read_rules` (`src/cli.cpp`), `single_item_checks`, `keepouts`, `sort` (`src/drc.cpp`)
  and `write` (`src/report.cpp`): single-threaded I/O, rule setup and post-processing stages,
  each at or below 2% of total runtime at 8 threads.
- `scan` (`src/scan.cpp`): skipped at `T=1` (0 ms) and runs in parallel at `T >= 2`
  (scaling from 19.6 ms at `T=2` to 4.5 ms at `T=18` on Jetson).

## Link-time and profile-guided optimisation (item 36)

Measured on 2026-12-25 on an Apple M5 Max (18 logical CPUs, Apple clang 21.0.0, commit
`6771b35`, KiCad 10.0.9 demo files). Each run used `--timing -q` under `/usr/bin/time -l`
and rotated the order of the five builds in each round after one warmup round.

- **base:** default Release (`-O3 -DNDEBUG -ffp-contract=off -Werror`).
- **lto-thin:** Release with `-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON` (`-flto=thin`).
- **lto-full:** Release with full LTO (`-flto`).
- **pgo:** Release with Clang instrumentation PGO (`-fprofile-instr-use`).
- **lto-pgo:** Release with `-flto=thin` and Clang instrumentation PGO.

**PGO training corpus:** strictly the 69 fixture boards in `tests/kicad/` and 200 generated
boards (`seeds 0:200` from `tools/parity_fuzz.py`), each run in default mode (`--threads 1`)
and KiCad mode (`--threads 4 --all-track-errors --creepage-kicad`), for 538 runs total, merged
with `xcrun llvm-profdata merge`. No demo board and no private board was used for training.

### Decision

Keep LTO and PGO **off by default** in Release builds (`-DHD_LTO=OFF`). Plan item 36 keeps an
optimisation in the default release build only if it is at least 5% faster on
`jetson-agx-thor-baseboard`. None of the four optimised builds reached 5% in CPU time,
hardware cycles, or retired instructions on Jetson (best was 3.2% to 4.1% faster at 1 thread
and 2.0% to 3.8% in CPU/cycles at 8 threads). In addition, PGO trained on small boards
(< 4 MiB) increased retired instructions on 8-thread Jetson (+0.78% to +1.51%) because the
4 MiB parallel reader path did not run during training.

`CMakeLists.txt` exposes `-DHD_LTO=ON` as an opt-in CMake option (failing closed when IPO/LTO
is unsupported). Because MSVC 19.52 miscompiled `closest_polygons` (`src/polygon.cpp`) at
`/O2`, any release optimisation requires a byte-identical report proof. The `lto-reports` job
in `.github/workflows/ci.yml` builds Release and `-DHD_LTO=ON` and verifies byte-identical
reports across all fixture boards and 200 generated boards.

### 20-round rotated confirmation on `jetson-agx-thor-baseboard`

CPU times come from `os.wait4` (`ru_utime + ru_stime`, microsecond resolution); wall times
come from `timing.total`; instructions and cycles come from `/usr/bin/time -l`. Host 1-minute
load average was 22.9 to 17.5 during the 1-thread block and 17.5 to 20.4 during the 8-thread
block.

| Threads | Build | CPU med (s) | CPU min (s) | dCPU | Wall med (s) | Wall min (s) | dWall | Insn (M) | dInsn | Cycles (M) | dCycles |
|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | base | 0.2368 | 0.2268 | 0.00% | 0.2307 | 0.2228 | 0.00% | 4,048.6 | 0.00% | 981.8 | 0.00% |
| 1 | lto-thin | 0.2328 | 0.2265 | -1.68% | 0.2278 | 0.2206 | -1.27% | 4,041.5 | -0.18% | 969.6 | -1.25% |
| 1 | lto-full | 0.2341 | 0.2239 | -1.17% | 0.2284 | 0.2205 | -1.00% | 4,019.3 | -0.72% | 973.1 | -0.89% |
| 1 | pgo | 0.2280 | 0.2183 | -3.73% | 0.2217 | 0.2145 | -3.91% | 3,904.2 | -3.57% | 946.0 | -3.65% |
| 1 | lto-pgo | 0.2292 | 0.2190 | -3.24% | 0.2224 | 0.2152 | -3.59% | 3,868.6 | -4.45% | 941.5 | -4.11% |
| 8 | base | 0.3419 | 0.3173 | 0.00% | 0.1963 | 0.1549 | 0.00% | 4,597.0 | 0.00% | 1,416.3 | 0.00% |
| 8 | lto-thin | 0.3351 | 0.3079 | -1.99% | 0.2052 | 0.1477 | +4.53% | 4,585.0 | -0.26% | 1,380.4 | -2.53% |
| 8 | lto-full | 0.3311 | 0.3193 | -3.17% | 0.1754 | 0.1554 | -10.64% | 4,537.1 | -1.30% | 1,361.9 | -3.84% |
| 8 | pgo | 0.3397 | 0.3089 | -0.64% | 0.1962 | 0.1490 | -0.09% | 4,666.4 | +1.51% | 1,380.1 | -2.55% |
| 8 | lto-pgo | 0.3334 | 0.3091 | -2.51% | 0.1830 | 0.1458 | -6.79% | 4,632.9 | +0.78% | 1,374.9 | -2.92% |

Note: the 8-thread wall medians reflect scheduler contention under host load 17.5 to 20.4
(compare the 8-thread best wall times: 0.1549 s base vs 0.1554 s lto-full, +0.3%, and
0.1458 s lto-pgo, -5.9%, while CPU time changed by -3.17% and -2.51%).

### 10-round rotated series on three demo boards

Measured before the 20-round Jetson confirmation while host 1-minute load average fell from
46.3 to 25.0. CPU times here come from `/usr/bin/time -l` (`user + sys`, 10 ms granularity);
instructions and cycles are exact hardware counter medians.

| Board | Threads | Load (1m) | Build | CPU med (s) | Wall med (s) | Insn (M) | dInsn | Cycles (M) | dCycles |
|---|---:|---|---|---:|---:|---:|---:|---:|---:|
| jetson-agx-thor-baseboard | 1 | 46.3 -> 39.4 | base | 0.280 | 0.319 | 4,053.8 | 0.00% | 1,114.0 | 0.00% |
| jetson-agx-thor-baseboard | 1 | 46.3 -> 39.4 | lto-thin | 0.275 | 0.314 | 4,047.7 | -0.15% | 1,110.7 | -0.29% |
| jetson-agx-thor-baseboard | 1 | 46.3 -> 39.4 | lto-full | 0.260 | 0.267 | 4,021.6 | -0.79% | 1,056.7 | -5.14% |
| jetson-agx-thor-baseboard | 1 | 46.3 -> 39.4 | pgo | 0.265 | 0.310 | 3,910.6 | -3.53% | 1,079.1 | -3.13% |
| jetson-agx-thor-baseboard | 1 | 46.3 -> 39.4 | lto-pgo | 0.260 | 0.279 | 3,873.9 | -4.44% | 1,084.9 | -2.61% |
| jetson-agx-thor-baseboard | 8 | 39.4 -> 35.0 | base | 0.330 | 0.168 | 4,594.3 | 0.00% | 1,356.7 | 0.00% |
| jetson-agx-thor-baseboard | 8 | 39.4 -> 35.0 | lto-thin | 0.320 | 0.166 | 4,586.0 | -0.18% | 1,354.3 | -0.18% |
| jetson-agx-thor-baseboard | 8 | 39.4 -> 35.0 | lto-full | 0.330 | 0.168 | 4,537.2 | -1.24% | 1,346.6 | -0.75% |
| jetson-agx-thor-baseboard | 8 | 39.4 -> 35.0 | pgo | 0.320 | 0.166 | 4,673.5 | +1.72% | 1,341.0 | -1.15% |
| jetson-agx-thor-baseboard | 8 | 39.4 -> 35.0 | lto-pgo | 0.320 | 0.165 | 4,635.5 | +0.90% | 1,350.0 | -0.50% |
| vme-wren | 1 | 35.0 -> 27.4 | base | 0.310 | 0.315 | 5,208.2 | 0.00% | 1,273.5 | 0.00% |
| vme-wren | 1 | 35.0 -> 27.4 | lto-thin | 0.300 | 0.308 | 5,141.8 | -1.27% | 1,253.5 | -1.58% |
| vme-wren | 1 | 35.0 -> 27.4 | lto-full | 0.310 | 0.312 | 5,133.1 | -1.44% | 1,257.5 | -1.26% |
| vme-wren | 1 | 35.0 -> 27.4 | pgo | 0.300 | 0.299 | 4,974.9 | -4.48% | 1,211.0 | -4.91% |
| vme-wren | 1 | 35.0 -> 27.4 | lto-pgo | 0.295 | 0.300 | 4,928.0 | -5.38% | 1,212.3 | -4.81% |
| vme-wren | 8 | 27.4 -> 24.1 | base | 0.360 | 0.206 | 5,489.7 | 0.00% | 1,490.1 | 0.00% |
| vme-wren | 8 | 27.4 -> 24.1 | lto-thin | 0.340 | 0.200 | 5,419.3 | -1.28% | 1,467.3 | -1.53% |
| vme-wren | 8 | 27.4 -> 24.1 | lto-full | 0.335 | 0.199 | 5,400.9 | -1.62% | 1,453.6 | -2.45% |
| vme-wren | 8 | 27.4 -> 24.1 | pgo | 0.330 | 0.195 | 5,384.2 | -1.92% | 1,436.5 | -3.60% |
| vme-wren | 8 | 27.4 -> 24.1 | lto-pgo | 0.345 | 0.199 | 5,335.7 | -2.80% | 1,454.3 | -2.40% |
| video | 1 | 24.1 -> 24.6 | base | 0.035 | 0.045 | 673.3 | 0.00% | 178.8 | 0.00% |
| video | 1 | 24.1 -> 24.6 | lto-thin | 0.030 | 0.042 | 671.6 | -0.26% | 173.1 | -3.17% |
| video | 1 | 24.1 -> 24.6 | lto-full | 0.030 | 0.043 | 666.8 | -0.96% | 176.3 | -1.41% |
| video | 1 | 24.1 -> 24.6 | pgo | 0.030 | 0.041 | 648.0 | -3.76% | 170.8 | -4.45% |
| video | 1 | 24.1 -> 24.6 | lto-pgo | 0.030 | 0.041 | 641.8 | -4.68% | 167.6 | -6.24% |
| video | 8 | 24.6 -> 25.0 | base | 0.050 | 0.036 | 716.5 | 0.00% | 241.6 | 0.00% |
| video | 8 | 24.6 -> 25.0 | lto-thin | 0.050 | 0.038 | 713.5 | -0.42% | 239.0 | -1.05% |
| video | 8 | 24.6 -> 25.0 | lto-full | 0.050 | 0.037 | 708.5 | -1.12% | 237.3 | -1.77% |
| video | 8 | 24.6 -> 25.0 | pgo | 0.045 | 0.035 | 705.7 | -1.51% | 233.6 | -3.29% |
| video | 8 | 24.6 -> 25.0 | lto-pgo | 0.045 | 0.036 | 697.5 | -2.66% | 234.2 | -3.06% |

### Byte-identical report proof

Every optimised build (`lto-thin`, `lto-full`, `pgo`, and `lto-pgo`) matched `base` with **0
byte differences** (after removing `seconds` and `threads`) across:

- All 69 fixture boards in `tests/kicad/` and 200 generated boards (`seeds 0:200`), in both
  `default` and `kicad` modes and with both `--threads 1` and `--threads 8` (539 bundle files
  per build via `tools/platform_reports.py`).
- All 13 KiCad 10.0.9 demo boards in both `default` and `kicad` modes and with both
  `--threads 1` and `--threads 8` (260 runs across the 5 builds).

## GPU broad phase: go or no-go (item 39)

Item 39 of [PLAN.md](PLAN.md) asks whether a GPU broad phase is worth a prototype. The plan
sets two gates:

1. Start only if the pair search is the largest stage after items 4 and 33.
2. Build a prototype only if the end-to-end estimate for `vme-wren` is at least 2 times faster.

**Decision: no-go.** Neither gate is met. We keep the CPU uniform-grid broad phase and do not
build a GPU prototype. Production code does not change.

### CPU pair-search throughput and stage shares

Measured on 2026-12-25 on an Apple M5 Max (18 logical CPUs: 6 performance and 12 efficiency
cores, 128 GB unified memory) with Apple Clang 21.0.0 (`-O3`, Release) on KiCad 10.0.9 demo
boards (`--all-track-errors --creepage-kicad --timing`).

Because other work ran on the host (1-minute load average 54.8 to 86.0 on 18 logical CPUs), we
measured both load-independent 1-thread process CPU time and wall-clock time at 1 and 8
threads.

**1-thread process CPU time (`6771b35`, median of 5 runs with `CLOCK_PROCESS_CPUTIME_ID`; host
load average 54.84 to 62.78):**

| Board | Shapes | Candidate pairs | `broad_phase` (ms) | `narrow_phase` (ms) | `zones` (ms) | `connectivity` (ms) | Check (ms) | Read (ms) | Total (ms) | `broad_phase` share (check / total) | `broad + narrow` share (check / total) | `broad_phase` throughput | `broad + narrow` throughput |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| video | 12,600 | 44,752 | 0.451 | 2.910 | 9.181 | 5.051 | 19.70 | 33.61 | 53.33 | 2.29% / 0.85% | 17.06% / 6.30% | 99.2 M pairs/s | 13.3 M pairs/s |
| vme-wren | 47,164 | 316,314 | 3.093 | 25.652 | 105.706 | 28.430 | 197.63 | 757.16 | 954.82 | 1.57% / 0.32% | 14.55% / 3.01% | 102.3 M pairs/s | 11.0 M pairs/s |
| jetson-agx-thor-baseboard | 34,039 | 220,935 | 2.183 | 19.646 | 74.026 | 22.496 | 134.84 | 374.95 | 511.00 | 1.62% / 0.43% | 16.19% / 4.27% | 101.2 M pairs/s | 10.1 M pairs/s |

The pair search is not the largest stage on any tested board:

- End to end, file reading is 63.0% to 79.3% of total 1-thread CPU time (`757.2 ms` of
  `954.8 ms` on `vme-wren`; `375.0 ms` of `511.0 ms` on `jetson-agx-thor-baseboard`).
- Inside checking (`run_drc`), `zones` is the largest stage (46.6% to 54.9% of check CPU
  time), followed by `connectivity` (14.4% to 25.6%).
- `broad_phase` is 1.57% to 2.29% of check time and 0.32% to 0.85% of total time. Even
  `broad_phase + narrow_phase` together is 14.55% to 17.06% of check time and 3.01% to 6.30%
  of total time.
- With the item 33 narrow-phase batch experiment enabled (`-DHD_BATCH_PAIRS=ON`, measured on
  the same Mac), 1-thread `narrow_phase` CPU time decreased further from `24.1 ms` to `17.8 ms`
  on `vme-wren` (9.8% of check time) and from `18.0 ms` to `13.7 ms` on
  `jetson-agx-thor-baseboard` (11.2% of check time), which reduces the pair-search share
  further.

**Wall-clock runs at 1 and 8 threads (`6771b35` and the item 33 `-DHD_BATCH_PAIRS=ON` build on
item 4 `5ef4ce6`, median / best of 7 runs; host load average 85.98 at start and 71.09 at end
on 18 logical CPUs):**

| Build | Board | Threads | `broad_phase` med / best (ms) | `narrow_phase` med / best (ms) | Check med / best (ms) | Total med / best (ms) | `broad + narrow` best throughput |
|---|---|---:|---:|---:|---:|---:|---:|
| `main` (`6771b35`) | video | 1 | 0.53 / 0.45 | 3.03 / 2.84 | 37.80 / 19.01 | 78.76 / 52.46 | 13.6 M pairs/s |
| `main` (`6771b35`) | video | 8 | 0.52 / 0.45 | 3.66 / 0.62 | 50.34 / 13.64 | 136.98 / 46.46 | 42.0 M pairs/s |
| `main` (`6771b35`) | vme-wren | 1 | 3.78 / 2.24 | 364.52 / 52.43 | 2,172.83 / 1,244.50 | 2,949.32 / 2,244.04 | 5.8 M pairs/s |
| `main` (`6771b35`) | vme-wren | 8 | 11.05 / 2.74 | 15.47 / 4.47 | 472.46 / 191.06 | 1,328.84 / 1,120.89 | 43.9 M pairs/s |
| `main` (`6771b35`) | jetson-agx-thor-baseboard | 1 | 2.06 / 1.82 | 83.29 / 27.66 | 855.36 / 587.57 | 1,844.94 / 1,240.82 | 7.5 M pairs/s |
| `main` (`6771b35`) | jetson-agx-thor-baseboard | 8 | 2.41 / 1.70 | 13.54 / 6.58 | 310.16 / 81.90 | 1,000.61 / 335.67 | 26.7 M pairs/s |
| item 33 (`-DHD_BATCH_PAIRS=ON`) | video | 1 | 0.49 / 0.44 | 2.07 / 1.93 | 20.05 / 19.11 | 74.39 / 53.42 | 18.9 M pairs/s |
| item 33 (`-DHD_BATCH_PAIRS=ON`) | video | 8 | 0.47 / 0.44 | 1.86 / 0.60 | 18.11 / 14.04 | 81.92 / 50.02 | 43.1 M pairs/s |
| item 33 (`-DHD_BATCH_PAIRS=ON`) | vme-wren | 1 | 2.90 / 2.74 | 36.67 / 19.67 | 862.40 / 455.62 | 1,659.25 / 988.42 | 14.1 M pairs/s |
| item 33 (`-DHD_BATCH_PAIRS=ON`) | vme-wren | 8 | 3.09 / 2.96 | 12.87 / 2.79 | 564.87 / 198.53 | 1,910.17 / 1,080.82 | 54.9 M pairs/s |
| item 33 (`-DHD_BATCH_PAIRS=ON`) | jetson-agx-thor-baseboard | 1 | 2.62 / 1.72 | 33.20 / 13.28 | 775.26 / 495.20 | 1,698.49 / 1,592.75 | 14.7 M pairs/s |
| item 33 (`-DHD_BATCH_PAIRS=ON`) | jetson-agx-thor-baseboard | 8 | 2.91 / 2.23 | 28.63 / 5.37 | 432.07 / 363.27 | 1,638.00 / 908.84 | 29.1 M pairs/s |

The median wall-clock times include waits for CPU time on the loaded host. Even so, `broad_phase`
is 0.2% to 2.6% of check wall-clock time across all 12 rows.

### End-to-end GPU broad-phase estimate for `vme-wren`

These figures are analytical estimates, not measurements from a GPU implementation.

To run the broad phase on a GPU and feed the CPU narrow phase, HyperDRC must pack each shape
(64-bit box `32 B`, layer mask `8 B`, net `4 B`, kind/flags `4 B`: `48 B` per shape, or `32 B`
with outward-rounded 32-bit boxes), execute the grid or sweep kernels plus a deterministic
pair sort, and return the candidate pairs (`8 B` per pair of 32-bit indices). The CPU grid
does not materialize a pair buffer; it streams candidates directly from cache into the narrow
phase.

- `vme-wren` (`47,164` shapes, `316,314` pairs): `2.26 MB` input (`1.51 MB` with 32-bit boxes)
  and `2.53 MB` candidate-pair output.
- `jetson-agx-thor-baseboard` (`34,039` shapes, `220,935` pairs): `1.63 MB` input (`1.09 MB`
  with 32-bit boxes) and `1.77 MB` candidate-pair output.

| Step (estimate for `vme-wren`) | Discrete PCIe Gen4 x16 GPU (~20 GB/s) | Unified-memory Apple Silicon GPU (Metal) |
|---|---:|---:|
| Cold GPU context and pipeline init (one-shot CLI only) | 20 to 200 ms | 10 to 50 ms |
| Pack shape buffer on CPU (`2.26 MB`) | 0.2 to 0.4 ms | 0.2 to 0.4 ms |
| Host-to-device upload (`2.26 MB` + transfer overhead) | 0.16 to 0.20 ms | 0 ms (shared memory) |
| GPU grid/sweep kernels + deterministic pair sort + sync | 0.3 to 0.6 ms | 0.3 to 0.8 ms |
| Device-to-host candidate readback (`2.53 MB` + sync) | 0.18 to 0.25 ms | 0 ms (shared memory) |
| **Warm GPU broad-phase subtotal (`--serve` daemon)** | **0.84 to 1.45 ms** | **0.5 to 1.2 ms** |
| **Cold GPU broad-phase total (one-shot CLI)** | **21 to 201 ms** | **10.5 to 51.2 ms** |
| Measured CPU `broad_phase` (`6771b35`, 1 thread / 8 threads best) | 3.09 ms / 2.74 ms | 3.09 ms / 2.74 ms |

**Amdahl's law upper bound (zero-time ideal GPU, from the 1-thread CPU profile):**

| Board | Ideal GPU replaces `broad_phase` only (check / end-to-end) | Ideal GPU replaces `broad_phase + narrow_phase` (check / end-to-end) |
|---|---:|---:|
| `vme-wren` | 1.016x / 1.003x (max 3.09 ms saved) | 1.170x / 1.031x (max 28.75 ms saved) |
| `jetson-agx-thor-baseboard` | 1.016x / 1.004x (max 2.18 ms saved) | 1.193x / 1.045x (max 21.83 ms saved) |

Even an infinitely fast GPU broad phase gives at most **1.003x** end-to-end speedup on
`vme-wren` (and **1.004x** on `jetson-agx-thor-baseboard`), far below the 2.0x threshold. In a
warm daemon, a GPU broad phase saves only 1.6 to 2.6 ms; in a one-shot CLI run, cold GPU
context initialization (10 to 200 ms) makes the run slower than the CPU path. By contrast,
PDRC (DAC 2024) reported a large GPU speedup on 1,097,664 segments (23 times more shapes than
`vme-wren`) with spacing checks only and no file reading, zone fills, connectivity or custom
rules, against an R-tree baseline of 12,821 ms.

## Physical creepage near rounded edges

Before the exact-arc boundary change, `creep_body` chorded every `Edge.Cuts` arc to
`kChordError = 100 nm` (125 segments per 5 mm quarter-turn, 1,111 segments for a 25 mm circle),
`collect_atoms` added every chord vertex (including convex outer vertices) to the visibility
graph, and `wall_edges_found` evaluated piece-pair × end-pair combinations in $O(N^4)$ time on
two-sided boards.

With cardinal-split exact `BoundaryRun` arcs (4 quarter-circle wall pieces for a full circle, 8
pieces for a rounded rectangle, 6 pieces for a rounded slot), free-space reflex vertex
filtering, and local bitangent pruning, physical creepage near rounded edges runs orders of
magnitude faster with exact circular-arc geometry.

Measured on 2026-12-25 on an Apple M5 Max (18 cores, Apple clang 21, Release, `--threads 1`,
default physical creepage model) against baseline commit `6771b35`. **The host was busy
(1-minute load average 81 during baseline, 130 during after)**; times are the median of 5 runs
for `after` (`timing.creepage` in milliseconds) and single 10 s timeout runs for `before` where
two-sided boards exceeded 10 s:

| Synthetic board (6 nets, 20 mm creepage rule) | Before (`6771b35`) | After | Speed-up |
|---|---:|---:|---:|
| `rounded_rect_r5_2side` (5 mm corner radius, 2-sided) | >10,000 ms (timeout) | 2.95 ms | >3,300× |
| `rounded_rect_r15_2side` (15 mm corner radius, 2-sided) | >10,000 ms (timeout) | 1.96 ms | >5,100× |
| `circular_r25_2side` (25 mm circle outline, 2-sided) | >10,000 ms (timeout) | 7.15 ms | >1,390× |
| `rounded_slot_r4_2side` (4 mm rounded cutout slot, 2-sided) | >10,000 ms (timeout) | 7.66 ms | >1,300× |
| `rounded_rect_r5_1side` (5 mm corner radius, 1-sided) | 12.80 ms | 1.00 ms | 12.8× |
| `circular_r25_1side` (25 mm circle outline, 1-sided) | 54.59 ms | 5.99 ms | 9.1× |
| `rounded_slot_r4_1side` (4 mm rounded cutout slot, 1-sided) | 70.03 ms | 1.12 ms | 62.5× |

### Cutout unions and smooth joins (items 121 and 122)

On 2026-12-27, `tools/compare_builds.py` compared the physical model with
`d1b274fe` on macOS arm64 (Apple Clang 21, Release, one thread). The tool
alternated the order for nine runs of each binary. All reports stayed the
same. The 1-minute load average was between 249 and 255 on 18 logical CPUs.
This load makes the elapsed times unreliable. The last column gives the
change in the minimum number of instructions for the whole process.

| Fixture | Median check before (ms) | Median check after (ms) | Instructions |
|---|---:|---:|---:|
| `creep_rounded_slot` | 7.8350 | 7.2548 | −0.02% |
| `creep_overlap_cutouts` | 1.1498 | 1.1641 | +0.44% |
| `creep_outline_overlap` | 1.8934 | 0.7175 | −35.23% |
| `filled_edge_cuts` | 0.2261 | 0.2523 | +0.54% |
| `creep_groove` | 21.6100 | 20.1535 | +0.38% |
| Rounded board, one face, no fill | 10.0750 | 9.1597 | −0.12% |
| Rounded board, two faces, no fill | 15.6914 | 17.6070 | +0.60% |
| Rounded board, one face, solid fill | 13.2326 | 10.4595 | 0.00% |
| Rounded board, two faces, solid fill | 18.3843 | 23.1376 | +0.98% |

The median check took 1.2% longer on `creep_overlap_cutouts` and 11.6%
longer on `filled_edge_cuts`. Clipping the notch on `creep_outline_overlap`
removed a wall that passed through air.

The last four rows use the 60 × 40 mm outline and three cutouts from the
boundary pruning test in `tests/test_creepage.cpp`. The board is 1.6 mm
thick. The tracks are 0.5 mm wide, from (16, 8) to (17, 8) and from
(19, 7) to (20, 7) in mm. An 8 mm creepage rule applies to both nets.
With the second track on the back, median times rose by 12.2% without
fill and 25.9% with fill. The instruction counts rose by less than 1%.

A separate test on the same machine compared `shortest` and
`shortest_unpruned` in the new build. It used the rounded board from the
boundary pruning test. For one face, the centres of the 0.25 mm radius
discs were (5, 19) and (51, 21) in mm, with an 80 mm limit. For two faces,
both centres were at (17, 8) in mm, with an 8 mm limit. The test alternated
the order of the two searches for nine runs and measured process CPU time
with `std::clock`. All 36 pairs agreed within 0.001 nm.

| Faces | Fill | Median CPU time, pruned (ms) | Median CPU time, unpruned (ms) |
|---|---|---:|---:|
| One | None | 6.807 | 8.252 |
| One | Solid | 6.719 | 8.181 |
| Two | None | 6.853 | 10.839 |
| Two | Solid | 6.839 | 10.702 |

## How to reproduce

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
python3 tools/bench.py --hyperdrc build/hyperdrc --demos tests/kicad/*.kicad_pcb --json bench.json   # with kicad-cli
python3 tools/bench.py --hyperdrc build/hyperdrc --no-kicad path/to/*.kicad_pcb                       # hyperdrc only
python3 tools/bench.py --hyperdrc build/hyperdrc --no-creepage board.kicad_pcb                         # KiCad without its creepage rules
python3 tools/compare_builds.py --base old/hyperdrc --new build/hyperdrc --high-voltage --runs 15 board.kicad_pcb   # two builds
python3 tools/thread_sweep.py --hyperdrc build/hyperdrc --demos --threads 1,2,4,8,12,16,18 --repeats 3 --all-track-errors --json sweep.json
python3 tools/old_formats.py --hyperdrc build/hyperdrc --fetch demos-old                              # boards of KiCad 6 to 9, with kicad-cli
build/hyperdrc --input board.kicad_pcb -q -v                                                           # stage times on stderr
python3 tools/kicad_io_timing.py --demos --json kicad-io.json                                          # KiCad's load and save (pcbnew)
python3 tools/bench_history.py record --hyperdrc build/hyperdrc --bench bench.json --out perf.json     # instruction counts (Linux, Valgrind)
python3 tools/bench_history.py check --record perf.json                                                # against tools/perf_budget.json
```
