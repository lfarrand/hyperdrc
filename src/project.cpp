// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/project.hpp"

#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <utility>

namespace hd {

namespace {

// A non-negative mm value from a JSON number, in nm; false if absent or not usable.
bool mm_member(const Json& obj, const std::string& key, double& out) {
    const Json* v = obj.get(key);
    if (!v || !v->is_number() || v->number < 0 || v->number > 1e6) return false;
    out = to_nm(v->number);
    return true;
}

// PROJECT_FILE nests these settings directly under tuning_profiles.
// The numbers here are already in KiCad's internal units.
int profile_number(const Json& entry, const std::string& key) {
    const Json* v = entry.get(key);
    if (!v || !v->is_number() || !(v->number >= std::numeric_limits<int>::min() && v->number <= std::numeric_limits<int>::max()))
        throw JsonError("invalid tuning profile number: " + key);
    return static_cast<int>(v->number);
}

std::string profile_text(const Json& entry, const std::string& key) {
    const Json* v = entry.get(key);
    if (!v || !v->is_string()) throw JsonError("invalid tuning profile string: " + key);
    return v->string;
}

void read_profiles(const Json& project, Rules& rules) {
    const Json* settings = project.get("tuning_profiles");
    const Json* profiles = settings ? settings->get("tuning_profiles_impedance_geometric") : nullptr;
    if (!profiles || !profiles->is_array()) return;
    for (const auto& entry : profiles->array) {
        if (!entry.is_object() || !entry.get("profile_name")) continue;
        TuningProfile p;
        p.name = profile_text(entry, "profile_name");
        p.differential = profile_number(entry, "type") != 0;
        const auto* time = entry.get("enable_time_domain_tuning");
        if (!time || time->type != Json::Type::Bool) throw JsonError("invalid time domain setting for " + p.name);
        p.time_domain = time->boolean;
        p.via_delay = profile_number(entry, "via_prop_delay");
        const auto* layers = entry.get("layer_entries");
        if (!layers || !layers->is_array()) throw JsonError("invalid tuning layers for " + p.name);
        for (const auto& layer : layers->array) {
            if (!layer.is_object()) continue;
            p.layers.push_back({profile_text(layer, "signal_layer"), profile_number(layer, "width"),
                                profile_number(layer, "diff_pair_gap"), profile_number(layer, "delay")});
        }
        if (const auto* overrides = entry.get("via_overrides")) {
            if (!overrides->is_array()) throw JsonError("invalid via overrides for " + p.name);
            for (const auto& via : overrides->array) {
                if (!via.get("signal_layer_from")) continue;
                p.overrides[{profile_text(via, "signal_layer_from"), profile_text(via, "signal_layer_to"),
                             profile_text(via, "via_layer_from"), profile_text(via, "via_layer_to")}] = profile_number(via, "delay");
            }
        }
        // KiCad caches overrides by profile name across duplicate entries.
        for (auto it = rules.profiles.rbegin(); it != rules.profiles.rend(); ++it) {
            if (it->name != p.name) continue;
            p.overrides.insert(it->overrides.begin(), it->overrides.end());
            break;
        }
        rules.profiles.push_back(std::move(p));
    }
}

constexpr int kDefaultPriority = std::numeric_limits<int>::max();

}  // namespace

void apply_project(const Json& project, Rules& rules, std::vector<std::string>& notes) {
    const Json* board = project.get("board");
    const Json* ds = board ? board->get("design_settings") : nullptr;
    if (const Json* r = ds ? ds->get("rules") : nullptr) {
        if (const Json* height = r->get("use_height_for_length_calcs"); height && height->type == Json::Type::Bool)
            rules.use_height_for_length_calcs = height->boolean;
        mm_member(*r, "min_clearance", rules.min_clearance);
        mm_member(*r, "min_track_width", rules.min_track_width);
        double value = 0;
        if (mm_member(*r, "min_text_height", value) && value <= 100000000) rules.min_text_height = value;
        if (mm_member(*r, "min_text_thickness", value) && value <= 25000000) rules.min_text_thickness = value;
        mm_member(*r, "min_via_diameter", rules.min_via_diameter);
        mm_member(*r, "min_through_hole_diameter", rules.min_drill);
        mm_member(*r, "min_via_annular_width", rules.min_annular);
        mm_member(*r, "min_microvia_diameter", rules.min_microvia_diameter);
        mm_member(*r, "min_microvia_drill", rules.min_microvia_drill);
        mm_member(*r, "min_hole_to_hole", rules.hole_to_hole);
        mm_member(*r, "min_hole_clearance", rules.hole_clearance);
        mm_member(*r, "min_copper_edge_clearance", rules.edge_clearance);
        if (const Json* n = r->get("min_resolved_spokes"); n && n->is_number() && n->number >= 0 && n->number <= 99)
            rules.min_resolved_spokes = static_cast<int>(n->number);
        double err = 0;
        if (mm_member(*r, "max_error", err) && err >= 100 && err <= 1e6) rules.max_error = err;
    }
    if (const Json* sv = ds ? ds->get("rule_severities") : nullptr; sv && sv->is_object()) {
        for (const auto& [type, v] : sv->object)
            if (v.is_string() && (v.string == "error" || v.string == "warning" || v.string == "ignore"))
                rules.severities[type] = v.string;
        // KiCad 6's name for hole_to_hole; the current name wins when both are present.
        if (const Json* legacy = sv->get("hole_near_hole"); legacy && legacy->is_string() && !sv->get("hole_to_hole") &&
                                                            (legacy->string == "error" || legacy->string == "warning" || legacy->string == "ignore"))
            rules.severities["hole_to_hole"] = legacy->string;
        // KiCad 5's two courtyard switches: KiCad puts them over the current names.
        for (const auto& [old, type] : {std::pair{"legacy_no_courtyard_defined", "missing_courtyard"}, std::pair{"legacy_courtyards_overlap", "courtyards_overlap"}})
            if (const Json* on = sv->get(old); on && on->type == Json::Type::Bool) rules.severities[type] = on->boolean ? "error" : "ignore";
    }

    read_profiles(project, rules);
    const Json* ns = project.get("net_settings");
    if (!ns) return;
    // KiCad 10.0.9 (common/netclass.cpp:61, common/project/net_settings.cpp:135,449,975):
    // NETCLASS defaults to priority -1, explicit numeric priorities are kept as written
    // (including negative ones), migrateSchema3to4() assigns 0-based list order to
    // non-Default classes only when net_settings.meta.version is in [0, 3], and
    // migrateSchema4to5() clears profile names in schemas 0..4.
    const auto* meta = ns->get("meta");
    const auto* version = (meta && meta->is_object()) ? meta->get("version") : nullptr;
    const bool has_version = version && version->is_number();
    const bool names = !has_version || version->number < 0 || version->number >= 5;
    const bool migrate_priority = has_version && version->number >= 0 && version->number < 4;
    std::set<std::string> defined;
    if (const Json* classes = ns->get("classes"); classes && classes->is_array()) {
        int next_priority = 0;
        for (const Json& c : classes->array) {
            const Json* name = c.get("name");
            if (!name || !name->is_string() || name->string.empty()) continue;
            defined.insert(name->string);
            if (const auto* profile = c.get("tuning_profile"); names && profile && profile->is_string() && !profile->string.empty())
                rules.tuning_by_class[name->string] = profile->string;
            int priority = name->string == "Default" ? kDefaultPriority : -1;
            if (migrate_priority) {
                priority = name->string == "Default" ? kDefaultPriority : next_priority++;
            } else if (const Json* prio = c.get("priority"); prio && prio->is_number() &&
                       prio->number >= std::numeric_limits<int>::min() && prio->number <= kDefaultPriority) {
                priority = static_cast<int>(prio->number);
            }
            // KiCad replaces its built-in Default class when the file supplies one.
            // An omitted field inherits. An explicit zero must not inherit.
            ViaDrills drills;
            auto read_drill = [&](const char* field) -> std::optional<double> {
                const Json* v = c.get(field);
                if (!v || !v->is_number()) return {};
                double nm = 0;
                if (!mm_member(c, field, nm) || nm > std::numeric_limits<int>::max()) return -1;
                return nm;
            };
            drills.via = read_drill("via_drill");
            drills.micro = read_drill("microvia_drill");
            drills.priority = priority;
            rules.via_drills[name->string] = drills;
            double clr = 0, dpg = 0;
            bool has_clr = mm_member(c, "clearance", clr);
            bool has_dpg = mm_member(c, "diff_pair_gap", dpg);
            const Json* tuning = c.get("tuning_profile");
            const bool has_tuning = names && tuning && tuning->is_string() && !tuning->string.empty();
            if (name->string == "Default") {
                rules.default_priority = priority;
                if (has_clr) rules.clearance = clr;
                rules.default_has_diff_pair_gap = has_dpg;
                if (has_dpg) rules.default_diff_pair_gap = dpg;
                else rules.default_diff_pair_gap.reset();
                rules.default_tuning_profile = has_tuning;
            } else {
                NetClass nc;
                if (has_clr) nc.clearance = clr;
                if (has_dpg) nc.diff_pair_gap = dpg;
                for (std::size_t i = 0; i < std::size(kNetClassParameters); ++i)
                    if (const Json* v = c.get(kNetClassParameters[i]); v && v->is_number()) nc.parameters |= 1u << i;
                if (has_tuning) nc.parameters |= kTuningProfileBit;
                nc.priority = priority;
                rules.classes[name->string] = nc;
            }
            // KiCad 6/7 keep each class's members in the class itself.
            if (const Json* nets = c.get("nets"); nets && nets->is_array())
                for (const Json& n : nets->array)
                    if (n.is_string()) rules.assignments[n.string].push_back(name->string);
        }
    }
    auto check_defined = [&](const std::string& cls) {
        if (!defined.count(cls)) notes.push_back("net class " + cls + " is assigned but not defined in the project; it uses Default");
    };
    // KiCad 8: net -> class name. KiCad 9: net -> list of class names.
    if (const Json* a = ns->get("netclass_assignments"); a && a->is_object()) {
        std::set<std::string> undefined;
        for (const auto& [net, v] : a->object) {
            std::vector<std::string> assigned;
            if (v.is_string()) assigned.push_back(v.string);
            if (v.is_array())
                for (const Json& s : v.array)
                    if (s.is_string()) assigned.push_back(s.string);
            for (const auto& n : assigned) {
                if (!defined.count(n)) undefined.insert(n);
                rules.assignments[net].push_back(n);
            }
        }
        for (const auto& u : undefined) check_defined(u);
    }
    if (const Json* p = ns->get("netclass_patterns"); p && p->is_array()) {
        std::set<std::string> undefined;
        for (const Json& e : p->array) {
            const Json* cls = e.get("netclass");
            const Json* pat = e.get("pattern");
            if (!cls || !pat || !cls->is_string() || !pat->is_string() || pat->string.empty()) continue;
            if (!defined.count(cls->string)) undefined.insert(cls->string);
            rules.add_pattern(pat->string, cls->string);
        }
        for (const auto& u : undefined) check_defined(u);
    }
}

void load_project(const std::filesystem::path& path, Rules& rules, std::vector<std::string>& notes) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + path.string());
    std::ostringstream ss;
    ss << f.rdbuf();
    try {
        apply_project(parse_json(ss.str()), rules, notes);
    } catch (const JsonError& e) {
        throw JsonError(path.string() + ": " + e.what());
    }
}

std::filesystem::path project_for(const std::filesystem::path& board) {
    std::filesystem::path p = board;
    p.replace_extension(".kicad_pro");
    return p;
}

}  // namespace hd
