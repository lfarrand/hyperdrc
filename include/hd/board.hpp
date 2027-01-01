// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The subset of a KiCad board that HyperDRC reads: tracks (segments and arcs), vias, the board
// outline, text, graphics on the selected layers, and footprints with their pads and courtyards. Everything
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
// The two entries refer to the front and back faces, in that order.
using MaskSides = std::array<bool, 2>;

// One copper track: a straight segment a-b, or (arc == true) the exact arc `geom` from a to b.
// An (arc ...) whose three points are collinear, or so near it that KiCad 10.0.9 reads it as a
// straight track, is the straight segment a-b here too.
struct Track {
    Vec a, b;
    bool mask = false;
    double mask_margin = 0;
    std::optional<double> local_mask_margin;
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
    bool locked = false;
    double mask_width = -1;  // exposed track width, nm, or -1 when covered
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
    MaskSides tented{true, true};
    ViaType type = ViaType::Through;
    // Its first and last copper layer in stack order ("keep end layers" keeps the pad there):
    // F.Cu and B.Cu for a through via, as in KiCad, whatever layer pair the file gives. An end
    // can be a disabled layer (Board::disabled_layers).
    int layer_from = 0;
    int layer_to = 0;
    // Length rules use the drill endpoints after PCB_VIA::SanitizeLayers.
    int drill_start = 0;
    int drill_end = 0;
    // KiCad's PCB_VIA::GetLayerSet: the layers that rules and hole tests see. Without a disabled
    // end, this is every layer from the first to the last. With one, KiCad counts as many layers
    // as the board has from the first one and goes on past the last inner layer to B.Cu.
    std::uint64_t layers = 0;
    // The layers from its first to its last one (PCB_VIA::IsOnLayer). FlashLayer and
    // creepage use this span. Connectivity also requires membership in `layers`.
    std::uint64_t span = 0;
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

// One piece of an edge clearance graphic (Edge.Cuts or Margin).
// All pieces of a rectangle or polygon share `item`.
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

struct EdgeSeg {
    Vec a, b;
    bool curved = false;
    bool straight_arc = false;  // KiCad changed a graphic arc to a segment before placement.
    bool off_semicircle = false;  // The original arc midpoint is off the circle with the two ends as its diameter.
    Arc geom;
    int item = 0;
    Vec at;               // the item's position as KiCad gives it: an arc's or circle's centre, else its first point
    int footprint = -1;   // a footprint's own outline graphic: index into Board::footprints
    int group = -1;       // index into Board::groups, -1 = in no group
    // The item as KiCad draws it, in whole nm, for KiCad's creepage model with a groove width: an
    // arc's centre and its ends by increasing angle, or a
    // circle's centre and the point that gives its radius.
    Vec drawn_centre, drawn_start, drawn_end;
    int margin_layer = -1;     // index in tech_layers for Margin, -1 for a real board edge
    double width = 0;          // the line width
    double corner_radius = 0;  // radius of the original Edge.Cuts rectangle, on each piece
    bool filled = false;       // filled Edge.Cuts graphic (solid rect/poly, or solid/hatched circle)
    int fill_poly = -1;        // index into Board::edge_polys for a filled rect or poly, else -1
    std::string kind;     // gr_line, gr_arc, gr_circle, gr_rect, gr_poly, gr_curve
    std::string uuid;
    int line = 0;
    std::optional<std::pair<Vec, Vec>> controls;  // Bezier inner points. The project sets the chord error.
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
    unsigned silk = 0;            // outer silkscreen layers, bit 0 front, bit 1 back
    std::uint16_t tech_layers = 0;  // surface_bit bits for Adhes, Paste, CrtYd, Fab
    int footprint = -1;           // index into Board::footprints
    std::string number;
    PadAttr attr = PadAttr::SMD;
    Vec at;                       // board position: the hole's centre
    double angle = 0;             // degrees, board frame (as in the file)
    std::uint64_t technical = 0;  // bit i for technical_name(kTechnicalBase+i)
    std::uint64_t layers = 0;     // copper layers: bit i is Board::copper_layers[i]
    std::uint64_t disabled = 0;   // disabled copper layers it names ("*.Cu" names them all),
                                  // for existsOnLayer() and net-tie checks
    std::uint32_t absent_inner = 0;  // see Zone::absent_inner
    MaskSides mask{};
    double effective_mask_margin = 0;     // pad, footprint or board value, before the size limit
    std::optional<double> local_mask_margin;
    std::vector<PadCopper> copper;            // copper[0] unless layer_shape says otherwise
    std::vector<std::uint8_t> layer_shape;    // per copper layer, an index into copper (empty: 0)
    std::vector<PadGeom> geoms;               // what each entry of copper was built from
    // The shape on each layer KiCad's pad checks look at (PADSTACK::ForEachUniqueLayer), as
    // indices into geoms: one entry for each layer, so a shape can come more than once.
    // Empty: one layer, with geoms[0].
    std::vector<std::uint8_t> checked_shapes;
    static constexpr int kNotOnBoard = 64;    // more than any copper layer: no rule's layers have it
    std::vector<int> checked_layers;          // enabled or disabled copper layer of each, or kNotOnBoard
    // The layers in the file's list that the pad checks ask about, on this board or not.
    enum LayerFlag : unsigned { kFrontCu = 1, kBackCu = 2, kInnerCu = 4, kFrontMask = 8, kBackMask = 16, kFrontPaste = 32, kBackPaste = 64 };
    unsigned layer_flags = 0;
    bool has_copper_layer() const { return (layer_flags & (kFrontCu | kBackCu | kInnerCu)) != 0; }
    std::int64_t die_delay = 0;   // pad-to-die time, attoseconds
    std::int64_t die_length = 0;  // pad-to-die distance, nm
    Vec drill;                    // drill size; (0, 0) when there is no hole
    bool oblong = false;          // a slot
    HoleShape hole;               // valid when has_hole()
    int net = 0;
    std::optional<double> clearance;  // the pad's own clearance override, nm (may be negative)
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
    bool no_connect = false;      // (pintype ...) contains "no_connect"
    bool can_have_number = true;  // no for unplated holes and pads without copper (apertures)
    Bores bores;                  // its backdrills, counterbores and countersinks
    std::string uuid;
    int line = 0;
    Teardrops teardrops;
    std::string pin_name, pin_type;
    std::optional<double> mask_margin, paste_margin, paste_ratio, thermal_width, thermal_gap;
    double thermal_angle = 90, corner_ratio = 0.25;

    // KiCad tests the full padstack layer set, even on a board with fewer layers.
    bool names_copper() const { return layers || disabled || absent_inner; }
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
    Vec report_pos;               // KiCad's GetPosition() in board coordinates
    std::string kind_name;        // gr_line, fp_poly, ...
    std::string uuid;
    int line = 0;
};

// Copper drawn in a net-tie footprint, which may join its pads: a graphic in board
// coordinates. Only the net-tie check uses these (docs/PLAN.md, items 10 to 12).
struct NetTieCopper {
    int graphic = -1;           // source in Board::graphics, shared by all the strokes of a chain
    PadPrimitive shape;
    std::string kind;             // fp_line, fp_arc, fp_circle, fp_rect, fp_poly
    std::uint64_t layers = 0;     // copper layers
    int net = 0;
    std::string uuid;
    int line = 0;
};
// A board or footprint drawing, in board coordinates. Only copper enters the pair checks.
struct Drawing {
    std::string kind;             // gr_line, gr_arc, ..., fp_curve
    GraphicGeom geom;
    int layer = 0;                // copper index, board drawing layer or canonical physical layer
    int mask_layer = -1;          // solder mask opening on an outer copper layer
    bool mask = false;
    double mask_margin = 0;
    std::optional<double> local_mask_margin;
    std::string disabled_layer;   // retained for the ratsnest
    int net = 0;
    bool has_net = false;         // board gr_*: explicit (net ...) was present in the file
    int footprint = -1;           // index into Board::footprints; -1: the board's own
    int group = -1;               // its own group (one inside the footprint for an fp_*), -1 = none
    std::string uuid;
    int line = 0;
    bool mask_open = false;  // a graphic on outer copper can also be on the mask
    std::string barcode_text;
};

struct CopperGraphic : Drawing {
    PadCopper copper;             // built from geom (build_graphic_copper)
};

// A text, field, text box, table, barcode or dimension on Edge.Cuts: never part of the board's
// outline (text_on_edge_cuts).
struct EdgeText {
    std::string kind;             // gr_text, property, dimension, ...
    Vec at;                       // KiCad's position of the item, on the board
    std::string uuid;
    int footprint = -1;           // index into Board::footprints, or -1
    int line = 0;
    std::string text;             // text value (or formatted dimension / barcode text)
    std::string field;            // property name or table column count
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
    // The first field with this name, or null if absent.
    const FootprintField* find_field(std::string_view name) const;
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
    // (component_classes (class "name") ...): the classes the schematic gave it, in file order.
    // The project file can add more (ClassAssignments).
    std::vector<std::string> component_classes;
    // Groups of pad numbers allowed to short (net ties). An empty string
    // preserves a nonempty declaration that assigns no pad numbers.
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
    // A graphic on that layer isn't read as KiCad reads it (a curve, a rounded rectangle, a
    // scaled footprint): the courtyard checks list the side as not checked.
    bool courtyard_unread[2] = {false, false};
    int first_pad = 0;            // its pads are Board::pads[first_pad, first_pad + pad_count)
    int pad_count = 0;
    bool pads_read = true;        // no: a scaled footprint, whose pads are not in Board::pads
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
    // Copper layers. As in KiCad, disabled layers count for a footprint's zone, and for a board
    // zone that is on no enabled layer (copper or technical).
    std::uint64_t layers = 0;
    std::uint64_t other_layers = 0;  // non-copper layers (indexed by non_copper_layer_index)
    std::uint32_t absent_inner = 0;
    std::vector<int> tech_layers; // its other layers: indices into Board::tech_layers
    std::uint64_t technical = 0;  // bit i for technical_name(kTechnicalBase+i)
    std::uint16_t surface_layers = 0;  // surface_bit bits for non-copper layers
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
    // The same rings with each arc as the chain of points KiCad makes of it (up to 0.5 um from the
    // arc, where `outline` is within 10 nm). Empty when the outline has no arc.
    std::vector<std::vector<Vec>> kicad_outline;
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
    int footprint = -1;          // index into Board::footprints, or -1
    int net = 0;                 // board graphic net, or 0
    std::string text;            // text value (or formatted dimension / barcode text)
    std::string field;           // property name or table column count
};

// Text metrics are independent of the copper geometry of the characters.
struct TextStroke {
    Vec a, b;
    double radius;
};
struct Text {
    enum Kind { Plain, Box, Dimension, Leader, Cell, Table } kind = Plain;
    struct RenderCache {
        std::string text;
        double angle = 0;
        PolySet glyphs;
    };
    std::vector<TextStroke> strokes;  // on copper, silkscreen, mask and silk target layers
    std::vector<Vec> mask_box;        // filled box corners for text boxes on mask layers
    double mask_box_border = 0;       // border stroke width for text boxes on mask layers
    int layer = -1;  // copper layer or kTechLayer + index into Board::tech_layers
    int footprint = -1, group = -1, line = 0;
    std::string uuid;
    Vec at;
    std::string content;
    bool hidden = false;
    bool implicit = false;            // a built-in field absent from the file
    double height = 0, width = 0, thickness = 0, pen = 0;
    double line_spacing = 1.0;
    bool mirrored = false, outline = false, bold = false, knockout = false, italic = false;
    bool locked = false, keep_upright = false;
    double angle = 0;
    std::string value, field, font = "KiCad Font";
    std::string_view horizontal = "Center", vertical = "Center";
    // Text box and table cell geometry in board coordinates, for LinebreakText
    // and GetDrawPos when optional outline font rendering is active.
    bool has_box_geom = false;
    bool box_is_poly = false;
    Vec box_start, box_end;
    std::vector<Vec> box_pts;
    double box_angle = 0;
    double margin_left = 0, margin_top = 0, margin_right = 0, margin_bottom = 0;
    // parseRenderCache makes a separate outline glyph from each polygon.
    // Empty if KiCad would render the text again or the cache cannot be verified.
    PolySet glyphs;
    // Rectangular board text box. A negative stroke omits the border.
    std::optional<Vec> stroke_box_end;
    double border = -1;
    double sliver_border = -1;  // KiCad adds only an enabled border to the filled box.
    bool pending_silk = false;  // the project can supply variables or an outline font
    bool unsupported_silk_target = false;  // geometry unavailable on a non-silk target layer
    // Box/Cell bounds. For dimensions, the line bounds if the label was
    // placed, otherwise a conservative bound used only to prove containment.
    std::optional<BBox> box;
    std::optional<Vec> dimension_label;
    // Saved render_cache on a board text box whose text needs font metrics
    // (LinebreakText) to verify whether KiCad keeps it or regenerates it.
    std::optional<RenderCache> unverified_cache;
};

struct Board {
    std::filesystem::path file_path;  // Empty for a board read from memory.
    std::vector<Text> texts;  // visible text only
    std::vector<Text> extra_texts;  // hidden fields, implicit fields and tables for disallow / variables
    std::vector<std::pair<std::string, std::string>> title_block;
    std::unordered_map<std::string, std::string> cached_properties;  // board text variables saved with the board
    std::vector<Drawing> drawings;  // non-copper graphics and board barcodes
    // Report indices put the items used only by disallow last (after physical_graphics).
    const Text& text_item(std::size_t i) const { return i < texts.size() ? texts[i] : extra_texts[i - texts.size()]; }
    const Drawing& graphic_item(std::size_t i) const {
        if (i < graphics.size()) return graphics[i];
        i -= graphics.size();
        if (i < physical_graphics.size()) return physical_graphics[i];
        i -= physical_graphics.size();
        if (i < drawings.size()) return drawings[i];
        return surface.at(i - drawings.size());
    }
    std::size_t enabled_other_layers = 0;  // the file can also refer to disabled layers
    std::uint64_t sliver_unread = 0;  // copper layers with missing shapes
    std::string version;                    // file format version, e.g. 20241229
    std::vector<std::string> copper_layers; // stack order: F.Cu, In1.Cu, ..., B.Cu
    std::vector<std::string> copper_user_names;  // the board's own name for each ("" if none)
    std::string edge_user_name;             // the board's own name for Edge.Cuts ("" if none)
    // The other layers, in file order: the canonical name, and the other name that it goes by
    // (the board's own, or KiCad's standard one; "" if none). Edge.Cuts is always among them.
    std::vector<std::pair<std::string, std::string>> tech_layers;
    int edge_layer = 0;                     // Edge.Cuts, in tech_layers
    // KiCad's other inner copper layers (In1.Cu to In30.Cu), which the board does not use. An
    // item can still name one. Their layer indices follow those of copper_layers.
    std::vector<std::string> disabled_layers;
    std::vector<DisabledItem> disabled_items;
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
    double mask_margin = 0, mask_min_width = 0;
    double shape_mask_margin = 0;        // max non-negative solder_mask_margin across all gr_*/fp_* shapes
    double local_shape_mask_margin = 0;  // max non-negative explicit local solder_mask_margin on non-copper/non-mask shapes
    std::vector<CopperGraphic> other_graphics;  // non-copper/non-mask shapes without local override
    bool allow_mask_bridges_in_footprints = false;
    std::vector<CopperGraphic> mask_graphics;  // graphics on mask alone
    std::vector<Track> tracks;
    std::vector<Via> vias;
    std::vector<EdgeSeg> edges;
    std::vector<GraphicGeom> edge_shapes;  // source shape of each outline item, before splitting
    std::vector<Polygon> edge_polys;        // filled Edge.Cuts rectangles and polygons (EdgeSeg::fill_poly)
    std::size_t edge_items = 0;             // source outline graphics (board and footprints)
    std::vector<EdgeArea> edge_areas;       // the solid ones among them
    std::vector<OutlineGraphic> outline;    // the same graphics for the outline check, in KiCad's order
    std::optional<BBox> drawing_bounds;     // non-copper drawings, only needed if there is no outline
    std::vector<EdgeText> edge_texts;       // text on Edge.Cuts
    std::vector<Footprint> footprints;
    std::vector<Pad> pads;
    std::vector<Zone> zones;
    std::vector<Group> groups;
    std::vector<NetTieCopper> net_tie_copper;
    std::vector<CopperGraphic> graphics;    // on copper layers
    std::vector<std::array<unsigned char, 16>> other_uuids;  // non-footprint item IDs not stored above
    // With physical rules, also read the strokes on other layers, including Edge.Cuts.
    // Their report indices follow those of the copper graphics.
    std::vector<CopperGraphic> physical_graphics;
    bool physical_geometry = false;
    std::uint64_t unread_technical = 0;  // text, dimensions, tables and barcodes
    // Surface indices follow the copper, physical and disallow drawings. Keep these shapes
    // out of copper connectivity, clearance and creepage.
    std::vector<CopperGraphic> surface;    // silkscreen, Margin, Edge.Cuts and tech layers
    std::uint16_t unsupported_silk_targets = 0;  // zones and graphics on extra silk targets
    std::size_t surface_begin() const { return graphics.size() + physical_graphics.size() + drawings.size(); }
    std::vector<std::string> notes;         // things read approximately or skipped
    bool incomplete_geometry = false;      // some geometry is not fully checked
    bool unread_rules = false;             // rules in the board file (KiCad 5), which KiCad uses
    // Copper the reader skipped, including graphics, visible text, barcodes, tables,
    // dimensions and targets. Creepage needs all of it.
    // The sliver check records missing geometry separately for each layer.
    std::size_t unread_copper = 0;
    std::size_t copper_graphics_not_checked = 0;  // subset of unread_copper (PLAN item 10)
    // The item kinds that were read. The others are empty here, whatever the file has.
    Reads read = reads::kAll;
    // Footprints with a scale (KiCad 11 files): their pads and graphics are not read, so a
    // board that has one is never proven clean (docs/PLAN.md, item 63).
    std::size_t scaled_footprints = 0;
    // Items of a kind that HyperDRC reads which were left out (each has a note): outline graphics
    // in a form it doesn't read, tracks and vias on a layer that isn't copper, the pads of a
    // scaled footprint.
    std::size_t skipped_items = 0;
    bool unread_connections = false;  // board graphics absent from the connectivity graph
    std::size_t copper_texts = 0;  // copper text items with stroke geometry
    // All of unread_copper, the items of an unknown kind and the scaled footprints. A note names
    // each kind. A board that has any is not proven clean.
    std::size_t items_not_checked = 0;

    // A board assembled or edited in memory can have an absent parent.
    const Footprint* footprint_at(int index) const {
        const auto i = static_cast<std::size_t>(index);
        return i < footprints.size() ? &footprints[i] : nullptr;
    }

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

// Parse an item ID as KiCad compares KIID values (16 bytes, case-insensitive).
// Returns nullopt for invalid IDs; returns zero bytes for the nil UUID.
std::optional<std::array<unsigned char, 16>> parse_item_id(std::string_view s);

// Parse the text of a .kicad_pcb file. Throws ParseError on malformed input. With `times`,
// adds the time of each reading stage to it. Large files are read on up to `threads` threads
// (0: as parse_sexpr chooses); the board is the same for any number.
// Whether to read the footprints' values and fields. Only the schematic parity checks use them,
// and they are much text, so the reader skips them by default.
enum class ReadFields { No, Yes };

// Parse the text of a .kicad_pcb file. Throws ParseError on malformed input. With `times`,
// adds the time of each reading stage to it. Large files are read on up to `threads` threads
// (0: as parse_sexpr chooses); the board is the same for any number. Item kinds that are not in
// `what` are skipped: they are not built, and an error inside one is not found.
Board read_board(std::string_view text, StageTimes* times = nullptr, unsigned threads = 0, Reads what = reads::kAll);
inline Board read_board(std::string_view text, StageTimes* times, unsigned threads, ReadFields) {
    return read_board(text, times, threads, reads::kAll);
}
inline Board read_board(std::string_view text, StageTimes* times, ReadFields) {
    return read_board(text, times, 0, reads::kAll);
}
// Read and parse a file. Throws std::runtime_error if it can't be read, or if it is written to
// while it is being read.
Board load_board(const std::filesystem::path& path, StageTimes* times = nullptr, unsigned threads = 0, Reads what = reads::kAll);
inline Board load_board(const std::filesystem::path& path, StageTimes* times, unsigned threads, ReadFields) {
    return load_board(path, times, threads, reads::kAll);
}
inline Board load_board(const std::filesystem::path& path, StageTimes* times, ReadFields) {
    return load_board(path, times, 0, reads::kAll);
}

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
