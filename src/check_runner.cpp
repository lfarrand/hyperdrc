// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "check_runner.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "hd/cli.hpp"
#include "hd/dru.hpp"
#include "hd/json.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"
#include "netclass_bus.hpp"

namespace hd {

namespace {

bool load_custom_rules(const std::string& label, const std::string& text, const Board& b, Rules& rules,
                       std::vector<std::string>& notes, bool creepage) {
    auto file = std::make_shared<RuleFile>(parse_board_rules(text, b, rules.class_assignments.get()));
    if (!creepage)
        for (auto& r : file->rules)
            for (const auto& k : r.constraints)
                if (k.type == Constraint::Creepage) {
                    r.not_applied.push_back("creepage is not checked (--no-creepage)");
                    break;
                }
    if (b.unread_connections)
        for (auto& r : file->rules)
            if ((r.condition && !r.condition->path_calls.empty()) ||
                std::any_of(r.constraints.begin(), r.constraints.end(), [](const RuleConstraint& k) {
                    return k.test && !k.test->path_calls.empty();
                }))
                r.not_applied.push_back("fromTo() needs board graphics on copper layers that were not read");
    bool incomplete = false;
    if (!file->errors.empty()) {
        notes.push_back("custom rules in " + label + " not applied: KiCad rejects the file (" + file->errors.front() +
                        (file->errors.size() > 1 ? ", and " + std::to_string(file->errors.size() - 1) + " more" : std::string()) + ")");
        incomplete = true;  // what KiCad would make of it is unknown: fail closed
    } else {
        std::uint16_t bad_silk_targets = b.unsupported_target_zones;
        for (const Text& t : b.texts) {
            if ((t.hidden && t.kind != Text::Box) || t.layer < kTechLayer) continue;
            const auto idx = static_cast<std::size_t>(t.layer - kTechLayer);
            if (idx >= b.tech_layers.size()) continue;
            const std::uint16_t bit = surface_layer_bit(b.tech_layers[idx].first);
            if (!(bit & (surface_bit::kExtraTargets | surface_bit::kMargin | surface_bit::kEdgeCuts))) continue;
            if (t.unsupported_silk_target || t.kind == Text::Dimension || t.kind == Text::Leader || t.kind == Text::Cell)
                bad_silk_targets |= bit;
        }
        std::size_t applied = 0, not_applied = 0, other = 0;
        for (const auto& r : file->rules) {
            if (r.applied()) {
                ++applied;
                // Fail closed if a silk_clearance rule targets a non-copper layer
                // that holds unsupported text or a non-rule-area zone.
                if (bad_silk_targets) {
                    for (const auto& k : r.constraints) {
                        if (k.type != Constraint::SilkClearance) continue;
                        for (const auto& [layer, alias] : b.tech_layers) {
                            if (!(surface_layer_bit(layer) & bad_silk_targets)) continue;
                            if (!r.layers.any && !kicad_matches(r.layers.source, layer) &&
                                (alias.empty() || !kicad_matches(r.layers.source, alias))) continue;
                            notes.push_back("custom rule '" + r.name + "': silk overlap with unsupported items on " + layer +
                                            " not fully checked");
                            incomplete = true;
                            break;
                        }
                    }
                }
            }
            else if (r.incomplete()) ++not_applied;
            else ++other;
        }
        notes.push_back("custom rules in " + label + ": " + std::to_string(applied) + " applied, " +
                        std::to_string(not_applied) + " not applied, " + std::to_string(other) +
                        " only with constraints HyperDRC doesn't check");
        for (const auto& r : file->rules) {
            if (!r.incomplete()) continue;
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
    if (!in.no_project) {
        out.rules = Rules::kicad_defaults();
        if (in.project_text && in.project_text->has_value()) {
            try {
                apply_project(parse_json(**in.project_text), out.rules, rule_notes);
            } catch (const JsonError& e) {
                throw JsonError((in.project_name.empty() ? std::string("project") : in.project_name) + ": " + e.what());
            }
            rule_notes.insert(rule_notes.begin(), "rules from " + (in.project_name.empty() ? std::string("memory") : in.project_name));
        } else {
            // With no project, KiCad's Default net class supplies DEFAULT_UVIA_DIAMETER
            // after the board minimum (DRC_ENGINE::loadImplicitRules, 10.0.9).
            out.rules.min_microvia_diameter = 300000;
            rule_notes.push_back(in.project_name.empty()
                                     ? "no project file; using KiCad's default rules"
                                     : "no project file " + in.project_name + "; using KiCad's default rules");
        }
    }
    if (in.apply_overrides) in.apply_overrides(out.rules);
    set_max_error(b, out.rules.max_error);
    out.incomplete = in.selected && !in.checks.types(false).empty();
    if (in.custom_text && in.custom_text->has_value()) {
        const std::string name = in.custom_rules_name.empty() ? std::string("memory.kicad_dru") : in.custom_rules_name;
        if (load_custom_rules(name, **in.custom_text, b, out.rules, rule_notes, !in.no_creepage)) out.incomplete = true;
        out.rules.custom_source = name;
    }
    read_rules.stop();

    if (b.incomplete_geometry || b.unread_rules) out.incomplete = true;
    bool regex_limit = false;
    bool regex_syntax = false;
    bool unsupported_bus = out.rules.bus_patterns_unchecked;
    for (const auto& net : b.nets) {
        if (regex_limit && regex_syntax && unsupported_bus) break;
        if (!regex_limit && out.rules.regex_unchecked(net)) regex_limit = true;
        if (!regex_syntax && out.rules.regex_syntax_unchecked(net)) regex_syntax = true;
        const auto issues = netclass_bus::check(out.rules, net);
        if (issues.unsupported) unsupported_bus = true;
        if (issues.regex_limit) regex_limit = true;
        if (issues.regex_syntax) regex_syntax = true;
    }
    if (regex_limit) {
        out.incomplete = true;
        b.notes.push_back("net class assignments not fully checked: regex or net name exceeds 256 characters");
    }
    if (regex_syntax) {
        out.incomplete = true;
        b.notes.push_back("net class assignments not fully checked: unsupported regex syntax");
    }
    if (unsupported_bus) {
        out.incomplete = true;
        b.notes.push_back("net class assignments not fully checked: unsupported bus expansion");
    }
    if (!in.netlist_note.empty()) rule_notes.push_back(in.netlist_note);
    if (b.unread_connections && out.rules.severity(vt::kUnconnected) != "ignore") {
        out.incomplete = true;
        b.notes.push_back("unconnected_items not fully checked: board graphics on copper layers can connect items");
    }
    b.notes.insert(b.notes.begin(), rule_notes.begin(), rule_notes.end());
    // A copper zone KiCad hasn't filled has no copper to check yet: not proven clean.
    for (const auto& z : b.zones)
        if (!z.rule_area && !z.filled && z.layers) out.incomplete = true;
    if (b.items_not_checked) out.incomplete = true;
    // Creepage runs over all the copper there is, and other copper bridges a path: with
    // copper that it leaves out (graphics and text on copper layers) it isn't fully checked.
    const std::size_t left_out = b.unread_copper + b.copper_texts + static_cast<std::size_t>(
        std::count_if(b.graphics.begin(), b.graphics.end(), [](const CopperGraphic& g) { return g.layer >= 0; }));
    if (in.checks.has(vt::kCreepage) && !in.no_creepage && out.rules.custom) {
        bool asked = false;
        for (const auto& rule : out.rules.custom->rules)
            for (const auto& k : rule.constraints)
                asked = asked || (rule.applied() && k.type == Constraint::Creepage && k.min.value_or(0.0) > 0);
        if (asked && out.rules.min_groove_width > 0 && in.creepage_kicad && !in.creepage_kicad_groove)
            b.notes.push_back("the project's minimum groove width is not used: KiCad uses it only with its advanced option "
                              "EnableCreepageSlot (--creepage-kicad-groove)");
        if (asked && left_out > 0) {
            out.incomplete = true;
            b.notes.push_back("creepage not fully checked: " + std::to_string(left_out) +
                              " graphics or text item(s) on copper layers are not in the creepage search, and a path can run through such copper");
        }
    }

    DrcOptions dopt;
    dopt.threads = in.threads;
    dopt.all_track_errors = in.all_track_errors;
    dopt.propagate_nets = !in.keep_nets;
    dopt.creepage = !in.no_creepage;
    dopt.creepage_kicad = in.creepage_kicad;
    dopt.creepage_kicad_groove = in.creepage_kicad_groove;
    if (!in.baseline && out.rules.exclusions.empty()) dopt.max_per_type = in.max_per_type;
    dopt.checks = in.checks;
    if (!in.baseline) dopt.severities = in.severities;
    if (in.netlist) dopt.netlist = in.netlist;

    out.drc = session ? session->check(out.rules, dopt, edits ? std::move(*edits) : Edits{}) : run_drc(b, out.rules, dopt);
    DrcResult& r = out.drc;

    if (r.ambiguous_paths) {
        out.incomplete = true;
        b.notes.push_back("fromTo() selected different items in another search order. "
                          "KiCad can select a different path. HyperDRC used graph order.");
    }
    if (r.parity_unchecked) {
        out.incomplete = true;
        b.notes.push_back("schematic parity not fully checked: the pads of " + std::to_string(r.parity_unchecked) +
                          " scaled footprint(s) are not read, so their nets are not compared");
    }
    if (r.ambiguous_nets)
        b.notes.push_back(std::to_string(r.ambiguous_nets) +
                          " group(s) of touching copper of different nets with no pad: KiCad gives each the net of an "
                          "item it picks by memory layout (it can differ between runs); HyperDRC uses the first in the file");
    if (r.mask_faces_unchecked) {
        out.incomplete = true;
        if (r.mask_faces_sampled)
            b.notes.push_back("silk_over_copper not fully checked: the healed mask uses sampled arcs or uncertain custom pads on " +
                              std::to_string(r.mask_faces_sampled) + " face(s)");
        if (const auto outside = r.mask_faces_unchecked - r.mask_faces_sampled)
            b.notes.push_back("silk_over_copper not fully checked: the healed mask is outside KiCad's coordinate range on " +
                              std::to_string(outside) + " face(s)");
    }
    if (r.text_thickness_unchecked) {
        out.incomplete = true;
        b.notes.push_back("text_thickness not fully checked for " + std::to_string(r.text_thickness_unchecked) +
                          " text items with outline fonts");
    }
    if (r.net_ties_unchecked) {
        out.incomplete = true;
        b.notes.push_back("net-tie pad groups not fully checked: " + std::to_string(r.net_ties_unchecked) +
                          " net-tie footprint(s) with a complex copper outline or an unsupported zone fill");
    }
    if (r.creepage_arcs_unchecked) {
        out.incomplete = true;
        b.notes.push_back("creepage not fully checked: " + std::to_string(r.creepage_arcs_unchecked) +
                          " arc(s) within reach of a curved board edge or hole, which KiCad's model joins in a way "
                          "--creepage-kicad doesn't reproduce (a path round that edge from the arc isn't searched)");
    }
    if (r.ambiguous_zone_queries) {
        out.incomplete = true;
        b.notes.push_back("Zone rules not fully checked. KiCad can reuse different intersectsArea() and "
                          "intersectsKeepout() answers depending on which track runs first. "
                          "HyperDRC reports the findings in board order.");
    }
    if (r.thermals_unchecked) {
        out.incomplete = true;
        b.notes.push_back("starved_thermal not fully checked: unsupported custom pad, outline, gap or coordinate range");
    }
    if (b.unread_connections && !b.zones.empty() &&
        (out.rules.severity(vt::kIsolated) != "ignore" || out.rules.severity(vt::kStarved) != "ignore")) {
        out.incomplete = true;
        b.notes.push_back("zone connections not fully checked: copper graphics can connect fills or add spokes");
    }
    if (r.net_lengths_unchecked) {
        out.incomplete = true;
        b.notes.push_back("length_out_of_range not fully checked: cannot measure " +
                          std::to_string(r.net_lengths_unchecked) + " net length(s) with this geometry (also applies to skew_out_of_range)");
    }
    if (b.unread_copper > 0 &&
        std::any_of(r.violations.begin(), r.violations.end(), [](const Violation& v) { return v.type == vt::kDiffPairGap; })) {
        out.incomplete = true;
        b.notes.push_back("diff_pair_gap not fully checked: graphics or text on copper layers can block a gap");
    }
    if (r.pair_gaps_unchecked) {
        out.incomplete = true;
        b.notes.push_back("diff_pair_gap not fully checked: coordinate outside the integer range or a custom pad boundary");
    }
    if (r.pair_lengths_unchecked) {
        out.incomplete = true;
        b.notes.push_back("diff_pair_uncoupled not fully checked: integer range, uncertain gap or unread copper");
    }
    if (r.via_drills_unchecked) {
        out.incomplete = true;
        b.notes.push_back("via drill from the net class not checked for " +
                          std::to_string(r.via_drills_unchecked) + " via(s)");
    }
    if (r.annular_widths_unchecked) {
        out.incomplete = true;
        b.notes.push_back("annular_width not fully checked: " + std::to_string(r.annular_widths_unchecked) +
                          " pad layer(s) outside the supported shapes or coordinate range");
    }
    if (r.creepage_outlines_unchecked) {
        out.incomplete = true;
        b.notes.push_back("creepage not fully checked: " + std::to_string(r.creepage_outlines_unchecked) +
                          " board outline or cutout overlap(s) cannot be modelled fully");
    }
    if (!r.creepage_groove_unchecked.empty()) {
        out.incomplete = true;
        b.notes.push_back("creepage not fully checked: " + r.creepage_groove_unchecked);
    }
    if (r.creepage_groove_unsettled) {
        out.incomplete = true;
        b.notes.push_back("creepage not fully checked: for " + std::to_string(r.creepage_groove_unsettled) +
                          " pair(s) of nets KiCad's Linux and macOS programs get different distances with this minimum groove "
                          "width (its square does not fit in KiCad's number); HyperDRC uses the shorter distance");
    }
    if (r.track_lengths_unchecked) {
        out.incomplete = true;
        b.notes.push_back("track_segment_length not fully checked: " + std::to_string(r.track_lengths_unchecked) +
                          " length(s) outside the signed 32-bit range in KiCad");
    }
    if (r.connection_width_unchecked) {
        out.incomplete = true;
        b.notes.push_back("connection_width not fully checked: unsupported copper geometry or ambiguous rule at a neck");
    }
    if (r.zone_pairs_unchecked) {
        out.incomplete = true;
        b.notes.push_back("zones_intersect not fully checked: " + std::to_string(r.zone_pairs_unchecked) +
                          " zone pair(s) with an outline detail (an edge, a tip, a neck or a gap) of 50 nm or less, or with an outline "
                          "that crosses itself and is within 1 nm of a different answer");
    }
    if (r.sliver_layers_unchecked) {
        out.incomplete = true;
        b.notes.push_back("copper_sliver not fully checked: missing copper geometry on " +
                          std::to_string(r.sliver_layers_unchecked) + " layer(s)");
    }
    if (r.track_joints_unchecked) {
        out.incomplete = true;
        b.notes.push_back("track_angle not fully checked: " + std::to_string(r.track_joints_unchecked) +
                          " track joint(s) at a wrong angle are so near the edge of a custom pad, or so far from the "
                          "origin, that HyperDRC can't tell if KiCad finds them in the pad (it reports none there)");
    }
    for (const auto& [i, why] : r.partial_rules) {
        out.incomplete = true;
        const DruRule& rule = out.rules.custom->rules[static_cast<std::size_t>(i)];
        b.notes.push_back("custom rule '" + rule.name + "' (line " + std::to_string(rule.line) + ") not fully checked: " + why);
    }
    for (const auto& why : r.outline_not_checked) {
        out.incomplete = true;
        b.notes.push_back("board outline not fully checked: " + why);
    }
    if (r.pads_unchecked) {
        out.incomplete = true;
        b.notes.push_back("padstacks not fully checked: " + std::to_string(r.pads_unchecked) +
                          " pad(s) with a shape that is too large, too complex or read approximately, or with a hole "
                          "that leaves copper less than 1 nm wide");
    }
    if (b.unread_connections &&
        ((!b.tracks.empty() && out.rules.severity(vt::kTrackDangling) != "ignore") ||
         (!b.vias.empty() && out.rules.severity(vt::kViaDangling) != "ignore"))) {
        out.incomplete = true;
        b.notes.push_back("dangling items not fully checked: a board graphic on a copper layer can connect a track or via");
    }
    if (r.courtyards_unchecked) {
        out.incomplete = true;
        b.notes.push_back("courtyards not fully checked: " + std::to_string(r.courtyards_unchecked) +
                          " footprint(s) with a courtyard HyperDRC can't make as KiCad does (a curve, a rounded rectangle, "
                          "an arc in the pre-KiCad-6 format, a scaled footprint, or nested outlines that cross), or an overlap that "
                          "depends on corners 50 nm or less apart");
    }
    if (r.bores_unreported) {
        out.incomplete = true;
        b.notes.push_back(std::to_string(r.bores_unreported) +
                          " pair(s) closer than the rules allow at a backdrilled or post-machined via or pad, which KiCad "
                          "doesn't report: the rest of a pad outside a narrower bore, or a bore much wider than its pad "
                          "(the other of the pair can be a rule area that bars the via or pad)");
    }
    if (r.creepage_bores_unchecked) {
        out.incomplete = true;
        b.notes.push_back("creepage not fully checked: " + std::to_string(r.creepage_bores_unchecked) +
                          (in.creepage_kicad ? " pad(s) with a bore so close to the pad's size that KiCad may or may not count the pad as removed"
                                             : " backdrilled or post-machined via(s) or pad(s) near other copper (a path down the bore to "
                                               "what is left of the plating isn't searched)"));
    }
    if (in.baseline)
        if (const std::size_t n = mark_known(b, r, *in.baseline))
            b.notes.push_back(std::to_string(n) + " finding(s) have an item with no UUID in the board file: they can't be "
                                                  "compared with the baseline and count as new");
    if (in.baseline && in.severities) select_severities(r, *in.severities);
    out.hidden = count_severities(r, sev::kAll & ~in.severities.value_or(sev::kAll));
    const std::size_t unconfirmed = static_cast<std::size_t>(
        std::count_if(r.violations.begin(), r.violations.end(), [](const Violation& v) { return v.exclusion == Violation::kUnconfirmed; }));
    if (unconfirmed)
        b.notes.push_back(std::to_string(unconfirmed) +
                          " finding(s) named by a DRC exclusion are still counted. "
                          "HyperDRC cannot confirm which rule or marker KiCad uses.");
    if (r.exclusions_unconfirmed > unconfirmed && in.severities && (*in.severities & sev::kExclusion)) {
        out.incomplete = true;
        b.notes.push_back(std::to_string(r.exclusions_unconfirmed - unconfirmed) +
                          " finding(s) named by a DRC exclusion are not reported. HyperDRC cannot confirm the "
                          "exclusion, so --severity-exclusions can miss them");
    }
    if (in.max_per_type && !dopt.max_per_type) limit_per_type(r, *in.max_per_type);
    out.known = count_known(r);
    out.fresh = count_severities(r, in.severities.value_or(sev::kError | sev::kWarning)) - out.known;
    if (stages) stages->merge(r.times);
    if (out.fresh) out.exit_code = in.exit_code_violations ? kExitKicadViolations : kExitViolations;
    else out.exit_code = out.incomplete ? kExitIncomplete : kExitClean;
    return out;
}

}  // namespace hd
