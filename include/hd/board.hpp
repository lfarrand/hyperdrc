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
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "hd/checks.hpp"
#include "hd/geometry.hpp"
#include "hd/graphic.hpp"
#include "hd/machining.hpp"
#include "hd/pad.hpp"
#include "hd/polyset.hpp"
#include "hd/timing.hpp"

namespace hd {

// Canonical KiCad copper layer names (0 = F.Cu, 1..30 = In1.Cu..In30.Cu, 31 = B.Cu).
inline constexpr std::array<std::string_view, 32> kCanonicalCopper = {
    "F.Cu",   "In1.Cu",  "In2.Cu",  "In3.Cu",  "In4.Cu",  "In5.Cu",  "In6.Cu",  "In7.Cu",
    "In8.Cu", "In9.Cu",  "In10.Cu", "In11.Cu", "In12.Cu", "In13.Cu", "In14.Cu", "In15.Cu",
    "In16.Cu","In17.Cu", "In18.Cu", "In19.Cu", "In20.Cu", "In21.Cu", "In22.Cu", "In23.Cu",
    "In24.Cu","In25.Cu", "In26.Cu", "In27.Cu", "In28.Cu", "In29.Cu", "In30.Cu", "B.Cu",
};

inline int canonical_copper_index(std::string_view name) {
    if (name == "F.Cu") return 0;
    if (name == "B.Cu") return 31;
    if (name.size() > 5 && name.substr(0, 2) == "In" && name.substr(name.size() - 3) == ".Cu") {
        int n = 0;
        for (char c : name.substr(2, name.size() - 5)) {
            if (c < '0' || c > '9') return -1;
            n = n * 10 + (c - '0');
            if (n > 30) return -1;
        }
        return n >= 1 ? n : -1;
    }
    return -1;
}

inline std::uint32_t canonical_copper_bit(std::string_view name) {
    const int idx = canonical_copper_index(name);
    return idx >= 0 ? (std::uint32_t{1} << idx) : 0u;
}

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
    int layer = 0;        // index into Board::copper_layers (or disabled copper in other_layers)
    std::uint32_t all_copper = 0;  // canonical 32-bit copper bit (F.Cu=0, In1..30=1..30, B.Cu=31)
    int net = 0;          // index into Board::nets (0 = no net)
    int group = -1;       // index into Board::groups, -1 = in no group
    std::string uuid;
    int line = 0;
    bool locked = false, soldermask = false;
    std::optional<double> mask_margin;
};

enum class ViaType { Through, Blind, Buried, Micro };

// What a via does on copper layers where nothing connects to it (KiCad 7+ "remove unused
// layers"): the pad is kept, or it is removed and only the hole remains there.
enum class UnusedLayers { KeepAll, RemoveAll, RemoveExceptStartEnd, StartEndOnly };

// BOARD_CONNECTED_ITEM defaults. Only pads and vias can change them in a board file.
struct Teardrops {
    double max_length = 1000000, max_width = 2000000;
    double length_ratio = 0.5, width_ratio = 1, filter_ratio = 0.9;
    bool enabled = false, curved = false, two_tracks = true, prefer_zones = true;
};

// KiCad can store one size for all inner layers or one size per layer.
// The rules run once per padstack entry, even if two entries have the same size.
struct ViaPadstack {
    std::vector<double> sizes;
    std::uint64_t rule_layers = 0;
    double widest = 0;
};

struct Via {
    Vec at;
    double size = 0;      // copper diameter, nm
    double drill = 0;     // hole diameter, nm. Zero selects the effective net class in run_drc.
    ViaType type = ViaType::Through;
    // The copper layers it spans (indices, from <= to): every layer for a through via, as in
    // KiCad, whatever layer pair the file gives.
    int layer_from = 0;
    int layer_to = 0;
    int drill_start = 0;  // the layer pair as given (where "keep end layers" keeps the pad)
    int drill_end = 0;
    // Non-through vias with a disabled copper endpoint follow KiCad's LAYER_RANGE (enabled_layers)
    // for shapes and canonical [start, end] (conn_layers) for connectivity.
    bool disabled_endpoints = false;
    std::uint64_t enabled_layers = 0;
    std::uint64_t conn_layers = 0;
    std::uint32_t all_copper = 0;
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
    Bores bores;          // its backdrills, counterbores and countersinks
    std::string uuid;
    int line = 0;
    bool locked = false;
    Teardrops teardrops;
    // Front and back. An unset option uses the board stackup.
    std::optional<bool> tenting[2], covering[2], plugging[2], capping, filling;
    std::shared_ptr<const ViaPadstack> stack;

    double size_on(int layer) const {
        const auto i = static_cast<std::size_t>(layer);
        return stack && i < stack->sizes.size() ? stack->sizes[i] : size;
    }
    double widest() const { return stack ? stack->widest : size; }
};

// One piece of the board outline (Edge.Cuts): a segment, an arc or a cubic Bezier.
// All pieces of a rectangle or polygon share `item`.
struct EdgeSeg {
    Vec a, b;
    bool curved = false;
    bool straight_arc = false;  // KiCad changed a graphic arc to a segment before placement.
    Arc geom;
    int item = 0;
    Vec at;               // the item's position as KiCad gives it: an arc's or circle's centre, else its first point
    int footprint = -1;   // a footprint's own outline graphic: index into Board::footprints
    int group = -1;       // index into Board::groups, -1 = in no group
    std::string kind;     // gr_line, gr_arc, gr_circle, gr_rect, gr_poly, gr_curve
    std::string uuid;
    int line = 0;
    std::optional<std::pair<Vec, Vec>> controls;  // Bezier inner points. The project sets the chord error.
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
    std::uint32_t all_copper = 0; // canonical 32-bit copper mask (enabled + disabled copper)
    std::vector<PadCopper> copper;            // copper[0] unless layer_shape says otherwise
    std::vector<std::uint8_t> layer_shape;    // per copper layer, an index into copper (empty: 0)
    std::int64_t die_delay = 0;   // pad-to-die time, attoseconds
    std::int64_t die_length = 0;  // pad-to-die distance, nm
    Vec drill;                    // drill size; (0, 0) when there is no hole
    bool oblong = false;          // a slot
    HoleShape hole;               // valid when has_hole()
    int net = 0;
    std::optional<double> clearance;  // the pad's own clearance override, nm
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
    Bores bores;                  // its backdrills, counterbores and countersinks
    std::string uuid;
    int line = 0;
    Teardrops teardrops;
    std::string pin_name, pin_type;
    std::optional<double> mask_margin, paste_margin, paste_ratio, thermal_width, thermal_gap;
    double thermal_angle = 90, corner_ratio = 0.25;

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
    Vec a, b;                     // fp_rect, fp_poly: the points KiCad keeps as its ends
    std::optional<Vec> mid;       // fp_arc: the middle point as given; fp_circle: the point given on it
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
    PadCopper copper;             // built from geom (build_graphic_copper)
    int layer = 0;                // index into Board::copper_layers, -1 if disabled
    std::string disabled_layer;   // retained for the ratsnest
    int net = 0;
    bool has_net = false;         // board gr_*: explicit (net ...) was present in the file
    int footprint = -1;           // index into Board::footprints; -1: the board's own
    int group = -1;               // its own group (one inside the footprint for an fp_*), -1 = none
    std::string uuid;
    int line = 0;
};

struct FootprintField {
    std::string name;
    std::string text;             // as in the file: text variables are not expanded
};

struct Footprint {
    std::string reference;        // the text of its Reference field
    // Its fields as KiCad has them: Reference, Value, Datasheet and Description, which every
    // footprint has, then its own in the order of the file.
    std::vector<FootprintField> fields;
    // The text of the first field with exactly this name; empty if there is none.
    std::string_view field(std::string_view name) const;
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
    // (component_classes (class "name") ...): the classes the schematic gave it, in file order.
    // The project file can add more (ClassAssignments).
    std::vector<std::string> component_classes;
    // Groups of pad numbers allowed to short (net ties). An empty string
    // preserves a nonempty declaration that assigns no pad numbers.
    std::vector<std::vector<std::string>> net_tie_groups;
    // The net-tie group a pad number belongs to (the last one naming it), or -1.
    int net_tie_group(std::string_view number) const;
    std::vector<FpGraphic> courtyard[2];  // F.CrtYd, B.CrtYd
    // A graphic on that layer isn't read as KiCad reads it (a curve, a rounded rectangle, a
    // scaled footprint): the courtyard checks list the side as not checked.
    bool courtyard_unread[2] = {false, false};
    int first_pad = 0;            // its pads are Board::pads[first_pad, first_pad + pad_count)
    int pad_count = 0;
    int line = 0;
    bool locked = false;
    std::string description, keywords;
    std::optional<double> paste_margin, paste_ratio;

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
    std::uint64_t layers = 0;        // copper layers
    std::uint32_t all_copper = 0;    // canonical 32-bit copper mask (retains disabled copper when no enabled layer)
    std::uint64_t other_layers = 0;  // non-copper layers (indexed by non_copper_layer_index)
    std::string name;
    std::string uuid;
    int priority = 0;
    std::optional<double> clearance;  // (connect_pads (clearance x)), nm
    int zone_connect = 1;        // 0 none, 1 thermal, 2 solid, 3 thermal for PTH only
    bool rule_area = false;       // (keepout ...)
    bool teardrop = false;        // a teardrop: checked like a track against other zones
    bool filled = false;          // (fill yes): KiCad filled it
    bool thick_outline = false;   // KiCad adds half the minimum width around the fills (KiCad 5)
    // Rule areas: what they keep out.
    bool no_tracks = false, no_vias = false, no_pads = false, no_pours = false, no_footprints = false;
    std::vector<std::vector<Vec>> outline;  // the zone's outline rings, board coordinates
    std::vector<ZoneFill> fills;
    std::vector<ZoneFill> other_fills;  // filled polygons on non-copper layers (keepouts)
    int footprint = -1;           // a footprint's own zone
    int group = -1;               // index into Board::groups, -1 = in no group
    int line = 0;
    bool locked = false, hatch = false, placement = false;
    std::string source_type = "Sheet Name", source_name;
    int remove_islands = 0;
    // ZONE_SETTINGS defaults in KiCad 10.0.9.
    double min_width = 250000, thermal_width = 500000, thermal_gap = 500000;
    double hatch_width = 1000000, hatch_gap = 1500000, hatch_min = 0.15;
    double smoothing_effort = 0, smoothing_amount = 0.1;
};

// A group of items: on the board, or inside one footprint. Each item is in one group at most,
// and a group can be in a group. A tuning pattern is also a group in KiCad.
struct Group {
    std::string name;
    int parent = -1;              // the group that it is in, -1 = none; never makes a loop
    int footprint = -1;           // a group inside a footprint: index into Board::footprints
    bool tuning = false;          // a tuning generator, distinct from a group with the same name
    bool locked = false;
};

// Text metrics are independent of the copper geometry of the characters.
struct Text {
    enum Kind { Plain, Box, Dimension, Leader, Cell } kind = Plain;
    int layer = -1;  // copper layers first, then Board::other_layers
    int footprint = -1, group = -1, line = 0;
    std::string uuid;
    Vec at;
    double height = 0, width = 0, thickness = 0, pen = 0;
    bool mirrored = false, outline = false, bold = false, knockout = false, italic = false;
    bool locked = false, keep_upright = false;
    double angle = 0;
    std::string value, field, font = "KiCad Font";
    std::string_view horizontal = "Center", vertical = "Center";
    // parseRenderCache makes a separate outline glyph from each polygon.
    // Empty if KiCad would render the text again or the cache cannot be verified.
    PolySet glyphs;
};

struct Board {
    std::vector<Text> texts;  // visible text only
    std::vector<std::pair<std::string, std::string>> other_layers;  // canonical name and alias
    std::size_t enabled_other_layers = 0;  // the file can also refer to disabled layers

    std::string version;                    // file format version, e.g. 20241229
    std::vector<std::string> copper_layers; // stack order: F.Cu, In1.Cu, ..., B.Cu
    std::vector<std::string> copper_user_names;  // the board's own name for each ("" if none)
    std::string edge_user_name;             // the same for Edge.Cuts
    std::vector<std::string> nets;          // nets[0] == "" (no net)
    // KiCad assigns net codes in declaration order. HyperDRC interns names in order of use.
    std::vector<std::string> declared_nets;  // empty for a board without a numbered net table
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
    std::vector<GraphicGeom> edge_shapes;  // source shape of each outline item, before splitting
    std::size_t edge_items = 0;             // source outline graphics (board and footprints)
    std::vector<Footprint> footprints;
    std::vector<Pad> pads;
    std::vector<Zone> zones;
    std::vector<Group> groups;
    std::vector<CopperGraphic> graphics;    // on copper layers
    std::vector<std::string> notes;         // things read approximately or skipped
    bool incomplete_geometry = false;      // some geometry is not fully checked
    bool unread_rules = false;             // rules in the board file (KiCad 5), which KiCad uses
    // Visible text, barcodes, tables and dimensions on copper layers, on the board or in
    // footprints, that are not read yet (docs/PLAN.md, items 11 and 12). They are copper all the
    // same: a check that depends on all the copper being there (creepage) is not complete while
    // any exist.
    std::size_t unread_copper = 0;
    // The item kinds that were read. The others are empty here, whatever the file has.
    Reads read = reads::kAll;
    bool unread_connections = false;  // board graphics absent from the connectivity graph
    // All of unread_copper, the items of an unknown kind and the scaled footprints. A note names
    // each kind. A board that has any is not proven clean.
    std::size_t items_not_checked = 0;

    // A board assembled or edited in memory can have an absent parent.
    const Footprint* footprint_at(int index) const {
        const auto i = static_cast<std::size_t>(index);
        return i < footprints.size() ? &footprints[i] : nullptr;
    }

    int copper_index(std::string_view name) const;  // -1 if not a copper layer of this board
    int net_id(const std::string& name);             // interns; "" -> 0

private:
    std::unordered_map<std::string, int> net_index_;
};

// Parse the text of a .kicad_pcb file. Throws ParseError on malformed input. With `times`,
// adds the time of each reading stage to it. Large files are read on up to `threads` threads
// (0: as parse_sexpr chooses); the board is the same for any number. Item kinds that are not in
// `what` are skipped: they are not built, and an error inside one is not found.
Board read_board(std::string_view text, StageTimes* times = nullptr, unsigned threads = 0, Reads what = reads::kAll);
// Read and parse a file. Throws std::runtime_error if it can't be read, or if it is written to
// while it is being read.
Board load_board(const std::filesystem::path& path, StageTimes* times = nullptr, unsigned threads = 0, Reads what = reads::kAll);

// Rebuild the copper graphics that depend on the board's max error (Beziers, filled rectangles
// with rounded corners) for one that isn't KiCad's default: the project gives it, after the board
// is read.
void set_max_error(Board& b, double max_error);

// Stack order of KiCad copper layer names: F.Cu first, In1.Cu.. by number, B.Cu last.
// Returns false for names that aren't copper layers.
bool copper_order_key(std::string_view name, int& key);

// Canonical index (0..62) of a KiCad non-copper layer name (e.g. B.SilkS, B.Silkscreen,
// F.Mask, User.1..User.45), or -1 if not a known non-copper layer.
int non_copper_layer_index(std::string_view name);

}  // namespace hd
