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
    r.classes["HV"] = {2000000, 0, std::nullopt, 0};
    r.classes["Fine"] = {100000, 3, std::nullopt, 0};
    r.classes["Impedance"] = {std::nullopt, 1, std::nullopt, 0};  // inherits the clearance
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
    CHECK(r.clearance_for(std::string(300, 'x') + "yz") == 2000000);
    CHECK(r.clearance_for("in" + std::string(300, '1')) == 200000);  // too long to try as a regex
    CHECK(r.patterns[2].re != nullptr);

    CHECK(r.clearance_for("MAINS_L") == 2000000);
    CHECK(r.clearance_for("DDR_DQ3") == 100000);
    CHECK(r.clearance_for("DDR_CLK") == 100000);   // Impedance (priority 1) sets none: Fine applies
    CHECK(r.clearance_for("PSU_HV") == 2000000);
    CHECK(r.clearance_for("in12") == 2000000);
    CHECK(r.clearance_for("xin12") == 200000);     // regex is anchored
    CHECK(r.clearance_for("bad(regex") == 100000);
    CHECK(r.clearance_for("GND") == 200000);
    CHECK(r.clearance_for("ORPHAN") == 200000);    // unknown class: Default
    CHECK(r.clearance_for("") == 200000);          // no net: always Default
    r.assignments["DDR_DQ3"] = {"HV"};              // explicit and pattern combine; HV has priority
    CHECK(r.clearance_for("DDR_DQ3") == 2000000);
    r.min_clearance = 150000;
    CHECK(r.clearance_for("DDR_DQ4") == 150000);   // floor
    CHECK(r.max_distance() == 2000000);
    Rules plain;
    CHECK(plain.max_distance() == 500000);         // edge clearance is the largest default
}

TEST_CASE("set_class_clearance adds classes after the existing ones", "[rules]") {
    Rules r;
    r.classes["A"] = {std::nullopt, 7, std::nullopt, 0};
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

TEST_CASE("diff pair gap override", "[rules]") {
    Rules r;
    r.clearance = 200000;
    CHECK_FALSE(r.diff_pair_gap_for("USB_DP").has_value());  // Default has no gap
    r.default_diff_pair_gap = 150000;
    CHECK(r.diff_pair_gap_for("USB_DP") == 150000);
    r.assignments["USB_DP"] = {"Default"};
    CHECK(r.diff_pair_gap_for("USB_DP") == 150000);
    r.default_diff_pair_gap = 250000;  // not smaller than the clearance: no override
    CHECK_FALSE(r.diff_pair_gap_for("USB_DP").has_value());

    NetClass usb;
    usb.clearance = 200000;
    usb.diff_pair_gap = 120000;
    r.classes["USB"] = usb;
    r.assignments["USB_DP"] = {"USB"};
    CHECK(r.diff_pair_gap_for("USB_DP") == 120000);
    r.min_clearance = 130000;
    CHECK(r.diff_pair_gap_for("USB_DP") == 130000);  // floor
    r.min_clearance = 0;
    r.classes["USB"].clearance.reset();  // inherits Default clearance (200 um): 120 < 200 applies
    CHECK(r.diff_pair_gap_for("USB_DP") == 120000);
    r.assignments["USB_DP"] = {"Nowhere"};  // undefined class falls back to Default (250 >= 200)
    CHECK_FALSE(r.diff_pair_gap_for("USB_DP").has_value());
    NetClass hv;
    hv.clearance = 500000;  // omits diff_pair_gap: inherits Default (250 < 500)
    hv.priority = 0;
    r.classes["HV"] = hv;
    r.assignments["USB_DP"] = {"HV"};
    CHECK(r.diff_pair_gap_for("USB_DP") == 250000);
    // Composite class: HV (priority 0) gives clearance 500 um, USB (priority 1) gives gap 120 um.
    r.classes["USB"].priority = 1;
    r.assignments["USB_DP"] = {"HV", "USB"};
    CHECK(r.diff_pair_gap_for("USB_DP") == 120000);
    // Higher-priority class diff_pair_gap overrides lower-priority class.
    r.classes["HV"].diff_pair_gap = 300000;
    CHECK(r.diff_pair_gap_for("USB_DP") == 300000);
}
