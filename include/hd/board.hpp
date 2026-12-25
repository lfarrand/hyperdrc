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
#include <utility>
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
    int layer = 0;        // copper layer index (Board::layer_name); one that is disabled has no copper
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
    // Its first and last copper layer in stack order ("keep end layers" keeps the pad there):
    // F.Cu and B.Cu for a through via, as in KiCad, whatever layer pair the file gives. An end
    // can be a disabled layer (Board::disabled_layers).
    int layer_from = 0;
    int layer_to = 0;
    // KiCad's PCB_VIA::GetLayerSet: the layers that rules and hole tests see. Without a disabled
    // end, this is every layer from the first to the last. With one, KiCad counts as many layers
    // as the board has from the first one and goes on past the last inner layer to B.Cu.
    std::uint64_t layers = 0;
    // The layers from its first to its last one (PCB_VIA::IsOnLayer). The via has a pad and
    // connects on those of `layers` that are here too. Creepage looks at these alone.
    std::uint64_t span = 0;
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

// The inside of a solid graphic on Edge.Cuts: copper in it is on the outline as much as copper
// across its line (which is in Board::edges).
struct EdgeArea {
    int item = 0;                 // EdgeSeg::item of its pieces
    Polygon poly;                 // no edges: a disc
    Vec centre;
    double radius = 0;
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
    std::uint64_t disabled = 0;   // disabled copper layers it names ("*.Cu" names them all): only
                                  // existsOnLayer() sees these
    std::uint32_t absent_inner = 0;  // see Zone::absent_inner
    std::vector<PadCopper> copper;            // copper[0] unless layer_shape says otherwise
    std::vector<std::uint8_t> layer_shape;    // per copper layer, an index into copper (empty: 0)
    std::vector<PadGeom> geoms;               // what each entry of copper was built from
    // The shape on each layer KiCad's pad checks look at (PADSTACK::ForEachUniqueLayer), as
    // indices into geoms: one entry for each layer, so a shape can come more than once.
    // Empty: one layer, with geoms[0].
    std::vector<std::uint8_t> checked_shapes;
    static constexpr int kNotOnBoard = 64;    // more than any copper layer: no rule's layers have it
    std::vector<int> checked_layers;          // the copper layer of each, or kNotOnBoard
    // The layers in the file's list that the pad checks ask about, on this board or not.
    enum LayerFlag : unsigned { kFrontCu = 1, kBackCu = 2, kInnerCu = 4, kFrontMask = 8, kBackMask = 16, kFrontPaste = 32, kBackPaste = 64 };
    unsigned layer_flags = 0;
    bool has_copper_layer() const { return (layer_flags & (kFrontCu | kBackCu | kInnerCu)) != 0; }
    double mask_margin = 0;       // (solder_mask_margin x), nm; 0 when not given
    double paste_margin = 0;      // (solder_paste_margin x), nm
    double paste_ratio = 0;       // (solder_paste_margin_ratio x)
    Vec drill;                    // drill size; (0, 0) when there is no hole
    bool oblong = false;          // a slot
    HoleShape hole;               // valid when has_hole()
    int net = 0;
    std::optional<double> clearance;  // the pad's own clearance override, nm (may be negative)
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
    bool no_connect = false;      // (pintype ...) contains "no_connect"
    bool can_have_number = true;  // no for unplated holes and pads without copper (apertures)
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

// A graphic on Edge.Cuts as the file gives it, for the outline check, which needs it as KiCad
// holds it: the points are in the footprint's frame, not yet turned and moved (EdgeSeg has the
// placed pieces that copper is checked against).
struct OutlineGraphic {
    enum class Kind { Segment, Rect, Circle, Arc, LegacyArc, Bezier, Poly };
    enum class Fill { None, Solid, Hatch };
    // A polygon's corner (a), or an arc a-mid-b in its boundary.
    struct Node {
        bool arc = false;
        Vec a, mid, b;
    };
    Kind kind = Kind::Segment;
    // Segment, Rect: a-b. Circle: centre a, a point on it b. Arc: a-c1-b. Bezier: a, c1, c2, b.
    // LegacyArc (before KiCad 6): centre a, start b, `sweep` degrees.
    Vec a, b, c1, c2;
    double sweep = 0;
    std::vector<Node> nodes;      // Poly
    double corner_radius = 0;     // Rect
    double width = 0;
    Fill fill = Fill::None;
    int footprint = -1;           // index into Board::footprints, or -1 for a board graphic
    Vec at;                       // the footprint's position and angle
    double angle = 0;
    std::string kind_name;        // gr_line, fp_poly, ...
    std::string uuid;
    int line = 0;
};

// Copper drawn in a net-tie footprint, which may join its pads: a graphic in board
// coordinates. Only the net-tie check uses these (docs/PLAN.md, items 10 to 12).
struct NetTieCopper {
    PadPrimitive shape;
    std::string kind;             // fp_line, fp_arc, fp_circle, fp_rect, fp_poly
    std::uint64_t layers = 0;     // copper layers
    int net = 0;
    std::string uuid;
    int line = 0;
};

// A text, field, text box, table, barcode or dimension on Edge.Cuts: never part of the board's
// outline (text_on_edge_cuts).
struct EdgeText {
    std::string kind;             // gr_text, property, dimension, ...
    Vec at;                       // KiCad's position of the item, on the board
    std::string uuid;
    int footprint = -1;           // index into Board::footprints, or -1
    int line = 0;
};
struct Footprint {
    std::string reference;
    // Only with ReadFields::Yes: the value, and the other fields by name (KiCad's default ones,
    // Datasheet and Description, included). A name that is there twice has its last text.
    std::string value;
    std::unordered_map<std::string, std::string> fields;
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
    bool net_tie = false;         // KiCad's IsNetTie: some group's text is not empty ("," counts)
    bool own_stackup = false;     // (stackup ...): its plated pads keep the layers the file gives
    int first_zone = 0;           // Board::zones[first_zone, first_zone + zone_count)
    int zone_count = 0;
    int first_tie_copper = 0;     // Board::net_tie_copper[first_tie_copper, + tie_copper_count)
    int tie_copper_count = 0;
    bool pads_unread = false;     // A scaled footprint has no pads in the model.
    bool tie_unread = false;      // a net tie with copper that is not read, or read approximately
    std::vector<FpGraphic> courtyard[2];  // F.CrtYd, B.CrtYd
    int first_pad = 0;            // its pads are Board::pads[first_pad, first_pad + pad_count)
    int pad_count = 0;
    bool pads_read = true;        // no: a scaled footprint, whose pads are not in Board::pads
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
    // Copper layers. As in KiCad, disabled layers count for a footprint's zone, and for a board
    // zone that is on no enabled layer (copper or technical).
    std::uint64_t layers = 0;
    std::uint32_t absent_inner = 0;
    std::vector<int> tech_layers; // its other layers: indices into Board::tech_layers
    std::string name;
    std::string uuid;
    int priority = 0;
    std::optional<double> clearance;  // (connect_pads (clearance x)), nm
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
};

// An item other than a track, via, pad or zone that is on a disabled copper layer: a graphic,
// text, a dimension, a table (and each of its cells) and so on. KiCad gives a finding for each.
struct DisabledItem {
    std::string kind;             // the file's keyword: gr_line, fp_text, property, table_cell...
    std::string label;            // for the text report: "gr_text", "property Value of R1"
    int layer = 0;                // copper layer index, at or above Board::copper_layers.size()
    Vec at;
    std::string uuid;
    int line = 0;
    bool kicad_unnamed = false;  // BOARD::FillItemMap cannot identify this item
};

struct Board {
    std::string version;                    // file format version, e.g. 20241229
    std::vector<std::string> copper_layers; // stack order: F.Cu, In1.Cu, ..., B.Cu
    std::vector<std::string> copper_user_names;  // the board's own name for each ("" if none)
    // The other layers, in file order: the canonical name, and the other name that it goes by
    // (the board's own, or KiCad's standard one; "" if none). Edge.Cuts is always among them.
    std::vector<std::pair<std::string, std::string>> tech_layers;
    int edge_layer = 0;                     // Edge.Cuts, in tech_layers
    // KiCad's other inner copper layers (In1.Cu to In30.Cu), which the board does not use. An
    // item can still name one. Their layer indices follow those of copper_layers.
    std::vector<std::string> disabled_layers;
    std::vector<DisabledItem> disabled_items;
    std::vector<std::string> nets;          // nets[0] == "" (no net)
    double thickness = 1600000;             // (general (thickness ...)), nm; KiCad's default 1.6 mm
    std::vector<Track> tracks;
    std::vector<Via> vias;
    std::vector<EdgeSeg> edges;
    std::size_t edge_items = 0;             // source outline graphics (board and footprints)
    std::vector<EdgeArea> edge_areas;       // the solid ones among them
    std::vector<OutlineGraphic> outline;    // the same graphics for the outline check, in KiCad's order
    std::vector<EdgeText> edge_texts;       // text on Edge.Cuts
    std::vector<Footprint> footprints;
    std::vector<Pad> pads;
    std::vector<Zone> zones;
    std::vector<Group> groups;
    std::vector<NetTieCopper> net_tie_copper;
    std::vector<std::string> notes;         // things read approximately or skipped
    bool incomplete_geometry = false;      // geometry that is not read as KiCad's collision check has it
    bool unread_rules = false;             // rules in the board file (KiCad 5), which KiCad uses
    // Graphics and visible text on copper layers, on the board or in footprints, that are not
    // read yet (docs/PLAN.md, items 10 to 12). They are copper all the same: a check that
    // depends on all the copper being there (creepage) is not complete while any exist.
    std::size_t unread_copper = 0;
    // Footprints with a scale (KiCad 11 files): their pads and graphics are not read, so a
    // board that has one is never proven clean (docs/PLAN.md, item 63).
    std::size_t scaled_footprints = 0;
    // Items of a kind that HyperDRC reads which were left out (each has a note): outline graphics
    // in a form it doesn't read, tracks and vias on a layer that isn't copper, the pads of a
    // scaled footprint.
    std::size_t skipped_items = 0;

    int copper_index(std::string_view name) const;  // -1 if not a copper layer of this board
    int tech_index(std::string_view name);          // interns a layer that isn't copper
    int layer_index(std::string_view name) const;   // copper_index, disabled layers included
    std::string_view layer_name(int layer) const;   // the inverse; "" for no copper layer
    bool disabled(int layer) const {
        return layer >= static_cast<int>(copper_layers.size()) &&
               layer < static_cast<int>(copper_layers.size() + disabled_layers.size());
    }
    std::uint64_t enabled_mask() const;             // one bit for each of copper_layers
    int net_id(const std::string& name);             // interns; "" -> 0

private:
    std::unordered_map<std::string, int> net_index_;
};

// Whether to read the footprints' values and fields. Only the schematic parity checks use them,
// and they are much text, so the reader skips them by default.
enum class ReadFields { No, Yes };

// Parse the text of a .kicad_pcb file. Throws ParseError on malformed input. With `times`,
// adds the time of each reading stage to it. Large files are read on up to `threads` threads
// (0: as parse_sexpr chooses); the board is the same for any number.
Board read_board(std::string_view text, StageTimes* times = nullptr, unsigned threads = 0, ReadFields fields = ReadFields::No);
inline Board read_board(std::string_view text, StageTimes* times, ReadFields fields) {
    return read_board(text, times, 0, fields);
}
// Read and parse a file. Throws std::runtime_error if it can't be read, or if it is written to
// while it is being read.
Board load_board(const std::filesystem::path& path, StageTimes* times = nullptr, unsigned threads = 0, ReadFields fields = ReadFields::No);
inline Board load_board(const std::filesystem::path& path, StageTimes* times, ReadFields fields) {
    return load_board(path, times, 0, fields);
}

// Stack order of KiCad copper layer names: F.Cu first, In1.Cu.. by number, B.Cu last.
// Returns false for names that aren't copper layers.
bool copper_order_key(std::string_view name, int& key);

}  // namespace hd
