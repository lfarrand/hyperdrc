// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <memory>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/constraints.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"

using namespace hd;
using hd::test::Pcb;

namespace {

Rules base_rules() {
    Rules r;
    r.clearance = 200000;
    r.hole_to_hole = 0;
    r.hole_clearance = 0;
    r.edge_clearance = 0;
    return hd::test::ignore_dangling(r);
}

std::shared_ptr<const RuleFile> rules_file(const std::string& text, int copper = 2) {
    std::vector<std::vector<std::string>> names = {{"F.Cu"}};
    for (int i = 1; i + 1 < copper; ++i) names.push_back({"In" + std::to_string(i) + ".Cu"});
    names.push_back({"B.Cu"});
    auto f = std::make_shared<RuleFile>(parse_rule_file(text, names));
    INFO((f->errors.empty() ? std::string() : f->errors[0]));
    REQUIRE(f->errors.empty());
    return f;
}

DrcResult check(const std::string& board, const Rules& r) {
    Board b = read_board(board);
    return run_drc(b, r, {1});
}

// Nets and their classes only, for resolving a constraint without a board.
struct Nets : RuleWorld {
    std::vector<std::string> names;                 // per net; [0]: no net
    std::vector<std::vector<std::string>> classes;  // per net, without a lone Default
    Nets(std::vector<std::string> n, std::vector<std::vector<std::string>> c) : names(std::move(n)), classes(std::move(c)) {}
    std::string_view net_name(int net) const override { return names[static_cast<std::size_t>(net)]; }
    const std::vector<std::string>& net_classes(int net) const override { return classes[static_cast<std::size_t>(net)]; }
    bool net_exists(std::string_view) const override { return false; }
    int copper_layers() const override { return 2; }
    std::vector<std::string_view> layer_names(int) const override { return {}; }
    std::string_view footprint_reference(int) const override { return {}; }
    std::string_view footprint_lib_id(int) const override { return {}; }
    std::string_view footprint_sheet(int) const override { return {}; }
    std::string_view footprint_field(int, std::string_view) const override { return {}; }
    const std::vector<std::string>& footprint_classes(int) const override {
        static const std::vector<std::string> empty;
        return empty;
    }
    double footprint_angle(int) const override { return 0; }
    std::string_view group_name(int) const override { return {}; }
    int group_parent(int) const override { return -1; }
    std::optional<bool> area(AreaFn, std::string_view, const RuleItem&, int) const override { return std::nullopt; }
    std::optional<bool> area_of(AreaFn, const RuleItem&, const RuleItem&, int) const override { return std::nullopt; }
};

std::size_t count(const DrcResult& r, const std::string& type) {
    return static_cast<std::size_t>(
        std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return v.type == type; }));
}

// Two tracks 0.15 mm apart: GND on top, +5V below.
std::string pair_board(const std::string& layer = "F.Cu", int inner = 0) {
    Pcb p(true, inner);
    p.segment(0, 0, 10, 0, 0.25, layer, "GND").segment(0, 0.4, 10, 0.4, 0.25, layer, "+5V");
    return p.str();
}

}  // namespace

TEST_CASE("custom clearance rules override the net classes, the last match winning", "[constraints]") {
    Rules r = base_rules();
    CHECK(check(pair_board(), r).violations.size() == 1);
    // relaxed for these nets: clean
    r.custom = rules_file("(version 1) (rule a (condition \"A.NetName == 'GND'\") (constraint clearance (min 0.1mm)))");
    CHECK(check(pair_board(), r).violations.empty());
    // a later rule wins over an earlier one
    r.custom = rules_file(
        "(version 1) (rule a (condition \"A.NetName == 'GND'\") (constraint clearance (min 0.1mm)))"
        " (rule b (constraint clearance (min 0.3mm)))");
    DrcResult rb = check(pair_board(), r);
    REQUIRE(rb.violations.size() == 1);
    CHECK(rb.violations[0].required == 300000);
    CHECK(rb.violations[0].rule == 1);
    r.custom = rules_file(
        "(version 1) (rule b (constraint clearance (min 0.3mm)))"
        " (rule a (condition \"A.NetName == 'GND'\") (constraint clearance (min 0.1mm)))");
    CHECK(check(pair_board(), r).violations.empty());
    // a rule that doesn't match leaves the net class clearance
    r.custom = rules_file("(version 1) (rule a (condition \"A.NetName == 'VCC'\") (constraint clearance (min 0.1mm)))");
    DrcResult rn = check(pair_board(), r);
    REQUIRE(rn.violations.size() == 1);
    CHECK(rn.violations[0].rule == -1);
}

TEST_CASE("a custom clearance is final: the board minimum is not a floor for it", "[constraints]") {
    Rules r = base_rules();
    r.min_clearance = 300000;
    r.custom = rules_file("(version 1) (rule a (constraint clearance (min 0.1mm)))");
    CHECK(check(pair_board(), r).violations.empty());
    // a matching rule with only a max still makes the result custom: no floor, the net class
    // clearance stays
    r.custom = rules_file("(version 1) (rule a (constraint clearance (max 1mm)))");
    DrcResult rm = check(pair_board(), r);
    REQUIRE(rm.violations.size() == 1);
    CHECK(rm.violations[0].required == 200000);
    // without a matching custom rule the floor applies
    r.custom = rules_file("(version 1) (rule a (condition \"A.NetName == 'X'\") (constraint clearance (min 0.1mm)))");
    DrcResult rf = check(pair_board(), r);
    REQUIRE(rf.violations.size() == 1);
    CHECK(rf.violations[0].required == 300000);
}

TEST_CASE("layer-scoped rules apply on their layers only", "[constraints]") {
    Rules r = base_rules();
    r.custom = rules_file("(version 1) (rule inner (layer inner) (constraint clearance (min 0.1mm)))", 4);
    CHECK(check(pair_board("F.Cu", 2), r).violations.size() == 1);
    CHECK(check(pair_board("In1.Cu", 2), r).violations.empty());
    r.custom = rules_file("(version 1) (rule l (condition \"A.Layer == 'In2.Cu'\") (constraint clearance (min 0.1mm)))", 4);
    CHECK(check(pair_board("In2.Cu", 2), r).violations.empty());
    CHECK(check(pair_board("In1.Cu", 2), r).violations.size() == 1);
    // two through vias meet on every layer: the layer that requires the most decides
    Pcb v(true, 2);
    v.via(0, 0, 0.6, 0.3, "GND").via(0.75, 0, 0.6, 0.3, "+5V");  // gap 0.15
    r.custom = rules_file("(version 1) (rule inner (layer inner) (constraint clearance (min 0.1mm)))", 4);
    DrcResult rv = check(v.str(), r);
    REQUIRE(rv.violations.size() == 1);
    CHECK(rv.violations[0].required == 200000);
    r.custom = rules_file(
        "(version 1) (rule all (constraint clearance (min 0.1mm))) (rule outer (layer outer) (constraint clearance (min 0.3mm)))", 4);
    DrcResult ro = check(v.str(), r);
    REQUIRE(ro.violations.size() == 1);
    CHECK(ro.violations[0].required == 300000);
    CHECK(ro.violations[0].rule == 1);
    // a condition on the layer, spelt in lower case, still makes the check per layer
    Pcb w(true, 2);
    w.via(0, 0, 0.6, 0.3, "GND").via(0.9, 0, 0.6, 0.3, "+5V");  // gap 0.3
    r.custom = rules_file("(version 1) (rule l (condition \"L.layer == 'B.Cu'\") (constraint clearance (min 0.4mm)))", 4);
    DrcResult rl = check(w.str(), r);
    REQUIRE(rl.violations.size() == 1);
    CHECK(rl.violations[0].required == 400000);
    // a rule naming a layer the board doesn't have applies nowhere
    r.custom = rules_file("(version 1) (rule gone (layer \"In7.Cu\") (constraint clearance (min 0.1mm)))", 4);
    CHECK(check(pair_board("In1.Cu", 2), r).violations.size() == 1);
}

TEST_CASE("rule severities: warning labels, ignore skips", "[constraints]") {
    Rules r = base_rules();
    r.custom = rules_file("(version 1) (rule w (severity warning) (constraint clearance (min 0.3mm)))");
    DrcResult rw = check(pair_board(), r);
    REQUIRE(rw.violations.size() == 1);
    CHECK(rw.violations[0].severity == "warning");
    r.custom = rules_file("(version 1) (rule i (severity ignore) (constraint clearance (min 0.3mm)))");
    CHECK(check(pair_board(), r).violations.empty());
    // the board ignoring the type wins over a rule's severity
    r.custom = rules_file("(version 1) (rule e (severity error) (constraint clearance (min 0.3mm)))");
    r.severities["clearance"] = "ignore";
    CHECK(check(pair_board(), r).violations.empty());
}

TEST_CASE("shorts use the board severity even with a clearance rule", "[constraints]") {
    Pcb p;
    p.raw(R"((footprint "pair" (layer "F.Cu") (at 5 5)
               (pad "1" smd circle (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "GND"))
               (pad "2" smd circle (at 0 0.8) (size 1 1) (layers "F.Cu") (net 2 "+5V"))))");
    Rules r = base_rules();
    r.custom = rules_file("(version 1) (rule w (severity warning) (constraint clearance (min 0.3mm)))");
    const auto shorts = check(p.str(), r).violations;
    REQUIRE(shorts.size() == 1);
    CHECK(shorts[0].type == "shorting_items");
    CHECK(shorts[0].severity == "error");
    CHECK(shorts[0].rule == -1);
    r.severities["shorting_items"] = "warning";
    r.custom = rules_file("(version 1) (rule e (severity error) (constraint clearance (min 0.3mm)))");
    const auto warnings = check(p.str(), r).violations;
    REQUIRE(warnings.size() == 1);
    CHECK(warnings[0].severity == "warning");
    r.severities["shorting_items"] = "ignore";
    const auto clearance = check(p.str(), r).violations;
    REQUIRE(clearance.size() == 1);
    CHECK(clearance[0].type == "clearance");
    CHECK(clearance[0].severity == "error");
    CHECK(clearance[0].rule == 0);
    r.severities["clearance"] = "ignore";
    CHECK(check(p.str(), r).violations.empty());
    r.severities.clear();
    r.custom = rules_file("(version 1) (rule i (severity ignore) (constraint clearance (min 0.3mm)))");
    CHECK(check(p.str(), r).violations.empty());
}

TEST_CASE("hole, edge and hole-to-hole rules", "[constraints]") {
    Rules r = base_rules();
    Pcb h;
    h.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").via(5, 1.0, 0.6, 0.3, "+5V");  // drill edge 0.725 from the track
    r.custom = rules_file("(version 1) (rule hc (condition \"A.Type == 'Via'\") (constraint hole_clearance (min 0.8mm)))");
    CHECK(count(check(h.str(), r), vt::kHoleClearance) == 1);
    r.custom = rules_file("(version 1) (rule hc (condition \"A.Type == 'Pad'\") (constraint hole_clearance (min 0.8mm)))");
    CHECK(check(h.str(), r).violations.empty());

    Pcb e;
    e.edge_rect(0, 0, 20, 20).segment(1, 1, 19, 1, 0.2, "F.Cu", "GND");  // 0.9 from the edge
    r.custom = rules_file("(version 1) (rule ec (constraint edge_clearance (min 1mm)))");
    DrcResult re = check(e.str(), r);
    REQUIRE(count(re, vt::kEdgeClearance) == 1);
    r.custom = rules_file("(version 1) (rule ec (condition \"A.NetName == 'VCC'\") (constraint edge_clearance (min 1mm)))");
    CHECK(check(e.str(), r).violations.empty());

    Pcb hh;
    hh.via(0, 0, 0.6, 0.3, "GND").via(0.8, 0, 0.6, 0.3, "GND");  // holes 0.5 apart
    r.custom = rules_file("(version 1) (rule hh (constraint hole_to_hole (min 0.6mm)))");
    DrcResult rh = check(hh.str(), r);
    REQUIRE(count(rh, vt::kHoleToHole) == 1);
    CHECK(rh.violations[0].severity == "warning");  // KiCad's default for the type
    r.custom = rules_file("(version 1) (rule hh (severity ignore) (constraint hole_to_hole (min 0.6mm)))");
    CHECK(check(hh.str(), r).violations.empty());
}

TEST_CASE("size rules: min and max, net and type conditions", "[constraints]") {
    Rules r = base_rules();
    Pcb p;
    p.segment(0, 0, 1, 0, 0.3, "F.Cu", "GND").segment(0, 5, 1, 5, 0.1, "F.Cu", "+5V").via(10, 10, 0.6, 0.3, "GND");
    r.custom = rules_file("(version 1) (rule w (condition \"A.NetName == 'GND'\") (constraint track_width (min 0.1mm) (max 0.2mm)))");
    DrcResult rw = check(p.str(), r);
    REQUIRE(count(rw, vt::kTrackWidth) == 1);
    CHECK(rw.violations[0].required == 200000);
    CHECK(rw.violations[0].actual == 300000);
    r.min_track_width = 150000;  // the board minimum still applies to nets the rule doesn't match
    CHECK(count(check(p.str(), r), vt::kTrackWidth) == 2);
    r.custom = rules_file(
        "(version 1) (rule v (condition \"A.Type == 'Via'\") (constraint via_diameter (min 0.7mm))"
        " (constraint hole_size (max 0.25mm)) (constraint annular_width (min 0.2mm)))");
    DrcResult rv = check(p.str(), r);
    CHECK(count(rv, vt::kViaDiameter) == 1);
    CHECK(count(rv, vt::kDrill) == 1);
    CHECK(count(rv, vt::kAnnular) == 1);
    // a hole size rule on a non-copper layer still applies: holes aren't on a layer
    r.custom = rules_file("(version 1) (rule s (layer \"F.SilkS\") (constraint hole_size (min 0.4mm)))");
    CHECK(count(check(p.str(), r), vt::kDrill) == 1);
    // but not to a via diameter, checked on F.Cu
    r.custom = rules_file("(version 1) (rule s (layer \"F.SilkS\") (constraint via_diameter (min 0.7mm)))");
    CHECK(count(check(p.str(), r), vt::kViaDiameter) == 0);
    // microvias: the implicit micro rule, then custom rules on their type
    Pcb m;
    m.raw("(via micro (at 0 0) (size 0.2) (drill 0.1) (layers \"F.Cu\" \"B.Cu\") (net 1))");
    Rules rm = base_rules();
    rm.min_via_diameter = 500000;  // doesn't apply to microvias
    rm.min_microvia_diameter = 150000;
    CHECK(check(m.str(), rm).violations.empty());
    rm.custom = rules_file("(version 1) (rule mv (condition \"A.Via_Type == 'Micro'\") (constraint hole_size (min 0.15mm)))");
    DrcResult rmv = check(m.str(), rm);
    REQUIRE(rmv.violations.size() == 1);
    CHECK(rmv.violations[0].type == vt::kMicroviaDrill);
}

TEST_CASE("a microvia gets its net class's diameter and the board's drill", "[constraints]") {
    Rules r = base_rules();
    r.min_via_diameter = 500000;
    r.min_microvia_diameter = 200000;
    r.min_microvia_drill = 100000;
    r.default_microvia_diameter = 250000;
    r.classes["Large"].microvia_diameter = 350000;
    r.classes["Small"].microvia_diameter = 150000;
    r.classes["Small"].priority = 1;
    r.classes["Plain"].priority = 2;
    r.assignments = {{"GND", {"Large"}}, {"+5V", {"Small"}}, {"SIG", {"Plain"}}};

    const Nets world({"", "GND", "+5V", "SIG", "NC"}, {{}, {"Large"}, {"Small"}, {"Plain"}, {"Plain", "Small"}});
    const std::vector<double> want = {250000, 350000, 150000, 250000, 150000};
    const ConstraintResolver resolver(r, nullptr, world);
    for (int net = 0; net <= 4; ++net) {
        RuleItem via;
        via.type = RuleItemType::Via;
        via.via_type = static_cast<int>(ViaType::Micro);
        via.connected = true;
        via.net = net;
        CHECK(resolver.resolve(Constraint::ViaDiameter, via, nullptr, 0).min == want[static_cast<std::size_t>(net)]);
        CHECK(resolver.resolve(Constraint::HoleSize, via, nullptr, -1).min == 100000);
        for (ViaType t : {ViaType::Through, ViaType::Blind, ViaType::Buried}) {
            via.via_type = static_cast<int>(t);
            CHECK(resolver.resolve(Constraint::ViaDiameter, via, nullptr, 0).min == 500000);
        }
    }

    // Through the checker, alone and under custom rules.
    auto vias = [](double size) {
        Pcb m;
        for (int net = 0; net <= 2; ++net)
            m.raw("(via micro (at " + std::to_string(net * 5) + " 0) (size " + std::to_string(size) +
                  ") (drill 0.1) (layers \"F.Cu\" \"B.Cu\") (net " + std::to_string(net) + "))");
        return m.str();
    };
    CHECK(count(check(vias(0.349999), r), vt::kViaDiameter) == 1);
    CHECK(count(check(vias(0.35), r), vt::kViaDiameter) == 0);
    CHECK(count(check(vias(0.249999), r), vt::kViaDiameter) == 2);
    CHECK(count(check(vias(0.149999), r), vt::kViaDiameter) == 3);
    // Default without a value: the board minimum for no net and +5V, none for GND, which is
    // assigned to Default.
    {
        Rules d = r;
        d.default_microvia_diameter.reset();
        d.assignments = {{"GND", {"Default"}}};
        const DrcResult found = check(vias(0.15), d);
        CHECK(count(found, vt::kViaDiameter) == 2);
        for (const Violation& v : found.violations) {
            if (v.type != vt::kViaDiameter) continue;
            CHECK(v.required == 200000);
            CHECK(v.pos.x != 5e6);
        }
    }
    // A maximum leaves the class's minimum standing; a minimum replaces it.
    r.custom = rules_file("(version 1) (rule m (condition \"A.Via_Type == 'Micro'\") (constraint via_diameter (max 0.4mm)))");
    CHECK(count(check(vias(0.3), r), vt::kViaDiameter) == 1);
    CHECK(count(check(vias(0.41), r), vt::kViaDiameter) == 3);
    r.custom = rules_file("(version 1) (rule m (condition \"A.Via_Type == 'Micro'\") (constraint via_diameter (min 0.12mm)))");
    CHECK(count(check(vias(0.13), r), vt::kViaDiameter) == 0);
}

TEST_CASE("custom rules the checker can't apply are ignored, and so is a rejected file", "[constraints]") {
    Rules r = base_rules();
    r.custom = rules_file("(version 1) (rule a (condition \"A.getField('Part') == 'test'\") (constraint clearance (min 0.1mm)))");
    CHECK(check(pair_board(), r).violations.size() == 1);
    auto bad = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule a (constraint clearance (min 0.1)))", {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE_FALSE(bad->errors.empty());
    r.custom = bad;
    CHECK(check(pair_board(), r).violations.size() == 1);
    CHECK(r.max_distance() == 200000);  // a rejected file adds nothing
}

TEST_CASE("a large custom clearance widens the spatial grid", "[constraints]") {
    Rules r = base_rules();
    Pcb p;
    p.segment(0, 0, 1, 0, 0.2, "F.Cu", "GND").segment(0, 3, 1, 3, 0.2, "F.Cu", "+5V");  // 2.8 mm apart
    for (int i = 0; i < 200; ++i) p.segment(50 + i, 50, 50.2 + i, 50, 0.1, "F.Cu", "SIG");  // small shapes: small cells
    r.custom = rules_file("(version 1) (rule hv (condition \"A.NetName == '+5V'\") (constraint clearance (min 5mm)))");
    CHECK(r.max_distance() == 5000000);
    DrcResult res = check(p.str(), r);
    REQUIRE(count(res, vt::kClearance) == 1);
    CHECK(res.violations[0].required == 5000000);
}

TEST_CASE("the diff pair gap override comes before custom rules", "[constraints]") {
    Pcb p(false);
    p.segment(0, 0, 10, 0, 0.1, "F.Cu", "USB_DP").segment(0, 0.25, 10, 0.25, 0.1, "F.Cu", "USB_DN");  // gap 0.15
    Rules r = base_rules();
    NetClass usb;
    usb.clearance = 200000;
    usb.diff_pair_gap = 150000;
    r.classes["USB"] = usb;
    r.add_pattern("USB_D?", "USB");
    r.custom = rules_file("(version 1) (rule nothing (condition \"A.NetName == 'X'\") (constraint clearance (min 1mm)))");
    CHECK(check(p.str(), r).violations.empty());
    r.custom = rules_file("(version 1) (rule usb (condition \"AB.isCoupledDiffPair()\") (constraint clearance (min 0.2mm)))");
    CHECK(check(p.str(), r).violations.size() == 1);
    r.custom = rules_file("(version 1) (rule usb (condition \"A.inDiffPair('USB_D') && A.NetClass == 'USB'\") (constraint clearance (min 0.2mm)))");
    CHECK(check(p.str(), r).violations.size() == 1);
}

TEST_CASE("the resolver on its own", "[constraints]") {
    class W : public RuleWorld {
    public:
        std::string_view net_name(int n) const override { return n == 1 ? "A" : n == 2 ? "B" : ""; }
        const std::vector<std::string>& net_classes(int) const override { return none_; }
        bool net_exists(std::string_view) const override { return true; }
        int copper_layers() const override { return 2; }
        std::vector<std::string_view> layer_names(int l) const override {
            return {l == 0 ? std::string_view("F.Cu") : std::string_view("B.Cu")};
        }
        std::string_view footprint_reference(int) const override { return {}; }
        std::string_view footprint_lib_id(int) const override { return {}; }
        std::string_view footprint_sheet(int) const override { return {}; }
        std::string_view group_name(int) const override { return {}; }
        int group_parent(int) const override { return -1; }
        std::string_view footprint_field(int, std::string_view) const override { return {}; }
        const std::vector<std::string>& footprint_classes(int) const override { return none_; }
        double footprint_angle(int) const override { return 0; }
        std::optional<bool> area(AreaFn, std::string_view, const RuleItem&, int) const override { return std::nullopt; }
        std::optional<bool> area_of(AreaFn, const RuleItem&, const RuleItem&, int) const override { return std::nullopt; }

    private:
        std::vector<std::string> none_;
    } w;
    Rules r = base_rules();
    r.min_clearance = 100000;
    r.hole_clearance = 250000;
    auto f = rules_file("(version 1) (rule a (layer \"F.Cu\") (condition \"A.NetName == 'A'\") (constraint clearance (min 0.05mm)))");
    ConstraintResolver cr(r, f.get(), w);
    CHECK(cr.has_custom(Constraint::Clearance));
    CHECK_FALSE(cr.has_custom(Constraint::HoleClearance));
    CHECK(cr.layer_dependent());
    CHECK(cr.max_distance() == 50000);
    RuleItem a;
    a.connected = true;
    a.net = 1;
    RuleItem b = a;
    b.net = 2;
    CHECK(*cr.resolve(Constraint::Clearance, a, &b, 0).min == 50000);
    CHECK(*cr.resolve(Constraint::Clearance, a, &b, 1).min == 200000);
    CHECK(*cr.resolve(Constraint::Clearance, b, &b, 0).min == 200000);
    CHECK(*cr.resolve(Constraint::HoleClearance, a, &b, 0).min == 250000);
    CHECK_FALSE(cr.resolve(Constraint::Disallow, a, nullptr, 0).min);
    ConstraintResolver none(r, nullptr, w);
    CHECK_FALSE(none.has_custom(Constraint::Clearance));
    CHECK_FALSE(none.layer_dependent());
    CHECK(none.max_distance() == 0);
    RuleItem nonet;
    CHECK(*none.resolve(Constraint::Clearance, nonet, &a, 0).min == 200000);
}

TEST_CASE("fromTo separates equal tracks on different branches in the rule cache", "[constraints]") {
    Pcb p;
    p.raw(R"((footprint "pair" (layer "F.Cu") (at 0 0) (property "Reference" "J1")
               (pad "1" smd circle (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "GND"))
               (pad "2" smd circle (at 10 0) (size 1 1) (layers "F.Cu") (net 1 "GND"))))");
    // The stub and the route have the same net, width, layer and gap to +5V.
    p.segment(5, 0, 5, 5, 0.2, "F.Cu", "GND").segment(0, 0, 10, 0, 0.2, "F.Cu", "GND");
    p.segment(5.5, 2, 5.5, 4, 0.2, "F.Cu", "+5V").segment(1, 0.5, 3, 0.5, 0.2, "F.Cu", "+5V");
    Rules r = base_rules();
    r.custom = rules_file(R"X((version 1)
        (rule gap (condition "B.fromTo('J1-1', 'J1-2') && A.NetName == '+5V'") (constraint clearance (min 0.4mm)))
        (rule width (condition "A.fromTo('J1-1', 'J1-2') && !A.intersectsArea('missing')")
                    (constraint track_width (min 0.3mm))))X");
    const auto result = check(p.str(), r);
    CHECK(count(result, vt::kClearance) == 1);
    CHECK(count(result, vt::kTrackWidth) == 1);
}

TEST_CASE("solder mask rules resolve opt and mask layers", "[constraints][mask]") {
    struct MaskWorld : Nets {
        MaskWorld() : Nets({"", "A"}, {{}, {}}) {}
        bool enabled_layer_matches(std::string_view pat) const override {
            return kicad_matches(pat, "F.Mask") || kicad_matches(pat, "B.Mask");
        }
        std::vector<std::string_view> layer_names(int l) const override {
            if (l == kTechLayer) return {"F.Mask"};
            if (l == kTechLayer + 1) return {"B.Mask"};
            return {};
        }
    } w;
    const std::vector<std::vector<std::string>> cu = {{"F.Cu"}, {"B.Cu"}};
    const std::vector<std::pair<std::string, std::string>> other = {{"F.Mask", ""}, {"B.Mask", ""}};
    Rules r = base_rules();
    auto f = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n"
        "(rule r0 (layer \"F.Mask\") (constraint solder_mask_expansion (opt 0.25mm)))\n"
        "(rule r1 (layer \"*.Mask\") (constraint solder_mask_expansion (min 0.05mm)))\n"
        "(rule r2 (layer outer) (constraint solder_mask_expansion (opt 0.4mm)))\n",
        cu, nullptr, {}, other));
    REQUIRE(f->errors.empty());
    ConstraintResolver cr(r, f.get(), w);
    RuleItem pad;
    pad.type = RuleItemType::Pad;
    pad.connected = true;
    pad.net = 1;
    // F.Mask: r0 sets opt=0.25mm, r1 sets min=0.05mm leaving opt=0.25mm; r2 (outer) does not match.
    Resolved fm = cr.resolve(Constraint::SolderMaskExpansion, pad, nullptr, kTechLayer);
    CHECK(fm.rule == 1);
    REQUIRE(fm.opt);
    CHECK(*fm.opt == 250000);
    CHECK(fm.min == 50000);
    // B.Mask: only r1 matches -> no opt, rule=1.
    Resolved bm = cr.resolve(Constraint::SolderMaskExpansion, pad, nullptr, kTechLayer + 1);
    CHECK(bm.rule == 1);
    CHECK_FALSE(bm.opt);
    // F.Cu (0): only r2 (outer) matches -> opt=0.4mm, rule=2.
    Resolved fc = cr.resolve(Constraint::SolderMaskExpansion, pad, nullptr, 0);
    CHECK(fc.rule == 2);
    REQUIRE(fc.opt);
    CHECK(*fc.opt == 400000);
}
