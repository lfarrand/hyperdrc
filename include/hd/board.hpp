// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The subset of a KiCad board that HyperDRC reads: tracks (segments and arcs), vias, the board
// outline, text, graphics on copper layers, and footprints with their pads and courtyards. Everything
// else in the file is counted and reported as not checked.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "hd/geometry.hpp"
#include "hd/graphic.hpp"
#include "hd/pad.hpp"
#include "hd/timing.hpp"

namespace hd {

// The two entries refer to the front and back faces, in that order.
using MaskSides = std::array<bool, 2>;

// One copper track: a straight segment a-b, or (arc == true) the exact arc `geom` from a to b.
// An (arc ...) whose three points are collinear, or so near it that KiCad 10.0.9 reads it as a
// straight track, is the straight segment a-b here too.
struct Track {
    Vec a, b;
    bool mask = false;
    double mask_margin = 0;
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
    MaskSides tented{true, true};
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
    bool free = false;    // (free yes): keeps its net whatever it touches
    bool micro = false;   // microvia: the via size and drill rules don't apply to it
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

// Non-copper layers that silk_clearance and area conditions can target.
namespace surface_bit {
inline constexpr std::uint16_t kSilkF = 1u << 0;
inline constexpr std::uint16_t kSilkB = 1u << 1;
inline constexpr std::uint16_t kMaskF = 1u << 2;
inline constexpr std::uint16_t kMaskB = 1u << 3;
inline constexpr std::uint16_t kAdhesF = 1u << 4;
inline constexpr std::uint16_t kAdhesB = 1u << 5;
inline constexpr std::uint16_t kPasteF = 1u << 6;
inline constexpr std::uint16_t kPasteB = 1u << 7;
inline constexpr std::uint16_t kCrtYdF = 1u << 8;
inline constexpr std::uint16_t kCrtYdB = 1u << 9;
inline constexpr std::uint16_t kFabF = 1u << 10;
inline constexpr std::uint16_t kFabB = 1u << 11;
inline constexpr std::uint16_t kEdgeCuts = 1u << 12;
inline constexpr std::uint16_t kMargin = 1u << 13;
inline constexpr std::uint16_t kFront = kSilkF | kMaskF | kAdhesF | kPasteF | kCrtYdF | kFabF;
inline constexpr std::uint16_t kBack = kSilkB | kMaskB | kAdhesB | kPasteB | kCrtYdB | kFabB;
inline constexpr std::uint16_t kExtraTargets =
    kAdhesF | kAdhesB | kPasteF | kPasteB | kCrtYdF | kCrtYdB | kFabF | kFabB;
}  // namespace surface_bit

inline std::uint16_t surface_layer_bit(std::string_view layer) {
    if (layer == "F.SilkS") return surface_bit::kSilkF;
    if (layer == "B.SilkS") return surface_bit::kSilkB;
    if (layer == "F.Mask") return surface_bit::kMaskF;
    if (layer == "B.Mask") return surface_bit::kMaskB;
    if (layer == "F.Adhes") return surface_bit::kAdhesF;
    if (layer == "B.Adhes") return surface_bit::kAdhesB;
    if (layer == "F.Paste") return surface_bit::kPasteF;
    if (layer == "B.Paste") return surface_bit::kPasteB;
    if (layer == "F.CrtYd") return surface_bit::kCrtYdF;
    if (layer == "B.CrtYd") return surface_bit::kCrtYdB;
    if (layer == "F.Fab") return surface_bit::kFabF;
    if (layer == "B.Fab") return surface_bit::kFabB;
    if (layer == "Edge.Cuts") return surface_bit::kEdgeCuts;
    if (layer == "Margin") return surface_bit::kMargin;
    return 0;
}

// A pad, in board coordinates. Its copper is the same on every copper layer it is on unless
// the file gives a padstack with per-layer shapes.
struct Pad {
    unsigned silk = 0;            // outer silkscreen layers, bit 0 front, bit 1 back
    std::uint16_t tech_layers = 0;  // surface_bit bits for Adhes, Paste, CrtYd, Fab
    int footprint = -1;           // index into Board::footprints
    std::string number;
    PadAttr attr = PadAttr::SMD;
    Vec at;                       // board position: the hole's centre
    double angle = 0;             // degrees, board frame (as in the file)
    std::uint64_t layers = 0;     // copper layers: bit i is Board::copper_layers[i]
    MaskSides mask{};
    double mask_margin = 0;     // pad, footprint or board value, before the size limit
    std::vector<PadCopper> copper;            // copper[0] unless layer_shape says otherwise
    std::vector<std::uint8_t> layer_shape;    // per copper layer, an index into copper (empty: 0)
    Vec drill;                    // drill size; (0, 0) when there is no hole
    bool oblong = false;          // a slot
    HoleShape hole;               // valid when has_hole()
    int net = 0;
    std::optional<double> clearance;  // the pad's own clearance override, nm
    int zone_connect = -1;        // -1 inherit, else KiCad's ZONE_CONNECTION value
    UnusedLayers unused = UnusedLayers::KeepAll;
    std::uint64_t zone_layers = 0;
    bool convex_hull_clearance = false;  // custom pad: zones keep clear of its convex hull
    bool castellated = false;     // (property pad_prop_castellated): may sit on the board edge
    // (property pad_prop_...): 0 none, 1 BGA, 2 global fiducial, 3 local fiducial, 4 test
    // point, 5 heatsink, 6 castellated, 7 mechanical, 8 press-fit (KiCad's PAD_PROP order)
    int fab_property = 0;
    bool free = false;            // (pintype "free"): a "free" pin, which takes a track's net
    int group = -1;               // its own group (one inside the footprint), -1 = none
    std::string uuid;
    int line = 0;

    double mask_expansion(int layer) const;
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

// A graphic on a copper layer, on the board (gr_*) or in a footprint (fp_*), in board
// coordinates. On the board it has a net, like a track; in a footprint it has none.
struct CopperGraphic {
    std::string kind;             // gr_line, gr_arc, ..., fp_curve
    GraphicGeom geom;
    bool mask = false;
    double mask_margin = 0;
    PadCopper copper;             // built from geom (build_graphic_copper)
    int layer = 0;                // index into Board::copper_layers
    int net = 0;
    int footprint = -1;           // index into Board::footprints; -1: the board's own
    int group = -1;               // its own group (one inside the footprint for an fp_*), -1 = none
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
    std::optional<double> mask_margin;
    // (attr ...): smd, through_hole, board_only, exclude_from_pos_files, exclude_from_bom,
    // allow_missing_courtyard, dnp, allow_soldermask_bridges
    std::vector<std::string> attributes;
    // Groups of pad numbers allowed to short (net ties). An empty string
    // preserves a nonempty declaration that assigns no pad numbers.
    std::vector<std::vector<std::string>> net_tie_groups;
    // The net-tie group a pad number belongs to (the last one naming it), or -1.
    int net_tie_group(std::string_view number) const;
    std::vector<FpGraphic> courtyard[2];  // F.CrtYd, B.CrtYd
    int first_pad = 0;            // its pads are Board::pads[first_pad, first_pad + pad_count)
    int pad_count = 0;
    int line = 0;

    bool has_attribute(std::string_view a) const;
    bool is_net_tie() const;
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
    std::uint16_t surface_layers = 0;  // surface_bit bits for non-copper layers
    std::string name;
    std::string uuid;
    int priority = 0;
    std::optional<double> clearance;  // (connect_pads (clearance x)), nm
    bool rule_area = false;       // (keepout ...)
    bool teardrop = false;        // a teardrop: checked like a track against other zones
    bool filled = false;          // (fill yes): KiCad filled it
    bool thick_outline = false;   // pre-KiCad-6 fills drawn with a thick outline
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
};

struct TextStroke {
    Vec a, b;
    double radius;
};
struct Text {
    std::vector<TextStroke> strokes;  // on copper, silkscreen, mask and silk target layers
    std::vector<Vec> mask_box;        // filled box corners for text boxes on mask layers
    double mask_box_border = 0;       // border stroke width for text boxes on mask layers
    enum Kind { Plain, Box, Dimension, Leader, Cell } kind = Plain;
    int layer = -1;  // copper layers first, then Board::other_layers
    int footprint = -1, group = -1, line = 0;
    std::string uuid;
    Vec at;
    double height = 0, width = 0, thickness = 0, pen = 0;
    bool mirrored = false, outline = false, bold = false, knockout = false, italic = false;
    bool hidden = false;  // hidden copper fields can still violate a disallow rule
    bool unsupported_silk_target = false;  // geometry unavailable on a non-silk target layer
};

struct Board {
    std::vector<Text> texts;  // visible text and hidden fields on copper
    std::vector<std::pair<std::string, std::string>> other_layers;  // canonical name and alias
    std::size_t enabled_other_layers = 0;  // the file can also refer to disabled layers

    std::string version;                    // file format version, e.g. 20241229
    std::vector<std::string> copper_layers; // stack order: F.Cu, In1.Cu, ..., B.Cu
    std::vector<std::string> copper_user_names;  // the board's own name for each ("" if none)
    std::vector<std::string> nets;          // nets[0] == "" (no net)
    double thickness = 1600000;             // (general (thickness ...)), nm; KiCad's default 1.6 mm
    double mask_margin = 0, mask_min_width = 0;
    bool allow_mask_bridges_in_footprints = false;
    std::vector<CopperGraphic> mask_graphics;  // graphics on mask alone
    std::vector<Track> tracks;
    std::vector<Via> vias;
    std::vector<EdgeSeg> edges;
    std::size_t edge_items = 0;             // source outline graphics (board and footprints)
    std::vector<Footprint> footprints;
    std::vector<Pad> pads;
    std::vector<Zone> zones;
    std::vector<Group> groups;
    std::vector<CopperGraphic> graphics;    // on copper layers
    // Graphic item indices continue here after graphics. Keep these shapes
    // out of copper connectivity, clearance and creepage.
    std::vector<CopperGraphic> surface;    // silkscreen, Margin, Edge.Cuts and tech layers
    std::uint16_t unsupported_target_zones = 0;  // non-rule-area zones on extra silk targets
    const CopperGraphic& graphic(std::size_t i) const {
        return i < graphics.size() ? graphics[i] : surface[i - graphics.size()];
    }
    std::vector<std::string> notes;         // things read approximately or skipped
    bool incomplete_geometry = false;      // arc geometry differs from KiCad's collision check
    // Visible text, barcodes, tables and dimensions on copper layers, on the board or in
    // footprints, that are not read yet (docs/PLAN.md, items 11 and 12). They are copper all the
    // same: a check that depends on all the copper being there (creepage) is not complete while
    // any exist.
    std::size_t unread_copper = 0;
    std::size_t copper_texts = 0;  // rendered items omitted from creepage until item 102
    // All of unread_copper, the items of an unknown kind and the scaled footprints. A note names
    // each kind. A board that has any is not proven clean.
    std::size_t items_not_checked = 0;

    int copper_index(std::string_view name) const;  // -1 if not a copper layer of this board
    int net_id(const std::string& name);             // interns; "" -> 0

private:
    std::unordered_map<std::string, int> net_index_;
};

// Parse the text of a .kicad_pcb file. Throws ParseError on malformed input. With `times`,
// adds the time of each reading stage to it.
Board read_board(std::string_view text, StageTimes* times = nullptr);
// Read and parse a file. Throws std::runtime_error if it can't be read.
Board load_board(const std::filesystem::path& path, StageTimes* times = nullptr);

// Rebuild the copper graphics that depend on the board's max error (Beziers, filled rectangles
// with rounded corners) for one that isn't KiCad's default: the project gives it, after the board
// is read.
void set_max_error(Board& b, double max_error);

// Stack order of KiCad copper layer names: F.Cu first, In1.Cu.. by number, B.Cu last.
// Returns false for names that aren't copper layers.
bool copper_order_key(std::string_view name, int& key);

}  // namespace hd
