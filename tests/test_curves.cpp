// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include "hd/polyset.hpp"

namespace {
using namespace hd::polyset;

Point read_point(std::istream& in) {
    Point p;
    in >> p.x >> p.y;
    return p;
}

PolySet convert(std::istream& in) {
    std::string kind;
    int error = 0, outside = 0, width = 0;
    in >> kind >> error >> outside;
    const CurveOptions opt{error, outside ? ErrorSide::Outside : ErrorSide::Inside};
    const Point a = read_point(in);
    if (kind == "circle") {
        in >> width;
        return {{circle(a, width, opt), {}}};
    }
    const Point b = read_point(in);
    if (kind == "oval") {
        in >> width;
        return oval(a, b, width, opt);
    }
    if (kind == "rect") {
        double degrees = 0;
        int inflate = 0;
        in >> width >> degrees >> inflate;
        return {{round_rect(a, b, width, degrees, opt, inflate), {}}};
    }
    const Point c = read_point(in);
    if (kind == "arc" || kind == "chain") {
        in >> width;
        if (kind == "arc") return stroke_arc(a, b, c, width, opt);
        return {{arc_chain(a, b, c, width, error), {}}};
    }
    const Point d = read_point(in);
    in >> width;
    if (kind == "stroke") return stroke_bezier(a, b, c, d, width, opt);
    if (kind == "bezier") return {{bezier(a, b, c, d, error), {}}};
    throw std::invalid_argument("unknown curve in test data");
}
}  // namespace

TEST_CASE("curve vertices in pcbnew 10.0.9 order", "[polyset][curves]") {
    std::ifstream data(std::filesystem::path(__FILE__).parent_path() / "kicad" / "curve_points.txt");
    REQUIRE(data);
    int cases = 0;
    for (std::string line; std::getline(data, line);) {
        ++cases;
        CAPTURE(cases);
        std::istringstream in(line);
        auto actual = convert(in);
        std::size_t paths = 0;
        REQUIRE(in >> paths);
        CHECK(actual.size() == paths);
        for (std::size_t j = 0; j < paths; ++j) {
            std::size_t n = 0;
            REQUIRE(in >> n);
            Ring expected;
            for (std::size_t i = 0; i < n; ++i) expected.push_back(read_point(in));
            REQUIRE(in);
            if (j >= actual.size()) continue;
            CHECK(actual[j].holes.empty());
            const auto& got = actual[j].outline;
            CHECK(got.size() == n);
            for (std::size_t i = 0; i < std::min(n, got.size()); ++i) {
                if (got[i] == expected[i]) continue;
                CAPTURE(j, i, expected[i].x, expected[i].y, got[i].x, got[i].y);
                CHECK(got[i] == expected[i]);
                break;
            }
        }
        CHECK((in >> std::ws).eof());
    }
    CHECK(cases == 100);
}

TEST_CASE("curve limits, closure and the side of the error", "[polyset][curves]") {
    CHECK(circle({}, 0) == Ring{{0, 0}});
    CHECK(circle({}, 1000, copper_sliver).size() == 9);
    CHECK(circle({}, 1000, copper_sliver, 16).size() == 17);
    CHECK(circle({}, 1000, copper_sliver, 17).size() == 25);
    CHECK(circle({}, 5000, {0, ErrorSide::Inside}) == circle({}, 5000, {1, ErrorSide::Inside}));
    const auto inside = circle({}, 100000, copper_sliver);
    const auto outside = circle({}, 100000, {20000, ErrorSide::Outside});
    CHECK(inside.front() == inside.back());
    CHECK(inside.front().x < 100000);
    CHECK(outside.front().x == 100000);
    CHECK(oval({}, {200, 200}, 0).empty());
    CHECK(oval({}, {200, 200}, 2000, {}, 16) != oval({}, {200, 200}, 2000));
    CHECK(stroke_arc({}, {20, 0}, {10, 0}, 12) == oval({}, {10, 0}, 12));
    CHECK(stroke_arc({}, {10, 0}, {}, 12) == oval({}, {}, 12));
    CHECK(stroke_arc({}, {5, 1}, {10, 0}, 11) == oval({}, {10, 0}, 12));
    CHECK(stroke_arc({}, {10, 50}, {80, 20}, 18, connection_width) ==
          stroke_arc({80, 20}, {10, 50}, {}, 18, connection_width));
    CHECK(arc_chain({}, {}, {}, 0) == Ring{{0, 0}});
    CHECK(arc_chain({}, {10, 1}, {100, 0}, 0, 10) == Ring{{0, 0}, {100, 0}});
    const auto full = arc_chain({9000, 0}, {-9000, 0}, {9000, 0}, 0, 500);
    CHECK(full.size() > 8);
    CHECK(full.front() == full.back());
    CHECK(bezier({}, {}, {}, {}, 0) == Ring{{0, 0}});
    CHECK(bezier({}, {0, 10000}, {10000, 10000}, {10000, 0}, -1) ==
          bezier({}, {0, 10000}, {10000, 10000}, {10000, 0}, 10));
    CHECK_THROWS_AS(circle({}, -1), std::invalid_argument);
    CHECK_THROWS_AS(circle({}, 1000, {}, -1), std::invalid_argument);
    CHECK_THROWS_AS(circle({INT32_MAX, 0}, 4000), std::overflow_error);
    CHECK_THROWS_AS(oval({}, {}, -1), std::invalid_argument);
    CHECK_THROWS_AS(stroke_bezier({}, {}, {}, {}, -1), std::invalid_argument);
    CHECK_THROWS_AS(stroke_arc({}, {}, {}, -1), std::invalid_argument);
    CHECK_THROWS_AS(arc_chain({}, {}, {}, -1), std::invalid_argument);
    CHECK_THROWS_AS(arc_chain({INT32_MIN, 0}, {}, {INT32_MAX, 0}, 1), std::overflow_error);
    CHECK_THROWS_AS(round_rect({}, {1, 2}, 20, 0), std::invalid_argument);
    CHECK_THROWS_AS(round_rect({}, {1000, 4000}, 20, 0, {}, INT32_MAX), std::overflow_error);
}

// pcbnew 10.0.9 reports an overflow for both inputs. Keep them out of
// the reference generator so an assertion dialog cannot stop that job.
TEST_CASE("arc conversion at the limits of KiCad integer arithmetic", "[polyset][curves]") {
    // A collinear arc from fuzz_polyset. CalcArcCenter puts its centre
    // near INT_MAX. Half the width then puts the outer radius above it.
    CHECK_THROWS_AS(arc_chain({0, 140000}, {0, 40000}, {0, 319435}, 12750, 5200), std::overflow_error);
    const CurveOptions outside{1, ErrorSide::Outside};
    const auto thin = stroke_arc({}, {200001, 199999}, {100001, 100000}, 20, outside);
    REQUIRE(thin.size() == 1);
    CHECK(thin.front().outline == Ring{{-7, 7}, {-10, 5}, {-11, -2}, {-8, -8}, {-2, -11}, {5, -10}, {7, -7},
                                       {16674, 16660}, {50008, 49993}, {83341, 83326}, {100008, 99993},
                                       {100011, 99995}, {100012, 100002}, {100009, 100008}, {100003, 100011},
                                       {99996, 100010}, {99994, 100007}, {66660, 66674}, {33327, 33340}, {-7, 7}});
    const Point a{INT32_MAX - 100, -1000}, b{INT32_MAX - 100, 1000};
    const auto overflow = stroke_arc(a, {INT32_MAX, 0}, b, 20, outside);
    REQUIRE(overflow.size() == 1);
    const auto& ring = overflow.front().outline;
    REQUIRE(ring.size() == 20);
    CHECK(ring.front() == a);
    CHECK(ring[1] == b);
    CHECK(ring.back() == Point{2147483537, -998});
    CHECK_FALSE(round_rect({}, {18, 12}, 1, 0, connection_width).empty());
}
