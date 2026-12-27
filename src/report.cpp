// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/report.hpp"

#include "hd/dru.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <streambuf>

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
bool in_degrees(const Violation& v) { return v.type == vt::kTrackAngle; }
std::string value(const Violation& v, double x, int decimals = 6) {
    if (v.type == vt::kStarved) return std::to_string(static_cast<std::int64_t>(x));
    if (v.type == vt::kViaCount) return std::to_string(std::llround(x));
    if (!in_degrees(v)) return mm(x, decimals);
    return decimals == 6 ? degrees(x) : mm(x * 1e6, decimals);
}

std::string layer_name(const Board& b, int layer) {
    if (layer == kFrontCourtyard) return "F.CrtYd";
    if (layer == kBackCourtyard) return "B.CrtYd";
    if (layer < 0) return "";
    if (static_cast<std::size_t>(layer) >= b.copper_layers.size()) {
        const auto i = static_cast<std::size_t>(layer) - b.copper_layers.size();
        return i < b.other_layers.size() ? b.other_layers[i].first : "";
    }
    return b.copper_layers[static_cast<std::size_t>(layer)];
}

struct ItemInfo {
    std::string kind, net, uuid, layer;
    int line = 0;
    std::string label;  // pads: "R7 pad 1"
};

// `checked`: the item's net as the checker used it (Violation::nets), or -1 for the file's.
ItemInfo info(const Board& b, const ItemRef& r, int checked = -1) {
    ItemInfo i;
    auto net = [&](int n) { return n >= 0 && static_cast<std::size_t>(n) < b.nets.size() ? b.nets[static_cast<std::size_t>(n)] : std::string(); };
    switch (r.kind) {
        case ItemKind::Track: {
            const Track& t = b.tracks[static_cast<std::size_t>(r.index)];
            i = {t.arc ? "arc" : "track", net(t.net), t.uuid, layer_name(b, t.layer), t.line, ""};
            break;
        }
        case ItemKind::Via: {
            const Via& v = b.vias[static_cast<std::size_t>(r.index)];
            i = {"via", net(v.net), v.uuid, layer_name(b, v.layer_from) + "-" + layer_name(b, v.layer_to), v.line, ""};
            break;
        }
        case ItemKind::Edge: {
            const EdgeSeg& e = b.edges[static_cast<std::size_t>(r.index)];
            i = {"edge", "", e.uuid, "Edge.Cuts", e.line, ""};
            break;
        }
        case ItemKind::Pad: {
            const Pad& p = b.pads[static_cast<std::size_t>(r.index)];
            std::string layers;
            for (std::size_t l = 0; l < b.copper_layers.size(); ++l) {
                if (!p.on_layer(static_cast<int>(l))) continue;
                if (layers.empty()) layers = b.copper_layers[l];
                else layers = layers.substr(0, layers.find('-')) + "-" + b.copper_layers[l];
            }
            const Footprint& f = b.footprints[static_cast<std::size_t>(p.footprint)];
            std::string label = (f.reference.empty() ? std::string("?") : f.reference) + " pad " + (p.number.empty() ? "(hole)" : p.number);
            i = {"pad", net(p.net), p.uuid, layers, p.line, label};
            break;
        }
        case ItemKind::Zone: {
            const Zone& z = b.zones[static_cast<std::size_t>(r.index)];
            std::string layers;
            for (std::size_t l = 0; l < b.copper_layers.size(); ++l)
                if (l < 64 && (z.layers >> l & 1u)) layers += (layers.empty() ? "" : ",") + b.copper_layers[l];
            i = {"zone", net(z.net), z.uuid, layers, z.line, z.teardrop ? "teardrop" : (z.name.empty() ? "zone" : "zone " + z.name)};
            break;
        }
        case ItemKind::Footprint: {
            const Footprint& f = b.footprints[static_cast<std::size_t>(r.index)];
            const std::string side = f.back ? (b.copper_layers.empty() ? "" : b.copper_layers.back()) : layer_name(b, 0);
            i = {"footprint", "", f.uuid, side, f.line, f.reference.empty() ? "footprint" : "footprint " + f.reference};
            break;
        }
        case ItemKind::Text: {
            const Text& t = b.texts[static_cast<std::size_t>(r.index)];
            i = {"text", "", t.uuid, layer_name(b, t.layer), t.line, ""};
            break;
        }
        case ItemKind::Graphic: {
            const CopperGraphic& g = b.graphics[static_cast<std::size_t>(r.index)];
            std::string label = "graphic";
            if (g.footprint >= 0) {
                const std::string& ref = b.footprints[static_cast<std::size_t>(g.footprint)].reference;
                label = (ref.empty() ? std::string("?") : ref) + " graphic";
            }
            i = {"graphic", net(g.net), g.uuid, g.layer < 0 ? g.disabled_layer : layer_name(b, g.layer), g.line, label};
            break;
        }
    }
    if (checked >= 0) i.net = net(checked);
    return i;
}
}  // namespace

std::size_t zones_not_checked(const Board& b) {
    std::size_t n = 0;
    for (const auto& z : b.zones)
        if (z.layers && !z.rule_area && !z.filled) ++n;
    return n;
}

std::string rule_name(const Rules& rules, const Violation& v) {
    if (v.rule < 0 || !rules.custom || static_cast<std::size_t>(v.rule) >= rules.custom->rules.size()) return v.rule_label;
    return rules.custom->rules[static_cast<std::size_t>(v.rule)].name;
}

bool custom_rules_complete(const Rules& rules) {
    if (!rules.custom) return true;
    if (!rules.custom->errors.empty()) return false;
    for (const auto& r : rules.custom->rules)
        if (r.incomplete()) return false;
    return true;
}

std::string custom_rules_json(const Rules& rules) {
    if (!rules.custom) return "null";
    const RuleFile& f = *rules.custom;
    std::ostringstream o;
    o << "{\"file\": " << json_string(rules.custom_source) << ", \"complete\": " << (custom_rules_complete(rules) ? "true" : "false")
      << ", \"errors\": [";
    for (std::size_t i = 0; i < f.errors.size(); ++i) o << (i ? ", " : "") << json_string(f.errors[i]);
    o << "], \"rules\": [";
    for (std::size_t i = 0; i < f.rules.size(); ++i) {
        const DruRule& r = f.rules[i];
        const char* status = "not checked";
        if (r.applied() && f.errors.empty()) status = "applied";
        else if (r.checked() || r.incomplete()) status = "not applied";
        o << (i ? ", " : "") << "{\"name\": " << json_string(r.name) << ", \"line\": " << r.line << ", \"status\": \"" << status
          << "\"";
        if (r.condition && !r.condition->path_calls.empty()) o << ", \"from_to\": true";
        o << ", \"why\": [";
        for (std::size_t k = 0; k < r.not_applied.size(); ++k) o << (k ? ", " : "") << json_string(r.not_applied[k]);
        o << "]}";
    }
    o << "]}";
    return o.str();
}

std::string json_string(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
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
    for (const auto& v : r.violations) ++m[v.type];
    for (const auto& [type, n] : r.removed) m[type] += n;
    return m;
}

std::size_t count_all(const DrcResult& r) {
    std::size_t n = r.violations.size();
    for (const auto& [type, k] : r.removed) n += k;
    return n;
}

std::string describe(const Board& b, const Violation& v) {
    std::ostringstream s;
    s << v.type << (v.severity == "warning" ? " (warning)" : "") << ": ";
    if (v.type == vt::kMissingProfile) return s.str() + v.rule_label;
    if (v.type == vt::kNotAllowed) s << "barred by " << (v.rule_label.empty() ? std::string("a disallow rule") : v.rule_label);
    else if (v.type == vt::kMirroredFront) s << "mirrored text";
    else if (v.type == vt::kNonmirroredBack) s << "text is not mirrored";
    else if (v.type == vt::kTextThickness && !v.items.empty() && v.items.front().kind == ItemKind::Text &&
             b.texts[static_cast<std::size_t>(v.items.front().index)].outline)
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
    else {
        const char* unit = in_degrees(v) ? " deg" : " mm";
        const int digits = v.type == vt::kLength || v.type == vt::kTextHeight || v.type == vt::kTextThickness ||
                           ((v.type == vt::kDrill || v.type == vt::kMicroviaDrill) && (v.actual < 0 || v.required < 1000)) ? 6 : 3;
        s << value(v, v.actual, digits) << unit << (v.actual > v.required ? " > " : " < ") << value(v, v.required, digits) << unit;
    }
    if (std::string l = layer_name(b, v.layer); !l.empty()) s << " on " << l;
    s << " at (" << mm(v.pos.x, 3) << ", " << mm(v.pos.y, 3) << ") mm:";
    for (std::size_t k = 0; k < v.items.size(); ++k) {
        if (v.type == vt::kViaCount && k > 0) break;
        ItemInfo i = info(b, v.items[k], k < v.nets.size() ? v.nets[k] : -1);
        s << (k ? " /" : "") << " " << (i.label.empty() ? i.kind : i.label);
        if (!i.net.empty()) s << " " << i.net;
        s << " (line " << i.line << ")";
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
    if (complete.has_value()) os << "  \"complete\": " << (*complete ? "true" : "false") << ",\n";
    os << "  \"seconds\": " << r.seconds << ",\n";
    os << "  \"threads\": " << r.threads_used << ",\n";
    if (timing) os << "  \"timing\": " << timing_json(*timing) << ",\n";
    os << "  \"stats\": {\"track_items\": " << b.tracks.size() << ", \"vias\": " << b.vias.size()
       << ", \"track_joints_unchecked\": " << r.track_joints_unchecked
       << ", \"net_lengths_unchecked\": " << r.net_lengths_unchecked
       << ", \"pair_gaps_unchecked\": " << r.pair_gaps_unchecked
       << ", \"pair_lengths_unchecked\": " << r.pair_lengths_unchecked
       << ", \"texts\": " << b.texts.size() << ", \"text_thickness_unchecked\": " << r.text_thickness_unchecked
       << ", \"track_lengths_unchecked\": " << r.track_lengths_unchecked
       << ", \"annular_widths_unchecked\": " << r.annular_widths_unchecked
       << ", \"outline_items\": " << b.edge_items << ", \"shapes\": " << r.shapes << ", \"pairs_tested\": " << r.pairs_tested
       << ", \"footprints\": " << b.footprints.size() << ", \"pads\": " << b.pads.size()
       << ", \"graphics\": " << b.graphics.size() << ", \"zones\": " << b.zones.size() << ", \"zones_not_checked\": " << zones_not_checked(b)
       << ", \"items_not_checked\": " << b.items_not_checked
       << ", \"courtyards_not_checked\": " << r.courtyards_unchecked
       << ", \"creepage_pairs\": " << r.creepage_pairs << ", \"creepage_searches\": " << r.creepage_searches << "},\n";
    os << "  \"rules\": {\"clearance\": " << mm(rules.clearance) << ", \"min_clearance\": " << mm(rules.min_clearance)
       << ", \"min_text_height\": " << mm(rules.min_text_height) << ", \"min_text_thickness\": " << mm(rules.min_text_thickness)
       << ", \"min_track_width\": " << mm(rules.min_track_width) << ", \"min_via_diameter\": " << mm(rules.min_via_diameter)
       << ", \"min_drill\": " << mm(rules.min_drill) << ", \"min_annular\": " << mm(rules.min_annular)
       << ", \"hole_to_hole\": " << mm(rules.hole_to_hole) << ", \"hole_clearance\": " << mm(rules.hole_clearance)
       << ", \"edge_clearance\": " << mm(rules.edge_clearance) << "},\n";
    os << "  \"custom_rules\": " << custom_rules_json(rules) << ",\n";
    auto types = [&](bool selected) {
        std::string s;
        for (const char* t : r.checks.types(selected)) s += (s.empty() ? "" : ", ") + json_string(t);
        return "[" + s + "]";
    };
    os << "  \"checks\": {\"checked\": " << types(true) << ", \"not_checked\": " << types(false) << "},\n";
    os << "  \"counts\": " << counts_json(count_by_type(r)) << ",\n";
    if (r.max_per_type) os << "  \"max_per_type\": " << *r.max_per_type << ",\n  \"removed\": " << counts_json(r.removed) << ",\n";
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
                    os << (k ? ", " : "") << json_string(b.zones[c.zone_links[k]].uuid);
            }
            os << "]}";
        }
        os << "],\n";
    }
    os << "  \"violations\": [";
    for (std::size_t k = 0; k < r.violations.size(); ++k) {
        const Violation& v = r.violations[k];
        os << (k ? "," : "") << "\n    {\"type\": " << json_string(v.type) << ", \"severity\": " << json_string(v.severity)
           << ", \"actual\": " << value(v, v.actual) << ", \"gap\": " << value(v, v.gap)
           << ", \"required\": " << value(v, v.required) << ", \"layer\": " << json_string(layer_name(b, v.layer))
           << ", \"pos\": [" << mm(v.pos.x) << ", " << mm(v.pos.y) << "], \"rule\": " << json_string(rule_name(rules, v))
           << ", \"description\": " << json_string(describe(b, v));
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
               << ", \"layer\": " << json_string(i.layer) << ", \"uuid\": " << json_string(i.uuid) << ", \"line\": " << i.line << "}";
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

}  // namespace hd
