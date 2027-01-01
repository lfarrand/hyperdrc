// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/project.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <utility>

#include "hd/dru.hpp"
#include "text_vars.hpp"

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

std::string trimmed(const std::string& s) {
    constexpr const char* kSpace = " \t\r\n\v\f";
    const std::size_t from = s.find_first_not_of(kSpace);
    return from == std::string::npos ? std::string() : s.substr(from, s.find_last_not_of(kSpace) - from + 1);
}

// wxString::ToInt: all of the text is one whole decimal number in the range of an int.
bool is_int(const std::string& s) {
    if (s.empty()) return false;
    char* end = nullptr;
    errno = 0;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    return errno == 0 && *end == '\0' && v >= std::numeric_limits<int>::min() && v <= std::numeric_limits<int>::max();
}

// One condition of a component class assignment as a rule expression, as KiCad writes it
// (COMPONENT_CLASS_ASSIGNMENT_DATA::GetAssignmentInDRCLanguage). Empty: it has no effect. nullopt:
// not a condition type of KiCad 10.
std::optional<std::string> assignment_expression(const std::string& type, const std::string& primary, const std::string& secondary) {
    const std::string p = trimmed(primary);
    if (type == "REFERENCE") {
        if (p.empty()) return p;
        std::string s;
        for (std::size_t from = 0;;) {  // the names between the commas, with their spaces
            const std::size_t comma = p.find(',', from);
            s += (from ? " || A.Reference == '" : "A.Reference == '") + p.substr(from, comma == std::string::npos ? comma : comma - from) + "'";
            if (comma == std::string::npos) return "( " + s + " )";
            from = comma + 1;
        }
    }
    if (type == "SIDE") {
        if (primary == "Any") return std::string();
        return std::string(primary == "Front" ? "( A.Layer == 'F.Cu' )" : "( A.Layer == 'B.Cu' )");
    }
    if (type == "ROTATION") return is_int(p) ? "( A.Orientation == " + p + " deg )" : std::string();
    if (type == "FOOTPRINT") return p.empty() ? p : "( A.Library_Link == '" + p + "' )";
    if (type == "CUSTOM") return p.empty() ? p : "( " + p + " )";
    if (type == "SHEET_NAME") return p.empty() ? p : "( A.memberOfSheet('" + p + "') )";
    if (type == "FOOTPRINT_FIELD") {
        const std::string match = trimmed(secondary);
        return p.empty() || match.empty() ? std::string() : "( A.getField('" + p + "') == '" + match + "' )";
    }
    return std::nullopt;
}

// Text that KiCad's rule file reader or its text variables would change, or that KiCad cuts (NUL).
bool changes_in_rule_text(const std::string& s) {
    return s.find_first_of(std::string_view("\"\\\r\n\0", 5)) != std::string::npos || s.find("${") != std::string::npos;
}

// Reads one assignment into `out`, and returns why HyperDRC can't tell what KiCad makes of it
// (empty: it can).
std::string read_assignment(const Json& j, ClassAssignment& out) {
    const Json* name = j.get("component_class");
    const Json* op = j.get("conditions_operator");
    const Json* conditions = j.get("conditions");
    if (name) out.component_class = name->string;
    if (!name || !name->is_string() || !op || !op->is_string() || !conditions || !(conditions->is_object() || conditions->is_null()))
        return "is malformed";
    if (changes_in_rule_text(name->string)) return "has special characters";
    std::string text;
    for (const auto& [key, c] : conditions->object) {
        std::string value[2];
        if (!c.is_object() && !c.is_null()) return "is malformed";
        for (int i = 0; i < 2; ++i) {
            const Json* v = c.get(i ? "secondary" : "primary");
            if (!v) continue;
            if (!v->is_string()) return "is malformed";
            value[i] = v->string;
            if (changes_in_rule_text(v->string)) return "has special characters";
        }
        const std::string type = key.substr(0, key.find('-'));  // KiCad numbers the repeated types: SIDE, SIDE-1
        const auto e = assignment_expression(type, value[0], value[1]);
        if (!e) return "has the unknown condition type " + type;
        if (!e->empty()) text += (text.empty() ? "" : op->string == "ALL" ? " && " : " || ") + *e;
    }
    if (text.empty()) return {};
    Condition c = compile_condition(text, ConditionFor::Assignment);
    if (!c.error.empty()) return "has a condition that HyperDRC can't read (" + c.error + ")";
    if (!c.unsupported.empty()) return "uses " + c.unsupported.front() + ", which HyperDRC doesn't evaluate yet";
    out.condition = std::move(c);
    return {};
}

// The component class assignments (KiCad's COMPONENT_CLASS_SETTINGS); null when there are none.
std::shared_ptr<const ClassAssignments> read_class_assignments(const Json& project, std::vector<std::string>& notes) {
    const Json* settings = project.get("component_class_settings");
    if (!settings) return nullptr;
    auto out = std::make_shared<ClassAssignments>();
    if (const Json* sheets = settings->get("sheet_component_classes"))
        if (const Json* on = sheets->get("enabled"); on && (on->type != Json::Type::Bool || on->boolean))
            out->unknown = "the project gives a class to each sheet, which HyperDRC doesn't evaluate yet";
    if (const Json* list = settings->get("assignments"); list && list->is_array()) {
        for (const Json& j : list->array) {
            ClassAssignment a;
            const std::string why = read_assignment(j, a);
            if (!why.empty() && out->unknown.empty())
                out->unknown = "the project's assignment of component class '" + a.component_class + "' " + why;
            out->list.push_back(std::move(a));
        }
    }
    // KiCad compiles the assignments together, and an assignment without a class name fails.
    if (out->unknown.empty() && std::any_of(out->list.begin(), out->list.end(), [](const ClassAssignment& a) { return a.component_class.empty(); })) {
        notes.push_back("a component class assignment has no class name; KiCad then applies none of the project's assignments");
        out->list.clear();
    }
    if (out->unknown.empty() && out->list.empty()) return nullptr;
    return out;
}

const std::string* drawing_sheet(const Json& project) {
    const Json* pcb = project.get("pcbnew");
    const Json* sheet = pcb ? pcb->get("page_layout_descr_file") : nullptr;
    return sheet && sheet->is_string() ? &sheet->string : nullptr;
}

// KiCad's DEFAULT_UVIA_DIAMETER (netclass.cpp): the Default class of a project that doesn't
// define the class itself.
constexpr double kDefaultMicroviaDiameterNm = 300000;

}  // namespace

void apply_project(const Json& project, Rules& rules, std::vector<std::string>& notes) {
    if (const Json* vars = project.get("text_variables"); vars && vars->is_object())
        for (const auto& [name, value] : vars->object)
            if (value.is_string()) rules.text_variables[name] = value.string;
    if (const auto* sheet = drawing_sheet(project)) rules.custom_drawing_sheet = !sheet->empty();
    const Json* board = project.get("board");
    const Json* ds = board ? board->get("design_settings") : nullptr;
    if (const Json* r = ds ? ds->get("rules") : nullptr) {
        if (const Json* height = r->get("use_height_for_length_calcs"); height && height->type == Json::Type::Bool)
            rules.use_height_for_length_calcs = height->boolean;
        mm_member(*r, "min_clearance", rules.min_clearance);
        double connection = 0;
        if (mm_member(*r, "min_connection", connection) && connection <= 1e8) rules.min_connection = connection;
        mm_member(*r, "min_track_width", rules.min_track_width);
        double value = 0;
        if (const Json* silk = r->get("min_silk_clearance"); silk && silk->is_number() && silk->number >= -10 && silk->number <= 100)
            rules.silk_clearance = to_nm(silk->number);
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
        if (const Json* h = r->get("use_height_for_length_calcs"); h && h->type == Json::Type::Bool)
            rules.use_height_for_length_calcs = h->boolean;
        if (mm_member(*r, "solder_mask_to_copper_clearance", value) && value <= 25000000) rules.mask_to_copper = value;
        // KiCad keeps its default for a value outside 0.1 um to 1 mm.
        if (double err = 0; mm_member(*r, "max_error", err) && err >= 100 && err <= 1e6) rules.max_error = err;
        // KiCad: from 0 to 25 mm, and a value out of that range is not used.
        double groove = 0;
        if (mm_member(*r, "min_groove_width", groove) && groove <= 25e6) rules.min_groove_width = groove;
    }
    if (const Json* sv = ds ? ds->get("rule_severities") : nullptr; sv && sv->is_object()) {
        for (const auto& [type, v] : sv->object) {
            // KiCad 10.0.9 omits these from DRC_ITEM::GetItemsWithSeverities.
            if (type == "assertion_failure" || type == "via_diameter" || type == "padstack_invalid" ||
                type == "generic_error" || type == "generic_warning") continue;
            if (v.is_string() && (v.string == "error" || v.string == "warning" || v.string == "ignore"))
                rules.severities[type] = v.string;
        }
        // KiCad 6's name for hole_to_hole; the current name wins when both are present.
        if (const Json* legacy = sv->get("hole_near_hole"); legacy && legacy->is_string() && !sv->get("hole_to_hole") &&
                                                            (legacy->string == "error" || legacy->string == "warning" || legacy->string == "ignore"))
            rules.severities["hole_to_hole"] = legacy->string;
        // KiCad 5's two courtyard switches: KiCad puts them over the current names.
        for (const auto& [old, type] : {std::pair{"legacy_no_courtyard_defined", "missing_courtyard"}, std::pair{"legacy_courtyards_overlap", "courtyards_overlap"}})
            if (const Json* on = sv->get(old); on && on->type == Json::Type::Bool) rules.severities[type] = on->boolean ? "error" : "ignore";
    }
    if (const Json* ex = ds ? ds->get("drc_exclusions") : nullptr) {
        std::size_t skipped = 0;
        rules.exclusions = read_exclusions(*ex, &skipped);
        if (skipped)
            notes.push_back(std::to_string(skipped) + " DRC exclusion" + (skipped == 1 ? "" : "s") +
                            " in the project not used: incomplete, or for via_diameter, which KiCad does not keep");
    }

    rules.class_assignments = read_class_assignments(project, notes);

    rules.default_microvia_diameter = kDefaultMicroviaDiameterNm;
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
            double clr = 0, dpg = 0, uvia = 0;
            bool has_clr = mm_member(c, "clearance", clr);
            bool has_dpg = mm_member(c, "diff_pair_gap", dpg);
            // The microvia drill sets the hole size for a zero drill. The board sets the minimum.
            bool has_uvia = mm_member(c, "microvia_diameter", uvia);
            const Json* tuning = c.get("tuning_profile");
            const bool has_tuning = names && tuning && tuning->is_string() && !tuning->string.empty();
            if (name->string == "Default") {
                rules.default_priority = priority;
                if (has_clr) rules.clearance = clr;
                rules.default_has_diff_pair_gap = has_dpg;
                if (has_dpg) rules.default_diff_pair_gap = dpg;
                else rules.default_diff_pair_gap.reset();
                rules.default_tuning_profile = has_tuning;
                rules.default_microvia_diameter = has_uvia ? std::optional<double>(uvia) : std::nullopt;
            } else {
                NetClass nc;
                if (has_clr) nc.clearance = clr;
                if (has_dpg) nc.diff_pair_gap = dpg;
                if (has_uvia) nc.microvia_diameter = uvia;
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
    auto has_nonempty_value = [](const Json& v) {
        if (v.is_string()) return !v.string.empty();
        if (v.is_array()) return !v.array.empty();
        if (v.is_object()) return !v.object.empty();
        return false;
    };
    auto has_nonempty_entries = [&](const Json* node) {
        if (!node) return false;
        if (node->is_array()) return !node->array.empty();
        if (!node->is_object()) return false;
        // RC1 NET_SETTINGS tests the assigned value, even for an unnamed chain.
        for (const auto& entry : node->object)
            if (has_nonempty_value(entry.second)) return true;
        return false;
    };
    if (has_nonempty_entries(ns->get("net_chain_netclasses"))) {
        rules.incomplete = true;
        notes.push_back("net chain netclass assignments are not applied yet");
    }
    if (has_nonempty_entries(ns->get("net_chain_classes"))) {
        rules.incomplete = true;
        notes.push_back("net chain classes are not applied yet");
    }
}

void load_project(const std::filesystem::path& path, Rules& rules, std::vector<std::string>& notes) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + path.string());
    std::ostringstream ss;
    ss << f.rdbuf();
    try {
        const auto project = parse_json(ss.str());
        apply_project(project, rules, notes);
        rules.project_name = path.stem().string();
        if (const auto* sheet = drawing_sheet(project); sheet && !sheet->empty())
            rules.custom_drawing_sheet = custom_sheet_available(*sheet, std::filesystem::absolute(path).parent_path(), rules);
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
