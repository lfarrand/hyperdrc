// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for custom rules: any input must parse as a rule file (errors are
// recorded, never thrown), compile as a condition, and be applied by the checker to a small
// board, without crashing, hanging or tripping the sanitizers. Whatever the rules, the per-item
// margins of the broad phase must find what one large margin for every item finds. The input is
// also read as a DRC exclusion of the project file: one that is accepted reads the same after it
// is written again. And it is read as a baseline report (--baseline): it is compared with the
// findings, or rejected with JsonError.
//   build-fuzz/fuzz/fuzz_rules fuzz/corpus_rules
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/exclusions.hpp"
#include "hd/json.hpp"
#include "hd/report.hpp"

namespace {
const char* kBoard = R"((kicad_pcb (version 20241229) (layers (0 "F.Cu" signal "top") (4 "In1.Cu" signal) (2 "B.Cu" signal))
 (net 0 "") (net 1 "GND") (net 2 "USB_DP") (net 3 "USB_DN")
 (segment (start 0 0) (end 10 0) (width 0.25) (layer "F.Cu") (net 1) (uuid "1"))
 (arc (start 0 1) (mid 1 2) (end 2 1) (width 0.2) (layer "In1.Cu") (net 2))
 (segment (start 0 0.4) (end 10 0.4) (width 0.1) (layer "F.Cu") (net 3))
 (via (at 5 5) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 2))
 (via micro (at 6 5) (size 0.3) (drill 0.1) (layers "F.Cu" "In1.Cu") (net 3))
 (segment (start 3 3) (end 9 3) (width 0.2) (layer "In5.Cu") (net 1))
 (via blind (at 3 4) (size 0.6) (drill 0.3) (layers "F.Cu" "In5.Cu") (net 2))
 (via buried (at 4 4) (size 0.6) (drill 0.3) (layers "In5.Cu" "In7.Cu") (net 3))
 (gr_rect (start -1 -1) (end 11 11) (layer "Edge.Cuts"))
 (zone (net 0) (net_name "") (layers "F.Cu" "B.Cu") (uuid "0000aaaa-0000-4000-8000-000000000001") (name "fast")
  (keepout (tracks not_allowed) (vias allowed) (pads not_allowed) (copperpour allowed) (footprints not_allowed))
  (polygon (pts (xy 2 -1) (xy 8 -1) (xy 8 6) (xy 2 6))))
 (zone (net 1) (layer "B.Cu") (uuid "z") (name "pour") (fill yes) (polygon (pts (xy 0 6) (xy 4 6) (xy 4 9) (xy 0 9)))
  (filled_polygon (layer "B.Cu") (pts (xy 0 6) (xy 4 6) (xy 4 9) (xy 0 9))))
 (zone (net 0) (layers "F.Cu" "F.SilkS") (uuid "s") (name "silk") (polygon (pts (xy 1 1) (xy 9 1) (xy 9 9) (xy 1 9))))
 (group "buck" (uuid "a1") (members "a2" "f1")) (group "" (uuid "a2") (members "1"))
 (footprint "L:R" (layer "F.Cu") (at 7 7) (uuid "f1") (sheetname "/power/buck/") (property "Reference" "R1")
  (property "Voltage" "230V") (property "" "10uF") (fp_text user "h" (layer "F.Fab") hide)
  (component_classes (class "two") (class "one")) (fp_rect (start -1 -1) (end 1 1) (layer "F.CrtYd"))
  (pad "1" thru_hole circle (at 0 0) (size 1 1) (drill 0.5) (layers "*.Cu") (net 1))))
)";
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    std::string_view text(reinterpret_cast<const char*>(data), size);
    static const hd::Board board = hd::read_board(kBoard, nullptr, 1,
        hd::reads::kAll | hd::reads::kPhysical | hd::reads::kDrawings);
    auto rules = std::make_shared<hd::RuleFile>(hd::parse_rule_file(text, {{"F.Cu", "top"}, {"In1.Cu"}, {"B.Cu"}}, board.disabled_layers));
    hd::Rules r;
    r.custom = rules;
    hd::DrcOptions o;
    o.threads = 1;
    hd::DrcResult found = hd::run_drc(board, r, o);
    o.uniform_margins = true;
    const hd::DrcResult reference = hd::run_drc(board, r, o);
    if (!std::equal(found.violations.begin(), found.violations.end(), reference.violations.begin(), reference.violations.end(),
                    [](const hd::Violation& a, const hd::Violation& b) {
                        return a.type == b.type && a.layer == b.layer && a.pos.x == b.pos.x && a.pos.y == b.pos.y && a.rule == b.rule;
                    }))
        __builtin_trap();
    try {
        hd::mark_known(board, found, hd::read_baseline(text, "baseline.json"));
    } catch (const hd::JsonError&) {
    }
    hd::compile_condition(text);
    // The same text as the condition of a component class assignment.
    auto assignments = std::make_shared<hd::ClassAssignments>();
    assignments->list.push_back({"three", hd::compile_condition(text, hd::ConditionFor::Assignment)});
    r.class_assignments = assignments;
    static const auto uses_classes = std::make_shared<hd::RuleFile>(hd::parse_rule_file(
        "(version 1) (rule c (condition \"A.ComponentClass == 'three'\") (constraint clearance (min 0.3mm)))", {{"F.Cu", "top"}, {"In1.Cu"}, {"B.Cu"}}));
    r.custom = uses_classes;
    hd::run_drc(board, r, o);
    hd::evaluate_number(text);
    if (const auto e = hd::parse_exclusion(text); e && e->type != "unconnected_items" && e->type != "copper_sliver" && !e->type.starts_with("generic_")) {
        const auto again = hd::parse_exclusion(e->type + "|" + std::to_string(e->x) + "|" + std::to_string(e->y) + "|" + e->main + "|" + e->aux);
        if (!again || again->x != e->x || again->y != e->y || again->main != e->main || again->aux != e->aux) std::abort();
    }
    return 0;
}
