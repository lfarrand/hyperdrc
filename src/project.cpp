// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/project.hpp"

#include <fstream>
#include <limits>
#include <set>
#include <sstream>

namespace hd {

namespace {

// A non-negative mm value from a JSON number, in nm; false if absent or not usable.
bool mm_member(const Json& obj, const std::string& key, double& out) {
    const Json* v = obj.get(key);
    if (!v || !v->is_number() || v->number < 0 || v->number > 1e6) return false;
    out = to_nm(v->number);
    return true;
}

constexpr int kDefaultPriority = std::numeric_limits<int>::max();

}  // namespace

void apply_project(const Json& project, Rules& rules, std::vector<std::string>& notes) {
    const Json* board = project.get("board");
    const Json* ds = board ? board->get("design_settings") : nullptr;
    if (const Json* r = ds ? ds->get("rules") : nullptr) {
        mm_member(*r, "min_clearance", rules.min_clearance);
        mm_member(*r, "min_track_width", rules.min_track_width);
        mm_member(*r, "min_via_diameter", rules.min_via_diameter);
        mm_member(*r, "min_through_hole_diameter", rules.min_drill);
        mm_member(*r, "min_via_annular_width", rules.min_annular);
        mm_member(*r, "min_microvia_diameter", rules.min_microvia_diameter);
        mm_member(*r, "min_microvia_drill", rules.min_microvia_drill);
        mm_member(*r, "min_hole_to_hole", rules.hole_to_hole);
        mm_member(*r, "min_hole_clearance", rules.hole_clearance);
        mm_member(*r, "min_copper_edge_clearance", rules.edge_clearance);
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
    }

    const Json* ns = project.get("net_settings");
    if (!ns) return;
    // KiCad 10.0.9 (common/netclass.cpp:61, common/project/net_settings.cpp:135,449,975):
    // NETCLASS defaults to priority -1, explicit numeric priorities are kept as written
    // (including negative ones), and migrateSchema3to4() assigns 0-based list order to
    // non-Default classes only when net_settings.meta.version is in [0, 3].
    bool migrate_priorities = false;
    if (const Json* meta = ns->get("meta"); meta && meta->is_object())
        if (const Json* ver = meta->get("version"); ver && ver->is_number())
            migrate_priorities = ver->number >= 0 && ver->number < 4;
    std::set<std::string> defined;
    if (const Json* classes = ns->get("classes"); classes && classes->is_array()) {
        int index = 0;
        for (const Json& c : classes->array) {
            const Json* name = c.get("name");
            if (!name || !name->is_string() || name->string.empty()) continue;
            defined.insert(name->string);
            double clr = 0, dpg = 0;
            bool has_clr = mm_member(c, "clearance", clr);
            bool has_dpg = mm_member(c, "diff_pair_gap", dpg);
            const Json* tuning = c.get("tuning_profile");
            const bool has_tuning = tuning && tuning->is_string() && !tuning->string.empty();
            if (name->string == "Default") {
                if (has_clr) rules.clearance = clr;
                if (has_dpg) rules.default_diff_pair_gap = dpg;
                rules.default_tuning_profile = has_tuning;
            } else {
                NetClass nc;
                if (has_clr) nc.clearance = clr;
                if (has_dpg) nc.diff_pair_gap = dpg;
                for (std::size_t i = 0; i < std::size(kNetClassParameters); ++i)
                    if (const Json* v = c.get(kNetClassParameters[i]); v && v->is_number()) nc.parameters |= 1u << i;
                if (has_tuning) nc.parameters |= kTuningProfileBit;
                if (migrate_priorities) {
                    nc.priority = index;
                } else {
                    const Json* prio = c.get("priority");
                    if (prio && prio->is_number() && prio->number >= std::numeric_limits<int>::min() &&
                        prio->number <= kDefaultPriority)
                        nc.priority = static_cast<int>(prio->number);
                    else
                        nc.priority = -1;
                }
                rules.classes[name->string] = nc;
                ++index;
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
            std::vector<std::string> names;
            if (v.is_string()) names.push_back(v.string);
            if (v.is_array())
                for (const Json& s : v.array)
                    if (s.is_string()) names.push_back(s.string);
            for (const auto& n : names) {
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
