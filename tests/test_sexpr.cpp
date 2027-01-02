// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>

#include "hd/sexpr.hpp"

using namespace hd;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("sexpr parses nested lists, atoms and line numbers", "[sexpr]") {
    SNode n = parse_sexpr("(kicad_pcb (version 20241229)\n (segment (start 1.5 -2e1) (layer \"F.Cu\")))");
    REQUIRE(n.is_list);
    CHECK(n.head() == "kicad_pcb");
    CHECK(n.find("version")->atom_at(1) == "20241229");
    const SNode* seg = n.find("segment");
    REQUIRE(seg);
    CHECK(seg->line == 2);
    CHECK(seg->find("start")->number_at(1) == 1.5);
    CHECK(seg->find("start")->number_at(2) == -20.0);
    CHECK(seg->find("layer")->items[1].quoted);
    CHECK(seg->find("layer")->atom_at(1) == "F.Cu");
    CHECK(n.find("missing") == nullptr);
    CHECK(n.find_all("segment").size() == 1);
    CHECK(n.size() == 3);
}

TEST_CASE("sexpr unescapes KiCad quoted strings", "[sexpr]") {
    SNode n = parse_sexpr(R"q((net 1 "a \"b\" \\c\nd\te\rf \x (g)"))q");
    CHECK(n.atom_at(2) == "a \"b\" \\c\nd\te\rf x (g)");
    const auto bytes = parse_sexpr(R"q((g "\x32\062" "\xA!\1!\42" "\x414\1012" "\a\b\f\v" "\\x32\q\x" "\xC3\251"))q");
    CHECK(bytes.atom_at(1) == "22");
    CHECK(bytes.atom_at(2) == "\n!\1!\"");
    CHECK(bytes.atom_at(3) == "A4A2");
    CHECK(bytes.atom_at(4) == "\a\b\f\v");
    CHECK(bytes.atom_at(5) == "\\x32\\qx");
    CHECK(bytes.atom_at(6) == "\xC3\xA9");
    CHECK_THROWS_AS(parse_sexpr(R"q((a "\x)q"), ParseError);
    for (const auto* invalid : {R"(\xff)", R"(\377)", R"(\x80)", R"(\xc0\x80)", R"(\xe0\x9f\xbf)",
                                R"(\xed\xa0\x80)", R"(\xf0\x8f\xbf\xbf)", R"(\xf4\x90\x80\x80)",
                                R"(\xc2)", R"(\xe2\x82)", R"(\xf0\x90\x80)", R"(\xc3X)"})
        CHECK_THROWS_AS(parse_sexpr(std::string("(a \"") + invalid + "\")"), ParseError);
    // Raw bytes, in a quoted string and in a bare word (KiCad 5 wrote names without quotes).
    for (const auto* raw : {"\xff", "A\xc3", "\xed\xa0\x80", "V\xb5"}) {
        CHECK_THROWS_WITH(parse_sexpr(std::string("(a\n\"") + raw + "\")"), Catch::Matchers::ContainsSubstring("line 2: invalid UTF-8"));
        CHECK_THROWS_WITH(parse_sexpr(std::string("(a ") + raw + ")"), Catch::Matchers::ContainsSubstring("line 1: invalid UTF-8"));
    }
    CHECK(parse_sexpr("(a \"\xc3\xa9\" \xc3\xa9)").atom_at(1) == "\xc3\xa9");
    CHECK(parse_sexpr("(a \"\xc3\xa9\" \xc3\xa9)").atom_at(2) == "\xc3\xa9");
    const auto limits = parse_sexpr(R"((a "\xc2\x80\xe0\xa0\x80\xed\x9f\xbf\xf0\x90\x80\x80\xf4\x8f\xbf\xbf"))");
    CHECK(limits.atom_at(1) == "\xc2\x80\xe0\xa0\x80\xed\x9f\xbf\xf0\x90\x80\x80\xf4\x8f\xbf\xbf");
    SNode m = parse_sexpr("(a \"x\ny\" b)");
    CHECK(m.atom_at(1) == "x\ny");
    CHECK(m.items[2].line == 2);
    SNode e = parse_sexpr("(a \"\")");
    CHECK(e.atom_at(1).empty());
    CHECK(e.items[1].quoted);
}

TEST_CASE("sexpr head of odd lists and atoms", "[sexpr]") {
    SNode n = parse_sexpr("(() x)");
    CHECK(n.head().empty());
    CHECK(n.items[0].head().empty());
    CHECK(n.items[1].head().empty());
    SNode empty = parse_sexpr("()");
    CHECK(empty.head().empty());
}

TEST_CASE("sexpr reports malformed input with a line", "[sexpr]") {
    CHECK_THROWS_WITH(parse_sexpr(""), ContainsSubstring("empty input"));
    CHECK_THROWS_WITH(parse_sexpr("   \n "), ContainsSubstring("empty input"));
    CHECK_THROWS_WITH(parse_sexpr("abc"), ContainsSubstring("expected '('"));
    CHECK_THROWS_WITH(parse_sexpr("(a (b)"), ContainsSubstring("unterminated list"));
    CHECK_THROWS_WITH(parse_sexpr("(a \"b)"), ContainsSubstring("unterminated quoted string"));
    CHECK_THROWS_WITH(parse_sexpr("(a \"b\\"), ContainsSubstring("unterminated quoted string"));
    CHECK_THROWS_WITH(parse_sexpr("(a) (b)"), ContainsSubstring("after top-level"));
    try {
        parse_sexpr("(a\n\n(b");
        FAIL("should throw");
    } catch (const ParseError& e) {
        CHECK(e.line() == 3);
    }
}

TEST_CASE("sexpr rejects absurd nesting instead of overflowing the stack", "[sexpr]") {
    std::string deep(2000, '(');
    deep += std::string(2000, ')');
    CHECK_THROWS_WITH(parse_sexpr(deep), ContainsSubstring("nesting too deep"));
    std::string ok(100, '(');
    ok += std::string(100, ')');
    CHECK_NOTHROW(parse_sexpr(ok));
}

TEST_CASE("sexpr accessors validate", "[sexpr]") {
    SNode n = parse_sexpr("(at 1 x (y))");
    CHECK_THROWS_WITH(n.atom_at(9), ContainsSubstring("missing item 9"));
    CHECK_THROWS_WITH(n.atom_at(3), ContainsSubstring("should be an atom"));
    CHECK_THROWS_WITH(n.number_at(2), ContainsSubstring("expected a number"));
    CHECK(n.number_at(1) == 1.0);
}

TEST_CASE("parse_number accepts plain decimals only", "[sexpr]") {
    double v = 0;
    CHECK(parse_number("1.25", v));
    CHECK(v == 1.25);
    CHECK(parse_number("-3e-2", v));
    CHECK(v == -0.03);
    CHECK_FALSE(parse_number("", v));
    CHECK_FALSE(parse_number("1.5mm", v));
    CHECK_FALSE(parse_number("nan", v));
    CHECK_FALSE(parse_number("inf", v));
    CHECK_FALSE(parse_number("-Infinity", v));
    CHECK_FALSE(parse_number("0x10", v));
    CHECK_FALSE(parse_number("1e999", v));
    CHECK_FALSE(parse_number(std::string(65, '1'), v));
}

namespace {
bool keep_seg(std::string_view kw) { return kw == "segment"; }
}  // namespace

TEST_CASE("sexpr can skip unwanted top-level items quickly", "[sexpr]") {
    const char* text =
        "(kicad_pcb\n"
        " (footprint \"R (1)\" (fp_text \"a \\\"q\\\" ) \\\\\" x)\n  (pad 1))\n"
        " (segment (start 1 2))\n"
        " (\"quoted head\" 1)\n"
        " (zone)\n"
        " atom)";
    SNode n = parse_sexpr(text, keep_seg);
    REQUIRE(n.size() == 6);
    const SNode& fp = n.items[1];
    CHECK(fp.skipped);
    CHECK(fp.head() == "footprint");
    CHECK(fp.size() == 1);
    CHECK(fp.line == 2);
    const SNode* seg = n.find("segment");
    REQUIRE(seg);
    CHECK_FALSE(seg->skipped);
    CHECK(seg->line == 4);  // lines still counted through the skipped item
    CHECK(seg->find("start")->number_at(2) == 2.0);
    CHECK(n.items[3].skipped);
    CHECK(n.items[3].head().empty());
    CHECK(n.items[4].head() == "zone");
    CHECK(n.items[5].atom == "atom");
    CHECK(n.find_all("footprint").size() == 1);

    CHECK_THROWS_WITH(parse_sexpr("(a (zone (x)", keep_seg), ContainsSubstring("unterminated list (opened on line 1)"));
    CHECK_THROWS_WITH(parse_sexpr("(a (zone \"x)", keep_seg), ContainsSubstring("unterminated quoted string"));
    // the same text parses fully without a filter
    CHECK_FALSE(parse_sexpr(text).items[1].skipped);
}

namespace {
bool keep_fp(std::string_view kw) { return kw == "footprint" || kw == "segment"; }
bool keep_pad(std::string_view, std::string_view kw, std::string_view raw) { return kw == "pad" || raw.find("keep") != std::string_view::npos; }
}  // namespace

TEST_CASE("sexpr filters see quotes inside an unquoted keyword", "[sexpr]") {
    const auto root = parse_sexpr(R"((root (footprint""L 1) ("footprint" 2) (footprint 3)))", keep_fp);
    REQUIRE(root.size() == 4);
    CHECK(root.items[1].skipped);
    CHECK(root.items[1].head() == R"(footprint""L)");
    CHECK(root.items[2].skipped);
    CHECK(root.items[2].head().empty());
    CHECK_FALSE(root.items[3].skipped);
}

TEST_CASE("sexpr can filter the children of chosen top-level items", "[sexpr]") {
    const char* text =
        "(kicad_pcb\n"
        " (footprint \"R\" (fp_line (a \")\")\n (b))\n  (pad 1 (at 0 0))\n  (fp_text keep) bare)\n"
        " (segment (start 1 2) (fp_line x))\n"
        " (zone (pad 2)))";
    ParseFilter f;
    f.top = keep_fp;
    f.parents[0] = "footprint";
    f.nested = keep_pad;
    SNode n = parse_sexpr(text, f);
    REQUIRE(n.size() == 4);
    const SNode& fp = n.items[1];
    CHECK_FALSE(fp.skipped);
    REQUIRE(fp.size() == 6);
    CHECK(fp.items[2].skipped);          // fp_line: rejected
    CHECK(fp.items[2].head() == "fp_line");
    CHECK(std::string_view(text).substr(fp.items[2].raw_begin, fp.items[2].raw_end - fp.items[2].raw_begin) == "(fp_line (a \")\")\n (b))");
    CHECK_FALSE(fp.items[3].skipped);    // pad: kept and built
    CHECK(fp.items[3].line == 4);        // lines counted through the skipped child
    CHECK(fp.items[3].find("at")->number_at(2) == 0.0);
    CHECK_FALSE(fp.items[4].skipped);    // kept for what its text holds
    CHECK(fp.items[5].atom == "bare");
    const SNode& seg = n.items[2];
    CHECK_FALSE(seg.items[2].skipped);   // other items' children aren't filtered
    CHECK(n.items[3].skipped);           // zone: rejected at the top
    CHECK_THROWS_WITH(parse_sexpr("(a (footprint (fp_line (x)", f), ContainsSubstring("unterminated list"));
}

TEST_CASE("sexpr reads the atoms that a list starts with", "[sexpr]") {
    SNode out[4];
    REQUIRE(leading_atoms("(property \"a \\\"b\\\" (c)\"\n  bare (at 1 2) after)", out) == 3);
    CHECK(out[0].atom == "property");
    CHECK_FALSE(out[0].quoted);
    CHECK(out[1].atom == "a \"b\" (c)");
    CHECK(out[1].quoted);
    CHECK(out[2].atom == "bare");
    CHECK(leading_atoms("(a b c d e f)", out) == 4);  // no more than there is room for
    CHECK(leading_atoms("(a)", out) == 1);
    CHECK(leading_atoms("( (a))", out) == 0);
    CHECK(leading_atoms("(a b", out) == 2);
}

TEST_CASE("large files are parsed in parallel, with the same tree and lines", "[sexpr]") {
    // Over 4 MB: parsed on several threads when the machine has them.
    std::string text = "(kicad_pcb (version 20241229)\n \"a \\\"quoted\\\"\nstring\" atom\n";
    const int n = 60000;
    for (int i = 0; i < n; ++i)
        text += " (segment (start " + std::to_string(i) + " 0) (end 1 1) (width 0.25) (layer \"F.Cu\") (net 1) (uuid \"x\"))\n";
    text += ")\n";
    REQUIRE(text.size() > (std::size_t{4} << 20));
    ParseFilter f;
    SNode root = parse_sexpr(text, f);
    REQUIRE(root.items.size() == static_cast<std::size_t>(n) + 4);
    CHECK(root.items[1].head() == "version");
    CHECK(root.items[2].atom == "a \"quoted\"\nstring");
    CHECK(root.items[3].atom == "atom");
    CHECK(root.items[4].line == 4);
    CHECK(root.items.back().line == n + 3);
    CHECK(root.items.back().find("start")->atom_at(1) == std::to_string(n - 1));
    SNode plain = parse_sexpr(text);
    REQUIRE(plain.items.size() == root.items.size());
    for (std::size_t i = 0; i < plain.items.size(); i += 997) CHECK(plain.items[i].line == root.items[i].line);

    // Malformed large files: the plain reader reports the error and its line.
    auto bad = [&](const std::string& t) { CHECK_THROWS_AS(parse_sexpr(t, f), ParseError); };
    bad(text.substr(0, text.size() - 2));                     // the top-level list never closes
    bad(text.substr(0, text.size() - 30));                    // nor does its last item
    bad(text + "(extra)");                                    // data after it
    bad("x" + text);                                          // doesn't start with '('
    bad(text.substr(0, text.size() - 2) + " \"open\n)");      // a string that never closes
    bad(text.substr(0, text.size() - 2) + " (a \"open)\n)");  // ... inside a list
    try {
        parse_sexpr(text.substr(0, text.size() - 2) + " (a)))", f);
        FAIL("expected a ParseError");
    } catch (const ParseError& e) {
        CHECK_THAT(e.what(), Catch::Matchers::ContainsSubstring("line"));
    }
}

TEST_CASE("skip_list handles deep quote-free 64-byte chunks with zero or two closing parens", "[sexpr]") {
    // Chunk 0 (bytes 0..63 after "(blob"): opens depth 2 via "(deep" then stays in depth 2.
    // Chunk 1 (bytes 64..127): 64 bytes with no ')' -> hits m_rp == 0 bulk advance.
    // Chunk 2 (bytes 128..191): starts with "))" at depth 2 with no prior '(' -> breaks out of bulk loop.
    // Tail padding ensures n - base > 64 when entering chunk 2.
    const std::string text = "(root\n (blob (deep " + std::string(121, 'a') + ")) " + std::string(80, ' ') +
                             "\n (after 1)\n)";
    SNode full = parse_sexpr(text);
    SNode skipped = parse_sexpr(text, [](std::string_view kw) { return kw != "blob"; });
    REQUIRE(skipped.items.size() == full.items.size());
    CHECK(skipped.items[1].skipped);
    CHECK(skipped.items[2].head() == "after");
    CHECK(skipped.items[2].line == full.items[2].line);
}
