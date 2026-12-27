// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Wall-clock time per stage of a run, for `hyperdrc --timing` and `-v`. Timing describes the
// run, not the board: it is left out when reports are compared for determinism.

#include <array>
#include <chrono>
#include <cstddef>

namespace hd {

enum class Stage : std::size_t {
    MapFile,           // copying the file into memory, and releasing the copy
    Scan,              // the scan for top-level items (0 when the file is read on one thread)
    Parse,             // building the S-expression tree, and freeing it
    BuildBoard,        // turning the tree into the board, fills excepted
    ReadFills,         // zone fills: coordinates and polygons
    ReadRules,         // the project file and the custom rules
    ReadNetlist,       // the schematic's netlist (0 without --netlist)
    Connectivity,      // what touches what, zones included; net propagation; where vias and pads have copper
    AreaClasses,       // custom-rule area and courtyard functions answered per item
    BuildShapes,       // rule items, interned keys, shapes and their boxes
    BroadPhase,        // the grid
    NarrowPhase,       // pair tests
    Zones,             // zone fills against shapes, and zone against zone
    SingleItemChecks,  // widths, diameters, drills, annular rings, hole sizes
    Dangling,          // tracks and vias that end in nothing
    Keepouts,          // rule areas and disallow rules
    Courtyards,        // courtyard overlaps, holes in courtyards, bad and missing courtyards
    Creepage,          // creepage: building the surfaces and the shortest paths
    SchematicParity,   // the footprints against the netlist (0 without --netlist)
    Sort,              // ordering, de-duplication and severities
    Write,             // formatting the JSON report (not writing it to disk)
    Count
};

constexpr std::size_t kStageCount = static_cast<std::size_t>(Stage::Count);

// The report's keys, in report order. Reading comes first, then the check (run_drc), then the
// report.
constexpr std::array<const char*, kStageCount> kStageNames = {
    "map_file",     "scan",          "parse",        "build_board", "read_fills",         "read_rules",
    "read_netlist", "connectivity",  "area_classes", "build_shapes", "broad_phase",       "narrow_phase",
    "zones",        "single_item_checks", "dangling", "keepouts", "courtyards", "creepage",   "schematic_parity",  "sort",
    "write"};

// The stages run_drc covers: their sum is about the report's "seconds".
constexpr bool is_check_stage(Stage s) { return s >= Stage::Connectivity && s <= Stage::Sort; }

struct StageTimes {
    std::array<double, kStageCount> seconds{};
    double& operator[](Stage s) { return seconds[static_cast<std::size_t>(s)]; }
    double operator[](Stage s) const { return seconds[static_cast<std::size_t>(s)]; }
    // Adds what `other` measured (stages it didn't measure are 0).
    void merge(const StageTimes& other) {
        for (std::size_t i = 0; i < kStageCount; ++i) seconds[i] += other.seconds[i];
    }
};

// Adds the time from construction to stop() (or destruction) to one stage; does nothing
// without a StageTimes.
class StageTimer {
public:
    StageTimer(StageTimes* t, Stage s) : t_(t), s_(s), t0_(std::chrono::steady_clock::now()) {}
    StageTimer(const StageTimer&) = delete;
    StageTimer& operator=(const StageTimer&) = delete;
    ~StageTimer() { stop(); }
    void stop() {
        if (!t_) return;
        (*t_)[s_] += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count();
        t_ = nullptr;
    }

private:
    StageTimes* t_;
    Stage s_;
    std::chrono::steady_clock::time_point t0_;
};

}  // namespace hd
