// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/report.hpp"

#include "hd/dru.hpp"
#include "hd/json.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <streambuf>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hd {

namespace {
std::string mm(double nm, int decimals = 6) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", decimals, nm / 1e6);
    std::string s = buf;
    if (s == "-0.000000" || s == "-0.000") s.erase(0, 1);
    return s;
}

// An angle for the JSON report. The last bits of std::acos are not the same on each platform, and
// a small angle can be a difference from 90 degrees with the error of the larger angle. Print 10
// decimal places, without zeros at the end after the sixth. Below 0.0005 degrees, where KiCad
// prints an exponent, print 8 digits.
std::string degrees(double x) {
    if (x == 0) return mm(0);
    char buf[64];
    if (std::abs(x) < 0.0005) {
        std::snprintf(buf, sizeof buf, "%.8g", x);
        return buf;
    }
    std::snprintf(buf, sizeof buf, "%.10f", x);
    std::string s = buf;
    const std::size_t shortest = s.size() - 4;
    while (s.size() > shortest && s.back() == '0') s.pop_back();
    return s;
}

// A violation's actual, gap and required in mm, degrees or whole counts.
bool in_degrees(const Violation& v) { return v.type == vt::kTrackAngle || v.type == vt::kCopperSliver; }
std::string value(const Violation& v, double x, int decimals = 6) {
    if (v.type == vt::kStarved) return std::to_string(static_cast<std::int64_t>(x));
    if (v.type == vt::kViaCount) return std::to_string(std::llround(x));
    if (!in_degrees(v)) return mm(x, decimals);
    return decimals == 6 ? degrees(x) : mm(x * 1e6, decimals);
}

std::string layer_name(const Board& b, int layer) {
    if (b.physical_geometry && layer >= kTechnicalBase) return std::string(technical_name(layer));
    if (layer == kFrontCourtyard) return "F.CrtYd";
    if (layer == kBackCourtyard) return "B.CrtYd";
    if (layer >= kTechLayer && static_cast<std::size_t>(layer - kTechLayer) < b.tech_layers.size())
        return b.tech_layers[static_cast<std::size_t>(layer - kTechLayer)].first;
    return std::string(b.layer_name(layer));
}

struct ItemInfo {
    std::string kind, net, uuid, layer;
    int line = 0;
    std::string label;  // pads: "R7 pad 1"
    bool kicad_unnamed = false;
};

// `checked`: the item's net as the checker used it (Violation::nets), or -1 for the file's.
ItemInfo info(const Board& b, const ItemRef& r, int checked = -1) {
    ItemInfo i;
    auto net = [&](int n) { return n >= 0 && static_cast<std::size_t>(n) < b.nets.size() ? b.nets[static_cast<std::size_t>(n)] : std::string(); };
    switch (r.kind) {
        case ItemKind::Track: {
            const Track& t = b.tracks.at(r.index);
            i = {t.arc ? "arc" : "track", net(t.net), t.uuid, layer_name(b, t.layer), t.line, ""};
            break;
        }
        case ItemKind::Via: {
            const Via& v = b.vias.at(r.index);
            i = {"via", net(v.net), v.uuid, layer_name(b, v.layer_from) + "-" + layer_name(b, v.layer_to), v.line, ""};
            break;
        }
        case ItemKind::Edge: {
            const EdgeSeg& e = b.edges.at(r.index);
            i = {"edge", "", e.uuid, e.margin_layer >= 0 ? "Margin" : "Edge.Cuts", e.line, ""};
            break;
        }
        case ItemKind::Pad: {
            const Pad& p = b.pads.at(r.index);
            std::string layers;
            for (std::size_t l = 0; l < b.copper_layers.size(); ++l) {
                if (!p.on_layer(static_cast<int>(l))) continue;
                if (layers.empty()) layers = b.copper_layers[l];
                else layers = layers.substr(0, layers.find('-')) + "-" + b.copper_layers[l];
            }
            const auto* fp = b.footprint_at(p.footprint);
            std::string label = (!fp || fp->reference.empty() ? std::string("?") : fp->reference) + " pad " + (p.number.empty() ? "(hole)" : p.number);
            i = {"pad", net(p.net), p.uuid, layers, p.line, label};
            break;
        }
        case ItemKind::Zone: {
            const Zone& z = b.zones.at(r.index);
            std::string layers;
            for (std::size_t l = 0; l < b.copper_layers.size(); ++l)
                if (l < 64 && (z.layers >> l & 1u)) layers += (layers.empty() ? "" : ",") + b.copper_layers[l];
            for (int l : z.tech_layers) layers += (layers.empty() ? "" : ",") + b.tech_layers[static_cast<std::size_t>(l)].first;
            if (layers.empty())  // only on disabled layers
                for (std::uint64_t m = z.layers; m; m &= m - 1) layers += (layers.empty() ? "" : ",") + layer_name(b, std::countr_zero(m));
            i = {"zone", net(z.net), z.uuid, layers, z.line, z.teardrop ? "teardrop" : (z.name.empty() ? "zone" : "zone " + z.name)};
            break;
        }
        case ItemKind::Footprint: {
            const Footprint& f = b.footprints.at(r.index);
            const std::string side = f.back ? (b.copper_layers.empty() ? "" : b.copper_layers.back()) : layer_name(b, 0);
            i = {"footprint", "", f.uuid, side, f.line, f.reference.empty() ? "footprint" : "footprint " + f.reference};
            break;
        }
        case ItemKind::Disabled: {
            const DisabledItem& d = b.disabled_items[static_cast<std::size_t>(r.index)];
            i = {d.kind, "", d.uuid, layer_name(b, d.layer), d.line, d.label, d.kicad_unnamed};
            break;
        }
        case ItemKind::Outline: {
            const OutlineGraphic& g = b.outline[static_cast<std::size_t>(r.index)];
            i = {"edge", "", g.uuid, "Edge.Cuts", g.line, g.kind_name};
            break;
        }
        case ItemKind::EdgeText: {
            const EdgeText& t = b.edge_texts[static_cast<std::size_t>(r.index)];
            i = {"text", "", t.uuid, "Edge.Cuts", t.line, t.kind};
            break;
        }
        case ItemKind::Board:
            i.kind = "board";
            break;
        case ItemKind::Text: {
            const Text& t = b.text_item(static_cast<std::size_t>(r.index));
            i = {"text", "", t.uuid, layer_name(b, t.layer), t.line, ""};
            if (t.kind == Text::Table) i.label = "table";
            if (!t.field.empty()) {
                i.label = t.field + " field";
                if (t.implicit) {
                    const auto& fp = b.footprints[static_cast<std::size_t>(t.footprint)];
                    i.uuid = fp.uuid + "/" + t.field;
                }
            }
            break;
        }
        case ItemKind::Graphic:
        case ItemKind::MaskGraphic: {
            const Drawing& g =
                r.kind == ItemKind::Graphic ? b.graphic_item(static_cast<std::size_t>(r.index))
                                            : b.mask_graphics[static_cast<std::size_t>(r.index)];
            std::string label = g.kind == "barcode" ? "barcode" : "graphic";
            if (const auto* fp = b.footprint_at(g.footprint)) {
                label = (fp->reference.empty() ? std::string("?") : fp->reference) + " graphic " + g.kind;
            }
            i = {"graphic", net(g.net), g.uuid, g.layer < 0 ? g.disabled_layer : layer_name(b, g.layer), g.line, label};
            break;
        }
    }
    if (checked >= 0) i.net = net(checked);
    return i;
}

// UUIDs in a form to compare: KiCad reads their letters in either case, and the order of the items
// in a finding follows their order in the file.
std::vector<std::string> comparable(std::vector<std::string> uuids) {
    for (auto& u : uuids)
        for (char& c : u)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    std::sort(uuids.begin(), uuids.end());
    return uuids;
}
}  // namespace

std::size_t zones_not_checked(const Board& b) {
    std::size_t n = 0;
    for (const auto& z : b.zones)
        if (z.layers && !z.rule_area && !z.filled) ++n;
    return n;
}

bool has_custom_rule(const Rules& rules, const Violation& v) {
    return v.rule >= 0 && rules.custom && static_cast<std::size_t>(v.rule) < rules.custom->rules.size();
}

std::string rule_name(const Rules& rules, const Violation& v) {
    if (!has_custom_rule(rules, v)) return v.rule_label;
    return rules.custom->rules[static_cast<std::size_t>(v.rule)].name;
}

bool custom_rules_complete(const Rules& rules, const DrcResult* result) {
    if (!rules.custom) return true;
    if (result && !result->partial_rules.empty()) return false;
    if (!rules.custom->errors.empty()) return false;
    for (const auto& r : rules.custom->rules)
        if (r.incomplete()) return false;
    return true;
}

std::string custom_rules_json(const Rules& rules, const DrcResult* result) {
    if (!rules.custom) return "null";
    const RuleFile& f = *rules.custom;
    std::ostringstream o;
    o << "{\"file\": " << json_string(rules.custom_source) << ", \"complete\": " << (custom_rules_complete(rules, result) ? "true" : "false")
      << ", \"errors\": [";
    for (std::size_t i = 0; i < f.errors.size(); ++i) o << (i ? ", " : "") << json_string(f.errors[i]);
    o << "], \"rules\": [";
    for (std::size_t i = 0; i < f.rules.size(); ++i) {
        const DruRule& r = f.rules[i];
        const char* status = "not checked";
        if (r.applied() && f.errors.empty()) status = "applied";
        else if (r.checked() || r.incomplete()) status = "not applied";
        std::vector<std::string> why = r.not_applied;
        if (result)
            for (const auto& [rule, reason] : result->partial_rules)
                if (static_cast<std::size_t>(rule) == i) {
                    status = "partly applied";
                    why.push_back(reason);
                }
        o << (i ? ", " : "") << "{\"name\": " << json_string(r.name) << ", \"line\": " << r.line << ", \"status\": \"" << status
          << "\"";
        if (r.severity == "exclusion") o << ", \"severity\": \"exclusion\"";
        if (r.condition && !r.condition->path_calls.empty()) o << ", \"from_to\": true";
        o << ", \"why\": [";
        for (std::size_t k = 0; k < why.size(); ++k) o << (k ? ", " : "") << json_string(why[k]);
        o << "]}";
    }
    o << "]}";
    return o.str();
}

std::string json_string(const std::string& s) {
    std::string o = "\"";
    for (char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    o += buf;
                } else {
                    o += static_cast<char>(c);
                }
        }
    }
    return o + "\"";
}

std::map<std::string, std::size_t> count_by_type(const DrcResult& r) {
    std::map<std::string, std::size_t> m;
    for (const auto& v : r.violations)
        if (counted(r, v)) ++m[v.type];
    for (const auto& [type, n] : r.removed_new) m[type] += n;
    for (const auto& [type, n] : r.removed_known) m[type] += n;
    return m;
}

bool counted(const DrcResult& r, const Violation& v) { return !v.excluded() || (r.severities && (*r.severities & sev::kExclusion)); }

const std::string& exclusion_comment(const Rules& rules, const Violation& v) {
    static const std::string none;
    if (v.exclusion < 0 || static_cast<std::size_t>(v.exclusion) >= rules.exclusions.size()) return none;
    return rules.exclusions[static_cast<std::size_t>(v.exclusion)].comment;
}

Baseline read_baseline(std::string_view json, const std::string& file) {
    std::string where;  // the finding that is read
    auto member = [&](const Json& from, const char* key, Json::Type type) -> const Json& {
        const Json* m = from.get(key);
        if (!m || m->type != type) throw JsonError(file + ": not a HyperDRC report: " + where + "\"" + key + "\" is missing or has the wrong type");
        return *m;
    };
    Json doc;
    try {
        doc = parse_json(json);
    } catch (const JsonError& e) {
        throw JsonError(file + ": " + e.what());
    }
    member(doc, "hyperdrc_version", Json::Type::String);
    Baseline base;
    base.file = file;
    for (const Json& v : member(doc, "violations", Json::Type::Array).array) {
        where = "finding " + std::to_string(base.findings.size() + 1) + ": ";
        Baseline::Finding f;
        f.type = member(v, "type", Json::Type::String).string;
        f.layer = member(v, "layer", Json::Type::String).string;
        const auto& pos = member(v, "pos", Json::Type::Array).array;
        if (pos.size() != 2 || !pos[0].is_number() || !pos[1].is_number())
            throw JsonError(file + ": not a HyperDRC report: " + where + "\"pos\" is not two numbers");
        f.pos = {pos[0].number * 1e6, pos[1].number * 1e6};
        std::vector<std::string> uuids;
        for (const Json& item : member(v, "items", Json::Type::Array).array) {
            std::string u = member(item, "uuid", Json::Type::String).string;
            if (u.empty() && item.get("kind") && member(item, "kind", Json::Type::String).string == "board") u = "\x01board";
            uuids.push_back(std::move(u));
        }
        f.items = comparable(std::move(uuids));
        // Keep both names case sensitive. The display text alone in older
        // reports cannot identify a profile, so leave those findings new.
        if (f.type == vt::kMissingProfile) {
            f.items.clear();
            if (v.get("net_class") && v.get("tuning_profile"))
                f.items = {member(v, "net_class", Json::Type::String).string,
                           member(v, "tuning_profile", Json::Type::String).string};
        } else if (f.type == vt::kInvalidOutline && f.items.empty()) {
            f.items = {"\x01outline"};
        } else if (f.type == vt::kCopperSliver && f.items.empty()) {
            f.items = {"\x01sliver"};
        } else if (f.type == vt::kZonesIntersect && f.items.empty()) {
            f.items = {"\x01zones"};
        } else if (f.items.empty() && (f.type == vt::kUnresolved || f.type == vt::kGenericWarning || f.type == vt::kGenericError)) {
            f.items = {"\x01sheet", v.get("message") ? member(v, "message", Json::Type::String).string : ""};
        } else if (f.type == vt::kMissingFootprint && f.items.empty() && v.get("description")) {
            const std::string& desc = member(v, "description", Json::Type::String).string;
            const std::size_t sep = desc.find(": ");
            f.items = {"\x01missing", sep == std::string::npos ? desc : desc.substr(sep + 2)};
        }
        if (v.get("severity")) f.severity = member(v, "severity", Json::Type::String).string;
        if (v.get("excluded") && member(v, "excluded", Json::Type::Bool).boolean) f.severity = "exclusion";
        base.findings.push_back(std::move(f));
    }
    return base;
}

std::size_t mark_known(const Board& b, DrcResult& r, const Baseline& base) {
    using Key = std::pair<std::string, std::vector<std::string>>;  // type and items
    std::map<Key, std::vector<const Baseline::Finding*>> left;     // not yet used
    for (const auto& f : base.findings) left[{f.type, f.items}].push_back(&f);
    std::vector<std::vector<const Baseline::Finding*>*> same(r.violations.size(), nullptr);  // per violation
    std::size_t unidentified = 0;
    for (std::size_t i = 0; i < r.violations.size(); ++i) {
        Violation& v = r.violations[i];
        v.known = false;
        std::vector<std::string> uuids;
        for (const ItemRef& item : v.items)
            uuids.push_back(item.kind == ItemKind::Board ? std::string("\x01board") : info(b, item).uuid);
        uuids = comparable(std::move(uuids));
        if (v.type == vt::kMissingProfile) {
            const auto& profile = r.missing_profiles.at(v.missing_profile);
            uuids = {profile.net_class, profile.name};
        } else if (v.type == vt::kInvalidOutline && uuids.empty()) {
            uuids = {"\x01outline"};
        } else if (v.type == vt::kCopperSliver && uuids.empty()) {
            uuids = {"\x01sliver"};
        } else if (v.type == vt::kZonesIntersect && uuids.empty()) {
            uuids = {"\x01zones"};
        } else if (uuids.empty() && (v.type == vt::kUnresolved || v.type == vt::kGenericWarning || v.type == vt::kGenericError)) {
            uuids = {"\x01sheet", v.message};
        } else if (v.type == vt::kMissingFootprint && uuids.empty()) {
            std::string msg;
            msg.reserve(v.message.size());
            for (char c : v.message) msg.push_back(static_cast<unsigned char>(c) < 0x20 ? ' ' : c);
            uuids = {"\x01missing", std::move(msg)};
        } else if (uuids.empty() || uuids.front().empty()) {  // sorted: a missing UUID is first
            ++unidentified;
            continue;
        }
        if (auto it = left.find({v.type, uuids}); it != left.end()) same[i] = &it->second;
    }
    enum class Same { PlaceAndSeverity, Place, Items };
    for (const Same pass : {Same::PlaceAndSeverity, Same::Place, Same::Items})
        for (std::size_t i = 0; i < r.violations.size(); ++i) {
            Violation& v = r.violations[i];
            if (v.known || !same[i]) continue;
            // The report gives a position to the nanometre.
            const std::string layer = layer_name(b, v.layer);
            auto at = std::find_if(same[i]->begin(), same[i]->end(), [&](const Baseline::Finding* f) {
                if (f->severity == "exclusion" && !v.excluded()) return false;  // its exclusion is gone: now a violation
                if (pass == Same::PlaceAndSeverity && f->severity != (v.excluded() ? "exclusion" : v.severity)) return false;
                return pass == Same::Items || (f->layer == layer && std::abs(f->pos.x - v.pos.x) < 1 && std::abs(f->pos.y - v.pos.y) < 1);
            });
            if (at == same[i]->end()) continue;
            same[i]->erase(at);
            v.known = true;
        }
    r.baseline = base.file;
    return unidentified;
}

std::size_t count_all(const DrcResult& r) { return count_new(r) + count_known(r); }

std::size_t count_new(const DrcResult& r) {
    std::size_t removed = 0;
    for (const auto& entry : r.removed_new) removed += entry.second;
    return removed + static_cast<std::size_t>(std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return counted(r, v) && !v.known; }));
}

std::size_t count_known(const DrcResult& r) {
    std::size_t removed = 0;
    for (const auto& entry : r.removed_known) removed += entry.second;
    return removed + static_cast<std::size_t>(std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return counted(r, v) && v.known; }));
}

std::string describe(const Board& b, const Violation& v) {
    std::ostringstream s;
    s << v.type << (v.severity == "warning" ? " (warning)" : "") << ": ";
    if (v.type == vt::kMissingProfile) return s.str() + v.rule_label;
    if (v.type == vt::kNotAllowed) s << "barred by " << (v.rule_label.empty() ? std::string("a disallow rule") : v.rule_label);
    else if (v.type == vt::kZonesIntersect) s << "zones of one net with the same priority overlap or touch";
    else if (v.type == vt::kUnresolved) s << "unresolved text variable";
    else if (v.type == vt::kGenericWarning || v.type == vt::kGenericError) s << v.message;
    else if (v.required == 0 && (v.type == vt::kSilkOverlap || v.type == vt::kSilkMask || v.type == vt::kSilkEdge))
        s << "silkscreen overlaps";
    else if (v.type == vt::kMaskBridge) s << "solder mask opening bridges items on different nets";
    else if (v.type == vt::kMirroredFront) s << "mirrored text";
    else if (v.type == vt::kNonmirroredBack) s << "text is not mirrored";
    else if (v.type == vt::kTextThickness && !v.items.empty() && v.items.front().kind == ItemKind::Text &&
             b.texts.at(v.items.front().index).outline)
        s << "outline font has insufficient stroke weight for a minimum of " << mm(v.required) << " mm";
    else if (v.type == vt::kShorting && !v.rule_label.empty()) s << "joins pads that are not in one net-tie group";
    else if (v.type == vt::kIsolated) s << "zone fill has no path to a pad";
    else if (v.type == vt::kStarved) {
        s << "thermal spokes " << v.actual << ", required " << v.required;
        if (v.ignored_spokes) s << ", " << v.ignored_spokes << " connected to an isolated island";
    } else if (v.type == vt::kUnconnected) s << "missing connection between items";
    else if (v.type == vt::kTrackDangling) s << "an end is not connected";
    else if (v.type == vt::kViaCount)
        s << (v.actual > v.required ? "too many vias" : "too few vias") << " ("
          << value(v, v.actual) << (v.actual > v.required ? " > " : " < ") << value(v, v.required) << ")";
    else if (v.type == vt::kViaDangling) s << "connected on fewer than two layers";
    else if (v.type == vt::kSkew) {
        s << mm(v.actual, 6) << " mm (" << (std::abs(v.actual) > v.required ? "max " : "min ") << mm(v.required, 6) << " mm)";
    } else if (v.type == vt::kMalformedCourtyard) s << "the courtyard is malformed (" << v.detail << ")";
    else if (v.type == vt::kMissingCourtyard) s << "the footprint has no courtyard";
    else if (v.type == vt::kPthInCourtyard || v.type == vt::kNpthInCourtyard) s << "a pad's hole is inside another footprint's courtyard";
    else if (v.type == vt::kCourtyardsOverlap && v.required <= 0) s << "the courtyards overlap";
    else if (v.type == vt::kPostMachined) s << "ends on a via or pad that is backdrilled or post-machined there";
    else if (v.type == vt::kViaCentre) s << "a track end is " << mm(v.actual) << " mm from the centre of the via";
    else if (v.type == vt::kFootprint) {
        s << "Footprint is not valid " << v.message;
    } else if (v.type == vt::kFootprintTypeMismatch) {
        s << "Footprint component type doesn't match footprint pads " << v.message;
    } else if (v.type == vt::kPadstack) {
        s << "padstack is questionable " << v.message;
    } else if (v.type == vt::kPadstackInvalid) {
        s << "padstack is not valid " << v.message;
    } else if (v.type == vt::kPadWithoutHole) {
        s << "through hole pad has no hole";
    } else if (!v.message.empty()) {
        // One line for each finding: a field's text can have more.
        for (char c : v.message) s << (static_cast<unsigned char>(c) < 0x20 ? ' ' : c);
        if (v.items.empty()) return s.str();  // not on the board: no position
    } else if (v.type == vt::kAssertion) {
        s << v.rule_label;
    } else if (v.type == vt::kDisabledLayer) {
        s << "the board does not use this copper layer";
    } else if (!v.detail.empty()) {
        s << v.detail;
    } else {
        const char* unit = in_degrees(v) ? " deg" : " mm";
        // A tip one nm past the limit can round to 20.000 degrees.
        const int digits = v.type == vt::kLength || v.type == vt::kTextHeight || v.type == vt::kTextThickness ||
                           (v.type == vt::kCopperSliver && v.required - v.actual < 0.0005) ||
                           ((v.type == vt::kDrill || v.type == vt::kMicroviaDrill) && (v.actual < 0 || v.required < 1000)) ? 6 : 3;
        auto actual = value(v, v.actual, digits);
        auto required = value(v, v.required, v.type == vt::kCopperSliver ? 3 : digits);
        // A difference of one nm can disappear when both lengths round to the same micrometre.
        if (!in_degrees(v) && actual == required && std::abs(v.actual - v.required) >= 1) {
            actual = mm(v.actual);
            required = mm(v.required);
        }
        s << actual << unit << (v.actual > v.required ? " > " : " < ") << required << unit;
    }
    if (v.items.empty() && v.type == vt::kUnresolved) return s.str() + " in drawing sheet";
    if (v.items.empty() && !v.message.empty()) return s.str();
    if (std::string l = layer_name(b, v.layer); !l.empty()) s << (v.type == vt::kDisabledLayer ? ": " : " on ") << l;
    s << " at (" << mm(v.pos.x, 3) << ", " << mm(v.pos.y, 3) << ") mm";
    if (v.type != vt::kCopperSliver) s << ":";
    for (std::size_t k = 0; k < v.items.size(); ++k) {
        if (v.type == vt::kViaCount && k > 0) break;
        ItemInfo i = info(b, v.items[k], k < v.nets.size() ? v.nets[k] : -1);
        s << (k ? " /" : "") << " " << (i.label.empty() ? i.kind : i.label);
        if (!i.net.empty()) s << " " << i.net;
        if (i.line > 0) s << " (line " << i.line << ")";
    }
    return s.str();
}

std::string timing_json(const ReportTiming& t) {
    std::ostringstream o;
    o.precision(9);
    o << "{\"total\": " << std::fixed << t.total;
    for (std::size_t i = 0; i < kStageCount; ++i) o << ", \"" << kStageNames[i] << "\": " << t.stages.seconds[i];
    o << "}";
    return o.str();
}

namespace {
// {"clearance": 3, ...}, in type order.
std::string counts_json(const std::map<std::string, std::size_t>& counts) {
    std::ostringstream o;
    o << "{";
    bool first = true;
    for (const auto& [type, n] : counts) {
        o << (first ? "" : ", ") << json_string(type) << ": " << n;
        first = false;
    }
    o << "}";
    return o.str();
}

// Accepts everything and keeps nothing.
class NullBuffer : public std::streambuf {
    int_type overflow(int_type c) override { return traits_type::not_eof(c); }
    std::streamsize xsputn(const char*, std::streamsize n) override { return n; }
};

// Writes the report one finding at a time, so its text is never in memory as a whole. With
// `timing` it has the "timing" object, with the other fields about the run.
void write_report(std::ostream& os, const Board& b, const Rules& rules, const DrcResult& r, const std::string& source,
                  const ReportTiming* timing, std::optional<bool> complete) {
    os << "{\n";
    os << "  \"hyperdrc_version\": " << json_string(kVersion) << ",\n";
    os << "  \"source\": " << json_string(source) << ",\n";
    os << "  \"file_version\": " << json_string(b.version) << ",\n";
    os << "  \"units\": \"mm\",\n";
    if (r.ambiguous_paths) os << "  \"ambiguous_paths\": true,\n";
    if (complete.has_value()) os << "  \"complete\": " << (*complete ? "true" : "false") << ",\n";
    os << "  \"seconds\": " << r.seconds << ",\n";
    os << "  \"threads\": " << r.threads_used << ",\n";
    if (timing) os << "  \"timing\": " << timing_json(*timing) << ",\n";
    os << "  \"stats\": {\"track_items\": " << b.tracks.size() << ", \"vias\": " << b.vias.size()
       << ", \"track_joints_unchecked\": " << r.track_joints_unchecked
       << ", \"net_lengths_unchecked\": " << r.net_lengths_unchecked
       << ", \"pair_gaps_unchecked\": " << r.pair_gaps_unchecked
       << ", \"pair_lengths_unchecked\": " << r.pair_lengths_unchecked
       << ", \"mask_faces_unchecked\": " << r.mask_faces_unchecked
       << ", \"texts\": " << std::count_if(b.texts.begin(), b.texts.end(), [](const Text& t) { return !t.hidden; })
 << ", \"text_thickness_unchecked\": " << r.text_thickness_unchecked;
    if (!r.text_thickness_unchecked_uuids.empty()) {
        os << ", \"text_thickness_unchecked_uuids\": [";
        for (std::size_t i = 0; i < r.text_thickness_unchecked_uuids.size(); ++i)
            os << (i ? ", " : "") << json_string(r.text_thickness_unchecked_uuids[i]);
        os << "]";
    }
    os << ", \"track_lengths_unchecked\": " << r.track_lengths_unchecked
       << ", \"annular_widths_unchecked\": " << r.annular_widths_unchecked
       << ", \"connection_width_unchecked\": " << (r.connection_width_unchecked ? 1 : 0)
       << ", \"text_variables_unchecked\": " << r.text_variables_unchecked
       << ", \"disallow_unchecked\": " << r.disallow_unchecked
       << ", \"physical_unchecked\": " << (r.physical_unchecked ? 1 : 0)
       << ", \"outline_unchecked\": " << r.outline_not_checked.size()
       << ", \"zone_pairs_unchecked\": " << r.zone_pairs_unchecked
       << ", \"sliver_layers_unchecked\": " << r.sliver_layers_unchecked
       << ", \"outline_items\": " << b.edge_items << ", \"shapes\": " << r.shapes << ", \"pairs_tested\": " << r.pairs_tested
       << ", \"footprints\": " << b.footprints.size() << ", \"pads\": " << b.pads.size()
       << ", \"graphics\": " << b.graphics.size() << ", \"zones\": " << b.zones.size() << ", \"zones_not_checked\": " << zones_not_checked(b)
       << ", \"items_not_checked\": " << b.items_not_checked
       << ", \"parity_unchecked\": " << r.parity_unchecked
       << ", \"pads_not_checked\": " << r.pads_unchecked << ", \"net_ties_not_checked\": " << r.net_ties_unchecked
       << ", \"copper_graphics_not_checked\": " << b.copper_graphics_not_checked
       << ", \"courtyards_not_checked\": " << r.courtyards_unchecked
       << ", \"creepage_pairs\": " << r.creepage_pairs << ", \"creepage_searches\": " << r.creepage_searches << "},\n";
    os << "  \"rules\": {\"clearance\": " << mm(rules.clearance) << ", \"min_clearance\": " << mm(rules.min_clearance)
       << ", \"min_silk_clearance\": " << mm(rules.silk_clearance)
       << ", \"min_text_height\": " << mm(rules.min_text_height) << ", \"min_text_thickness\": " << mm(rules.min_text_thickness)
       << ", \"min_connection\": " << mm(rules.min_connection)
       << ", \"min_track_width\": " << mm(rules.min_track_width) << ", \"min_via_diameter\": " << mm(rules.min_via_diameter)
       << ", \"min_drill\": " << mm(rules.min_drill) << ", \"min_annular\": " << mm(rules.min_annular)
       << ", \"hole_to_hole\": " << mm(rules.hole_to_hole) << ", \"hole_clearance\": " << mm(rules.hole_clearance)
       << ", \"edge_clearance\": " << mm(rules.edge_clearance) << "},\n";
    os << "  \"custom_rules\": " << custom_rules_json(rules, &r) << ",\n";
    auto types = [&](bool selected) {
        std::string s;
        for (const char* t : r.checks.types(selected)) s += (s.empty() ? "" : ", ") + json_string(t);
        return "[" + s + "]";
    };
    os << "  \"checks\": {\"checked\": " << types(true) << ", \"not_checked\": " << types(false) << "},\n";
    os << "  \"counts\": " << counts_json(count_by_type(r)) << ",\n";
    if (r.max_per_type) os << "  \"max_per_type\": " << *r.max_per_type << ",\n  \"removed\": " << counts_json(r.removed) << ",\n";
    if (r.baseline)
        os << "  \"baseline\": {\"file\": " << json_string(*r.baseline) << ", \"new\": " << count_new(r)
           << ", \"known\": " << count_known(r) << "},\n";
    os << "  \"exclusions\": {\"in_project\": " << rules.exclusions.size() << ", \"excluded\": " << r.excluded
       << ", \"unconfirmed\": " << r.exclusions_unconfirmed << "},\n";
    if (r.severities) {
        os << "  \"included_severities\": [";
        bool first = true;
        for (const char* s : {"error", "warning", "exclusion"}) {
            if (!(severity_bit(s) & *r.severities)) continue;
            os << (first ? "" : ", ") << json_string(s);
            first = false;
        }
        os << "],\n  \"severity_counts\": {";
        first = true;
        for (const auto& [severity, n] : r.by_severity) {
            os << (first ? "" : ", ") << json_string(severity) << ": " << n;
            first = false;
        }
        os << "},\n";
    }
    os << "  \"notes\": [";
    for (std::size_t i = 0; i < b.notes.size(); ++i) os << (i ? ", " : "") << json_string(b.notes[i]);
    os << "],\n";
    if (!r.split_clusters.empty()) {
        os << "  \"split_clusters\": [";
        for (std::size_t j = 0; j < r.split_clusters.size(); ++j) {
            const auto& c = r.split_clusters[j];
            os << (j ? ", " : "") << "{\"net\": " << json_string(b.nets.at(c.net)) << ", \"items\": [";
            for (std::size_t k = 0; k < c.items.size(); ++k)
                os << (k ? ", " : "") << json_string(info(b, c.items[k]).uuid);
            if (!c.zone_links.empty()) {
                os << "], \"zone_links\": [";
                for (std::size_t k = 0; k < c.zone_links.size(); ++k)
                    os << (k ? ", " : "") << json_string(b.zones.at(c.zone_links[k]).uuid);
            }
            os << "]}";
        }
        os << "],\n";
    }
    os << "  \"violations\": [";
    for (std::size_t k = 0; k < r.violations.size(); ++k) {
        const Violation& v = r.violations[k];
        os << (k ? "," : "") << "\n    {\"type\": " << json_string(v.type) << ", \"severity\": " << json_string(v.severity);
        if (r.baseline) os << ", \"known\": " << (v.known ? "true" : "false");
        if (v.excluded()) os << ", \"excluded\": true, \"comment\": " << json_string(exclusion_comment(rules, v));
        if (v.exclusion == Violation::kUnconfirmed) {
            os << ", \"exclusion_unconfirmed\": true";
            // The zone check clears the rule severity to keep this finding active.
            // Use the original rule index because rule names can repeat.
            if (v.type == vt::kNotAllowed && v.items.size() == 1 && v.items.front().kind == ItemKind::Zone &&
                has_custom_rule(rules, v) && rules.custom->rules[static_cast<std::size_t>(v.rule)].severity == "exclusion")
                os << ", \"exclusion_rule_index\": " << v.rule;
        }
        os << ", \"actual\": " << value(v, v.actual) << ", \"gap\": " << value(v, v.gap)
           << ", \"required\": " << value(v, v.required) << ", \"layer\": " << json_string(layer_name(b, v.layer))
           << ", \"pos\": [" << mm(v.pos.x) << ", " << mm(v.pos.y) << "], \"rule\": " << json_string(rule_name(rules, v));
        if (has_custom_rule(rules, v)) os << ", \"rule_index\": " << v.rule;
        os << ", \"description\": " << json_string(describe(b, v));
        if (!v.message.empty()) os << ", \"message\": " << json_string(v.message);
        if (v.type == vt::kMissingProfile) {
            const auto& profile = r.missing_profiles.at(v.missing_profile);
            os << ", \"net_class\": " << json_string(profile.net_class) << ", \"tuning_profile\": " << json_string(profile.name);
        }
        if (v.ignored_spokes) os << ", \"ignored_spokes\": " << v.ignored_spokes;
        if (!v.path.empty()) {
            os << ", \"path\": [";
            for (std::size_t j = 0; j < v.path.size(); ++j) os << (j ? ", " : "") << "[" << mm(v.path[j].x) << ", " << mm(v.path[j].y) << "]";
            os << "]";
        }
        os << ", \"items\": [";
        for (std::size_t j = 0; j < v.items.size(); ++j) {
            ItemInfo i = info(b, v.items[j], j < v.nets.size() ? v.nets[j] : -1);
            os << (j ? ", " : "") << "{\"kind\": " << json_string(i.kind) << ", \"net\": " << json_string(i.net)
               << ", \"layer\": " << json_string(i.layer) << ", \"uuid\": " << json_string(i.uuid) << ", \"line\": " << i.line;
            if (i.kicad_unnamed) os << ", \"kicad_unnamed\": true";
            os << "}";
        }
        os << "]}";
    }
    os << (r.violations.empty() ? "" : "\n  ") << "]\n}\n";
}
}  // namespace

void write_json(std::ostream& os, const Board& b, const Rules& rules, const DrcResult& r, const std::string& source,
                ReportTiming* timing, bool emit_timing, std::optional<bool> complete) {
    if (timing) {
        // The "timing" object comes before the findings and gives the time to format them: format
        // the report once for the clock and once for the output, and keep neither.
        const auto t0 = std::chrono::steady_clock::now();
        NullBuffer nowhere;
        std::ostream null(&nowhere);
        write_report(null, b, rules, r, source, nullptr, complete);
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        timing->stages[Stage::Write] += secs;
        timing->total += secs;
    }
    write_report(os, b, rules, r, source, emit_timing ? timing : nullptr, complete);
}

namespace {
constexpr const char* kSarifSchema = "https://docs.oasis-open.org/sarif/sarif/v2.1.0/errata01/os/schemas/sarif-schema-2.1.0.json";

// The SARIF rules: every finding type, with what it means.
struct SarifRule {
    std::string id, title, text;
};
const std::vector<SarifRule>& sarif_rules() {
    static const std::vector<SarifRule> rules = {
        {vt::kClearance, "Clearance violation", "Copper of two nets is closer than the clearance."},
        {vt::kShorting, "Items shorting two nets", "Copper of two nets touches or overlaps."},
        {vt::kTracksCrossing, "Tracks crossing", "Two tracks of different nets cross on one layer."},
        {vt::kHoleClearance, "Hole clearance violation", "A hole is closer than the hole clearance to copper of another net."},
        {vt::kHoleToHole, "Drilled hole too close to other hole", "Two drilled holes are closer than the hole to hole distance."},
        {vt::kHolesColocated, "Drilled holes co-located", "Two drilled holes have the same position."},
        {vt::kEdgeClearance, "Board edge clearance violation", "Copper is closer than the edge clearance to the board outline."},
        {vt::kTrackWidth, "Track width", "The width of a track is outside its limits."},
        {vt::kTrackAngle, "Track angle", "The angle between two connected tracks is outside its limits."},
        {vt::kTrackSegmentLength, "Track segment length", "The length of a track or arc is outside its limits."},
        {vt::kGenericError, "Error", "A DRC_ERROR marker specifies an error."},
        {vt::kGenericWarning, "Warning", "A DRC_WARNING marker specifies a warning."},
        {vt::kUnresolved, "Unresolved text variable", "A text variable has no value."},
        {vt::kNotAllowed, "Items not allowed", "An item is in a rule area (keepout) that bars it, or a custom rule disallows it."},
        {vt::kViaDiameter, "Via diameter", "The diameter of a via is outside its limits."},
        {vt::kDrill, "Drill out of range", "The size of a hole is outside its limits."},
        {vt::kMicroviaDrill, "Micro via drill out of range", "The size of the hole of a microvia is outside its limits."},
        {vt::kAnnular, "Annular width", "The width of the annular ring of a via or pad is outside its limits."},
        {vt::kCreepage, "Creepage violation", "The path along the board surface between two nets is shorter than the creepage distance."},
        {vt::kCourtyardsOverlap, "Courtyards overlap", "Two footprint courtyards overlap or are closer than their clearance."},
        {vt::kPthInCourtyard, "PTH inside courtyard", "A plated through-hole pad is inside another footprint's courtyard."},
        {vt::kNpthInCourtyard, "NPTH inside courtyard", "A non-plated through-hole pad is inside another footprint's courtyard."},
        {vt::kMalformedCourtyard, "Malformed courtyard", "A footprint courtyard is not a single closed outline."},
        {vt::kMissingCourtyard, "Missing courtyard", "A footprint has no courtyard."},
        {vt::kPostMachined, "Track on post-machined layer", "A track ends on a via or pad that is backdrilled or post-machined on that layer."},
        {vt::kViaCentre, "Track not centered on via", "A track end is offset from the centre of a via."},
    };
    return rules;
}

// A SARIF message object. The text of a SARIF message has its braces doubled ({0} is an argument),
// and "[a](b)" is a link: a net name must not make one.
std::string sarif_message(const std::string& s) {
    std::string t;
    for (char c : s) {
        if (c == '(' && !t.empty() && t.back() == ']') t += ' ';
        t += c;
        if (c == '{' || c == '}') t += c;
    }
    return "{\"text\": " + json_string(t) + "}";
}

const char* sarif_level(const std::string& severity) { return severity == "warning" ? "warning" : "error"; }

// The "artifactLocation" of the board. A relative path stays relative, to the folder named
// %SRCROOT%. SARIF does not allow ".." in a path: such a path becomes absolute.
std::string sarif_artifact(const std::string& source, bool& relative) {
    namespace fs = std::filesystem;
    fs::path p(source);
    if (std::find(p.begin(), p.end(), fs::path("..")) != p.end()) p = fs::weakly_canonical(fs::absolute(p));
    else if (p.has_root_path() || p.has_root_name()) p = fs::absolute(p);  // Windows: C:board is relative to a drive
    p = p.lexically_normal();
    relative = !p.has_root_path();
    std::string uri;
    bool drive = p.has_root_name();  // Windows: the colon of C:/
    for (const char8_t c8 : p.generic_u8string()) {
        const auto c = static_cast<unsigned char>(c8);
        const bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '.' || c == '_' || c == '~' || c == '/';
        if (plain || (c == ':' && drive)) {
            uri += static_cast<char>(c);
        } else {
            char buf[4];
            std::snprintf(buf, sizeof buf, "%%%02X", static_cast<unsigned>(c));
            uri += buf;
        }
        if (c == ':') drive = false;
    }
    if (relative) return "{\"uri\": " + json_string(uri) + ", \"uriBaseId\": \"%SRCROOT%\"}";
    const bool share = p.has_root_name() && uri.rfind("//", 0) == 0;  // Windows: //server/share
    return "{\"uri\": " + json_string((share ? "file:" : uri.front() == '/' ? "file://" : "file:///") + uri) + "}";
}

// FNV-1a, 64 bits, as 16 hexadecimal digits.
std::string sarif_hash(const std::string& s) {
    std::uint64_t h = 0xcbf29ce484222325u;
    for (unsigned char c : s) h = (h ^ c) * 0x100000001b3u;
    char buf[17];
    std::snprintf(buf, sizeof buf, "%08lx%08lx", static_cast<unsigned long>(h >> 32), static_cast<unsigned long>(h & 0xffffffffu));
    return buf;
}
}  // namespace

void write_sarif(std::ostream& os, const Board& b, const Rules& rules, const DrcResult& r, const std::string& source, bool complete) {
    bool relative = false;
    const std::string artifact = sarif_artifact(source, relative);
    std::vector<SarifRule> types = sarif_rules();
    std::map<std::string, std::size_t> index;
    for (const SarifRule& t : types) index.emplace(t.id, index.size());
    // A type with no entry above is still a rule. An excluded finding does not count, but it is a result.
    for (const Violation& v : r.violations)
        if (index.emplace(v.type, types.size()).second) types.push_back({v.type, v.type, "A finding of type " + v.type + "."});

    os << "{\n  \"$schema\": " << json_string(kSarifSchema) << ",\n  \"version\": \"2.1.0\",\n  \"runs\": [{\n";
    os << "  \"tool\": {\"driver\": {\"name\": \"HyperDRC\", \"version\": " << json_string(kVersion) << ", \"semanticVersion\": " << json_string(kVersion)
       << ", \"informationUri\": \"https://github.com/lfarrand/hyperdrc\", \"rules\": [";
    for (std::size_t i = 0; i < types.size(); ++i) {
        const SarifRule& t = types[i];
        const std::string& severity = rules.severity(t.id);
        os << (i ? "," : "") << "\n    {\"id\": " << json_string(t.id) << ", \"shortDescription\": " << sarif_message(t.title)
           << ", \"fullDescription\": " << sarif_message(t.text)
           << ", \"help\": " << sarif_message(t.text + " KiCad's name for this check is " + t.id + ". Its limits and severity are in KiCad's Board Setup and in the custom rules.")
           << ", \"defaultConfiguration\": ";
        if (severity == "ignore") os << "{\"enabled\": false}}";
        else os << "{\"level\": \"" << sarif_level(severity) << "\"}}";
    }
    os << "\n  ]}},\n";
    if (relative) os << "  \"originalUriBaseIds\": {\"%SRCROOT%\": {\"description\": {\"text\": \"The folder in which hyperdrc ran.\"}}},\n";
    // An error notification means that the results can be incomplete.
    os << "  \"invocations\": [{\"executionSuccessful\": " << (complete ? "true" : "false") << ", \"toolExecutionNotifications\": [";
    if (!complete) {
        os << "\n    {\"level\": \"error\", \"message\": "
           << sarif_message("The check is not complete, so the board can have more violations. The notes give the reasons.") << "}";
    }
    for (std::size_t i = 0; i < b.notes.size(); ++i)
        os << (i || !complete ? "," : "") << "\n    {\"level\": \"note\", \"message\": " << sarif_message(b.notes[i]) << "}";
    os << "]}],\n  \"columnKind\": \"utf16CodeUnits\",\n  \"results\": [";

    // SARIF: either every result of a run has "suppressions", or none has.
    const bool excluded = std::any_of(r.violations.begin(), r.violations.end(), [](const Violation& v) { return v.excluded(); });
    std::unordered_map<std::string, std::size_t> seen;  // fingerprint -> findings with it so far
    for (std::size_t k = 0; k < r.violations.size(); ++k) {
        const Violation& v = r.violations[k];
        os << (k ? "," : "") << "\n    {\"ruleId\": " << json_string(v.type) << ", \"ruleIndex\": " << index.at(v.type) << ", \"level\": \""
           << sarif_level(v.severity) << "\", \"message\": " << sarif_message(describe(b, v)) << ", \"locations\": [";
        if (v.items.empty()) os << "{\"physicalLocation\": {\"artifactLocation\": " << artifact << "}}";
        std::vector<std::string> ids;
        for (std::size_t j = 0; j < v.items.size(); ++j) {
            const ItemInfo i = info(b, v.items[j], j < v.nets.size() ? v.nets[j] : -1);
            const std::string name = (i.label.empty() ? i.kind : i.label) + (i.net.empty() ? "" : " " + i.net);
            ids.push_back(i.uuid.empty() ? i.kind + " " + name : i.uuid);
            // The first item is the location, the others are related locations.
            if (j) os << (j > 1 ? ", " : "], \"relatedLocations\": [") << "{\"id\": " << j << ", ";
            else os << "{";
            os << "\"physicalLocation\": {\"artifactLocation\": " << artifact;
            if (i.line > 0) os << ", \"region\": {\"startLine\": " << i.line << "}";
            os << "}, \"message\": " << sarif_message(name) << ", \"properties\": {\"uuid\": " << json_string(i.uuid) << ", \"layer\": " << json_string(i.layer) << "}}";
        }
        // The order of the items in the file does not matter. Findings with the same type and
        // items (on two layers, say) are numbered. GitHub reads the fingerprint of this name only.
        if (v.type == vt::kMissingProfile) {
            const auto& profile = r.missing_profiles.at(v.missing_profile);
            // A length prefix separates the two names even if they contain a newline.
            ids.push_back(std::to_string(profile.net_class.size()) + ":" + profile.net_class + profile.name);
        }
        std::sort(ids.begin(), ids.end());
        std::string key = v.type;
        for (const std::string& id : ids) key += "\n" + id;
        const std::string hash = sarif_hash(key);
        os << "], \"partialFingerprints\": {\"primaryLocationLineHash\": \"" << hash << ":" << ++seen[hash] << "\"}";
        if (r.baseline) os << ", \"baselineState\": \"" << (v.known ? "unchanged" : "new") << "\"";
        if (excluded) {
            os << ", \"suppressions\": [";
            if (v.excluded()) {
                os << "{\"kind\": \"external\", \"status\": \"accepted\"";
                // Plain text, not a SARIF message: the braces are not doubled.
                if (const std::string& why = exclusion_comment(rules, v); !why.empty()) os << ", \"justification\": " << json_string(why);
                os << "}";
            }
            os << "]";
        }
        os << ", \"properties\": {\"layer\": " << json_string(layer_name(b, v.layer)) << ", \"pos\": [" << mm(v.pos.x) << ", " << mm(v.pos.y)
           << "], \"rule\": " << json_string(rule_name(rules, v));
        if (has_custom_rule(rules, v)) os << ", \"rule_index\": " << v.rule;
        if (v.exclusion == Violation::kUnconfirmed) os << ", \"exclusion_unconfirmed\": true";
        os << "}}";
    }
    os << (r.violations.empty() ? "" : "\n  ") << "]\n  }]\n}\n";
}

namespace {
std::string csv_field(const std::string& s) {
    bool quote = false;
    for (char c : s)
        if (c == ',' || c == '"' || c == '\n' || c == '\r') {
            quote = true;
            break;
        }
    if (!quote) return s;
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += "\"\"";
        else out += c;
    }
    return out + "\"";
}
}  // namespace

void write_creepage_table(std::ostream& os, const Board& b, const DrcResult& r) {
    auto net = [&](int n) -> const std::string& {
        static const std::string empty;
        return n >= 0 && static_cast<std::size_t>(n) < b.nets.size() ? b.nets[static_cast<std::size_t>(n)] : empty;
    };
    os << "rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n";
    for (const CreepageRow& row : r.creepage_table) {
        os << csv_field(row.rule_name) << ',' << csv_field(net(row.net_a)) << ',' << csv_field(net(row.net_b)) << ','
           << mm(row.required) << ',';
        if (row.found) {
            // A shortfall can round to zero. Keep its sign even when mm() would drop it.
            const double margin = row.distance - row.required;
            os << mm(row.distance) << ',' << (margin < 0 ? "-" : "") << mm(std::abs(margin)) << ',';
        } else {
            os << "more than " << mm(row.limit) << ",more than " << mm(row.limit - row.required) << ',';
        }
        os << csv_field(layer_name(b, row.layer)) << '\n';
    }
}

}  // namespace hd
