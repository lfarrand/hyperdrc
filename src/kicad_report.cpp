// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/kicad_report.hpp"
#include "text_vars.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <numbers>
#include <optional>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "hd/dru.hpp"
#include "hd/exclusions.hpp"
#include "hd/report.hpp"
#include "kicad_arc.hpp"

namespace hd {

namespace {

// Which list of the report a finding type goes into (PCB_MARKER's constructor).
enum class List : std::uint8_t { Violations, Unconnected, Parity };

struct TypeInfo {
    const char* key;
    const char* title;
    bool checked = false;  // HyperDRC has this check
    List list = List::Violations;
};

// KiCad's finding types in the order it lists them (pcbnew/drc/drc_item.cpp, allItemTypes),
// without its generic error and warning, which are not checks.
constexpr TypeInfo kTypes[] = {
    {"shorting_items", "Items shorting two nets", true},
    {"tracks_crossing", "Tracks crossing", true},
    {"clearance", "Clearance violation", true},
    {"creepage", "Creepage violation", true},
    {"via_dangling", "Via is not connected or connected on only one layer", true},
    {"track_dangling", "Track has unconnected end", true},
    {"starved_thermal", "Thermal relief connection to zone incomplete", true},
    {"copper_edge_clearance", "Board edge clearance violation", true},
    {"hole_clearance", "Hole clearance violation", true},
    {"hole_to_hole", "Drilled hole too close to other hole", true},
    {"holes_co_located", "Drilled holes co-located", true},
    {"track_width", "Track width", true},
    {"track_angle", "Track angle", true},
    {"track_segment_length", "Track segment length", true},
    {"annular_width", "Annular width", true},
    {"drill_out_of_range", "Hole size out of range", true},
    {"microvia_drill_out_of_range", "Micro via hole size out of range", true},
    {"courtyards_overlap", "Courtyards overlap", true},
    {"missing_courtyard", "Footprint has no courtyard defined", true},
    {"malformed_courtyard", "Footprint has malformed courtyard", true},
    {"invalid_outline", "Board has malformed outline", true},
    {"copper_sliver", "Copper sliver", true},
    {"solder_mask_bridge", "Solder mask aperture bridges items with different nets", true},
    {"connection_width", "Copper connection too narrow", true},
    {"track_on_post_machined_layer", "Track connected to post-machined or backdrilled layer", true},
    {"track_not_centered_on_via", "Track endpoint not centered on via", true},
    {"tuning_profile_track_geometries", "Tuning profile track geometries"},
    {"duplicate_footprints", "Duplicate footprints", true, List::Parity},
    {"missing_footprint", "Missing footprint", true, List::Parity},
    {"extra_footprint", "Extra footprint", true, List::Parity},
    {"footprint_symbol_mismatch", "Footprint attributes don't match symbol", true, List::Parity},
    {"footprint_symbol_field_mismatch", "Footprint field does not match symbol field", true, List::Parity},
    {"footprint_filters_mismatch", "Footprint doesn't match symbol's footprint filters", true, List::Parity},
    {"net_conflict", "Pad net doesn't match schematic", true, List::Parity},
    {"unconnected_items", "Missing connection between items", true, List::Unconnected},
    {"length_out_of_range", "Track length out of range", true},
    {"skew_out_of_range", "Skew between tracks out of range", true},
    {"too_many_vias", "Too many or too few vias on a connection", true},
    {"diff_pair_gap_out_of_range", "Differential pair gap out of range", true},
    {"diff_pair_uncoupled_length_too_long", "Differential uncoupled length too long", true},
    {"silk_overlap", "Silkscreen clearance", true},
    {"silk_over_copper", "Silkscreen clipped by solder mask", true},
    {"silk_edge_clearance", "Silkscreen clipped by board edge", true},
    {"text_height", "Text height out of range", true},
    {"text_thickness", "Text thickness out of range", true},
    {"mirrored_text_on_front_layer", "Mirrored text on front layer", true},
    {"nonmirrored_text_on_back_layer", "Non-Mirrored text on back layer", true},
    {"items_not_allowed", "Items not allowed", true},
    {"text_on_edge_cuts", "Text or graphic on Edge.Cuts layer", true},
    {"zones_intersect", "Copper zones intersect", true},
    {"isolated_copper", "Isolated copper fill", true},
    {"footprint", "Footprint is not valid", true},
    {"padstack", "Padstack is questionable", true},
    {"pth_inside_courtyard", "PTH inside courtyard", true},
    {"npth_inside_courtyard", "NPTH inside courtyard", true},
    {"item_on_disabled_layer", "Item on a disabled copper layer", true},
    {"unresolved_variable", "Unresolved text variable", true},
    {"generic_warning", "Warning", true},
    {"generic_error", "Error", true},
    {"footprint_type_mismatch", "Footprint component type doesn't match footprint pads", true},
    {"lib_footprint_issues", "Footprint not found in libraries"},
    {"lib_footprint_mismatch", "Footprint doesn't match copy in library"},
    {"through_hole_pad_without_hole", "Through hole pad has no hole", true},
    {"missing_tuning_profile", "Missing tuning profile", true},
    {"padstack_invalid", "Padstack is not valid", true},
};
// Not in that list, so KiCad never names them as ignored checks.
constexpr TypeInfo kViaDiameter = {"via_diameter", "Via diameter", true};
constexpr TypeInfo kAssertion = {"assertion_failure", "Assertion failure", true};

const TypeInfo* type_info(std::string_view key) {
    if (key == kViaDiameter.key) return &kViaDiameter;
    if (key == kAssertion.key) return &kAssertion;
    for (const TypeInfo& t : kTypes)
        if (key == t.key) return &t;
    return nullptr;
}

std::string print(const char* format, double v) {
    char buf[400];  // "%.10f" of the largest double needs 320
    std::snprintf(buf, sizeof buf, format, v);
    return buf;
}

// As MessageTextFromValue: a value that would read as zero gets an exponent.
std::string print_nonzero(const char* format, double v) {
    std::string s = print(format, v);
    if (v != 0 && s.find_first_of("123456789") == std::string::npos) s = print("%.3e", v);
    return s;
}

// Without the zeros at the end.
std::string trimmed(std::string s) {
    s.erase(s.find_last_not_of('0') + 1);
    if (s.back() == '.') s.pop_back();
    return s;
}

// KiCad's exact text of a length: "0.2000004 mm" (StringFromValue).
std::string exact_length(double nm) { return trimmed(print("%.10f", nm / 1e6)) + " mm"; }

// "(<source> <what> <required>; actual <actual>)": rounded to 0.1 um, or exact where both
// would read the same (DRC_TEST_PROVIDER::formatMsg).
// `degrees`: the two are angles.
std::string limit_text(const std::string& source, const char* what, double required, double actual, bool degrees = false) {
    auto rounded = [&](double x) { return degrees ? print_nonzero("%.3f", x) + "\xc2\xb0" : kicad_length(x); };
    auto exact = [&](double x) { return degrees ? trimmed(print("%.4f", x)) + "\xc2\xb0" : exact_length(x); };
    std::string r = rounded(required), a = rounded(actual);
    if (r == a) {
        r = exact(required);
        a = exact(actual);
    }
    return "(" + source + " " + what + " " + r + "; actual " + a + ")";
}

template <class T>
const T& at(const std::vector<T>& v, int i) {
    return v.at(static_cast<std::size_t>(i));
}

// Where a requirement comes from: its name in the finding's description, and the rule the text
// report names (`has_rule == false`: KiCad writes "Local override"; a custom rule named "" has
// `has_rule == true` and `rule == ""`, which prints "Rule: ").
struct Source {
    std::string name, rule;
    bool has_rule = false;
};

class Describer {
public:
    Describer(const Board& b, const Rules& rules, const DrcResult& result) : b_(b), rules_(rules), result_(result) {}

    std::string item(const ItemRef& r, int net) const {
        switch (r.kind) {
            case ItemKind::Track: return track(at(b_.tracks, r.index), net);
            case ItemKind::Via: return via(at(b_.vias, r.index), net);
            case ItemKind::Edge: return edge(at(b_.edges, r.index));
            case ItemKind::Pad: return pad(at(b_.pads, r.index), net);
            case ItemKind::Zone: return zone(at(b_.zones, r.index), net);
            case ItemKind::MaskGraphic:
            case ItemKind::Graphic: {
                const auto& g = graphic(r);
                const char* name = g.geom.shape == GraphicShape::Line ? "Segment" : g.geom.shape == GraphicShape::Arc ? "Arc"
                                   : g.geom.shape == GraphicShape::Circle ? "Circle" : g.geom.shape == GraphicShape::Rect ? "Rectangle"
                                   : g.geom.shape == GraphicShape::Poly ? "Polygon" : "Curve";
                if (g.kind == "barcode") return kicad_item_desc(g.kind, g.barcode_text, {}, g.footprint, net, layer(g.layer));
                std::string label = name;
                if (g.layer < kTechLayer) label += " " + net_text(net);
                if (const auto* fp = b_.footprint_at(g.footprint)) label += " of " + fp->reference;
                return label + " on " + (g.layer < 0 ? g.disabled_layer : layer(g.layer));
            }
            case ItemKind::Text: {
                const auto& t = b_.text_item(static_cast<std::size_t>(r.index));
                if (t.kind == Text::Table) return kicad_item_desc("table", {}, t.value, t.footprint, net, layer(t.layer));
                const auto shown = displayed_text(t, b_, rules_);
                if (const auto* fp = b_.footprint_at(t.footprint); fp && t.kind == Text::Plain) {
                    const auto& ref = fp->reference;
                    if (t.field == "Reference") return "Reference field of " + ref;
                    return (t.field.empty() ? "Footprint text" : t.field + " field") + " of " + ref + " (" + shown + ")";
                }
                const char* kind = t.kind == Text::Box ? "PCB text box" :
                                   t.kind == Text::Dimension || t.kind == Text::Leader ? "Dimension" : "PCB text";
                return std::string(kind) + " '" + shown + "' on " + layer(t.layer);
            }
            case ItemKind::Disabled: {
                const DisabledItem& d = at(b_.disabled_items, r.index);
                return kicad_item_desc(d.kind, d.text, d.field, d.footprint, d.net, layer(d.layer));
            }
            case ItemKind::Outline: {
                const OutlineGraphic& g = at(b_.outline, r.index);
                const std::string k = g.kind_name.size() > 3 ? g.kind_name.substr(3) : g.kind_name;
                std::string s = k == "arc" ? "Arc" : k == "circle" ? "Circle" : k == "rect" ? "Rectangle" :
                                k == "poly" ? "Polygon" : k == "curve" ? "Curve" : "Segment";
                const auto* fp = b_.footprint_at(g.footprint);
                if (k == "rect" && fp && std::fmod(fp->angle, 90.0) != 0) s = "Polygon";
                if (fp) s += " of " + fp->reference;
                return s + " on " + (b_.edge_user_name.empty() ? "Edge.Cuts" : b_.edge_user_name);
            }
            case ItemKind::EdgeText: {
                const EdgeText& t = at(b_.edge_texts, r.index);
                return kicad_item_desc(t.kind, t.text, t.field, t.footprint, 0,
                                       b_.edge_user_name.empty() ? std::string("Edge.Cuts") : b_.edge_user_name);
            }
            case ItemKind::Board: return "Board";
            case ItemKind::Footprint: break;
        }
        const std::string& ref = at(b_.footprints, r.index).reference;
        return "Footprint " + (ref.empty() ? "<no reference designator>" : ref);
    }

    const Drawing& graphic(const ItemRef& r) const {
        return r.kind == ItemKind::MaskGraphic ? at(b_.mask_graphics, r.index)
                                               : b_.graphic_item(static_cast<std::size_t>(r.index));
    }

    // The item's position (EDA_ITEM::GetPosition): not the place of the finding.
    Vec position(const ItemRef& r) const {
        switch (r.kind) {
            case ItemKind::Track: {
                const Track& t = at(b_.tracks, r.index);
                return t.arc ? kicad_arc_center(t.a, t.mid, t.b) : t.a;
            }
            case ItemKind::Via: return at(b_.vias, r.index).at;
            case ItemKind::Edge: return at(b_.edges, r.index).at;
            case ItemKind::Pad: return at(b_.pads, r.index).at;
            case ItemKind::Zone: {
                const auto& outline = at(b_.zones, r.index).outline;
                return outline.empty() || outline[0].empty() ? Vec{} : outline[0][0];
            }
            case ItemKind::MaskGraphic:
            case ItemKind::Graphic: {
                return graphic_position(graphic(r).geom);
            }
            case ItemKind::Text: return b_.text_item(static_cast<std::size_t>(r.index)).at;
            case ItemKind::Disabled: return at(b_.disabled_items, r.index).at;
            case ItemKind::Outline: return at(b_.outline, r.index).report_pos;
            case ItemKind::EdgeText: return at(b_.edge_texts, r.index).at;
            case ItemKind::Board: return {};
            case ItemKind::Footprint: break;
        }
        return at(b_.footprints, r.index).at;
    }

    const std::string& uuid(const ItemRef& r) const {
        switch (r.kind) {
            case ItemKind::Track: return at(b_.tracks, r.index).uuid;
            case ItemKind::Via: return at(b_.vias, r.index).uuid;
            case ItemKind::Edge: return at(b_.edges, r.index).uuid;
            case ItemKind::Pad: return at(b_.pads, r.index).uuid;
            case ItemKind::Zone: return at(b_.zones, r.index).uuid;
            case ItemKind::MaskGraphic:
            case ItemKind::Graphic: return graphic(r).uuid;
            case ItemKind::Text: return b_.text_item(static_cast<std::size_t>(r.index)).uuid;
            case ItemKind::Disabled: return at(b_.disabled_items, r.index).uuid;
            case ItemKind::Outline: return at(b_.outline, r.index).uuid;
            case ItemKind::EdgeText: return at(b_.edge_texts, r.index).uuid;
            case ItemKind::Board: {
                static const std::string kNil = "00000000-0000-0000-0000-000000000000";
                return kNil;
            }
            case ItemKind::Footprint: break;
        }
        return at(b_.footprints, r.index).uuid;
    }

    // The net a finding's item was checked with: Violation::nets where given, else the file's.
    int net_of(const Violation& v, std::size_t k) const {
        if (k < v.nets.size() && v.nets[k] >= 0) return v.nets[k];
        const ItemRef& r = v.items[k];
        switch (r.kind) {
            case ItemKind::Track: return at(b_.tracks, r.index).net;
            case ItemKind::Via: return at(b_.vias, r.index).net;
            case ItemKind::Pad: return at(b_.pads, r.index).net;
            case ItemKind::Zone: return at(b_.zones, r.index).net;
            case ItemKind::MaskGraphic:
            case ItemKind::Graphic: return graphic(r).net;
            case ItemKind::Text:
            case ItemKind::Edge:
            case ItemKind::Disabled:
            case ItemKind::Outline:
            case ItemKind::EdgeText:
            case ItemKind::Board:
            case ItemKind::Footprint: break;
        }
        return 0;
    }

    // What follows the type's title in the description, and the rule.
    Source detail(const Violation& v) {
        const Source s = source(v);
        const bool under = v.actual < v.required || v.under_min;
        // KiCad's distances are whole nm, cut off, its creepage and angles floating point numbers.
        const double actual = v.type == vt::kCreepage || v.type == vt::kTrackAngle ? v.actual : std::floor(v.actual + 1e-3);
        auto limit = [&](const char* what) { return limit_text(s.name, what, v.required, actual); };
        std::string text;
        if (v.type == vt::kShorting) {
            if (!v.rule_label.empty() || !v.message.empty()) return {};  // net-tie pad groups
            text = "(nets " + (v.items.empty() ? "" : raw_net(net_of(v, 0))) + " and " + (v.items.size() < 2 ? "" : raw_net(net_of(v, 1))) + ")";
        } else if (v.type == vt::kNotAllowed) {
            // KiCad tests tracks against keepouts apart from the rules, and names no area.
            const bool track = !v.items.empty() && v.items[0].kind == ItemKind::Track;
            if (track && v.rule < 0) return {};
            text = "(" + s.name + ")";
        } else if (v.type == vt::kClearance) {
            text = limit("clearance");
        } else if (v.type == vt::kHoleClearance) {
            text = v.required > 0 ? limit("clearance") : "(" + s.name + " clearance " + exact_length(0) + "; actual < 0)";
        } else if (v.type == vt::kEdgeClearance || v.type == vt::kSilkEdge || v.type == vt::kSilkMask || v.type == vt::kSilkOverlap) {
            if (v.required > 0) text = limit("clearance");  // else the copper crosses the edge
        } else if (v.type == vt::kHoleToHole) {
            text = limit("min");
        } else if (v.type == vt::kTextHeight) {
            text = limit(under ? "min height" : "max height");
        } else if (v.type == vt::kTextThickness) {
            if (!v.items.empty() && v.items[0].kind == ItemKind::Text && at(b_.texts, v.items[0].index).outline)
                text = "(TrueType font characters with insufficient stroke weight)";
            else text = limit(under ? "min thickness" : "max thickness");
        } else if (v.type == vt::kTrackWidth) {
            text = limit(under ? "min width" : "max width");
        } else if (v.type == vt::kViaDiameter) {
            text = limit(under ? "min diameter" : "max diameter");
        } else if (v.type == vt::kDrill || v.type == vt::kMicroviaDrill) {
            text = limit(under ? "min hole" : "max hole");
        } else if (v.type == vt::kAnnular) {
            text = limit(under ? "min annular width" : "max annular width");
        } else if (v.type == vt::kStarved) {
            text = "(layer " + layer(v.layer) + "; ";
            if (v.ignored_spokes)
                text += std::to_string(v.ignored_spokes) + " spokes connected to isolated island)";
            else {
                const bool custom = v.items.size() == 2 && v.items[1].kind == ItemKind::Pad &&
                                    at(b_.pads, v.items[1].index).copper_on(v.layer).custom_spokes;
                text += (v.rule < 0 ? "zone" : s.name) + (custom ? " custom" : " min") +
                        " spoke count " + std::to_string(std::llround(v.required)) + "; actual " + std::to_string(std::llround(v.actual)) + ")";
            }
        } else if (v.type == vt::kViaCount) {
            text = "(" + s.name + (under ? " min" : " max") + " count " + std::to_string(std::llround(v.required)) +
                   "; actual " + std::to_string(std::llround(v.actual)) + ")";
        } else if (v.type == vt::kDiffPairGap) {
            text = limit(under ? "minimum gap" : "maximum gap");
        } else if (v.type == vt::kDiffPairUncoupled) {
            text = limit("maximum uncoupled length");
        } else if (v.type == vt::kSkew) {
            text = limit(std::abs(v.actual) > v.required ? "max skew" : "min skew");
            const auto it = result_.skew_targets.find({v.rule, v.nets.empty() ? -1 : v.nets.front()});
            if (it != result_.skew_targets.end()) {
                const double target = static_cast<double>(it->second.length);
                text.pop_back();
                text += "; target net length " + kicad_length(target) + " (from " + raw_net(it->second.net) +
                        "); actual " + kicad_length(target + v.actual) + ")";
            }
        } else if (v.type == vt::kTrackSegmentLength || v.type == vt::kLength) {
            text = limit(under ? "min length" : "max length");
        } else if (v.type == vt::kTrackAngle) {
            text = limit_text(s.name, under ? "min angle" : "max angle", v.required, actual, true);
        } else if (v.type == vt::kCreepage) {
            text = limit("creepage");
        } else if (v.type == vt::kConnectionWidth) {
            text = limit("minimum connection width") + " (" + layer(v.layer) + ")";
        } else if (v.type == vt::kCopperSliver) {
            const std::string l = layer(v.layer);
            if (!l.empty()) text = "(" + l + ")";
        } else if (v.type == vt::kZonesIntersect) {
            text = "(intersecting zones must have distinct priorities)";
        } else if (v.type == vt::kCourtyardsOverlap) {
            if (v.required > 0) text = limit("clearance");
        } else if (v.type == vt::kMalformedCourtyard || v.type == vt::kInvalidOutline) {
            if (!v.detail.empty()) text = v.detail[0] == '(' ? v.detail : "(" + v.detail + ")";
        } else if (v.type == vt::kAssertion) {
            if (!s.name.empty()) text = "(" + s.name + ")";
        } else if (v.type == vt::kDisabledLayer) {
            const std::string l = layer(v.layer);
            if (!l.empty()) text = "(layer " + l + ")";
        } else if (v.type == vt::kPadstack || v.type == vt::kPadstackInvalid || v.type == vt::kPadWithoutHole ||
                   v.type == vt::kFootprint || v.type == vt::kFootprintTypeMismatch) {
            if (!v.message.empty()) text = v.message[0] == '(' ? v.message : "(" + v.message + ")";
        }
        return {text, s.rule, s.has_rule};
    }

private:
    const Board& b_;
    const Rules& rules_;
    const DrcResult& result_;
    std::optional<bool> names_classes_;

    const std::string& raw_name(int net) const {
        static const std::string kNone;
        return net > 0 && static_cast<std::size_t>(net) < b_.nets.size() ? at(b_.nets, net) : kNone;
    }
    std::string raw_net(int net) const { return raw_name(net).empty() ? "<no net>" : raw_name(net); }
    std::string net_text(int net) const { return "[" + (raw_name(net).empty() ? "<no net>" : kicad_unescape(raw_name(net))) + "]"; }

    std::string layer(int l) const {
        if (l < 0) return "";
        if (l >= kTechnicalBase) {
            const auto name = technical_name(l);
            for (const auto& [canonical, label] : b_.tech_layers)
                if (canonical == name && !label.empty()) return label;
            return std::string(name);
        }
        if (l >= kTechLayer) {
            const auto other = static_cast<std::size_t>(l - kTechLayer);
            if (other >= b_.tech_layers.size()) return "";
            const auto& [name, user] = b_.tech_layers[other];
            return user.empty() ? name : user;
        }
        const auto i = static_cast<std::size_t>(l);
        if (i >= b_.copper_layers.size()) return std::string(b_.layer_name(l));
        return i < b_.copper_user_names.size() && !b_.copper_user_names[i].empty() ? b_.copper_user_names[i] : b_.copper_layers[i];
    }

    // The copper layers of a mask in the order of KiCad's layer numbers: front, back, inner.
    std::vector<int> layers_of(std::uint64_t mask) const {
        std::vector<int> out;
        const int n = std::min(static_cast<int>(b_.copper_layers.size()), 64);
        auto add = [&](int l) {
            if (mask >> l & 1u) out.push_back(l);
        };
        if (n > 0) add(0);
        if (n > 1) add(n - 1);
        for (int l = 1; l < n - 1; ++l) add(l);
        return out;
    }

    std::string track(const Track& t, int net) const {
        double len = length(t.b - t.a);
        if (t.arc) {  // PCB_ARC::GetLength: about the rounded centre
            const Vec c = kicad_arc_center(t.a, t.mid, t.b);
            auto normal = [](double deg) { return deg <= -180 ? deg + 360 : deg > 180 ? deg - 360 : deg; };
            const double sweep = normal(kicad_angle_deg(t.mid - c) - kicad_angle_deg(t.a - c)) + normal(kicad_angle_deg(t.b - c) - kicad_angle_deg(t.mid - c));
            len = std::min(length(t.a - c), 2147483647.0 / 2) * std::abs(sweep) * std::numbers::pi / 180;
        }
        return std::string(t.arc ? "Track (arc) " : "Track ") + net_text(net) + " on " + layer(t.layer) + ", length " + kicad_length(len);
    }

    std::string via(const Via& v, int net) const {
        const char* kind = v.type == ViaType::Blind    ? "Blind via "
                           : v.type == ViaType::Buried ? "Buried via "
                           : v.type == ViaType::Micro  ? "Micro via "
                                                       : "Via ";
        return kind + net_text(net) + " on " + layer(v.layer_from) + " - " + layer(v.layer_to);
    }

    std::string edge(const EdgeSeg& e) const {
        const std::string k = e.kind.size() > 3 ? e.kind.substr(3) : e.kind;  // after gr_ or fp_
        const Footprint* f = b_.footprint_at(e.footprint);
        std::string s = k == "arc" && !e.straight_arc ? "Arc" : k == "circle" ? "Circle" : k == "rect" ? "Rectangle" : k == "poly" ? "Polygon"
                        : k == "curve" ? "Curve" : "Segment";
        if (k == "rect" && f && std::fmod(f->angle, 90.0) != 0) s = "Polygon";  // as EDA_SHAPE::rotate leaves it
        if (f) s += " of " + f->reference;
        if (e.margin_layer >= 0) return s + " on " + layer(kTechLayer + e.margin_layer);
        return s + " on " + (b_.edge_user_name.empty() ? "Edge.Cuts" : b_.edge_user_name);
    }

    std::string pad(const Pad& p, int net) const {
        const auto* fp = b_.footprint_at(p.footprint);
        const std::string of = fp ? " of " + fp->reference : "";
        if (p.attr == PadAttr::NPTH) return "NPTH pad" + of;
        const std::string name = "ad " + (p.number.empty() ? "" : p.number + " ") + net_text(net) + of;
        if (p.attr == PadAttr::PTH) return "PTH p" + name;
        auto on = layers_of(p.layers);
        if (on.size() == b_.copper_layers.size()) return "P" + name + " on all copper layers";
        // BOARD_ITEM::LayerMaskDescribe prefers enabled technical layers
        // to user layers. technical_name follows KiCad's layer ID order.
        if (on.empty() && p.technical) {
            std::vector<int> other;
            for (std::size_t i = 0; i < b_.enabled_other_layers; ++i) {
                const auto& canonical = b_.tech_layers.at(i).first;
                const int id = technical_layer(canonical);
                if (id < kTechnicalBase || !(p.technical & (std::uint64_t{1} << (id - kTechnicalBase)))) continue;
                const bool tech = (surface_layer_bit(canonical) & (surface_bit::kFront | surface_bit::kBack)) != 0;
                (tech ? on : other).push_back(id);
            }
            if (on.empty()) on = std::move(other);
            std::sort(on.begin(), on.end());
        }
        return "P" + name + " on " + (on.empty() ? "no layers" : layer(on[0]) + (on.size() > 1 ? " and others" : ""));
    }

    std::string kicad_item_desc(const std::string& kind, const std::string& text, const std::string& field,
                                int footprint, int net, const std::string& lay) const {
        const auto* fp = b_.footprint_at(footprint);
        const std::string ref = fp ? fp->reference : std::string{};
        if (kind == "target") return "Target";
        if (kind == "table") return (field.empty() ? std::string("0") : field) + " column table";
        if (kind == "gr_text") return "PCB text '" + text + "' on " + lay;
        if (kind == "gr_text_box" || kind == "fp_text_box") return "PCB text box '" + text + "' on " + lay;
        if (kind == "dimension") return "Dimension '" + text + "' on " + lay;
        if (kind == "barcode") return "Barcode '" + text + "' on " + lay;
        if (kind == "property") return field + " field of " + ref + " (" + text + ")";
        if (kind == "fp_text") return "Footprint text of " + ref + " (" + text + ")";
        if (kind.rfind("gr_", 0) == 0 || kind.rfind("fp_", 0) == 0) {
            const std::string k = kind.substr(3);
            std::string s = k == "arc" ? "Arc" : k == "circle" ? "Circle" : k == "rect" ? "Rectangle" :
                            k == "poly" ? "Polygon" : k == "curve" ? "Curve" : "Segment";
            s += " " + net_text(net);
            if (fp) s += " of " + ref;
            return s + " on " + lay;
        }
        return kind + " on " + lay;
    }

    std::string zone(const Zone& z, int net) const {
        std::vector<std::string> names;
        for (int l : layers_of(z.layers)) names.push_back(layer(l));
        const int n_cu = static_cast<int>(b_.copper_layers.size());
        const int n_all = std::min(static_cast<int>(b_.copper_layers.size() + b_.disabled_layers.size()), 64);
        for (int l = n_cu; l < n_all; ++l)
            if (z.layers >> l & 1u) names.push_back(layer(l));
        for (int tl : z.tech_layers) names.push_back(layer(kTechLayer + tl));
        std::string where;
        if (!names.empty()) where = "on " + names[0];
        if (names.size() == 2) where += " and " + names[1];
        if (names.size() == 3) where += ", " + names[1] + " and " + names[2];
        if (names.size() > 3) where += ", " + names[1] + " and " + std::to_string(names.size() - 2) + " more";
        if (z.rule_area) return z.name.empty() ? "Rule Area " + where : "Rule area '" + z.name + "' " + where;
        const int znet = z.layers == 0 ? 0 : net;  // non-copper zones have no net in KiCad
        if (z.teardrop) return "Teardrop " + net_text(znet) + " " + where;
        return "Zone " + (z.name.empty() ? "" : "'" + z.name + "' ") + net_text(znet) + " " + where + ", priority " + std::to_string(z.priority);
    }

    bool is_custom_rule(const Violation& v) const {
        return v.rule >= 0 && rules_.custom && static_cast<std::size_t>(v.rule) < rules_.custom->rules.size();
    }

    Source source(const Violation& v) {
        if (v.type == vt::kDiffPairGap || v.type == vt::kDiffPairUncoupled) {
            std::string name = rule_name(rules_, v);
            if (is_custom_rule(v)) return {name, name, true};
            if (name.empty()) name = "board minimum";
            return {name, name, !name.empty()};
        }
        if (v.rule_label.starts_with("tuning profile '")) {
            // KiCad names the implicit minimum in the detail and keeps the profile as the violating rule.
            if (v.type == vt::kTrackWidth && (v.actual < v.required || v.under_min))
                return {"board setup constraints", v.rule_label, true};
            return {v.rule_label, v.rule_label, true};
        }
        if (is_custom_rule(v)) {
            const std::string name = rule_name(rules_, v);
            return {"rule '" + name + "'", name, true};
        }
        if (v.type == vt::kMaskBridge) return {"", "board setup solder mask min width", true};
        if (v.type == vt::kSilkEdge || v.type == vt::kSilkOverlap)
            return {"board setup constraints silk", "board setup constraints silk", true};
        if (v.type == vt::kSilkMask) return {};
        if (v.type == vt::kTextHeight) return {"board setup constraints silk text height", "board setup constraints silk text height", true};
        if (v.type == vt::kTextThickness) return {"board setup constraints silk text thickness", "board setup constraints silk text thickness", true};
        if (v.type == vt::kNotAllowed) return {v.rule_label, v.rule_label, !v.rule_label.empty()};
        if (v.type == vt::kClearance) return clearance_source(v);
        if (v.type == vt::kHoleClearance) {
            Source s;
            if (local_override(v, rules_.hole_clearance, "board minimum hole", s) > 0) return s;
            return {"board setup constraints hole", "board setup constraints hole", true};
        }
        if (v.type == vt::kEdgeClearance) return {"board setup constraints edge", "board setup constraints edge", true};
        // KiCad decides these two by the clearance, but its finding has no more to say.
        if (v.type == vt::kShorting || v.type == vt::kHolesColocated || v.type == vt::kCourtyardsOverlap ||
            v.type == vt::kCopperSliver || v.type == vt::kZonesIntersect ||
            v.type == vt::kMissingCourtyard || v.type == vt::kMalformedCourtyard || v.type == vt::kPthInCourtyard ||
            v.type == vt::kNpthInCourtyard || v.type == vt::kPostMachined || v.type == vt::kViaCentre ||
            v.type == vt::kInvalidOutline || v.type == vt::kTextOnEdge || v.type == vt::kDisabledLayer ||
            v.type == vt::kPadstack || v.type == vt::kPadstackInvalid || v.type == vt::kPadWithoutHole ||
            v.type == vt::kFootprint || v.type == vt::kFootprintTypeMismatch ||
            v.type == vt::kDuplicateFootprints || v.type == vt::kMissingFootprint || v.type == vt::kExtraFootprint ||
            v.type == vt::kNetConflict || v.type == vt::kSymbolMismatch || v.type == vt::kFieldMismatch ||
            v.type == vt::kFiltersMismatch)
            return {};
        if (v.type == vt::kTracksCrossing) {
            const Source s = class_source(v).second;
            return {"", s.rule, s.has_rule};
        }
        return {"board setup constraints", "board setup constraints", true};
    }

    // A pad's clearance, or its footprint's, which beats every rule but the board's minimum.
    // Returns the value (0: none) and where it comes from.
    double local_override(const Violation& v, double board_minimum, const char* minimum_name, Source& s) const {
        double value = 0;
        for (const ItemRef& r : v.items) {
            if (r.kind != ItemKind::Pad) continue;
            const Pad& p = at(b_.pads, r.index);
            const auto* fp = b_.footprint_at(p.footprint);
            if (p.clearance) {
                if (*p.clearance <= value) continue;
                value = *p.clearance;
                s.name = "pad";
            } else if (fp && fp->clearance && *fp->clearance > value) {
                value = *fp->clearance;
                s.name = "footprint " + fp->reference;
            }
        }
        if (value > 0 && value < board_minimum) {
            value = board_minimum;
            s.name = minimum_name;
        }
        return value;
    }

    // The net class a net gets its clearance (or its diff pair gap) from.
    std::string class_of(const std::string& net, bool gap) const {
        for (const std::string& name : rules_.classes_by_priority(net)) {
            auto it = rules_.classes.find(name);
            if (it != rules_.classes.end() && (gap ? it->second.diff_pair_gap : it->second.clearance)) return name;
        }
        return "Default";
    }

    // Whether KiCad's description names the net class. Without a custom clearance rule and
    // without a class whose diff pair gap is under its clearance it takes a short cut that
    // leaves the name out (DRC_ENGINE::EvalRules).
    bool names_classes() {
        if (names_classes_) return *names_classes_;
        bool names = rules_.default_diff_pair_gap && *rules_.default_diff_pair_gap < rules_.clearance;
        for (const auto& [name, c] : rules_.classes) names = names || (c.diff_pair_gap && c.clearance && *c.diff_pair_gap < *c.clearance);
        if (rules_.custom && rules_.custom->errors.empty())
            for (const auto& rule : rules_.custom->rules)
                for (const auto& k : rule.constraints) names = names || k.type == Constraint::Clearance;
        // A net of several classes can take the gap from one and the clearance from another.
        for (std::size_t n = 1; !names && n < b_.nets.size(); ++n) {
            const std::string& net = b_.nets[n];
            const auto it = rules_.classes.find(class_of(net, true));
            const std::optional<double> gap = it == rules_.classes.end() ? rules_.default_diff_pair_gap : it->second.diff_pair_gap;
            names = gap && *gap < rules_.class_values_for(net).clearance;
        }
        names_classes_ = names;
        return names;
    }

    // The implicit clearance of two items' nets (ConstraintResolver::resolve), and its class.
    std::pair<double, Source> class_source(const Violation& v) {
        if (v.items.size() < 2) return {};
        const std::string &na = raw_name(net_of(v, 0)), &nb = raw_name(net_of(v, 1));
        const double a = rules_.class_values_for(na).clearance, b = rules_.class_values_for(nb).clearance;
        const std::string ca = class_of(na, false), cb = class_of(nb, false);
        // Two classes with the same clearance: KiCad's sorted rules leave the later name.
        double value = std::max(a, b);
        std::string name = "netclass '" + (a > b || (a == b && (cb == "Default" || ca > cb) && ca != "Default") ? ca : cb) + "'";
        std::string pa, pb;
        const bool pair = (diff_pair_partner(na, pa) && pa == nb) || (diff_pair_partner(nb, pb) && pb == na);
        if (pair) {
            const std::optional<double> ga = rules_.class_values_for(na).diff_pair_gap, gb = rules_.class_values_for(nb).diff_pair_gap;
            if (ga || gb) {
                const bool first = ga.value_or(0.0) >= gb.value_or(0.0);
                value = std::max(ga.value_or(0.0), gb.value_or(0.0));
                name = "netclass '" + class_of(first ? na : nb, true) + "' (diff pair)";
            }
        }
        if (!names_classes()) name.clear();
        return {value, {name, name, !name.empty()}};
    }

    Source clearance_source(const Violation& v) {
        Source s;
        double value = local_override(v, rules_.min_clearance, "board minimum", s);
        if (value <= 0) {
            std::tie(value, s) = class_source(v);
            for (const ItemRef& r : v.items) {
                if (r.kind != ItemKind::Zone) continue;
                const std::optional<double> own = at(b_.zones, r.index).clearance;
                if (!own || *own <= value) continue;
                value = *own;
                s = {"zone", "", false};
            }
            if (value < rules_.min_clearance) {
                value = rules_.min_clearance;
                s = {"board minimum", "", false};
            }
        }
        // Never name a source that does not give the clearance that was checked.
        return std::abs(value - v.required) < 1 ? s : Source{};
    }
};

std::string now_text() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    // Not std::localtime: its result is one buffer for all threads.
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &local);
    return buf;
}

// The finding with its items in the order KiCad names them. HyperDRC's own order depends on its
// search. KiCad compares two pads, tracks or vias, and two holes, in the order of their ids
// (drc_test_provider_copper_clearance.cpp, drc_test_provider_hole_to_hole.cpp), puts a zone last,
// and puts the outline first.
Violation in_kicad_order(const Violation& v, const Describer& d) {
    Violation out = v;
    if (v.items.size() != 2) return out;
    const bool by_id = v.type == vt::kClearance || v.type == vt::kShorting || v.type == vt::kTracksCrossing ||
                       v.type == vt::kHoleToHole || v.type == vt::kHolesColocated || v.type == vt::kCourtyardsOverlap;
    const bool zones = v.items[0].kind == ItemKind::Zone || v.items[1].kind == ItemKind::Zone;
    bool swap = v.outline == 1 || v.hole_first;
    // Footprint net-tie checks name the graphic before the pad. Two pads keep
    // the order in which the footprint check found them.
    if (v.type == vt::kShorting && (!v.rule_label.empty() || !v.message.empty())) swap = v.items[1].kind == ItemKind::Graphic;
    else if (v.type == vt::kClearance && ((v.items[0].kind == ItemKind::Text && v.items[1].kind == ItemKind::Pad) ||
                                        (v.items[1].kind == ItemKind::Text && v.items[0].kind == ItemKind::Pad)))
        swap = v.items[1].kind == ItemKind::Pad;
    else if (by_id && zones) swap = v.items[0].kind == ItemKind::Zone && v.items[1].kind != ItemKind::Zone;
    else if (by_id) swap = kicad_uuid(d.uuid(v.items[1])) < kicad_uuid(d.uuid(v.items[0]));
    if (swap) {
        std::swap(out.items[0], out.items[1]);
        if (out.nets.size() == 2) std::swap(out.nets[0], out.nets[1]);
        if (out.outline >= 0) out.outline = 1 - out.outline;
    }
    return out;
}

// How high KiCad sorts a severity: excluded findings, errors, warnings.
int rank(const KicadFinding& f) { return f.excluded ? 2 : f.severity == "error" ? 1 : 0; }

// ---- JSON, laid out as KiCad's: four spaces, keys in alphabetical order ----

// A coordinate in mm: the shortest decimal (they are whole nm), with a decimal point.
std::string json_mm(double nm) {
    std::string s = print("%.6f", std::round(nm) / 1e6);
    s.erase(s.find_last_not_of('0') + 1);
    if (s.back() == '.') s += '0';
    return s == "-0.0" ? "0.0" : s;
}

template <class T, class F>
void write_array(std::ostream& os, const std::string& indent, const char* key, const std::vector<T>& items, F write_item) {
    os << indent << "\"" << key << "\": [";
    for (std::size_t i = 0; i < items.size(); ++i) {
        os << (i ? ",\n" : "\n") << indent << "    ";
        write_item(items[i], indent + "    ");
    }
    if (!items.empty()) os << "\n" << indent;
    os << "]";
}

void write_findings(std::ostream& os, const char* key, const std::vector<KicadFinding>& findings) {
    write_array(os, "    ", key, findings, [&](const KicadFinding& f, const std::string& in) {
        os << "{\n";
        if (f.excluded) os << in << "    \"comment\": " << json_string(f.comment) << ",\n";
        os << in << "    \"description\": " << json_string(f.description) << ",\n";
        if (f.excluded) os << in << "    \"excluded\": true,\n";
        write_array(os, in + "    ", "items", f.items, [&](const KicadReportItem& i, const std::string& at) {
            os << "{\n"
               << at << "    \"description\": " << json_string(i.description) << ",\n"
               << at << "    \"pos\": {\n"
               << at << "        \"x\": " << json_mm(i.pos.x) << ",\n"
               << at << "        \"y\": " << json_mm(i.pos.y) << "\n"
               << at << "    },\n"
               << at << "    \"uuid\": " << json_string(i.uuid) << "\n"
               << at << "}";
        });
        os << ",\n"
           << in << "    \"severity\": " << json_string(f.severity) << ",\n"
           << in << "    \"type\": " << json_string(f.type) << "\n"
           << in << "}";
    });
}

void write_findings_text(std::ostream& os, const std::vector<KicadFinding>& findings, const char* what) {
    os << "\n** Found " << findings.size() << " " << what << " **\n";
    for (const KicadFinding& f : findings) {
        os << "[" << f.type << "]: " << f.description << "\n    " << (f.has_rule ? "Rule: " + f.rule : "Local override") << "; "
           << f.severity << (f.excluded ? " (excluded)" : "") << "\n";
        for (const KicadReportItem& i : f.items)
            os << "    @(" << kicad_length(i.pos.x) << ", " << kicad_length(i.pos.y) << "): " << i.description << "\n";
        if (f.excluded && !f.comment.empty()) os << "    " << f.comment << "\n";
    }
}

}  // namespace

std::string kicad_length(double nm) {
    return print_nonzero("%.4f", nm / 1e6) + " mm";
}

std::string kicad_unescape(const std::string& s) {
    static constexpr std::pair<std::string_view, char> kTokens[] = {
        {"dblquote", '"'}, {"quote", '\''}, {"lt", '<'},    {"gt", '>'},     {"backslash", '\\'}, {"slash", '/'},   {"bar", '|'},
        {"comma", ','},    {"colon", ':'},  {"space", ' '}, {"dollar", '$'}, {"tab", '\t'},       {"return", '\n'}, {"brace", '{'},
    };
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const std::size_t end = s[i] == '{' ? s.find('}', i) : std::string::npos;
        if (end == std::string::npos) {
            out += s[i];
            continue;
        }
        const std::string_view token = std::string_view(s).substr(i + 1, end - i - 1);
        const bool markup = i > 0 && std::string_view("$~^_").find(s[i - 1]) != std::string_view::npos;
        const auto* known = std::find_if(std::begin(kTokens), std::end(kTokens), [&](const auto& t) { return t.first == token; });
        if (markup || known == std::end(kTokens)) {
            out += s[i];  // the braces stay; what is inside may hold tokens of its own
            continue;
        }
        out += known->second;
        i = end;
    }
    return out;
}

std::string kicad_uuid(const std::string& s) {
    std::string id = canonical_uuid(s);
    if (id.empty()) return std::string(kNilUuid);
    return id;
}

KicadReport make_kicad_report(const Board& b, const Rules& rules, const DrcResult& r, const std::string& source,
                              const KicadReportOptions& opt) {
    KicadReport out;
    out.source = std::filesystem::path(source).filename().string();
    out.date = opt.date.empty() ? now_text() : opt.date;
    if (opt.errors) out.included_severities.push_back("error");
    if (opt.warnings) out.included_severities.push_back("warning");
    if (opt.exclusions) out.included_severities.push_back("exclusion");

    Describer d(b, rules, r);
    // BOARD::FillItemMap assigns pads in footprint order. For a repeated
    // UUID the report names the last pad, even when the first pad collided.
    std::unordered_map<std::string, int> last_pad;
    for (std::size_t i = 0; i < b.pads.size(); ++i)
        if (!b.pads[i].uuid.empty()) last_pad[canonical_uuid(b.pads[i].uuid)] = static_cast<int>(i);
    for (const Violation& found : r.violations) {
        const Violation v = in_kicad_order(found, d);
        KicadFinding f;
        f.type = v.type;
        // A custom rule's severity can be "exclusion" too: KiCad treats both alike.
        f.excluded = v.excluded();
        if (f.excluded) f.comment = exclusion_comment(rules, v);
        // An excluded finding is reported with the board's severity for its type.
        f.severity = f.excluded ? rules.severity(v.type) : v.severity;
        if (f.severity != "warning") f.severity = "error";
        if (f.excluded ? !opt.exclusions : f.severity == "error" ? !opt.errors : !opt.warnings) continue;
        const TypeInfo* type = type_info(v.type);
        const List list = type ? type->list : List::Violations;
        const Source detail = d.detail(v);
        f.description = type ? type->title : v.type;
        if (v.internal_clearance) f.description = "Internal clearance violation";
        if (v.type == vt::kMaskBridge) {
            const bool rear = v.layer >= kTechLayer ? at(b.tech_layers, v.layer - kTechLayer).first == "B.Mask"
                                                    : v.layer > 0;
            f.description = std::string(rear ? "Rear" : "Front") + " solder mask aperture bridges items with different nets";
        }
        if (v.type == vt::kViaCount) f.description = v.actual > v.required ? "Too many vias on a connection" : "Too few vias on a connection";
        if (v.type == vt::kGenericError || v.type == vt::kGenericWarning) f.description = v.message;
        if (v.type == vt::kMissingProfile) f.description = v.rule_label;
        if (list == List::Parity && !v.message.empty()) f.description = v.message;
        if (!detail.name.empty()) f.description += " " + detail.name;
        f.rule = detail.rule;
        f.has_rule = detail.has_rule;
        // The native via count report keeps the full selection. KiCad names one witness.
        const std::size_t witnesses = v.type == vt::kViaCount ? 1 : 2;
        for (std::size_t k = 0; k < v.items.size() && k < witnesses; ++k) {
            if (v.items[k].kind == ItemKind::Disabled && at(b.disabled_items, v.items[k].index).kicad_unnamed) continue;
            // BOARD::FillItemMap indexes board Zones() only, never footprint->Zones().
            if (v.items[k].kind == ItemKind::Zone && at(b.zones, v.items[k].index).footprint >= 0) continue;
            if (v.items[k].kind == ItemKind::Text) {
                const auto& t = b.text_item(static_cast<std::size_t>(v.items[k].index));
                if (t.kind == Text::Cell || (!t.field.empty() && t.field != "Reference" && t.field != "Value") ||
                    (t.hidden && t.field.empty() && t.kind != Text::Box)) continue;
            }
            ItemRef item = v.items[k];
            const auto id = kicad_uuid(d.uuid(item));
            int net = d.net_of(v, k);
            if (item.kind == ItemKind::Pad) {
                const auto pad = last_pad.find(id);
                if (pad != last_pad.end() && pad->second != item.index) {
                    item.index = pad->second;
                    net = at(b.pads, item.index).net;
                }
            }
            f.items.push_back({id, d.item(item, net), d.position(item)});
        }
        (list == List::Unconnected ? out.unconnected_items : list == List::Parity ? out.schematic_parity : out.violations).push_back(std::move(f));
    }
    for (auto* list : {&out.violations, &out.unconnected_items, &out.schematic_parity})
        std::stable_sort(list->begin(), list->end(), [](const KicadFinding& x, const KicadFinding& y) { return rank(x) > rank(y); });

    for (const TypeInfo& t : kTypes) {
        const bool checked = t.checked && std::find(opt.not_checked.begin(), opt.not_checked.end(), t.key) == opt.not_checked.end();
        if (rules.severity(t.key) == "ignore") out.ignored_checks.push_back({t.key, t.title});
        else if (!checked) out.ignored_checks.push_back({t.key, std::string(t.title) + " (not checked by HyperDRC)"});
    }
    return out;
}

void write_kicad_json(std::ostream& os, const KicadReport& r) {
    os << "{\n    \"$schema\": \"https://schemas.kicad.org/drc.v1.json\",\n    \"coordinate_units\": \"mm\",\n    \"date\": "
       << json_string(r.date) << ",\n";
    write_array(os, "    ", "ignored_checks", r.ignored_checks, [&](const KicadIgnoredCheck& c, const std::string& in) {
        os << "{\n"
           << in << "    \"description\": " << json_string(c.description) << ",\n"
           << in << "    \"key\": " << json_string(c.key) << "\n"
           << in << "}";
    });
    os << ",\n";
    write_array(os, "    ", "included_severities", r.included_severities, [&](const std::string& s, const std::string&) { os << json_string(s); });
    os << ",\n    \"kicad_version\": " << json_string(kKicadVersion) << ",\n";
    write_findings(os, "schematic_parity", r.schematic_parity);
    os << ",\n    \"source\": " << json_string(r.source) << ",\n";
    write_findings(os, "unconnected_items", r.unconnected_items);
    os << ",\n";
    write_findings(os, "violations", r.violations);
    os << "\n}\n";
}

void write_kicad_text(std::ostream& os, const KicadReport& r) {
    os << "** Drc report for " << r.source << " **\n** Created on " << r.date << " **\n** Report includes: ";
    for (std::size_t i = 0; i < r.included_severities.size(); ++i) {
        const std::string& s = r.included_severities[i];
        os << (i ? ", " : "") << (s == "error" ? "Errors" : s == "warning" ? "Warnings" : "Exclusions");
    }
    os << (r.included_severities.empty() ? "None" : "") << " **\n";
    write_findings_text(os, r.violations, "DRC violations");
    write_findings_text(os, r.unconnected_items, "unconnected pads");
    write_findings_text(os, r.schematic_parity, "Footprint errors");
    os << "\n** Ignored checks **\n";
    for (const KicadIgnoredCheck& c : r.ignored_checks) os << "    - " << c.description << "\n";
    if (r.ignored_checks.empty()) os << "    - None\n";
    os << "\n** End of Report **\n";
}

}  // namespace hd
