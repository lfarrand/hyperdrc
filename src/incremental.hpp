// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "hd/sexpr.hpp"
#include "scan.hpp"
#include "pad_outlines.hpp"

namespace hd {

// Only unchanged items have an image. A changed item leaves its old
// neighbourhood and enters its new one, even when it keeps its index.
struct IndexMap {
    std::vector<int> next, prev;
    void link(std::size_t before, std::size_t after) {
        next[before] = static_cast<int>(after);
        prev[after] = static_cast<int>(before);
    }
    void invalidate(std::size_t i) {
        int j = prev[i];
        if (j >= 0) next[static_cast<std::size_t>(j)] = prev[i] = -1;
    }
};

struct Edits {
    IndexMap tracks, vias, pads, zones, graphics;
    // Indexed by new zone index `zi`: maps old fill indices of `zones.prev[zi]`
    // (`next`) and new fill indices of `zi` (`prev`). Empty when `zones.prev[zi] < 0`.
    std::vector<IndexMap> fills;
    bool local = false;
    bool zones_changed = false;
    std::size_t parsed = 0;

    int old_fill(std::size_t new_z, std::size_t new_f) const {
        if (new_z >= zones.prev.size() || zones.prev[new_z] < 0) return -1;
        const auto& map = fills[new_z];
        return new_f < map.prev.size() ? map.prev[new_f] : -1;
    }

    std::pair<int, int> new_fill(std::size_t old_z, std::size_t old_f) const {
        if (old_z >= zones.next.size() || zones.next[old_z] < 0) return {-1, -1};
        const int nz = zones.next[old_z];
        const auto& map = fills[static_cast<std::size_t>(nz)];
        const int nf = old_f < map.next.size() ? map.next[old_f] : -1;
        return nf < 0 ? std::pair{-1, -1} : std::pair{nz, nf};
    }

    void invalidate_zone(std::size_t new_z) {
        zones.invalidate(new_z);
        if (new_z < fills.size()) fills[new_z] = {};
        zones_changed = true;
    }
};

struct ConnectivityCache;
struct ConnectivityStats {
    bool incremental = false;
    std::size_t rebuilt_nets = 0;
};

struct DrcCache;
struct CreepCacheStats {
    bool full = true;
    std::size_t reused = 0;
    std::size_t searched = 0;
};
struct BoardSession {
    Board board;
    SNode root;
    std::string text;
    std::string uncommented;  // Only stored if the board has comment lines.
    std::vector<scan::Element> elements;
    std::vector<std::size_t> hashes;
    std::map<std::string, std::string> net_table;
    std::vector<std::vector<std::uint64_t>> fill_hashes;
    std::shared_ptr<DrcCache> cache;
    Reads last_reads = reads::kAll;
    // Discard this session if reading or checking throws.
    Edits read(std::string_view input, StageTimes* times = nullptr, unsigned threads = 0, Reads what = reads::kAll);
    // The caller must set local to false if the rules or options changed.
    DrcResult check(const Rules& rules, const DrcOptions& options, Edits edits);
    // Last connectivity pass stats (for tests and diagnostics).
    ConnectivityStats last_connectivity_stats() const;
};

CreepCacheStats creep_cache_stats(const BoardSession& session);

void append_element(std::string_view text, const ParseFilter& filter, const std::vector<scan::Element>& elements,
                    std::size_t i, SNode& root);
void parse_elements(std::string_view text, const ParseFilter& filter, const std::vector<scan::Element>& elements,
                    unsigned threads, SNode& root);
Connectivity update_connectivity(const Board& b, bool propagate, bool track_links,
                                 std::shared_ptr<ConnectivityCache>& cache, const Edits* edits,
                                 ConnectivityStats* stats = nullptr, const PadOutlines* outlines = nullptr,
                                 bool track_vias = false, unsigned threads = 1);

enum class CheckGroup : std::uint8_t {
    Pairs,
    SingleItem,
    TrackAngle,
    Text,
    Routing,
    Connectivity,
    Dangling,
    Keepouts,
    Creepage,
    FullBoard,
};

// Reach-driven cache helpers used by the incremental checker (and tested directly).
// Every checked finding type declares one CheckReach and one CheckGroup in the
// single table in src/drc.cpp. FullBoard and unknown types are never reused.
bool group_reusable(CheckGroup group, CheckReach reach);
void save_by_reach(const std::vector<Violation>& src, std::size_t from, CheckReach stage_reach,
                   std::vector<Violation>& dst);
bool reuse_with_reach(const Violation& v, CheckReach declared_reach, CheckReach stage_reach, const Edits& e,
                      const std::vector<char>& dirty_nets, const Connectivity& old_flash,
                      const Board& board, Violation& remapped);
bool reuse_cached_violation(const Violation& v, CheckReach stage_reach, const Edits& e,
                            const std::vector<char>& dirty_nets, const Connectivity& old_flash,
                            const Board& board, Violation& remapped);

}  // namespace hd
