// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include "hd/rules.hpp"

using namespace hd;

TEST_CASE("wildcard matching is whole-name and case-sensitive", "[rules]") {
    CHECK(wildcard_match("*", ""));
    CHECK(wildcard_match("*", "anything"));
    CHECK(wildcard_match("USB_D?", "USB_DP"));
    CHECK_FALSE(wildcard_match("USB_D?", "usb_dp"));
    CHECK(wildcard_match("/CPU/*", "/CPU/DDR_DQ0"));
    CHECK(wildcard_match("*DQ*", "/CPU/DDR_DQ0"));
    CHECK(wildcard_match("a*b*c", "aXXbYYc"));
    CHECK(wildcard_match("a**c", "abc"));
    CHECK_FALSE(wildcard_match("a*b*c", "aXXbYY"));
    CHECK_FALSE(wildcard_match("USB_D?", "USB_D"));
    CHECK_FALSE(wildcard_match("", "x"));
    CHECK(wildcard_match("", ""));
    CHECK_FALSE(wildcard_match("abc", "abd"));
    CHECK_FALSE(wildcard_match("abc", "abcd"));  // anchored
}

TEST_CASE("to_nm rounds to whole nanometres", "[rules]") {
    CHECK(to_nm(0.0969) == 96900);
    CHECK(to_nm(0.1) == 100000);
    CHECK(to_nm(-1.0000004) == -1000000);
}

TEST_CASE("net class resolution follows KiCad 9: union of classes, priority wins", "[rules]") {
    Rules r;
    r.clearance = 200000;
    r.classes["HV"] = {2000000, 0};
    r.classes["Fine"] = {100000, 3};
    r.classes["Impedance"] = {std::nullopt, 1};  // inherits the clearance
    r.assignments["MAINS_L"] = {"HV"};
    r.assignments["ORPHAN"] = {"Missing"};
    r.assignments["DDR_CLK"] = {"Impedance"};
    r.add_pattern("DDR_*", "Fine");
    r.add_pattern("*_HV", "HV");
    r.add_pattern("in\\d+", "HV");     // a regex
    r.add_pattern("bad(regex", "Fine");  // not a regex: wildcard only
    CHECK(r.patterns.back().re == nullptr);
    r.add_pattern(std::string(300, 'x') + "*", "HV");  // too long for a regex: wildcard only
    CHECK(r.patterns.back().re == nullptr);
    CHECK(r.values_for(std::string(300, 'x') + "yz").clearance == 2000000);
    CHECK(r.values_for("in" + std::string(300, '1')).clearance == 200000);  // too long to try as a regex
    CHECK(r.patterns[2].re != nullptr);

    CHECK(r.values_for("MAINS_L").clearance == 2000000);
    CHECK(r.values_for("DDR_DQ3").clearance == 100000);
    CHECK(r.values_for("DDR_CLK").clearance == 100000);   // Impedance (priority 1) sets none: Fine applies
    CHECK(r.values_for("PSU_HV").clearance == 2000000);
    CHECK(r.values_for("in12").clearance == 2000000);
    CHECK(r.values_for("xin12").clearance == 200000);     // regex is anchored
    CHECK(r.values_for("bad(regex").clearance == 100000);
    CHECK(r.values_for("GND").clearance == 200000);
    CHECK(r.values_for("ORPHAN").clearance == 200000);    // unknown class: Default
    CHECK(r.values_for("").clearance == 200000);          // no net: always Default
    r.assignments["DDR_DQ3"] = {"HV"};              // explicit and pattern combine; HV has priority
    CHECK(r.values_for("DDR_DQ3").clearance == 2000000);
    r.min_clearance = 150000;
    CHECK(r.values_for("DDR_DQ4").clearance == 150000);   // floor
    CHECK(r.max_distance() == 2000000);
    Rules plain;
    CHECK(plain.max_distance() == 500000);         // edge clearance is the largest default
}

TEST_CASE("set_class_clearance adds classes after the existing ones", "[rules]") {
    Rules r;
    r.classes["A"] = {std::nullopt, 7};
    r.set_class_clearance("B", 1000);
    CHECK(r.classes["B"].priority == 8);
    CHECK(*r.classes["B"].clearance == 1000);
    r.set_class_clearance("A", 5000);
    CHECK(r.classes["A"].priority == 7);
    CHECK(*r.classes["A"].clearance == 5000);
    Rules empty;
    empty.set_class_clearance("X", 1);
    CHECK(empty.classes["X"].priority == 0);
}

TEST_CASE("diff pair partners follow KiCad's naming", "[rules]") {
    std::string p;
    CHECK(diff_pair_partner("USB_DP", p));
    CHECK(p == "USB_DN");
    CHECK(diff_pair_partner("USB_DN", p));
    CHECK(p == "USB_DP");
    CHECK(diff_pair_partner("CLK+", p));
    CHECK(p == "CLK-");
    CHECK(diff_pair_partner("CLK-", p));
    CHECK(p == "CLK+");
    CHECK(diff_pair_partner("/PCIE.TX_P_1", p));
    CHECK(p == "/PCIE.TX_N_1");
    CHECK_FALSE(diff_pair_partner("GND", p));
    CHECK_FALSE(diff_pair_partner("123_", p));
    CHECK_FALSE(diff_pair_partner("", p));
}

TEST_CASE("Default joins a net's classes when they leave a parameter unset", "[rules]") {
    using Names = std::vector<std::string>;
    constexpr unsigned all = kTuningProfileBit - 1;
    Rules r;
    r.classes["Full"].parameters = all;
    r.classes["Full"].priority = 2;
    r.classes["Half"].parameters = 0x1f;
    r.classes["Half"].priority = 1;
    r.classes["Rest"].parameters = all & ~0x1fu;
    r.classes["Rest"].priority = 3;
    CHECK(r.classes_by_priority("N").empty());
    r.assignments["N"] = {"Full"};
    CHECK(r.classes_by_priority("N") == Names{"Full"});
    r.assignments["N"] = {"Half"};
    CHECK(r.classes_by_priority("N") == Names{"Half", "Default"});
    r.assignments["N"] = {"Rest", "Half"};  // each sets what the other leaves
    CHECK(r.classes_by_priority("N") == Names{"Half", "Rest"});
    r.assignments["N"] = {"Default", "Zeta", "Half"};  // Zeta isn't defined: before Default, after the rest
    CHECK(r.classes_by_priority("N") == Names{"Half", "Zeta", "Default"});
    r.assignments["N"] = {"Zeta"};
    CHECK(r.classes_by_priority("N") == Names{"Zeta", "Default"});
    r.set_class_clearance("Cli", 300000);
    CHECK(r.classes["Cli"].parameters == 1u);
    r.assignments["N"] = {"Full"};
    r.default_tuning_profile = true;  // then a class without a profile isn't complete
    CHECK(r.classes_by_priority("N") == Names{"Full", "Default"});
    r.classes["Full"].parameters |= kTuningProfileBit;
    CHECK(r.classes_by_priority("N") == Names{"Full"});
}

TEST_CASE("diff pair gap override", "[rules]") {
    Rules r;
    r.clearance = 200000;
    CHECK_FALSE(r.values_for("USB_DP").diff_pair_gap.has_value());  // Default has no gap
    r.default_diff_pair_gap = 150000;
    CHECK(r.values_for("USB_DP").diff_pair_gap == 150000);
    r.assignments["USB_DP"] = {"Default"};
    CHECK(r.values_for("USB_DP").diff_pair_gap == 150000);
    r.default_diff_pair_gap = 250000;  // not smaller than the clearance: no override
    CHECK_FALSE(r.values_for("USB_DP").diff_pair_gap.has_value());

    NetClass usb;
    usb.clearance = 200000;
    usb.diff_pair_gap = 120000;
    r.classes["USB"] = usb;
    r.assignments["USB_DP"] = {"USB"};
    CHECK(r.values_for("USB_DP").diff_pair_gap == 120000);
    r.min_clearance = 130000;
    CHECK(r.values_for("USB_DP").diff_pair_gap == 130000);  // floor
    r.min_clearance = 0;
    r.classes["USB"].clearance.reset();  // the clearance is then Default's (tests/kicad/class_pairs)
    CHECK(r.values_for("USB_DP").diff_pair_gap == 120000);
    r.assignments["USB_DP"] = {"Nowhere"};  // Default's gap, 0.25 mm, is not below its clearance
    CHECK_FALSE(r.values_for("USB_DP").diff_pair_gap.has_value());
    r.default_diff_pair_gap = 150000;
    CHECK(r.values_for("USB_DP").diff_pair_gap == 150000);
    r.assignments["USB_DP"] = {"Other", "USB"};  // the class with the higher priority that sets a gap
    r.classes["Other"].priority = 1;
    CHECK(r.values_for("USB_DP").diff_pair_gap == 120000);
    r.classes["Other"].diff_pair_gap = 170000;
    CHECK(r.values_for("USB_DP").diff_pair_gap == 120000);
    r.classes["Other"].priority = -1;
    CHECK(r.values_for("USB_DP").diff_pair_gap == 170000);
}

TEST_CASE("of two classes with the same priority, the first by name gives the value", "[rules]") {
    // KiCad sorts by priority, then name (tests/kicad/class_pairs). The order of assignment has no effect.
    Rules r;
    r.clearance = 200000;
    r.classes["TieA"].clearance = 300000;
    r.classes["TieA"].diff_pair_gap = 100000;
    r.classes["TieB"].clearance = 150000;
    r.classes["TieB"].diff_pair_gap = 120000;
    r.classes["TieA"].priority = r.classes["TieB"].priority = 4;
    for (const auto& order : {std::vector<std::string>{"TieB", "TieA"}, std::vector<std::string>{"TieA", "TieB"}}) {
        r.assignments["N"] = order;
        CHECK(r.classes_by_priority("N").front() == "TieA");
        CHECK(r.class_values_for("N").clearance == 300000);
        CHECK(r.class_values_for("N").diff_pair_gap == 100000);
        CHECK(r.values_for("N").clearance == 300000);
        CHECK(r.values_for("N").diff_pair_gap == 100000);
    }
    r.classes["TieB"].priority = 3;  // the priority comes before the name
    CHECK(r.values_for("N").clearance == 150000);
    CHECK(r.values_for("N").diff_pair_gap == 120000);
    r.classes["TieB"].clearance.reset();  // each value from the first class that sets it
    CHECK(r.values_for("N").clearance == 300000);
    CHECK(r.values_for("N").diff_pair_gap == 120000);
}

TEST_CASE("equal priorities use the class name for literal and wildcard patterns", "[rules]") {
    Rules r;
    r.classes["Alpha"] = {500000, 0};
    r.classes["Bus"] = {300000, 1};
    r.classes["Narrow"] = {100000, 0};
    r.add_pattern("CLK", "Narrow");
    r.add_pattern("CLK*", "Bus");
    r.add_pattern("CLK", "Alpha");
    CHECK(r.values_for("CLK").clearance == 500000);
    CHECK(r.values_for("CLK1").clearance == 300000);
    CHECK(r.values_for("clk").clearance == 200000);
}

TEST_CASE("KiCad default board design settings", "[rules]") {
    const Rules d = Rules::kicad_defaults();
    CHECK(d.clearance == 200000);
    CHECK(d.min_clearance == 0);
    CHECK(d.min_track_width == 200000);
    CHECK(d.min_via_diameter == 500000);
    CHECK(d.min_drill == 300000);
    CHECK(d.min_annular == 100000);
    CHECK(d.min_microvia_diameter == 200000);
    CHECK(d.min_microvia_drill == 100000);
    CHECK(d.hole_to_hole == 250000);
    CHECK(d.hole_clearance == 250000);
    CHECK(d.edge_clearance == 500000);
}

TEST_CASE("set_class_clearance saturates without signed overflow at INT_MAX priority", "[rules]") {
    constexpr int kMax = std::numeric_limits<int>::max();
    Rules r;
    NetClass max_prio;
    max_prio.clearance = 150000.0;
    max_prio.priority = kMax;
    max_prio.parameters = 1u;
    r.classes["MaxPrio"] = max_prio;
    r.set_class_clearance("Extra", 200000.0);
    REQUIRE(r.classes.count("Extra") == 1);
    CHECK(r.classes["Extra"].priority == kMax);
    CHECK(r.classes["Extra"].clearance == 200000.0);
    r.assignments["N"] = {"MaxPrio", "Extra"};
    // Both have priority INT_MAX; alphabetical tie-break picks Extra before MaxPrio.
    CHECK(r.values_for("N").clearance == 200000.0);
}
