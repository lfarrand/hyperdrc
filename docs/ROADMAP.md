# Roadmap

The aim: KiCad's DRC results, fast enough to run after every edit on complex boards. Each step
is measured against `kicad-cli pcb drc` with `tools/bench.py`, and nothing is called done
until the comparison shows no missed findings on the demo boards. Since items 1 to 10 below,
CI also fails on any extra finding.

## v0.1

- [x] `.kicad_pcb` reader (KiCad 6 to 10 formats) that skips what it doesn't check, fast.
- [x] `.kicad_pro` rules: constraints, net classes with assignments, wildcard and regex
      patterns, KiCad 9 priorities, diff pair gaps, severities.
- [x] Tracks, exact arcs, vias and the board outline: clearance, shorts, crossings, hole
      clearance, hole to hole, co-located holes, copper to edge, track width, via diameter,
      via drill, annular ring. KiCad's epsilon and same-net rules.
- [x] Multithreaded uniform-grid broad phase; identical output for any thread count.
- [x] JSON report, KiCad action plugin, benchmark harness, CI (Linux, Windows, macOS,
      coverage, sanitizers, fuzzing).

## The next ten (done)

1. [x] **Parity on the v0.1 checks.** One-Air-Max's extras explained (KiCad stops at 199
       findings of a type; the comparison counts those as *beyond KiCad's limit*).
2. [x] **CI gate**: `--max-missed 0`, and now `--max-extra 0` (the extras allowlist is gone).
3. [x] **Polygon kernel**: polygons with holes, exact distances to segments, arcs and other
       polygons, an edge grid for large ones.
4. [x] **Footprints and pads**: placement, every pad shape, padstacks, holes and slots, net
       ties, overrides; every pad of 15 demo boards matches KiCad's own (`check_pads.py`).
5. [x] **Pad copper checks**, with KiCad's net propagation and flashing (connectivity).
6. [x] **Pad holes and slots**: hole clearance, hole to hole, co-located, drill size, annular
       ring.
7. [x] **Zone fills**: items, holes, outline and other pours against fills as KiCad left
       them; unfilled zones are reported and keep the exit code from 0.
8. [x] **Rule areas and courtyards**: keepouts (`items_not_allowed`), courtyards from
       graphics, and an area index for the custom-rule functions.
9. [x] **Custom rules (`.kicad_dru`)**: the rule language, applied to every item kind.
10. [x] **Custom rules with geometry conditions**: `intersectsArea`, `enclosedByArea`,
       `intersectsKeepout`/`insideArea`, `intersectsCourtyard` (front, back), custom
       `disallow` rules, `A.Net`, `A.Fabrication_Property`. No rule is left "not applied" on
       vme-wren, Jetson or the MPS Switching Cell board, and all three match KiCad exactly.

Missed: the Jetson board's 0.6 s target (0.66 s on the 2-core benchmark VM,
[BENCHMARKS.md](BENCHMARKS.md)).

## Next

In this order. Items 8 and 9 don't depend on 6 and 7 and can come first if high-voltage
sign-off matters more than routing completeness. Every speed figure below is a target, not a
measurement.

1. **Scope ledger, stage timings, microvia fixture.** `tools/bench.py` counts, per board,
   what KiCad finds that HyperDRC doesn't check yet, by type; a machine-readable timing of
   each stage; and a KiCad-checked board for micro, blind and buried vias (the microvia
   diameter and drill minimums are already applied and unit-tested, but have no such board).
2. **Per-item broad-phase margin**, so that a few nets with large custom clearances (the MPS
   board's 8 mm) don't widen the search for every shape. Target: that board's check at 150 ms
   or less (557 ms today).
3. **Reader speed.** Footprints and fills are most of the time on large boards. Target: the
   Jetson board at 0.6 s or less end to end (0.66 s today).
4. **Copper graphics**, on the board and in footprints, and the `graphic` disallow rule.
5. **Copper text**: KiCad's stroke font (its glyph data is GPL-3.0-or-later; to be confirmed
   before it is included), outline fonts from the cache KiCad stores, knockout text; the
   `text` disallow rule; text height and thickness.
6. **Unconnected items**, with zone fills added to the net propagation that is already there.
7. **Dangling tracks and vias, isolated copper, starved thermals.**
8. **Creepage engine.** KiCad's creepage check is the slowest part of its DRC on high-voltage
   boards and ran out of memory on the MPS Switching Cell board. An exact surface-path check
   (a visibility graph, not a raster), parallel by net pair. Design notes and two reference
   implementations are in [research/mps-switching-cell](research/mps-switching-cell/README.md).
9. **Creepage as a check**: `creepage` constraints from custom rules, with fail-closed rule
   bookkeeping; compared with KiCad on small boards (tie-aware, since KiCad's witness items
   vary between runs); the raster checker becomes a test oracle for the MPS board.
10. **Incremental checking.** `--watch` and a serve mode that keep the board, grid and
    findings between runs, re-read only the items whose text changed and re-check only what
    they can affect; the incremental report must be byte-identical to a full run. The KiCad
    plugin moves to it.

## Later

- An IPC API plugin for KiCad 9+: live markers, with no save in between.
- Silkscreen, solder mask and courtyard overlap checks.
- Length, skew, via count and diff pair coupling; minimum connection width.
- The remaining condition functions (`fromTo`, `memberOfGroup`, `memberOfSheet`,
  `getField`, component classes) and the `A`/`B` forms of the area functions.
- GPU broad phase, once the CPU path is complete enough to measure it against.
