// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The subset of a KiCad board that HyperDRC reads: tracks (segments and arcs), vias, the board
// outline, and footprints with their pads and courtyards. Everything else in the file is
// counted and reported as not checked.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "hd/geometry.hpp"
#include "hd/pad.hpp"
#include "hd/timing.hpp"

namespace hd {

// One copper track: a straight segment a-b, or (arc == true) the exact arc `geom` from a to b.
// An (arc ...) whose three points are collinear, or so near it that KiCad 10.0.9 reads it as a
// straight track, is the straight segment a-b here too.
struct Track {
    Vec a, b;
    bool arc = false;     // an arc in KiCad (a PCB_ARC)
    bool curved = false;  // geom holds the arc (false: straight segment a-b)
    Arc geom;
    Vec mid;              // an arc's mid point, as written
    double width = 0;     // nm
    int layer = 0;        // index into Board::copper_layers
    int net = 0;          // index into Board::nets (0 = no net)
    int group = -1;       // index into Board::groups, -1 = in no group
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
    // (zone_layer_connections ...), when the file has it: the layers it lists always have the
    // pad, and on the others a zone doesn't connect where the pad may be removed.
    std::optional<std::uint64_t> zone_connections;
    int net = 0;
    bool free = false;    // (free yes): keeps its net whatever it touches
    bool complex_bore = false;  // per-layer sizes or machining need more than one via diameter
    bool micro = false;   // microvia: the via size and drill rules don't apply to it
    int preceding_tracks = 0;  // restore file order for differential pair rules
    int group = -1;       // index into Board::groups, -1 = in no group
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
    int footprint = -1;   // a footprint's own outline graphic: index into Board::footprints
    int group = -1;       // index into Board::groups, -1 = in no group
    std::string kind;     // gr_line, gr_arc, gr_circle, gr_rect, gr_poly
    std::string uuid;
    int line = 0;
};

// A pad, in board coordinates. Its copper is the same on every copper layer it is on unless
// the file gives a padstack with per-layer shapes.
struct Pad {
    int footprint = -1;           // index into Board::footprints
    std::string number;
    PadAttr attr = PadAttr::SMD;
    Vec at;                       // board position: the hole's centre
    double angle = 0;             // degrees, board frame (as in the file)
    std::uint64_t layers = 0;     // copper layers: bit i is Board::copper_layers[i]
    std::vector<PadCopper> copper;            // copper[0] unless layer_shape says otherwise
    std::vector<std::uint8_t> layer_shape;    // per copper layer, an index into copper (empty: 0)
    std::int64_t die_delay = 0;   // pad-to-die time, attoseconds
    std::int64_t die_length = 0;  // pad-to-die distance, nm
    Vec drill;                    // drill size; (0, 0) when there is no hole
    bool oblong = false;          // a slot
    HoleShape hole;               // valid when has_hole()
    int net = 0;
    std::optional<double> clearance;  // the pad's own clearance override, nm
    double thermal_gap = 0;       // nm, 0 inherits
    int zone_connect = -1;        // -1 inherit, else KiCad's ZONE_CONNECTION value
    UnusedLayers unused = UnusedLayers::KeepAll;
    std::optional<std::uint64_t> zone_connections;  // as Via::zone_connections
    bool convex_hull_clearance = false;  // custom pad: zones keep clear of its convex hull
    bool castellated = false;     // (property pad_prop_castellated): may sit on the board edge
    // (property pad_prop_...): 0 none, 1 BGA, 2 global fiducial, 3 local fiducial, 4 test
    // point, 5 heatsink, 6 castellated, 7 mechanical, 8 press-fit (KiCad's PAD_PROP order)
    int fab_property = 0;
    bool free = false;            // (pintype "free"): a "free" pin, which takes a track's net
    int group = -1;               // its own group (one inside the footprint), -1 = none
    std::string uuid;
    int line = 0;

    bool has_hole() const { return drill.x > 0 && drill.y > 0; }
    bool on_layer(int layer) const { return layer >= 0 && layer < 64 && ((layers >> layer) & 1u); }
    const PadCopper& copper_on(int layer) const {
        if (layer_shape.empty() || layer < 0 || static_cast<std::size_t>(layer) >= layer_shape.size()) return copper[0];
        return copper[layer_shape[static_cast<std::size_t>(layer)]];
    }
};

// One courtyard or footprint graphic, in board coordinates: a segment, an arc or a circle
// (curved), or a closed polygon (pts).
struct FpGraphic {
    std::string kind;             // fp_line, fp_arc, fp_circle, fp_rect, fp_poly
    Vec a, b;
    bool curved = false;
    Arc geom;
    std::vector<Vec> pts;         // fp_rect and fp_poly: the corners, closed implicitly
    double width = 0;
    bool filled = false;
    std::string uuid;
    int line = 0;
};

struct Footprint {
    std::string reference;
    std::string lib_id;
    std::string sheet;            // path of its schematic sheet, as KiCad writes it ("/power/")
    int group = -1;               // index into Board::groups, -1 = in no group
    std::string uuid;
    Vec at;
    double angle = 0;             // degrees
    bool back = false;            // placed on the back side (flipped)
    std::optional<double> clearance;  // footprint-level clearance override, nm
    int zone_connect = -1;
    // (attr ...): smd, through_hole, board_only, exclude_from_pos_files, exclude_from_bom,
    // allow_missing_courtyard, dnp, allow_soldermask_bridges
    std::vector<std::string> attributes;
    // Groups of pad numbers allowed to short (net ties).
    std::vector<std::vector<std::string>> net_tie_groups;
    // The net-tie group a pad number belongs to (the last one naming it), or -1.
    int net_tie_group(std::string_view number) const;
    std::vector<FpGraphic> courtyard[2];  // F.CrtYd, B.CrtYd
    int first_pad = 0;            // its pads are Board::pads[first_pad, first_pad + pad_count)
    int pad_count = 0;
    int line = 0;

    bool has_attribute(std::string_view a) const;
};

// One filled polygon of a zone's fill on one layer (KiCad stores fills "fractured": one ring
// per polygon, holes joined to the outline by slits).
struct ZoneFill {
    int layer = 0;
    Polygon poly;
};

// A zone: a copper pour (with its fill as KiCad last made it; HyperDRC doesn't refill) or a
// rule area (keepout).
struct Zone {
    int net = 0;
    std::uint64_t layers = 0;     // copper layers
    std::string name;
    std::string uuid;
    int priority = 0;
    std::optional<double> clearance;  // (connect_pads (clearance x)), nm
    int zone_connect = 1;        // 0 none, 1 thermal, 2 solid, 3 thermal for PTH only
    double thermal_gap = 500000;  // nm
    bool rule_area = false;       // (keepout ...)
    bool teardrop = false;        // a teardrop: checked like a track against other zones
    bool filled = false;          // (fill yes): KiCad filled it
    bool thick_outline = false;   // KiCad adds half the minimum width around the fills (KiCad 5)
    // Rule areas: what they keep out.
    bool no_tracks = false, no_vias = false, no_pads = false, no_pours = false, no_footprints = false;
    std::vector<std::vector<Vec>> outline;  // the zone's outline rings, board coordinates
    std::vector<ZoneFill> fills;
    int footprint = -1;           // a footprint's own zone
    int group = -1;               // index into Board::groups, -1 = in no group
    int line = 0;
};

// A group of items: on the board, or inside one footprint. Each item is in one group at most,
// and a group can be in a group. A tuning pattern is also a group in KiCad.
struct Group {
    std::string name;
    int parent = -1;              // the group that it is in, -1 = none; never makes a loop
    int footprint = -1;           // a group inside a footprint: index into Board::footprints
    bool tuning = false;          // a tuning generator, distinct from a group with the same name
};

// Board copper used for connectivity only. Other checks on graphics are item 10.
struct CopperRect {
    Polygon poly;
    double width;
    int layer, net, line;
    std::string uuid;

    Vec center() const {
        const auto& box = poly.box();
        // BOX2I::Centre adds half the positive size to the minimum coordinate.
        return {std::floor((box.minx + box.maxx) / 2), std::floor((box.miny + box.maxy) / 2)};
    }
};

struct Board {
    std::string version;                    // file format version, e.g. 20241229
    std::vector<std::string> copper_layers; // stack order: F.Cu, In1.Cu, ..., B.Cu
    std::vector<std::string> copper_user_names;  // the board's own name for each ("" if none)
    std::vector<std::string> nets;          // nets[0] == "" (no net)
    double thickness = 1600000;             // (general (thickness ...)), nm; KiCad's default 1.6 mm
    // Each copper foil and the dielectric above it. Empty for the default stackup.
    struct Foil {
        std::int64_t thickness, above;
    };
    std::vector<Foil> stackup;
    int mask_layers = 0;
    std::vector<Track> tracks;
    std::vector<Via> vias;
    std::vector<EdgeSeg> edges;
    std::size_t edge_items = 0;             // source outline graphics (board and footprints)
    std::vector<Footprint> footprints;
    std::vector<Pad> pads;
    std::vector<Zone> zones;
    std::vector<Group> groups;
    std::vector<std::string> notes;         // things read approximately or skipped
    bool incomplete_geometry = false;      // geometry that is not read as KiCad's collision check has it
    bool unread_rules = false;             // rules in the board file (KiCad 5), which KiCad uses
    // Graphics and visible text on copper layers, on the board or in footprints, that are not
    // read yet (docs/PLAN.md, items 10 to 12). They are copper all the same: a check that
    // depends on all the copper being there (creepage) is not complete while any exist.
    std::size_t unread_copper = 0;
    bool unread_connections = false;  // board graphics absent from the connectivity graph
    std::vector<CopperRect> copper_rects;

    int copper_index(std::string_view name) const;  // -1 if not a copper layer of this board
    int net_id(const std::string& name);             // interns; "" -> 0

private:
    std::unordered_map<std::string, int> net_index_;
};

// Parse the text of a .kicad_pcb file. Throws ParseError on malformed input. With `times`,
// adds the time of each reading stage to it. Large files are read on up to `threads` threads
// (0: as parse_sexpr chooses); the board is the same for any number.
Board read_board(std::string_view text, StageTimes* times = nullptr, unsigned threads = 0);
// Read and parse a file. Throws std::runtime_error if it can't be read, or if it is written to
// while it is being read.
Board load_board(const std::filesystem::path& path, StageTimes* times = nullptr, unsigned threads = 0);

// Stack order of KiCad copper layer names: F.Cu first, In1.Cu.. by number, B.Cu last.
// Returns false for names that aren't copper layers.
bool copper_order_key(std::string_view name, int& key);

}  // namespace hd
