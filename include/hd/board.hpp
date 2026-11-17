// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The subset of a KiCad board that HyperDRC checks today: tracks (segments and arcs), vias
// and the board outline. Everything else in the file is counted and reported as not checked.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "hd/geometry.hpp"

namespace hd {

// One copper track: a straight segment a-b, or (arc == true) the exact arc `geom` from a to b.
// An arc whose three points are collinear is kept as the straight segment a-b.
struct Track {
    Vec a, b;
    bool arc = false;     // read from an (arc ...) item
    bool curved = false;  // geom holds the arc (false: straight segment a-b)
    Arc geom;
    double width = 0;     // nm
    int layer = 0;        // index into Board::copper_layers
    int net = 0;          // index into Board::nets (0 = no net)
    std::string uuid;
    int line = 0;
};

enum class ViaType { Through, Blind, Buried, Micro };

// What a via does on copper layers where nothing connects to it (KiCad 7+ "remove unused
// layers"): the pad is kept, or it is removed and only the hole remains there.
enum class UnusedLayers { KeepAll, RemoveAll, RemoveExceptStartEnd, StartEndOnly };

struct Via {
    Vec at;
    double size = 0;      // copper diameter, nm
    double drill = 0;     // hole diameter, nm
    ViaType type = ViaType::Through;
    // The copper layers it spans (indices, from <= to): every layer for a through via, as in
    // KiCad, whatever layer pair the file gives.
    int layer_from = 0;
    int layer_to = 0;
    int drill_start = 0;  // the layer pair as given (where "keep end layers" keeps the pad)
    int drill_end = 0;
    UnusedLayers unused = UnusedLayers::KeepAll;
    std::uint64_t zone_layers = 0;  // layers listed in zone_layer_connections: always flashed
    int net = 0;
    bool micro = false;   // microvia: the via size and drill rules don't apply to it
    std::string uuid;
    int line = 0;
};

// One piece of the board outline (Edge.Cuts): a straight segment or an exact arc. A
// rectangle or polygon is several pieces sharing `item`.
struct EdgeSeg {
    Vec a, b;
    bool curved = false;
    Arc geom;
    int item = 0;
    std::string kind;     // gr_line, gr_arc, gr_circle, gr_rect, gr_poly
    std::string uuid;
    int line = 0;
};

struct Board {
    std::string version;                    // file format version, e.g. 20241229
    std::vector<std::string> copper_layers; // stack order: F.Cu, In1.Cu, ..., B.Cu
    std::vector<std::string> copper_user_names;  // the board's own name for each ("" if none)
    std::vector<std::string> nets;          // nets[0] == "" (no net)
    std::vector<Track> tracks;
    std::vector<Via> vias;
    std::vector<EdgeSeg> edges;
    std::size_t edge_items = 0;             // source outline graphics
    std::size_t footprints = 0;             // present but not checked yet
    std::size_t zones = 0;                  // present but not checked yet
    std::vector<std::string> notes;         // things read approximately or skipped

    int copper_index(std::string_view name) const;  // -1 if not a copper layer of this board
    int net_id(const std::string& name);             // interns; "" -> 0

private:
    std::unordered_map<std::string, int> net_index_;
};

// Parse the text of a .kicad_pcb file. Throws ParseError on malformed input.
Board read_board(std::string_view text);
// Read and parse a file. Throws std::runtime_error if it can't be read.
Board load_board(const std::filesystem::path& path);

// Stack order of KiCad copper layer names: F.Cu first, In1.Cu.. by number, B.Cu last.
// Returns false for names that aren't copper layers.
bool copper_order_key(std::string_view name, int& key);

}  // namespace hd
