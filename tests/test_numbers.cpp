// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>

#include "board_number.hpp"
#include "hd/board.hpp"
#include "hd/sexpr.hpp"

using namespace hd;

namespace {
// Compare the two conversions with the old double calculation. Test the sign
// separately because equal zeros can give different text in a report.
void compare_number(const char* text, double mm) {
    double number = 0, nm = 0;
    if (!parse_number(text, number) || number != mm || std::signbit(number) != std::signbit(mm))
        FAIL("double differs for " << text);
    const auto status = parse_coord(text, nm);
    if (std::abs(mm) > 1e6) {
        if (status != CoordStatus::OutOfRange) FAIL("range check failed for " << text);
        return;
    }
    const double expected = std::round(mm * 1e6);
    if (status != CoordStatus::Ok || nm != expected || std::signbit(nm) != std::signbit(expected))
        FAIL("nm differs for " << text << ", expected " << expected << ", got " << nm);
}

int compare_atoms(const SNode& node) {
    if (node.is_list) {
        int count = 0;
        for (const auto& child : node.items) count += compare_atoms(child);
        return count;
    }
    if (node.quoted || node.atom.empty()) return 0;
    const char* text = node.atom.c_str();
    char* end;
    double mm = std::strtod(text, &end);
    if (end != text + node.atom.size() || !std::isfinite(mm)) return 0;
    compare_number(text, mm);
    return 1;
}
}  // namespace

TEST_CASE("coordinates match strtod at limits and half nanometres", "[numbers]") {
    for (const char* text : {"0", "-0", "+0.", "-.0", ".000001", "-.5", "+.02", "000001.", "001.002003",
                             "0.00000049999999999", "0.0000005", "-0.0000005", "0.0000005000000001",
                             "0.0001245", "-0.0001245", "-1.2345675", "999999.9999995", "1e-6", "+1.E+3",
                             "-.5E-6", "-0e999", "1e-307", "1.7976931348623157e308", "1000000", "-1000000.000000",
                             "1000000.000001", "-1000000.0000001", "10000009.999999", "100000001e-3",
                             "18446744073709551616", "9999999999999999999999999999999999999999999999999999999999999999"}) {
        char* end;
        double mm = std::strtod(text, &end);
        REQUIRE(*end == '\0');
        compare_number(text, mm);
    }
    const std::string padded = std::string(63, '0') + "1";
    compare_number(padded.c_str(), 1);
}

TEST_CASE("invalid numbers do not change the result", "[numbers]") {
    auto invalid = [](std::string_view text) {
        CAPTURE(text);
        double out = 42;
        CHECK_FALSE(parse_number(text, out));
        CHECK(out == 42);
        CHECK(parse_coord(text, out) == CoordStatus::Invalid);
        CHECK(out == 42);
    };
    for (const char* text : {"", " ", "+", "-", ".", "+.", "-.", "+-1", "--1", "++1", " 1", "1 ", "1 2", "1..",
                             "1e", "1e+", "1.e--5", ".e2", "1,2", "0x10", "NaN", "-inf", "1e309", "1e-999",
                             "1e-320", "1.234567mm", "100000000000000000000x"})
        invalid(text);
    invalid(std::string(65, '0'));
    invalid(std::string_view("1\0", 2));
}

TEST_CASE("ten million random decimals match strtod", "[numbers]") {
    std::mt19937_64 random(31);
    for (int i = 0; i < 10000000; ++i) {
        char text[32];
        char* p = text;
        if (i % 3) *p++ = i % 3 == 1 ? '-' : '+';
        // Reserve room for the point, up to seven digits and the terminator.
        const auto integer = std::to_chars(p, text + sizeof(text) - 9, random() % 1000000);
        if (integer.ec != std::errc{}) FAIL("integer part did not fit");
        p = integer.ptr;
        *p++ = '.';
        auto digits = random();
        for (int j = 0; j < i % 7; ++j) {
            *p++ = static_cast<char>('0' + digits % 10);
            digits /= 10;
        }
        *p = '\0';
        compare_number(text, std::strtod(text, nullptr));
        // Also try a seventh digit on a sample of the six-place decimals.
        if (i % 70 == 6) {
            *p++ = static_cast<char>('0' + digits % 10);
            *p = '\0';
            compare_number(text, std::strtod(text, nullptr));
        }
    }
    SUCCEED();
}

TEST_CASE("each number in the fixture boards matches strtod", "[numbers]") {
    int count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(std::string(HD_SOURCE_DIR) + "/tests/kicad")) {
        if (entry.path().extension() != ".kicad_pcb") continue;
        INFO(entry.path().string());
        std::ifstream file(entry.path());
        REQUIRE(file);
        std::string text{std::istreambuf_iterator<char>(file), {}};
        if (entry.path().filename() == "legacy_teardrop.kicad_pcb") {
            // The board reader repairs KiCad 9's missing bracket. The raw S-expression reader must reject it.
            CHECK_THROWS_AS(parse_sexpr(text), ParseError);
            CHECK(read_board(text).tracks.size() == 2);
            const auto at = text.find(")filter_ratio ");
            REQUIRE(at != std::string::npos);
            text.insert(at + 1, "(");
        }
        count += compare_atoms(parse_sexpr(text));
    }
    CHECK(count > 1000);
}

TEST_CASE("six-place fill decimals validate every digit and keep whole nanometres", "[numbers]") {
    const auto board = [](const std::string& x, const std::string& y) {
        return read_board("(kicad_pcb (zone (layer F.Cu) (filled_polygon (layer F.Cu) (pts (xy " +
                          x + " " + y + ") (xy 0 1) (xy 1 0)))))");
    };
    for (const std::string x : {"12.345678", "123.456789", "999.999999", "001.000005", "12.3456789", "12.345678e1"}) {
        const auto b = board(x, x);
        double expected = 0;
        REQUIRE(parse_coord(x, expected) == CoordStatus::Ok);
        const auto& box = b.zones.at(0).fills.at(0).poly.box();
        CHECK(box.maxx == expected);
        CHECK(box.maxy == expected);
    }
    for (const std::string x : {"12.345678", "123.456789"}) {
        for (std::size_t i = 0; i < x.size(); ++i) {
            for (char c : {'/', ':', '\xff'}) {
                auto bad = x;
                bad[i] = c;
                CHECK_THROWS_WITH(board(bad, "12.345678"), Catch::Matchers::ContainsSubstring("bad coordinate"));
            }
        }
    }
}

TEST_CASE("the board and fill readers use the same conversion", "[numbers]") {
    Board b = read_board(R"((kicad_pcb
        (segment (start -.000001 +1.) (end 5e-7 1.0000005) (width .25) (layer "F.Cu"))
        (zone (layer "F.Cu") (fill yes)
          (filled_polygon (layer "F.Cu") (pts (xy -.000001 +1.) (xy 5e-7 1.0000005) (xy 2 0))))))");
    REQUIRE(b.tracks.size() == 1);
    CHECK(b.tracks[0].a.x == -1);
    CHECK(b.tracks[0].a.y == 1000000);
    CHECK(b.tracks[0].b.x == 1);
    CHECK(b.tracks[0].b.y == 1000001);
    REQUIRE(b.zones.size() == 1);
    REQUIRE(b.zones[0].fills.size() == 1);
    CHECK(b.zones[0].fills[0].poly.box().minx == -1);
    CHECK(b.zones[0].fills[0].poly.box().maxy == 1000001);
    CHECK_THROWS_WITH(read_board("(kicad_pcb (segment (start 0\n +-1) (end 1 1) (width 1) (layer F.Cu)))"),
                      Catch::Matchers::ContainsSubstring("line 2: 'start' expected a number, got '+-1'"));
    CHECK_THROWS_WITH(read_board("(kicad_pcb (segment (start -1000000.000001 0) (end 1 1) (width 1) (layer F.Cu)))"),
                      Catch::Matchers::ContainsSubstring("'start' value out of range"));
    for (const std::string bad : {"+-1", "1e+", "1000000.0000001", "1e999"})
        CHECK_THROWS_WITH(read_board("(kicad_pcb (zone (layer F.Cu) (filled_polygon (layer F.Cu) (pts (xy " +
                                     bad + " 1)))))"), Catch::Matchers::ContainsSubstring("bad coordinate"));
}
