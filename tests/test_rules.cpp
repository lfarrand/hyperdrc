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
    CHECK(wildcard_match("*AB", "ΔAAB"));
    CHECK(wildcard_match("*?B", "ΔB"));
    CHECK(wildcard_match("*Δ?", "AΔλ"));
    CHECK_FALSE(wildcard_match("*A*Z", "ΔAA"));
    CHECK_FALSE(wildcard_match("a*b*c", "aXXbYY"));
    CHECK_FALSE(wildcard_match("USB_D?", "USB_D"));
    CHECK_FALSE(wildcard_match("", "x"));
    CHECK(wildcard_match("", ""));
    CHECK_FALSE(wildcard_match("abc", "abd"));
    CHECK_FALSE(wildcard_match("abc", "abcd"));  // anchored
}

TEST_CASE("net class patterns use character boundaries and KiCad anchors", "[rules]") {
    auto matches = [](const std::string& pattern, const std::string& net) {
        Rules r;
        r.add_pattern(pattern, "Strong");
        r.set_class_clearance("Strong", 390000);
        return r.clearance_for(net) == 390000;
    };
    CHECK(matches("A|B", "AXX"));
    CHECK_FALSE(matches("A|B", "XXB"));
    CHECK_FALSE(matches("(A|B)", "AXX"));
    CHECK(matches("^A|B$", "B"));
    // The wildcard misses. The regex can skip the literal prefix or its last character.
    CHECK(matches("A|B", "B"));
    CHECK(matches("AB|AC", "AC"));
    CHECK(matches("AB?C", "AC"));
    CHECK(matches("AB*C", "AC"));
    CHECK(matches("^AB", "AB"));
    CHECK(matches(R"(A\?)", "A?"));
    // The wildcard treats the anchor and backslash as literal characters.
    CHECK(matches("^AB", "^AB"));
    CHECK(matches(R"(A\?)", R"(A\B)"));
    CHECK(matches("prefix|B", "B"));
    CHECK(matches("/bus.DQ", "/bus-DQ"));
    CHECK_FALSE(matches("/bus.DQ", "/aux-DQ"));
    CHECK(matches("name?", "nam"));
    CHECK(matches("name*", "nam"));
    CHECK(matches("name{", "name{"));
    CHECK(matches("name?", "name1"));
    CHECK(matches("A*B", "B"));
    CHECK(matches("AX[BC]", "AXB"));
    CHECK(matches("A\xc3\xa9?", "A"));
    for (const auto& net : {"AX", "A\xc3\xa9", "A\xe4\xb8\xad", "A\xf0\x9f\x9a\x80"}) {
        CHECK(matches("A?", net));
        CHECK(matches("A.", net));
        CHECK_FALSE(matches("A??", net));
        CHECK_FALSE(matches("A..", net));
        CHECK(wildcard_match("*?", net));
        CHECK_FALSE(wildcard_match("*???", net));
    }
    CHECK(matches("A\xc3\xa9.", "A\xc3\xa9\xe4\xb8\xad"));
    CHECK(matches("A[\xf0\x9f\x98\x80]", "A\xf0\x9f\x98\x80"));
    CHECK(matches("A[\xc3\x80-\xc3\xbf]", "A\xc3\x9c"));
    CHECK_FALSE(matches("A[\xc3\x80-\xc3\xbf]", "A\xe4\xb8\xad"));
    CHECK(matches("A[^a]", "A\xc3\xa9"));
    CHECK(matches("A\xc3\xa9+", "A\xc3\xa9\xc3\xa9"));
    CHECK_FALSE(matches("A.{2}", "A\xc3\xa9\xc3\xa9"));
    CHECK_FALSE(matches("A(\xc3\xa9", "A\xc3\xa9"));
    CHECK(matches("A[.]B", "A.B"));
    CHECK_FALSE(matches("A[.]B", "A\xc3\xa9" "B"));
    CHECK(matches(R"(A\.B)", "A.B"));
    CHECK_FALSE(matches(R"(A\.B)", "A\xc3\xa9" "B"));
}

TEST_CASE("net class regex escapes and the size limit use Unicode characters", "[rules]") {
    auto matches = [](const std::string& pattern, const std::string& net) {
        Rules r;
        r.add_pattern(pattern, "Strong");
        return !r.classes_of(net).empty();
    };
    const std::string name = "A\xc3\xa9";
    CHECK(matches(R"(A\101)", "AA"));
    CHECK(matches(R"(A\41)", "A!"));
    CHECK(matches(R"(A\041)", "A!"));
    CHECK(matches(R"(A\056)", "A."));
    CHECK_FALSE(matches(R"(A\056)", "Ax"));
    CHECK(matches(R"(A\351)", name));
    CHECK(matches(R"(A[\300-\377])", name));
    CHECK_FALSE(matches(R"(A[^\351])", name));
    CHECK(matches(R"(A\400)", "A\xc4\x80"));
    CHECK(matches(R"((A)\101)", "AA"));
    CHECK(matches(R"((A)\1)", "AA"));
    CHECK(matches(R"((A)(B)\2\1)", "ABBA"));
    CHECK_FALSE(matches(R"(A\\101)", "AA"));
    CHECK(matches(R"(A\xE9)", name));
    CHECK(matches(R"(A\u00e9)", name));
    CHECK(matches(R"(A\xE4\xE9)", "A\xc3\xa4\xc3\xa9"));
    CHECK_FALSE(matches(R"(A\u0100)", name));
    CHECK_FALSE(matches(R"(A\u010A)", name));
    CHECK_FALSE(matches(R"(A[\u0100-\u011F])", name));
    CHECK(matches(R"(A[^\u0100-\u011F])", name));
    CHECK_FALSE(matches(R"(A\412)", name));
    CHECK_FALSE(matches(R"(A\u0141)", "AA"));
    CHECK_FALSE(matches(R"(A[^\xE9])", name));
    CHECK(matches(R"(A[\xC0-\u00ff])", name));
    CHECK(matches(R"(A\x2e)", "A."));
    CHECK_FALSE(matches(R"(A\x2e)", name));
    CHECK(matches(R"(A\\xE9)", R"(A\xE9)"));
    CHECK_FALSE(matches(R"(A\\xE9)", name));
    CHECK_FALSE(matches(R"(A\xX9)", name));
    CHECK_FALSE(matches(R"(A\u0)", name));
    std::string net;
    for (int i = 0; i < 90; ++i) net += name;
    CHECK(matches("(A\xc3\xa9)+", net));
    CHECK(matches(net + "$", net));
    for (int i = 90; i < 128; ++i) net += name;
    CHECK(matches("(A\xc3\xa9)+", net));
    CHECK(matches("(A\xc3\xa9)+", net + name));
    CHECK_FALSE(matches("(A\xc3\xa9)+", std::string(1025, 'A')));
}

TEST_CASE("net class patterns identify skipped regexes only when needed", "[rules]") {
    const std::string name(257, 'A');
    Rules r;
    CHECK_FALSE(r.regex_unchecked(name));
    r.add_pattern(name, "Literal");
    CHECK_FALSE(r.regex_unchecked(name));
    CHECK_FALSE(r.regex_unchecked("Other"));
    r.add_pattern("A*", "Wildcard");
    CHECK_FALSE(r.regex_unchecked(name));
    r.add_pattern("A+", "Regex");
    CHECK_FALSE(r.regex_unchecked(name));
    r.add_pattern("A.+", "Unsupported");
    CHECK(r.regex_unchecked(name));
    CHECK_FALSE(r.regex_unchecked(name.substr(1)));
    r.add_pattern(name.substr(1) + "$", "Long");
    CHECK_FALSE(r.regex_unchecked(name.substr(1)));
    r.add_pattern(name + ".", "Unsupported");
    CHECK(r.regex_unchecked(name.substr(1)));
    CHECK_FALSE(r.regex_unchecked(""));
    Rules group;
    group.add_pattern("G{" + name + ".+,B}", "Bus");
    CHECK(group.regex_unchecked("C"));
    CHECK(group.bus_unchecked("G{A,B}"));
}

TEST_CASE("long net class patterns have an exact iterative subset", "[rules]") {
    auto matches = [](const std::string& pattern, const std::string& net) {
        Rules r;
        r.add_pattern(pattern, "Strong");
        CHECK_FALSE(r.regex_unchecked(net));
        CHECK_FALSE(r.bus_unchecked(net));
        return !r.classes_of(net).empty();
    };
    const std::string a(257, 'A');
    CHECK(matches("^" + a + "$", a));
    CHECK_FALSE(matches("^" + a + "$", a + "A"));
    CHECK(matches("N|A|B", a));
    CHECK(matches("N|" + a, a));
    CHECK_FALSE(matches("N|A", a));
    CHECK_FALSE(matches("N|B", a + "B"));
    CHECK(matches("A+[12]", a + "[1..2]"));
    CHECK_FALSE(matches("A+[12]", a + "[1..3]"));
    CHECK(matches("A+[12]", a + "2"));
    CHECK_FALSE(matches("A+[12]", a + "3"));
    CHECK_FALSE(matches(a + "X+", a));
    CHECK_FALSE(matches(a + "1+[12]", a + "1"));
    CHECK(matches(a + "1+[12]", a + "11"));
    CHECK(matches(a + "+", a + "+"));  // The wildcard form matches the literal plus.
    for (const std::string ch : {"A", "\xc3\xa9", "\xe4\xb8\xad", "\xf0\x9f\x98\x80"}) {
        std::string net;
        for (int i = 0; i < 1025; ++i) net += ch;
        CHECK(matches("^Q" + ch + "+$", "Q" + net));
        CHECK_FALSE(matches("Q" + ch + "+", net));
        CHECK_FALSE(matches(ch + "+", net + "X"));
        CHECK(matches("(" + net + ")+", net + net));
        CHECK_FALSE(matches("(" + net + ")+", net + ch));
    }
}

TEST_CASE("unsupported long expressions cannot certify a class", "[rules]") {
    const std::string name(257, 'A');
    for (const auto* pattern : {"A.+", "A|B+", "A|", "|A", "A+[]", "A+[0-9]", "A+]", "+",
                                ")+", "()+", "(A(B))+", "A(B)+C", "A+A+", "A\\d+", "A\n+"}) {
        CAPTURE(pattern);
        Rules r;
        r.add_pattern(pattern, "Strong");
        CHECK(r.regex_unchecked(name));
        CHECK_FALSE(r.via_drill_for(name, false));
    }
    Rules r;
    r.add_pattern("A+", "Strong");
    CHECK(r.regex_unchecked(name + "\n"));
}

TEST_CASE("unsupported wxRE_ADVANCED regex syntax fails closed without hiding valid patterns", "[rules]") {
    for (const auto* pattern : {
             "(?i:abc)", "DEF(?<=F)", "DEF(?<!X)", "I\\Q.\\E", "M(?i)m", "H[[:alpha:]]",
             "H[[.ch.]]", "H[[=a=]]", "L\\R", "\\Aabc", "abc\\Z", "abc\\z", "\\pL",
             "\\v", "\\a", "\\e", "\"\\x{41}\"", "\"\\u{0041}\"", "\\x4", "\\u004", "(*UTF)abc",
             "***:abc", "***=abc", "[]a]", "[^]a]", "[\\B]", "a++", "a*+", "a?+", "\"a{1,2}+\"",
             "\"a{2}+\"", "\"a{2,}+\"", "(?#comment)a", "(?>a)", "(?<n>a)", "(?"}) {
        CAPTURE(pattern);
        Rules r;
        r.add_pattern(pattern, "Strong");
        CHECK(r.has_unsupported_regex);
        CHECK(r.regex_syntax_unchecked("AbC"));
        CHECK_FALSE(r.regex_unchecked("AbC"));
        CHECK_FALSE(r.regex_syntax_unchecked(""));
        CHECK_FALSE(r.via_drill_for("AbC", false));
        // A bus net whose members fail syntax checks also reports bus_unchecked.
        CHECK(r.bus_unchecked("D[0..1]"));
    }
    // Wildcard match still certifies the assignment even on an unsupported regex.
    {
        Rules r;
        r.add_pattern("(?i:abc)", "Strong");
        CHECK_FALSE(r.regex_syntax_unchecked("(?i:abc)"));
        CHECK(r.classes_of("(?i:abc)") == std::vector<std::string>{"Strong"});
    }
    // Valid ECMAScript constructs, overbars, and mutually invalid regexes stay complete.
    for (const auto* ok : {
             "(?:abc)", "(?=a)abc", "(?!b)abc", "N\\x41", "P\\141", "G\\w+", "J\\d", "K\\s",
             "[\\x41][a]", "[\\u0041][a]", "\\bA\\B", "R(Ω", "~{CLK}+", "a\\{1,2}+", "a\\++", "a{1,2}?", "a+?"}) {
        CAPTURE(ok);
        Rules r;
        r.add_pattern(ok, "Strong");
        CHECK_FALSE(r.has_unsupported_regex);
        CHECK_FALSE(r.regex_syntax_unchecked("AbC"));
    }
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
    // Adding a class after INT_MAX saturates without signed overflow.
    Rules maxp;
    maxp.classes["Max"] = {1000, std::numeric_limits<int>::max(), std::nullopt, 0};
    maxp.set_class_clearance("Next", 2000);
    CHECK(maxp.classes["Next"].priority == std::numeric_limits<int>::max());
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
    r.default_diff_pair_gap = 150000;
    r.assignments["USB_DP"] = {"Nowhere"};
    CHECK(r.values_for("USB_DP").diff_pair_gap == 150000);
    r.classes["USB"].priority = 0;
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

TEST_CASE("net class patterns expand bus members as KiCad 10.0.9 does", "[rules][class_drill]") {
    auto members = [](const std::string& bus) {
        Rules r;
        r.add_pattern(bus, "C");
        std::vector<std::string> names;
        for (const auto& p : r.patterns) names.push_back(p.pattern);
        return names;
    };
    using Names = std::vector<std::string>;
    CHECK(members("D[02..0]-") == Names{"D0-", "D1-", "D2-"});
    CHECK(members("I^{2}C[1..2]P") == Names{"I^{2}C1P", "I^{2}C2P"});
    CHECK(members("~{BE[0..1]}") == Names{"~{BE0}", "~{BE1}"});
    CHECK(members("MEM{D_{[1..2]} ~{LATCH},A}") == Names{"D1", "D2", "~{LATCH}", "A"});
    CHECK(members(R"(G{"Data Bus"[1..2], Net\ One})") == Names{"Data Bus1", "Data Bus2", "Net\\ One"});
    CHECK(members(R"("Data Bus"[1..2])") == Names{"Data Bus1", "Data Bus2"});
    CHECK(members(R"(G{"Net \"A\"" A/B C})") == Names{"Net\\ \"A\"", "slash", "C"});
    CHECK(members("G{A B}tail") == Names{"A", "B"});
    CHECK(members("G{}").empty());
    for (const auto& text : {"D[1..1]", "D[2]", "D[1..2]X", "G{A B", "Q{a b{c}}", "A B[1..2]", "~{RST}", "D[0..1]}"})
        CHECK(members(text) == Names{text});
    CHECK(members("D[2147483646..2147483647]") == Names{"D2147483646", "D2147483647"});
    for (const auto& text : {"D[1..]", "D[..2]", "D[1..2", "D[0..4096]", "D[0..2147483648]", "D[3..9x]"}) {
        Rules r;
        r.add_pattern(text, "A");
        CHECK(r.bus_patterns_unchecked);
        CHECK(r.patterns.empty());
        CHECK(r.bus_unchecked("D1"));
        CHECK_FALSE(r.via_drill_for("D1", false));
    }
}

TEST_CASE("a bus inherits only the class common to every member", "[rules]") {
    Rules r;
    r.set_class_clearance("Top", 390000);
    r.set_class_clearance("Other", 220000);
    r.add_pattern("D[0..1]", "Top");
    CHECK(r.clearance_for("D[0..1]") == 390000);
    CHECK(r.clearance_for("G{D0 D1}") == 390000);
    CHECK(r.clearance_for("D[0..2]") == 200000);
    r.assignments["D0"] = {"Other"};
    CHECK(r.clearance_for("D[0..1]") == 200000);
    r.assignments["D1"] = {"Top", "Other"};
    CHECK(r.clearance_for("D[0..1]") == 390000);
    r.assignments["D[0..1]"] = {"Other"};
    CHECK(r.clearance_for("D[0..1]") == 220000);
    CHECK(r.bus_unchecked("D[0..400000]"));
}

TEST_CASE("the pattern selects the via drill in whole characters", "[class_drill][rules]") {
    auto drill = [](const std::string& pattern, const std::string& net) {
        Rules r;
        r.via_drills["Strong"] = {390000, {}, 1};
        r.via_drills["Weak"] = {220000, {}, 4};
        r.assignments[net] = {"Weak"};
        r.add_pattern(pattern, "Strong");
        return r.via_drill_for(net, false);
    };
    CHECK(drill(R"(A\351)", "A\xc3\xa9") == 390000);
    CHECK(drill("A+", std::string(257, 'A')) == 390000);
    CHECK(drill("A+", std::string(256, 'A') + "X") == 220000);
    CHECK(drill("AB+", "A" + std::string(257, 'B')) == 390000);
    CHECK(drill("AB+", "Z" + std::string(257, 'B')) == 220000);
    CHECK(drill("AB(CD)+", "AB" + std::string(130, 'C')) == 220000);
    CHECK(drill("AB+[12]", "A" + std::string(256, 'B') + "2") == 390000);
    CHECK(drill("AB+[12]", "Z" + std::string(256, 'B') + "2") == 220000);
    CHECK(drill("N|A|B", "A" + std::string(257, 'X')) == 390000);
    CHECK(drill("A.+", std::string(257, 'A')) == std::nullopt);
    CHECK_FALSE(drill("A.+", "Z" + std::string(256, 'A')));
    CHECK(drill("A*", std::string(257, 'A')) == 390000);
    CHECK(drill(R"(A\xE9)", "A\xc3\xa9") == 390000);
    CHECK(drill(R"(A\u0100)", "A\xc3\xa9") == 220000);
    std::string net;
    for (int i = 0; i < 90; ++i) net += "A\xc3\xa9";
    CHECK(drill("(A\xc3\xa9)+", net) == 390000);
    CHECK(drill("A|B", "AXX") == 390000);
    CHECK(drill("A|B", "XXB") == 220000);
    CHECK(drill("(A|B)", "AXX") == 220000);
    CHECK(drill("A?", "A\xc3\xa9") == 390000);
    CHECK(drill("A.", "A\xc3\xa9") == 390000);
    CHECK(drill("A??", "A\xc3\xa9") == 220000);
    CHECK(drill("A..", "A\xc3\xa9") == 220000);
}

TEST_CASE("only a shared member class supplies an unassigned bus", "[rules][class_drill]") {
    Rules r;
    r.via_drills["Top"] = {390000, {}, 1};
    r.via_drills["Other"] = {220000, 200000, 4};
    r.via_drills["Alpha"] = {360000, 180000, 1};
    r.add_pattern("D[0..1]", "Top");
    CHECK(r.via_drill_for("D[0..1]", false) == 390000);
    CHECK(r.via_drill_for("D[0..2]", false) == 300000);
    CHECK(r.via_drill_for("G{D0 D1}", false) == 390000);
    r.assignments["D0"] = {"Other"};
    CHECK(r.via_drill_for("D[0..1]", false) == 300000);
    r.assignments["D1"] = {"Top", "Other"};
    CHECK(r.via_drill_for("D[0..1]", false) == 390000);
    CHECK(r.via_drill_for("D[0..1]", true) == 200000);
    r.add_pattern("G{D1 D0}", "Alpha");
    CHECK(r.via_drill_for("D[0..1]", false) == 360000);
    r.assignments["D[0..1]"] = {"Other"};
    CHECK(r.via_drill_for("D[0..1]", false) == 220000);
    CHECK_FALSE(r.via_drill_for("D[0..400000]", false));
    CHECK(r.via_drill_for("", true) == 100000);
}

TEST_CASE("wxRE_ADVANCED regex constructs not supported by ECMAScript fail closed", "[rules]") {
    for (const char* pat : {
             R"(A\NX)",
             R"(A\CX)",
             R"(A[]X]X)",
             R"(A[^]Y]X)",
             R"(A[\N]X)",
             R"(A\ZX)",
             R"(A(?|X)X)",
             R"(A\GX)",
             R"(A(*MARK:foo)XX)",
             R"(~{AX{,2}})",
             R"(A[\8]X)",
             R"(A[\9]X)",
             R"(A\8X)",
             R"(A\9X)",
             R"(A\cIX)",
             R"(A[[:alpha:]]X)",
         }) {
        Rules r;
        r.add_pattern(pat, "Strong");
        INFO(pat);
        CHECK(r.regex_syntax_unchecked("AXX"));
    }
    // Unquoted { ... } is bus-expanded before regex compilation, as in KiCad 10.0.9.
    for (const char* pat : {R"(A\o{130}X)", R"(A\N{U+0058}X)", R"(AX{,2})"}) {
        Rules r;
        r.set_class_clearance("Strong", 390000);
        r.add_pattern(pat, "Strong");
        INFO(pat);
        CHECK_FALSE(r.regex_syntax_unchecked("AXX"));
        CHECK(r.clearance_for("AXX") == 200000);
    }
    // Octal escapes in character classes and valid backreferences stay supported.
    for (const char* pat : {
             R"(A[\101]X)",
             R"(U[\300-\377])",
             R"(A(X)\1)",
             R"((a)(b)(c)(d)(e)(f)(g)(h)\8)",
             R"(A\x58X)",
             R"(A\u00e9X)",
         }) {
        Rules r;
        r.add_pattern(pat, "Strong");
        INFO(pat);
        CHECK_FALSE(r.regex_syntax_unchecked("AXX"));
    }
    Rules r;
    r.set_class_clearance("Strong", 390000);
    r.add_pattern(R"(A[\101]X)", "Strong");
    CHECK(r.clearance_for("AAX") == 390000);
}

TEST_CASE("unicode regex matching keeps \\w, \\d, \\s ASCII-only across platforms", "[rules][regex]") {
    Rules r;
    r.clearance = 200000;
    r.set_class_clearance("Strong", 390000);
    r.add_pattern(R"(G\w+)", "Strong");
    r.add_pattern(R"(J\d)", "Strong");
    r.add_pattern(R"(K\s)", "Strong");
    r.add_pattern(R"(U[\300-\377])", "Strong");
    r.add_pattern(R"(W\W+)", "Strong");
    CHECK(r.clearance_for("G\xc3\xa9") == 200000);       // Gé: non-ASCII letter does not match \w
    CHECK(r.clearance_for("G1") == 390000);
    CHECK(r.clearance_for("J\xd9\xa2") == 200000);       // J٢: non-ASCII digit does not match \d
    CHECK(r.clearance_for("J2") == 390000);
    CHECK(r.clearance_for("K\xc2\xa0") == 200000);       // K<NBSP>: non-ASCII space does not match \s
    CHECK(r.clearance_for("K ") == 390000);
    CHECK(r.clearance_for("U\xc3\xa9") == 390000);       // Ué: octal range preserves code-point order
    CHECK(r.clearance_for("W\xc3\xa9") == 390000);       // Wé: non-ASCII letter matches \W
}

TEST_CASE("literal closing braces in netclass regex patterns match across stdlib implementations", "[rules][regex]") {
    Rules r;
    r.clearance = 200000;
    r.set_class_clearance("Strong", 390000);
    r.add_pattern(R"([A]\{2,3}+)", "Strong");
    r.add_pattern(R"([B]\{4}+)", "Strong");
    r.add_pattern(R"([C]\{x}+)", "Strong");
    r.add_pattern(R"((?:D)(?=P)P[[]1\])", "Strong");
    CHECK(r.clearance_for("A{2,3}") == 390000);
    CHECK(r.clearance_for("A{2,3}}") == 390000);
    CHECK(r.clearance_for("B{4}") == 390000);
    CHECK(r.clearance_for("C{x}") == 390000);
    CHECK(r.clearance_for("DP[1]") == 390000);
    CHECK(r.clearance_for("A{2,3") == 200000);
}
