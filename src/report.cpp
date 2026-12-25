// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/report.hpp"

#include "hd/dru.hpp"

#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <sstream>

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

// A violation's actual, gap and required: mm, or degrees for an angle.
bool in_degrees(const Violation& v) { return v.type == vt::kTrackAngle; }
std::string value(const Violation& v, double x, int decimals = 6) {
    if (!in_degrees(v)) return mm(x, decimals);
    return decimals == 6 ? degrees(x) : mm(x * 1e6, decimals);
}

std::string layer_name(const Board& b, int layer) { return std::string(b.layer_name(layer)); }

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
            for (int l : z.tech_layers) layers += (layers.empty() ? "" : ",") + b.tech_layers[static_cast<std::size_t>(l)].first;
            if (layers.empty())  // only on disabled layers
                for (std::uint64_t m = z.layers; m; m &= m - 1) layers += (layers.empty() ? "" : ",") + layer_name(b, std::countr_zero(m));
            i = {"zone", net(z.net), z.uuid, layers, z.line, z.teardrop ? "teardrop" : (z.name.empty() ? "zone" : "zone " + z.name)};
            break;
        }
        case ItemKind::Footprint: {
            const Footprint& f = b.footprints[static_cast<std::size_t>(r.index)];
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
        case ItemKind::Graphic: {
            const NetTieCopper& g = b.net_tie_copper[static_cast<std::size_t>(r.index)];
            std::string layers;
            for (std::size_t l = 0; l < b.copper_layers.size(); ++l)
                if (l < 64 && (g.layers >> l & 1u)) layers += (layers.empty() ? "" : ",") + b.copper_layers[l];
            i = {"graphic", net(g.net), g.uuid, layers, g.line, g.kind};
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

bool custom_rules_complete(const Rules& rules, const DrcResult* result) {
    if (!rules.custom) return true;
    if (result && !result->partial_rules.empty()) return false;
    if (!rules.custom->errors.empty()) return false;
    for (const auto& r : rules.custom->rules)
        if (r.checked() && !r.applied()) return false;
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
        const char* status = !r.checked() ? "not checked" : (r.applied() && f.errors.empty()) ? "applied" : "not applied";
        std::vector<std::string> why = r.not_applied;
        if (result)
            for (const auto& [rule, reason] : result->partial_rules)
                if (static_cast<std::size_t>(rule) == i) {
                    status = "partly applied";
                    why.push_back(reason);
                }
        o << (i ? ", " : "") << "{\"name\": " << json_string(r.name) << ", \"line\": " << r.line << ", \"status\": \"" << status
          << "\", \"why\": [";
        for (std::size_t k = 0; k < why.size(); ++k) o << (k ? ", " : "") << json_string(why[k]);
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
    return m;
}

std::string describe(const Board& b, const Violation& v) {
    std::ostringstream s;
    s << v.type << (v.severity == "warning" ? " (warning)" : "") << ": ";
    if (v.type == vt::kFootprint) {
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
    } else if (v.type == vt::kNotAllowed) {
        s << "barred by " << (v.rule_label.empty() ? std::string("a disallow rule") : v.rule_label);
    } else if (v.type == vt::kAssertion) {
        s << v.rule_label;
    } else if (v.type == vt::kDisabledLayer) {
        s << "the board does not use this copper layer";
    } else if (!v.detail.empty()) {
        s << v.detail;
    } else {
        const char* unit = in_degrees(v) ? " deg" : " mm";
        s << value(v, v.actual, 3) << unit << (v.actual > v.required ? " > " : " < ") << value(v, v.required, 3) << unit;
    }
    if (std::string l = layer_name(b, v.layer); !l.empty()) s << (v.type == vt::kDisabledLayer ? ": " : " on ") << l;
    s << " at (" << mm(v.pos.x, 3) << ", " << mm(v.pos.y, 3) << ") mm:";
    for (std::size_t k = 0; k < v.items.size(); ++k) {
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

void write_json(std::ostream& os, const Board& b, const Rules& rules, const DrcResult& r, const std::string& source,
                ReportTiming* timing, bool emit_timing, std::optional<bool> complete) {
    if (timing) {
        // Format the report without the timing first, timing it; then write it with the timing.
        const auto t0 = std::chrono::steady_clock::now();
        std::ostringstream body;
        write_json(body, b, rules, r, source, nullptr, false, complete);
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        timing->stages[Stage::Write] += secs;
        timing->total += secs;
        std::string text = body.str();
        // The timing object goes right after "threads", with the other fields about the run.
        const std::string key = "\n  \"stats\": ";
        const std::size_t at = text.find(key);  // always there: strings escape newlines
        if (emit_timing && at != std::string::npos) text.insert(at + 1, "  \"timing\": " + timing_json(*timing) + ",\n");
        os << text;
        return;
    }
    os << "{\n";
    os << "  \"hyperdrc_version\": " << json_string(kVersion) << ",\n";
    os << "  \"source\": " << json_string(source) << ",\n";
    os << "  \"file_version\": " << json_string(b.version) << ",\n";
    os << "  \"units\": \"mm\",\n";
    if (complete.has_value()) os << "  \"complete\": " << (*complete ? "true" : "false") << ",\n";
    os << "  \"seconds\": " << r.seconds << ",\n";
    os << "  \"threads\": " << r.threads_used << ",\n";
    os << "  \"stats\": {\"track_items\": " << b.tracks.size() << ", \"vias\": " << b.vias.size()
       << ", \"track_joints_unchecked\": " << r.track_joints_unchecked
       << ", \"track_lengths_unchecked\": " << r.track_lengths_unchecked
       << ", \"outline_items\": " << b.edge_items << ", \"shapes\": " << r.shapes << ", \"pairs_tested\": " << r.pairs_tested
       << ", \"footprints\": " << b.footprints.size() << ", \"pads\": " << b.pads.size()
       << ", \"zones\": " << b.zones.size() << ", \"zones_not_checked\": " << zones_not_checked(b)
       << ", \"parity_unchecked\": " << r.parity_unchecked
       << ", \"pads_not_checked\": " << r.pads_unchecked << ", \"net_ties_not_checked\": " << r.net_ties_unchecked
       << ", \"creepage_pairs\": " << r.creepage_pairs << ", \"creepage_searches\": " << r.creepage_searches << "},\n";
    os << "  \"rules\": {\"clearance\": " << mm(rules.clearance) << ", \"min_clearance\": " << mm(rules.min_clearance)
       << ", \"min_track_width\": " << mm(rules.min_track_width) << ", \"min_via_diameter\": " << mm(rules.min_via_diameter)
       << ", \"min_drill\": " << mm(rules.min_drill) << ", \"min_annular\": " << mm(rules.min_annular)
       << ", \"hole_to_hole\": " << mm(rules.hole_to_hole) << ", \"hole_clearance\": " << mm(rules.hole_clearance)
       << ", \"edge_clearance\": " << mm(rules.edge_clearance) << "},\n";
    os << "  \"custom_rules\": " << custom_rules_json(rules, &r) << ",\n";
    os << "  \"counts\": {";
    bool first = true;
    for (const auto& [type, n] : count_by_type(r)) {
        os << (first ? "" : ", ") << json_string(type) << ": " << n;
        first = false;
    }
    os << "},\n";
    os << "  \"notes\": [";
    for (std::size_t i = 0; i < b.notes.size(); ++i) os << (i ? ", " : "") << json_string(b.notes[i]);
    os << "],\n";
    os << "  \"violations\": [";
    for (std::size_t k = 0; k < r.violations.size(); ++k) {
        const Violation& v = r.violations[k];
        os << (k ? "," : "") << "\n    {\"type\": " << json_string(v.type) << ", \"severity\": " << json_string(v.severity)
           << ", \"actual\": " << value(v, v.actual) << ", \"gap\": " << value(v, v.gap)
           << ", \"required\": " << value(v, v.required) << ", \"layer\": " << json_string(layer_name(b, v.layer))
           << ", \"pos\": [" << mm(v.pos.x) << ", " << mm(v.pos.y) << "], \"rule\": " << json_string(rule_name(rules, v))
           << ", \"description\": " << json_string(describe(b, v));
        if (!v.message.empty()) os << ", \"message\": " << json_string(v.message);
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

}  // namespace hd
