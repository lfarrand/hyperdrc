// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad's text rules for names (hd/kicad_text.hpp).
#include <catch2/catch_test_macros.hpp>

#include <string>

#include "hd/kicad_text.hpp"

using namespace hd;

namespace {
std::string utf8(const char8_t* s) { return reinterpret_cast<const char*>(s); }
bool matches(const std::string& text, const std::string& mask) { return wx_matches(decode_utf8(text), decode_utf8(mask)); }
}  // namespace

TEST_CASE("UTF-8 is decoded, and bytes that are not UTF-8 stay different", "[text]") {
    CHECK(decode_utf8(utf8(u8"a\u00b5\u20ac\U0001F600")) == U"a\u00b5\u20ac\U0001F600");
    CHECK(decode_utf8("").empty());
    // A lone continuation byte, a cut sequence, an overlong form, a surrogate, a value too large.
    CHECK(decode_utf8("\x80") == std::u32string{0xDC80});
    CHECK(decode_utf8("\xE2\x82") == std::u32string{0xDCE2, 0xDC82});
    CHECK(decode_utf8("\xE0\x80\x80").size() == 3);
    CHECK(decode_utf8("\xED\xA0\x80").size() == 3);
    CHECK(decode_utf8("\xF4\x90\x80\x80").size() == 4);
    CHECK(decode_utf8("\xC0\xAF").size() == 2);
    CHECK(decode_utf8("\xFF") != decode_utf8("\xFE"));
}

TEST_CASE("lowercase follows Unicode's simple mapping", "[text]") {
    CHECK(wx_lower("R_0805 [Z]") == U"r_0805 [z]");
    CHECK(wx_lower(utf8(u8"\u00c9\u00d7\u00de")) == U"\u00e9\u00d7\u00fe");         // the multiplication sign has no case
    CHECK(wx_lower(utf8(u8"\u0100\u0101\u0102")) == U"\u0101\u0101\u0103");         // every second one
    CHECK(wx_lower(utf8(u8"\u0130\u0178\u03a9\u0416")) == U"i\u00ff\u03c9\u0436");
    CHECK(wx_lower(utf8(u8"\u00a0\u4e2d\U0001F600")) == U"\u00a0\u4e2d\U0001F600");  // no lowercase
}

TEST_CASE("filters match as wxString::Matches does", "[text]") {
    CHECK(matches("r_0805", "r_*"));
    CHECK(matches("r_0805", "r_????"));
    CHECK_FALSE(matches("r_0805", "r_???"));
    CHECK_FALSE(matches("r_0805", "r_?????"));
    CHECK(matches("r_0805", "r_0805"));
    CHECK_FALSE(matches("r_0805", "r_080"));
    CHECK_FALSE(matches("r_080", "r_0805"));
    CHECK(matches("", ""));
    CHECK(matches("", "*"));
    CHECK_FALSE(matches("", "?"));
    CHECK_FALSE(matches("a", ""));
    CHECK(matches("soic-8_3.9x4.9mm", "soic*3.9x4.9mm*"));
    CHECK(matches("abcabc", "*abc"));      // the text goes on after the first "abc": it looks again
    CHECK(matches("xabcabc", "?*abc"));
    CHECK_FALSE(matches("abcab", "*abc"));
    CHECK(matches("ab", "**b"));
    CHECK(matches("b", "*?b"));            // not a wildcard search: a ? after a * takes no character
    CHECK(matches(utf8(u8"\u00b5"), "?"));         // one character, two bytes
    // A true wildcard search accepts this one. KiCad takes the first "bc" and does not go back.
    CHECK_FALSE(matches("abcd-bcde", "a*bc?e"));
}

TEST_CASE("library ids are split and repaired as LIB_ID does", "[text]") {
    LibId id;
    REQUIRE(parse_lib_id("Resistor_SMD:R_0805", id));
    CHECK(id.library == "Resistor_SMD");
    CHECK(id.item == "R_0805");
    CHECK(id.format() == "Resistor_SMD:R_0805");
    REQUIRE(parse_lib_id("R_0805", id));
    CHECK(id.library.empty());
    CHECK(id.format() == "R_0805");
    REQUIRE(parse_lib_id(":R", id));
    CHECK(id.format() == "R");
    REQUIRE(parse_lib_id("L:a:b<c>\\\"d", id));
    CHECK(id.item == "a_b_c___d");
    REQUIRE(parse_lib_id("", id));
    CHECK(id.format().empty());
    CHECK_FALSE(parse_lib_id("a\\b:c", id));
    CHECK_FALSE(parse_lib_id("a\tb:c", id));
}

TEST_CASE("stacked pin numbers expand as in KiCad", "[text]") {
    const PinNumbers plain("A1");
    CHECK_FALSE(plain.stacked());
    CHECK(plain.contains("A1"));
    CHECK_FALSE(plain.contains("A"));

    const PinNumbers p("[1, 3-5,,A9-A11,B]");
    CHECK(p.stacked());
    for (const char* n : {"1", "3", "4", "5", "A9", "A10", "A11", "B", "[1, 3-5,,A9-A11,B]"}) CHECK(p.contains(n));
    for (const char* n : {"2", "6", "A8", "A12", "A010", "03", "", "b", "A"}) CHECK_FALSE(p.contains(n));
    CHECK(PinNumbers("[0-1]").contains("0"));

    // One bad range and KiCad drops the notation: only the text itself is a number.
    for (const char* bad : {"[1,5-3]", "[1,A1-B2]", "[1,A-B]", "[1,2-]", "[1,-2]", "[]", "[ ]", "[1", "1]", "x[1]",
                            "[1,1-99999999999999999999]"}) {
        INFO(bad);
        const PinNumbers q(bad);
        CHECK_FALSE(q.stacked());
        CHECK_FALSE(q.contains("1"));
        CHECK(q.contains(bad));
    }
}

TEST_CASE("old overbars become the new notation", "[text]") {
    CHECK(new_overbar_notation("RESET") == "RESET");
    CHECK(new_overbar_notation("~") == "~");
    CHECK(new_overbar_notation("~RESET~") == "~{RESET}");
    CHECK(new_overbar_notation("~RESET") == "~{RESET}");
    CHECK(new_overbar_notation("~CS~/A ~B C") == "~{CS}/A ~{B} C");
    CHECK(new_overbar_notation("a~~b") == "a~b");
    CHECK(new_overbar_notation("~{RESET}") == "~{RESET}");  // already new
    CHECK(new_overbar_notation("a~~{b") == "a~~{b");
    CHECK(new_overbar_notation("(~A)") == "(~{A})");
}
