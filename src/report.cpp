// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/report.hpp"

#include "hd/dru.hpp"

#include <chrono>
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

std::string layer_name(const Board& b, int layer) {
    if (layer < 0 || static_cast<std::size_t>(layer) >= b.copper_layers.size()) return "";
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
        if (r.checked() && !r.applied()) return false;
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
        const char* status = !r.checked() ? "not checked" : (r.applied() && f.errors.empty()) ? "applied" : "not applied";
        o << (i ? ", " : "") << "{\"name\": " << json_string(r.name) << ", \"line\": " << r.line << ", \"status\": \"" << status
          << "\", \"why\": [";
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
    return m;
}

std::string describe(const Board& b, const Violation& v) {
    std::ostringstream s;
    s << v.type << (v.severity == "warning" ? " (warning)" : "") << ": ";
    if (v.type == vt::kNotAllowed) s << "barred by " << (v.rule_label.empty() ? std::string("a disallow rule") : v.rule_label);
    else s << mm(v.actual, 3) << " mm < " << mm(v.required, 3) << " mm";
    if (std::string l = layer_name(b, v.layer); !l.empty()) s << " on " << l;
    s << " at (" << mm(v.pos.x, 3) << ", " << mm(v.pos.y, 3) << ") mm:";
    for (std::size_t k = 0; k < v.items.size(); ++k) {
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
       << ", \"outline_items\": " << b.edge_items << ", \"shapes\": " << r.shapes << ", \"pairs_tested\": " << r.pairs_tested
       << ", \"footprints\": " << b.footprints.size() << ", \"pads\": " << b.pads.size()
       << ", \"zones\": " << b.zones.size() << ", \"zones_not_checked\": " << zones_not_checked(b)
       << ", \"creepage_pairs\": " << r.creepage_pairs << ", \"creepage_searches\": " << r.creepage_searches << "},\n";
    os << "  \"rules\": {\"clearance\": " << mm(rules.clearance) << ", \"min_clearance\": " << mm(rules.min_clearance)
       << ", \"min_track_width\": " << mm(rules.min_track_width) << ", \"min_via_diameter\": " << mm(rules.min_via_diameter)
       << ", \"min_drill\": " << mm(rules.min_drill) << ", \"min_annular\": " << mm(rules.min_annular)
       << ", \"hole_to_hole\": " << mm(rules.hole_to_hole) << ", \"hole_clearance\": " << mm(rules.hole_clearance)
       << ", \"edge_clearance\": " << mm(rules.edge_clearance) << "},\n";
    os << "  \"custom_rules\": " << custom_rules_json(rules) << ",\n";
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
           << ", \"actual\": " << mm(v.actual) << ", \"gap\": " << mm(v.gap)
           << ", \"required\": " << mm(v.required) << ", \"layer\": " << json_string(layer_name(b, v.layer))
           << ", \"pos\": [" << mm(v.pos.x) << ", " << mm(v.pos.y) << "], \"rule\": " << json_string(rule_name(rules, v))
           << ", \"description\": " << json_string(describe(b, v));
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

}  // namespace hd
