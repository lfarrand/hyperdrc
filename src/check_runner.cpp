// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "check_runner.hpp"

#include <algorithm>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "hd/cli.hpp"
#include "hd/dru.hpp"
#include "hd/json.hpp"
#include "hd/project.hpp"

namespace hd {

namespace {

// Read the custom rules, note what can't be applied; true if some can't (or the file is
// rejected), so the board can't be called clean.
bool load_custom_rules(const std::string& name, std::string_view text, const Board& b, Rules& rules,
                       std::vector<std::string>& notes, bool creepage) {
    std::vector<std::vector<std::string>> names;
    for (std::size_t l = 0; l < b.copper_layers.size(); ++l) {
        names.push_back({b.copper_layers[l]});
        if (l < b.copper_user_names.size() && !b.copper_user_names[l].empty()) names.back().push_back(b.copper_user_names[l]);
    }
    auto file = std::make_shared<RuleFile>(parse_rule_file(text, names));
    if (!creepage)
        for (auto& r : file->rules)
            for (const auto& k : r.constraints)
                if (k.type == Constraint::Creepage) {
                    r.not_applied.push_back("creepage is not checked (--no-creepage)");
                    break;
                }
    bool incomplete = false;
    if (!file->errors.empty()) {
        notes.push_back("custom rules in " + name + " not applied: KiCad rejects the file (" + file->errors.front() +
                        (file->errors.size() > 1 ? ", and " + std::to_string(file->errors.size() - 1) + " more" : std::string()) + ")");
        incomplete = true;  // what KiCad would make of it is unknown: fail closed
    } else {
        std::size_t applied = 0, not_applied = 0, other = 0;
        for (const auto& r : file->rules) {
            if (r.applied()) ++applied;
            else if (r.checked()) ++not_applied;
            else ++other;
        }
        notes.push_back("custom rules in " + name + ": " + std::to_string(applied) + " applied, " + std::to_string(not_applied) +
                        " not applied, " + std::to_string(other) + " only with constraints HyperDRC doesn't check");
        for (const auto& r : file->rules) {
            if (!r.checked() || r.applied()) continue;
            incomplete = true;
            notes.push_back("custom rule '" + r.name + "' (line " + std::to_string(r.line) + ") not applied: " + r.not_applied.front());
        }
    }
    rules.custom = std::move(file);
    return incomplete;
}

}  // namespace

CheckOutput run_checked_board(Board& b, const CheckInput& in, BoardSession* session, Edits* edits, StageTimes* stages) {
    CheckOutput out;
    StageTimer read_rules(stages, Stage::ReadRules);
    std::vector<std::string> rule_notes;
    if (in.project_text && in.project_text->has_value()) {
        try {
            apply_project(parse_json(**in.project_text), out.rules, rule_notes);
        } catch (const JsonError& e) {
            throw JsonError((in.project_name.empty() ? std::string("project") : in.project_name) + ": " + e.what());
        }
        rule_notes.insert(rule_notes.begin(), "rules from " + (in.project_name.empty() ? std::string("memory") : in.project_name));
    } else if (!in.no_project) {
        rule_notes.push_back(in.project_name.empty() ? "no project file; using hyperdrc's default rules"
                                                     : "no project file " + in.project_name + "; using hyperdrc's default rules");
    }
    if (in.apply_overrides) in.apply_overrides(out.rules);
    if (in.custom_text && in.custom_text->has_value()) {
        const std::string name = in.custom_rules_name.empty() ? std::string("memory.kicad_dru") : in.custom_rules_name;
        out.incomplete = load_custom_rules(name, **in.custom_text, b, out.rules, rule_notes, !in.no_creepage);
        out.rules.custom_source = name;
    }
    read_rules.stop();

    if (b.incomplete_geometry || b.unread_rules) out.incomplete = true;
    b.notes.insert(b.notes.begin(), rule_notes.begin(), rule_notes.end());
    // A copper zone KiCad hasn't filled has no copper to check yet: not proven clean.
    for (const auto& z : b.zones)
        if (!z.rule_area && !z.filled && z.layers) out.incomplete = true;
    // Creepage runs over all the copper there is, and other copper bridges a path: with
    // copper that is not read (graphics and text on copper layers) it isn't fully checked.
    if (!in.no_creepage && b.unread_copper > 0 && out.rules.custom) {
        bool asked = false;
        for (const auto& rule : out.rules.custom->rules)
            for (const auto& k : rule.constraints)
                asked = asked || (rule.applied() && k.type == Constraint::Creepage && k.min.value_or(0.0) > 0);
        if (asked) {
            out.incomplete = true;
            b.notes.push_back("creepage not fully checked: " + std::to_string(b.unread_copper) +
                              " graphics or text item(s) on copper layers are not read, and a path can run through such copper");
        }
    }

    DrcOptions dopt;
    dopt.threads = in.threads;
    dopt.all_track_errors = in.all_track_errors;
    dopt.propagate_nets = !in.keep_nets;
    dopt.creepage = !in.no_creepage;
    dopt.creepage_kicad = in.creepage_kicad;
    out.drc = (session && edits) ? session->check(out.rules, dopt, std::move(*edits)) : run_drc(b, out.rules, dopt);

    if (out.drc.ambiguous_nets)
        b.notes.push_back(std::to_string(out.drc.ambiguous_nets) +
                          " group(s) of touching copper of different nets with no pad: KiCad gives each the net of an "
                          "item it picks by memory layout (it can differ between runs); HyperDRC uses the first in the file");
    if (out.drc.creepage_arcs_unchecked) {
        out.incomplete = true;
        b.notes.push_back("creepage not fully checked: " + std::to_string(out.drc.creepage_arcs_unchecked) +
                          " arc(s) within reach of a curved board edge or hole, which KiCad's model joins in a way "
                          "--creepage-kicad doesn't reproduce (a path round that edge from the arc isn't searched)");
    }
    if (out.drc.track_lengths_unchecked) {
        out.incomplete = true;
        b.notes.push_back("track_segment_length not fully checked: " + std::to_string(out.drc.track_lengths_unchecked) +
                          " length(s) outside the signed 32-bit range in KiCad");
    }
    if (out.drc.track_joints_unchecked) {
        out.incomplete = true;
        b.notes.push_back("track_angle not fully checked: " + std::to_string(out.drc.track_joints_unchecked) +
                          " track joint(s) at a wrong angle are so near the edge of a custom pad, or so far from the "
                          "origin, that HyperDRC can't tell if KiCad finds them in the pad (it reports none there)");
    }

    if (stages) stages->merge(out.drc.times);
    out.exit_code = !out.drc.violations.empty() ? kExitViolations : (out.incomplete ? kExitIncomplete : kExitClean);
    return out;
}

}  // namespace hd
