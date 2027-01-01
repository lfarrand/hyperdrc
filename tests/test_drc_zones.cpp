// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Zones: the reader (outline, fills, flags, rule areas) and the checks KiCad makes against a
// zone's fill (items, holes, the outline, other zones, teardrops).
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/report.hpp"
#include "hd/sexpr.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {

Rules rules0() {
    Rules r;
    r.clearance = 200000;
    r.hole_to_hole = 0;
    r.hole_clearance = 0;
    r.edge_clearance = 0;
    return hd::test::ignore_dangling(r);
}

std::vector<std::vector<std::string>> names(const Board& b) {
    std::vector<std::vector<std::string>> out;
    for (const auto& l : b.copper_layers) out.push_back({l});
    return out;
}

std::size_t count(const DrcResult& r, const std::string& type) {
    return static_cast<std::size_t>(
        std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return v.type == type; }));
}

DrcResult check(const Board& b, const Rules& r, int threads = 1) {
    DrcOptions o;
    o.threads = threads;
    o.propagate_nets = false;
    return run_drc(b, r, o);
}

std::string pts(std::initializer_list<std::pair<double, double>> p) {
    std::string s = "(pts";
    for (auto [x, y] : p) s += " (xy " + std::to_string(x) + " " + std::to_string(y) + ")";
    return s + ")";
}

std::string square(double x0, double y0, double x1, double y1) { return pts({{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}); }

// A filled zone (KiCad 10 style: net by name) with one fill on `layer` equal to `fill`.
std::string zone(const std::string& net, const std::string& layer, const std::string& fill, const std::string& extra = "",
                 const std::string& uuid = "z") {
    return "(zone (net \"" + net + "\") (net_name \"" + net + "\") (layer \"" + layer + "\") (uuid \"" + uuid + "\") " + extra +
           " (hatch edge 0.5) (fill yes (thermal_gap 0.5)) (polygon " + fill + ") (filled_polygon (layer \"" + layer + "\") " +
           fill + "))";
}

bool has_note(const Board& b, const std::string& text) {
    return std::any_of(b.notes.begin(), b.notes.end(), [&](const std::string& n) { return n.find(text) != std::string::npos; });
}

}  // namespace

TEST_CASE("zones: net, layers, flags, outline and fills", "[board][zone]") {
    Pcb p(false, 2);
    p.raw(R"X((zone (net "GND") (net_name "GND") (layers "F.Cu" "In1.Cu") (uuid "z1") (name "pour") (priority 3)
        (connect_pads (clearance 0.4)) (fill yes (thermal_gap 0.5))
        (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10) (xy 0 10)))
        (filled_polygon (layer "F.Cu") (pts (xy 1 1) (xy 9 1) (xy 9 9) (xy 1 9)))
        (filled_polygon (layer In1.Cu) (island) (pts (xy 2 2) (xy 8 2)
           (xy 8 8)))
        (filled_polygon (layer "F.SilkS") (pts (xy 1 1) (xy 9 1) (xy 9 9)))
        (filled_polygon (layer "B.Cu") (pts (xy 1 1) (xy 9 1)))))X");
    p.raw(R"X((zone (net 0) (net_name "+5V") (layer "B.Cu") (uuid "z2") (attr (teardrop (type padvia)))
        (fill (thermal_gap 0.5)) (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1)))))X");
    p.raw(R"X((zone (net 0) (net_name "") (layers "F&B.Cu") (uuid "ra") (name "keep")
        (keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour not_allowed) (footprints not_allowed))
        (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1)))))X");
    p.raw(R"X((zone (net 0) (layer "F.Cu") (filled_areas_thickness yes) (fill yes)
        (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))) (filled_polygon (layer "F.Cu") (pts (xy 0 0) (xy 1 0) (xy 1 1)))
        (fill_segments (layer "F.Cu") (pts (xy 0 0) (xy 1 0)))))X");
    Board b = read_board(p.str());
    REQUIRE(b.zones.size() == 4);

    const Zone& z = b.zones[0];
    CHECK(z.net == b.net_id("GND"));
    CHECK(z.layers == 0b011u);  // F.Cu, In1.Cu
    CHECK(z.name == "pour");
    CHECK(z.uuid == "z1");
    CHECK(z.priority == 3);
    REQUIRE(z.clearance);
    CHECK(*z.clearance == Approx(400000));
    CHECK(z.filled);
    CHECK_FALSE(z.rule_area);
    CHECK_FALSE(z.teardrop);
    CHECK(z.footprint == -1);
    REQUIRE(z.outline.size() == 1);
    CHECK(z.outline[0].size() == 4);
    CHECK(z.outline[0][2].x == Approx(10e6));
    // The silkscreen fill and the two-point fill are dropped.
    REQUIRE(z.fills.size() == 2);
    CHECK(z.fills[0].layer == 0);
    CHECK(z.fills[0].poly.box().minx == Approx(1e6));
    CHECK(z.fills[0].poly.box().maxy == Approx(9e6));
    CHECK(z.fills[1].layer == 1);  // an unquoted layer name, points across lines
    CHECK(z.fills[1].poly.box().maxx == Approx(8e6));

    const Zone& t = b.zones[1];
    CHECK(t.net == b.net_id("+5V"));  // net 0 with a net name: the name wins
    CHECK(t.teardrop);
    CHECK_FALSE(t.filled);  // (fill ...) without yes
    CHECK(t.layers == (1u << 3));  // B.Cu is last in stack order

    const Zone& ra = b.zones[2];
    CHECK(ra.rule_area);
    CHECK(ra.net == 0);
    CHECK(ra.layers == 0b1001u);
    CHECK(ra.no_tracks);
    CHECK(ra.no_vias);
    CHECK_FALSE(ra.no_pads);
    CHECK(ra.no_pours);
    CHECK(ra.no_footprints);

    CHECK(b.zones[3].thick_outline);
    CHECK_FALSE(has_note(b, "rule areas"));
    CHECK(has_note(b, "1 zones not filled: not checked"));
    CHECK(has_note(b, "zone filled with segments (pre-KiCad-6) not checked"));
    CHECK(has_note(b, "zone fill drawn with a thick outline (pre-KiCad-6) read without it"));
    CHECK(zones_not_checked(b) == 1);  // the teardrop isn't filled; rule areas are checked
}

TEST_CASE("zones: outlines with arcs are read as chords", "[board][zone]") {
    Pcb p;
    p.raw("(zone (net 0) (layer \"F.Cu\") (uuid \"r\") (keepout (tracks not_allowed)) (polygon (pts (xy 0 0) (xy 10 0) "
          "(arc (start 10 0) (mid 15 5) (end 10 10)) (xy 0 10))))");
    Board b = read_board(p.str());
    REQUIRE(b.zones.size() == 1);
    REQUIRE(b.zones[0].outline.size() == 1);
    const auto& ring = b.zones[0].outline[0];
    CHECK(ring.size() > 10);
    double right = 0;
    for (Vec v : ring) right = std::max(right, v.x);
    CHECK(right == Approx(15e6).margin(20));
}

TEST_CASE("zones: arcs either way round are sampled from start to end", "[board][zone]") {
    for (const char* arc : {"(arc (start 10 0) (mid 15 5) (end 10 10))", "(arc (start 10 0) (mid 5 5) (end 10 10))"}) {
        Pcb p;
        p.raw(std::string("(zone (net 0) (layer \"F.Cu\") (uuid \"r\") (keepout (tracks not_allowed)) (polygon (pts (xy 10 -5) ") +
              arc + " (xy 10 15))))");
        Board b = read_board(p.str());
        REQUIRE(b.zones.size() == 1);
        const auto& ring = b.zones[0].outline[0];
        REQUIRE(ring.size() > 10);
        // No jump across the chord: consecutive points along the arc stay close together.
        double worst = 0;
        for (std::size_t i = 2; i + 2 < ring.size(); ++i) worst = std::max(worst, length(ring[i] - ring[i - 1]));
        INFO(arc);
        CHECK(worst < 0.5e6);
    }
}

TEST_CASE("zones: a bad fill coordinate is an error, a fill without points is dropped", "[board][zone]") {
    Pcb bad;
    bad.raw(zone("GND", "F.Cu", "(pts (xy 0 nope) (xy 1 0) (xy 1 1))"));
    CHECK_THROWS_AS(read_board(bad.str()), ParseError);
    Pcb huge;
    huge.raw(zone("GND", "F.Cu", "(pts (xy 0 1e30) (xy 1 0) (xy 1 1))"));
    CHECK_THROWS_AS(read_board(huge.str()), ParseError);
    Pcb empty;
    empty.raw("(zone (net 1) (layer \"F.Cu\") (fill yes) (filled_polygon (layer \"F.Cu\")) (filled_polygon (layer \"F.Mask\") (pts (xy 0 0) (xy 1 0) (xy 1 1))) (filled_polygon (pts)))");
    Board b = read_board(empty.str());
    REQUIRE(b.zones.size() == 1);
    CHECK(b.zones[0].fills.empty());  // no points; not on copper
    // In a fill that needs a full parse (no layer, or escapes in its name), the error has the line in the file.
    for (const char* layer : {"", "(layer \"F\\x2eCu\")"}) {
        Pcb p;
        p.raw("\n\n(zone (net 1) (layer \"F.Cu\") (fill yes) (filled_polygon " + std::string(layer) + " (pts (xy 0 nope) (xy 1 0) (xy 1 1))))");
        const std::string text = p.str();
        const auto line = 1 + std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(text.find("nope")), '\n');
        try {
            read_board(text);
            FAIL("no error");
        } catch (const ParseError& e) {
            CHECK(std::string(e.what()).find("line " + std::to_string(line)) != std::string::npos);
        }
    }
}

TEST_CASE("zones in footprints: outline in board coordinates before KiCad 11, placed after", "[board][zone]") {
    const std::string body = R"X((footprint "L:Z" (layer "F.Cu") (at 10 20) (property "Reference" "Z1")
        (zone (net 0) (layer "F.Cu") (uuid "fz") (fill yes) (polygon (pts (xy 1 0) (xy 2 0) (xy 2 1)))
          (filled_polygon (layer "F.Cu") (pts (xy 1 0) (xy 2 0) (xy 2 1))))))X";
    Pcb old;
    old.raw(body);
    Board b = read_board(old.str());
    REQUIRE(b.zones.size() == 1);
    CHECK(b.zones[0].footprint == 0);
    CHECK(b.zones[0].outline[0][0].x == Approx(1e6));
    REQUIRE(b.zones[0].fills.size() == 1);
    CHECK(b.zones[0].fills[0].poly.box().minx == Approx(1e6));  // fills are always in board coordinates

    std::string text = old.str();
    text.replace(text.find("20241229"), 8, "20260616");
    Board n = read_board(text);
    REQUIRE(n.zones.size() == 1);
    CHECK(n.zones[0].outline[0][0].x == Approx(11e6));
    CHECK(n.zones[0].outline[0][0].y == Approx(20e6));
}

TEST_CASE("zone fill against tracks: clearance, never a short, own net exempt", "[drc][zone]") {
    auto run = [](const std::string& track_net, double y, const std::string& extra = "", const std::string& layer = "F.Cu") {
        Pcb p(false);
        p.raw(zone("+5V", "F.Cu", square(0, 0, 10, 10), extra, "pour"));
        p.segment(2, y, 8, y, 0.2, layer, track_net, "t");
        Board b = read_board(p.str());
        return std::make_pair(b, check(b, rules0()));
    };
    {
        auto [b, r] = run("GND", 10.25);  // 0.15 mm from the fill
        REQUIRE(r.violations.size() == 1);
        const Violation& v = r.violations[0];
        CHECK(v.type == "clearance");
        CHECK(v.actual == Approx(150000).margin(1));
        CHECK(v.required == Approx(200000));
        CHECK(v.layer == 0);
        CHECK((v.items[0].kind == ItemKind::Zone || v.items[1].kind == ItemKind::Zone));
        CHECK_THAT(describe(b, v), ContainsSubstring("zone"));
    }
    {
        auto [b, r] = run("GND", 5);  // over the pour: clearance with nothing to spare, not a short
        REQUIRE(r.violations.size() == 1);
        CHECK(r.violations[0].type == "clearance");
        CHECK(r.violations[0].actual == 0);
    }
    CHECK(run("+5V", 5).second.violations.empty());           // its own net
    CHECK(run("GND", 10.35).second.violations.empty());       // 0.25 mm away
    CHECK(run("GND", 5, "", "B.Cu").second.violations.empty());  // another layer
    {
        // The zone's own clearance raises the requirement.
        auto [b, r] = run("GND", 10.4, "(connect_pads (clearance 0.5))");
        REQUIRE(r.violations.size() == 1);
        CHECK(r.violations[0].required == Approx(500000));
    }
}

TEST_CASE("a no-net pour is checked against no-net items", "[drc][zone]") {
    Pcb p(false);
    p.raw("(zone (net 0) (layer \"F.Cu\") (uuid \"z\") (fill yes) (polygon " + square(0, 0, 10, 10) + ") (filled_polygon (layer \"F.Cu\") " +
          square(0, 0, 10, 10) + "))");
    p.segment(2, 5, 8, 5, 0.2, "F.Cu", "", "t");
    Board b = read_board(p.str());
    DrcResult r = check(b, rules0());
    CHECK(count(r, "clearance") == 1);
}

TEST_CASE("zone fill against holes and the board outline", "[drc][zone]") {
    Pcb p(false);
    p.edge_rect(-5, -5, 30, 30);
    p.raw(zone("+5V", "F.Cu", square(-5, -5, 10, 10), "", "pour"));  // touches the outline on two sides
    p.via(5, 10.6, 0.6, 0.3, "GND");  // copper 0.3 mm away, hole 0.45 mm
    Board b = read_board(p.str());
    Rules r = rules0();
    r.hole_clearance = 500000;
    r.edge_clearance = 300000;
    DrcResult res = check(b, r);
    CHECK(count(res, "clearance") == 0);
    CHECK(count(res, "hole_clearance") == 1);
    CHECK(count(res, "copper_edge_clearance") == 1);  // one outline finding per zone and layer

    r.hole_clearance = 0;  // hole clearance 0: not tested
    CHECK(count(check(b, r), "hole_clearance") == 0);
}

TEST_CASE("pours of two nets: compared by their edges, only when their boxes meet", "[drc][zone]") {
    auto run = [](const std::string& second, const std::string& net2 = "+5V") {
        Pcb p(false);
        p.raw(zone("GND", "F.Cu", square(0, 0, 10, 10), "", "a"));
        p.raw(zone(net2, "F.Cu", second, "", "b"));
        Board b = read_board(p.str());
        return check(b, rules0());
    };
    // An L around the square, 0.1 mm from it: the boxes meet.
    const std::string ell = pts({{10.1, 0}, {20, 0}, {20, 20}, {0, 20}, {0, 10.1}, {10.1, 10.1}});
    DrcResult r = run(ell);
    REQUIRE(count(r, "clearance") == 1);
    CHECK(r.violations[0].actual == Approx(100000).margin(1));
    CHECK(r.violations[0].items[0].kind == ItemKind::Zone);
    CHECK(r.violations[0].items[1].kind == ItemKind::Zone);
    CHECK(run(ell, "GND").violations.empty());                     // the same net
    CHECK(run(square(10.1, 0, 20, 10)).violations.empty());        // 0.1 mm apart, boxes apart: KiCad skips them
    CHECK(run(square(2, 2, 8, 8)).violations.empty());             // one inside the other, edges far apart
    CHECK(count(run(square(5, 5, 15, 15)), "clearance") == 1);      // edges cross
}

TEST_CASE("pours round the distance between the projections before comparison", "[drc][zone]") {
    // At the middle point the projections differ by (100000, 173205) nm.
    // The length is 199999.930 nm. Rounding gives the full clearance.
    for (int delta : {-1, 0, 1}) {
        Pcb p(false);
        p.raw(zone("GND", "F.Cu", pts({{-0.616025, 0.933013}, {1.116025, -0.066987}, {0, -1}}), "", "a"));
        p.raw(zone("+5V", "F.Cu", pts({{0.300001, 0.635085 + delta * 1e-6}, {1, 1}, {0, 2}}), "", "b"));
        CHECK(count(check(read_board(p.str()), rules0()), "clearance") == (delta < 0 ? 1 : 0));
    }
}

TEST_CASE("teardrops are tested like items against pours", "[drc][zone]") {
    auto run = [](const std::string& pour_net, const std::string& drop_net) {
        Pcb p(false);
        p.raw(zone(pour_net, "F.Cu", square(0, 0, 10, 10), "", "pour"));
        p.raw(zone(drop_net, "F.Cu", square(4, 4, 6, 6), "(attr (teardrop (type padvia)))", "drop"));
        Board b = read_board(p.str());
        return std::make_pair(b, check(b, rules0()));
    };
    auto [b, r] = run("GND", "+5V");
    REQUIRE(count(r, "clearance") == 1);
    CHECK(r.violations[0].actual == 0);
    CHECK_THAT(describe(b, r.violations[0]), ContainsSubstring("teardrop"));
    CHECK(run("GND", "GND").second.violations.empty());
}

TEST_CASE("rule areas and unfilled zones add no clearance findings", "[drc][zone]") {
    Pcb p(false);
    p.raw("(zone (net 0) (layer \"F.Cu\") (uuid \"ra\") (keepout (tracks not_allowed)) (polygon " + square(0, 0, 10, 10) +
          ") (filled_polygon (layer \"F.Cu\") " + square(0, 0, 10, 10) + "))");
    p.raw("(zone (net \"GND\") (layer \"F.Cu\") (uuid \"u\") (fill (thermal_gap 0.5)) (polygon " + square(0, 0, 10, 10) + "))");
    p.segment(2, 5, 8, 5, 0.2, "F.Cu", "+5V", "t");
    Board b = read_board(p.str());
    DrcResult r = check(b, rules0());
    REQUIRE(r.violations.size() == 1);  // only the keepout barring the track
    CHECK(r.violations[0].type == "items_not_allowed");
    CHECK(zones_not_checked(b) == 1);
}

TEST_CASE("zones of one net and one priority whose outlines meet", "[drc][zone]") {
    // Two squares that overlap by 1 mm; `a` and `b` go into each zone, `lb` is the second's layers.
    auto two = [](const std::string& na, const std::string& nb, const std::string& a = "", const std::string& b = "",
                  const std::string& lb = "(layer \"F.Cu\")", const std::string& second = square(4, 4, 9, 9)) {
        auto z = [](const std::string& net, const std::string& layers, const std::string& more, const std::string& p, const char* uuid) {
            return "(zone (net \"" + net + "\") (net_name \"" + net + "\") " + layers + " (uuid \"" + uuid + "\") " + more + " (polygon " + p + "))";
        };
        Pcb p(false, 2);
        p.raw(z(na, "(layers \"F.Cu\" \"In1.Cu\")", a, square(0, 0, 5, 5), "z1"));
        p.raw(z(nb, lb, b, second, "z2"));
        return read_board(p.str());
    };
    const Rules r = rules0();
    const DrcResult hit = check(two("GND", "GND"), r);
    REQUIRE(count(hit, "zones_intersect") == 1);
    const Violation& v = hit.violations[0];
    CHECK(v.severity == "error");  // KiCad's default
    CHECK(v.layer == 0);
    REQUIRE(v.items.size() == 2);
    CHECK((v.items[0].kind == ItemKind::Zone && v.items[0].index == 0));
    CHECK((v.items[1].kind == ItemKind::Zone && v.items[1].index == 1));
    CHECK((v.pos.x >= 4e6 && v.pos.x <= 5e6 && v.pos.y >= 4e6 && v.pos.y <= 5e6));
    CHECK_THAT(describe(two("GND", "GND"), v), ContainsSubstring("same priority overlap or touch on F.Cu"));

    // No net counts as a net here; another net does not count, nor another priority.
    CHECK(count(check(two("", ""), r), "zones_intersect") == 1);
    CHECK(count(check(two("GND", "+5V"), r), "zones_intersect") == 0);
    CHECK(count(check(two("GND", ""), r), "zones_intersect") == 0);
    CHECK(count(check(two("GND", "GND", "(priority 1)"), r), "zones_intersect") == 0);
    CHECK(count(check(two("GND", "GND", "(priority 2)", "(priority 2)"), r), "zones_intersect") == 1);
    // Teardrops and rule areas may overlap anything.
    CHECK(count(check(two("GND", "GND", "", "(attr (teardrop (type padvia)))"), r), "zones_intersect") == 0);
    CHECK(count(check(two("", "", "", "(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))"), r),
                "zones_intersect") == 0);
    // One finding per shared enabled layer.
    const DrcResult inner = check(two("GND", "GND", "", "", "(layers \"In1.Cu\" \"B.Cu\")"), r);
    REQUIRE(count(inner, "zones_intersect") == 1);
    CHECK(inner.violations[0].layer == 1);
    Board multi = two("GND", "GND", "", "", "(layers \"*.Cu\")");
    multi.zones[0].layers |= std::uint64_t{1} << 31;
    multi.zones[1].layers |= std::uint64_t{1} << 31;
    const DrcResult both = check(multi, r);
    REQUIRE(count(both, "zones_intersect") == 2);
    CHECK(both.violations.at(0).layer == 0);
    CHECK(both.violations.at(1).layer == 1);
    multi.zones[0].outline = {{{0, 0}, {5e6, 0}, {5e6, 2e6}, {5000080, 2000010}, {5e6, 2000020}, {5e6, 5e6}, {0, 5e6}}};
    multi.zones[1].outline = {{{5000060, 1e6}, {9e6, 1e6}, {9e6, 4e6}, {5000060, 4e6}}};
    const DrcResult tip = check(multi, r);
    CHECK(count(tip, "zones_intersect") == 0);
    CHECK(tip.zone_pairs_unchecked == 1);
    // The small corners are far from each square. On the back, the
    // outline has a hole that contains one of the three squares.
    const auto detail = check(load_board(std::filesystem::path(__FILE__).parent_path() / "kicad/zone_detail.kicad_pcb"), r);
    CHECK(detail.zone_pairs_unchecked == 0);
    CHECK(count(detail, "zones_intersect") == 3);
    Rules off = r;
    off.severities["zones_intersect"] = "ignore";
    CHECK(check(multi, off).zone_pairs_unchecked == 0);  // not asked for: the check is complete
    CHECK(count(check(two("GND", "GND", "", "", "(layer \"B.Cu\")"), r), "zones_intersect") == 0);
    // Apart; and an outline with an arc, whose chain KiCad draws up to 0.5 um outside the arc.
    CHECK(count(check(two("GND", "GND", "", "", "(layer \"F.Cu\")", square(5.000001, 0, 9, 5)), r), "zones_intersect") == 0);
    const std::string bulge = "(pts (arc (start 10.0003 0) (mid 5.0003 5) (end 10.0003 10)))";
    const Board arc = two("GND", "GND", "", "", "(layer \"F.Cu\")", bulge);
    CHECK(arc.zones[0].kicad_outline.empty());
    REQUIRE(arc.zones[1].kicad_outline.size() == 1);
    CHECK(arc.zones[1].kicad_outline[0].size() < arc.zones[1].outline[0].size());
    CHECK(count(check(arc, r), "zones_intersect") == 1);

    // The severity is the project's; the clearances do not matter.
    Rules quiet = r;
    quiet.clearance = 0;
    quiet.severities["clearance"] = "ignore";
    CHECK(count(check(two("GND", "GND"), quiet), "zones_intersect") == 1);
    quiet.severities["zones_intersect"] = "warning";
    CHECK(check(two("GND", "GND"), quiet).violations.at(0).severity == "warning");
    quiet.severities["zones_intersect"] = "ignore";
    CHECK(count(check(two("GND", "GND"), quiet), "zones_intersect") == 0);

    // Marker position matches KiCad 10.0.9 (4, 4) mm so project exclusions match identically:
    // exclusion at (5, 4) mm does not exclude (zonea), exclusion at (4, 4) mm excludes (zonec).
    Board exb = two("GND", "GND");
    exb.zones[0].uuid = "deff6f9b-d01b-59f4-bf8d-fe8647ecaf4c";
    exb.zones[1].uuid = "9f84bca3-4aff-528c-b6d2-f3acc09a63f6";
    const std::string& za_id = exb.zones[0].uuid;
    const std::string& zb_id = exb.zones[1].uuid;
    Rules zonea = r;
    zonea.exclusions.push_back({vt::kZonesIntersect, 5000000, 4000000, za_id, zb_id, "touch", ""});
    const DrcResult ra = check(exb, zonea);
    REQUIRE(count(ra, vt::kZonesIntersect) == 1);
    CHECK(ra.violations[0].pos.x == 4000000);
    CHECK(ra.violations[0].pos.y == 4000000);
    CHECK_FALSE(ra.violations[0].excluded());
    CHECK(ra.violations[0].exclusion == Violation::kNotExcluded);

    Rules zonec = r;
    zonec.exclusions.push_back({vt::kZonesIntersect, 4000000, 4000000, za_id, zb_id, "touch", ""});
    const DrcResult rc = check(exb, zonec);
    REQUIRE(count(rc, vt::kZonesIntersect) == 1);
    CHECK(rc.violations[0].excluded());
    CHECK(rc.violations[0].exclusion == 0);
}

TEST_CASE("zone findings don't depend on the thread count", "[drc][zone]") {
    Pcb p(false);
    for (int i = 0; i < 6; ++i) {
        double x = i * 12.0;
        p.raw(zone(i % 2 ? "GND" : "+5V", "F.Cu", square(x, 0, x + 10, 10), "", "z" + std::to_string(i)));
        p.segment(x + 1, 10.1, x + 9, 10.1, 0.1, "F.Cu", "SIG", "t" + std::to_string(i));
    }
    Board b = read_board(p.str());
    DrcResult one = check(b, rules0(), 1);
    DrcResult four = check(b, rules0(), 4);
    REQUIRE(one.violations.size() == 6);
    REQUIRE(four.violations.size() == one.violations.size());
    for (std::size_t i = 0; i < one.violations.size(); ++i) {
        CHECK(one.violations[i].pos.x == four.violations[i].pos.x);
        CHECK(one.violations[i].items[0].index == four.violations[i].items[0].index);
    }
}

TEST_CASE("custom rules apply to zones", "[drc][zone][dru]") {
    Pcb p(false);
    p.raw(zone("+5V", "F.Cu", square(0, 0, 10, 10), "", "pour"));
    p.segment(2, 10.6, 8, 10.6, 0.2, "F.Cu", "GND", "t");  // 0.5 mm from the fill
    Board b = read_board(p.str());
    Rules r = rules0();
    CHECK(check(b, r).violations.empty());
    r.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1) (rule pour (constraint clearance (min 1mm)) (condition \"A.Type == 'Zone' || B.Type == 'Zone'\"))", names(b)));
    DrcResult res = check(b, r);
    REQUIRE(res.violations.size() == 1);
    CHECK(res.violations[0].required == Approx(1e6));
    CHECK(rule_name(r, res.violations[0]) == "pour");
}

TEST_CASE("a zone's own clearance reaches past the other rules' search distance", "[drc][zone]") {
    Pcb p(false);
    p.raw(zone("+5V", "F.Cu", square(0, 0, 10, 10), "(connect_pads (clearance 1))", "pour"));
    p.segment(2, 10.85, 8, 10.85, 0.2, "F.Cu", "GND", "t");  // 0.75 mm from the fill
    Board b = read_board(p.str());
    DrcResult r = check(b, rules0());
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].required == Approx(1e6));
    CHECK(r.violations[0].actual == Approx(750000).margin(1));
}

TEST_CASE("Margin circles keep their stroke against vias but drop it against tracks and pours", "[drc][zone]") {
    Rules rules = rules0();
    rules.edge_clearance = 500000;
    for (const std::string fill : {"no", "yes"}) {
        CAPTURE(fill);
        // The report comparison ignores actual distances. Pin KiCad 10.0.9's
        // values from margin_edges as well as the two gaps outside the limit.
        const auto b = read_board(R"((kicad_pcb (version 20241229)
            (layers (0 F.Cu signal) (2 B.Cu signal) (25 Edge.Cuts user) (27 Margin user))
            (gr_rect (start -10 -10) (end 10 10) (fill no) (layer Edge.Cuts))
            (gr_circle (center 0 0) (end 2 0) (stroke (width 0.4)) (layer Margin) (fill )" + fill + R"())
            (segment (start -1 -2.4) (end 1 -2.4) (width 0.2) (layer F.Cu) (net "A"))
            (segment (start -1 2.65) (end 1 2.65) (width 0.2) (layer F.Cu) (net "A"))
            (via (at 2.65 0) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net "A")))" +
            zone("B", "F.Cu", square(-4, -1, -2.35, 1)) +
            zone("C", "B.Cu", square(-4, -1, -2.6, 1), "", "far") + ")");
        const auto result = check(b, rules);
        REQUIRE(count(result, vt::kEdgeClearance) == 3);
        for (const auto& v : result.violations) {
            if (v.type != vt::kEdgeClearance) continue;
            const auto kind = v.items.at(v.items.front().kind == ItemKind::Edge ? 1 : 0).kind;
            CHECK(v.actual == Approx(kind == ItemKind::Zone ? 350000 : kind == ItemKind::Via ? 150000 : 300000));
        }
    }
}

TEST_CASE("a finding that several layers share is on the first of them, for any thread count", "[drc][zone]") {
    // Each via is as near to the fill on all four layers. The sort left the layer to chance, and
    // the number of outline findings with it (one for each zone and layer).
    Pcb p(false, 2);
    p.edge_rect(-20, -20, 70, 10.3);
    std::string fills;
    for (const char* layer : {"B.Cu", "In2.Cu", "F.Cu", "In1.Cu"}) fills += std::string(" (filled_polygon (layer \"") + layer + "\") " + square(0, 0, 60, 10) + ")";
    p.raw("(zone (net \"GND\") (net_name \"GND\") (layers \"*.Cu\") (uuid \"z\") (filled_areas_thickness no) (fill yes) (polygon " +
          square(0, 0, 60, 10) + ")" + fills + ")");
    for (int i = 0; i < 25; ++i) p.via(1 + 2 * i, -0.4, 0.6, 0.3, "SIG");
    Board b = read_board(p.str());
    Rules r = rules0();
    r.edge_clearance = 500000;
    for (int threads : {1, 2, 4, 8}) {
        DrcResult res = check(b, r, threads);
        CHECK(count(res, "clearance") == 25);
        CHECK(count(res, "copper_edge_clearance") == 1);
        CHECK(std::all_of(res.violations.begin(), res.violations.end(), [](const Violation& v) { return v.layer == 0; }));
    }
}

TEST_CASE("single-sided PTH pad expands onto opposite-side zones via FixUpPadsForBoard", "[drc][zone]") {
    Pcb p(false);
    p.raw("(footprint \"H1\" (layer \"F.Cu\") (at 10 10) "
          "(pad \"1\" thru_hole circle (at 0 0) (size 1.4 1.4) (drill 0.8) (layers \"F.Cu\" \"F.Mask\") (remove_unused_layers no) (net \"A\")))");
    p.raw(zone("GND", "B.Cu", square(10.75, 8, 13, 12), "(connect_pads (clearance 0.2))", "z1"));
    DrcResult r = check(read_board(p.str()), rules0());
    REQUIRE(count(r, vt::kClearance) == 1);
    CHECK(r.violations[0].layer == 1);
    CHECK(r.violations[0].actual == Approx(50000));

    // A footprint with a custom (stackup ...) does not expand the pad onto B.Cu.
    Pcb q(false);
    q.raw("(footprint \"H2\" (layer \"F.Cu\") (at 10 10) (stackup (layer \"F.Cu\") (layer \"B.Cu\")) "
          "(pad \"1\" thru_hole circle (at 0 0) (size 1.4 1.4) (drill 0.8) (layers \"F.Cu\" \"F.Mask\") (remove_unused_layers no) (net \"A\")))");
    q.raw(zone("GND", "B.Cu", square(10.75, 8, 13, 12), "(connect_pads (clearance 0.2))", "z2"));
    CHECK(check(read_board(q.str()), rules0()).violations.empty());
}

TEST_CASE("each stored island needs a path to a pad of its net", "[zones][thermal]") {
    Pcb p(false, 2);
    p.raw(zone("GND", "In1.Cu", square(-2, -2, 2, 2),
               "(filled_polygon (layer \"In1.Cu\") " + square(3, 3, 4, 4) + ")"));
    p.via(0, 0, 0.6, 0.3, "GND");
    Rules rules = rules0();
    rules.severities.erase(vt::kIsolated);
    auto r = check(read_board(p.str()), rules);
    REQUIRE(r.violations.size() == 2);
    for (const auto& v : r.violations) {
        CHECK(v.type == vt::kIsolated);
        CHECK(v.severity == "warning");
        CHECK(v.layer == 1);
        CHECK(v.items.at(0).kind == ItemKind::Zone);
    }
    p.raw(R"((footprint "f" (layer "F.Cu") (at 0 0) (pad "1" smd circle (at 0 0)
          (size 1 1) (layers "F.Cu") (net "GND"))))");
    r = check(read_board(p.str()), rules);
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].pos.x == 3000000);
    CHECK(r.violations[0].pos.y == 3000000);
}

namespace {
Board thermal_board(const std::string& shape, const std::string& pad = "", const std::string& mode = "",
                    const std::string& fp = "", const std::string& size = "2 2") {
    Pcb p(false);
    p.raw("(footprint \"f\" (layer \"F.Cu\") (at 0 0) " + fp + " (pad \"1\" smd " + shape +
          " (at 0 0) (size " + size + ") (layers \"F.Cu\") (net \"GND\") " + pad + "))");
    p.raw(zone("GND", "F.Cu", square(0.6, -0.1, 1.3, 0.1), "(connect_pads " + mode + " (clearance 0.2))"));
    return read_board(p.str());
}

DrcResult thermal(const Board& b, const std::string& rule = "") {
    Rules rules = rules0();
    rules.severities.erase(vt::kStarved);
    auto file = std::make_shared<RuleFile>(parse_rule_file("(version 1)" + rule, names(b)));
    REQUIRE(file->errors.empty());
    for (const auto& r : file->rules) REQUIRE(r.applied());
    rules.custom = file;
    return check(b, rules);
}
}  // namespace

TEST_CASE("thermal outline crosses the fill twice for one spoke", "[zones][thermal]") {
    for (const auto& b : {thermal_board("circle"), thermal_board("rect"), thermal_board("oval", "", "", "", "2 1"),
                          thermal_board("trapezoid", "(rect_delta 0.2 0)"),
                          thermal_board("roundrect", "(roundrect_rratio 0.2)"),
                          thermal_board("roundrect", "(roundrect_rratio 0.2) (chamfer_ratio 0.2) (chamfer top_left)")}) {
        auto r = thermal(b);
        REQUIRE(r.violations.size() == 1);
        const auto& v = r.violations[0];
        CHECK(v.type == vt::kStarved);
        CHECK(v.actual == 1);
        CHECK(v.required == 2);
        CHECK(v.layer == 0);
        CHECK(v.items.at(0).kind == ItemKind::Zone);
        CHECK(v.items.at(1).kind == ItemKind::Pad);
        CHECK_THAT(describe(b, v), ContainsSubstring("thermal spokes 1"));
    }
}

TEST_CASE("thermal overrides take precedence over pad rules, then parent rules and defaults", "[zones][thermal]") {
    const auto normal = thermal_board("rect");
    const std::string solid = "(rule solid (constraint zone_connection solid))";
    const std::string relief = "(rule t (constraint zone_connection thermal_reliefs))";
    const std::string wide = "(rule gap (constraint thermal_relief_gap (min 0.8mm)))";
    const std::string parent = "(rule fp (condition \"A.Type == 'Footprint'\") (constraint zone_connection none))";
    CHECK(thermal(normal, solid).violations.empty());
    CHECK(thermal(normal, parent).violations.empty());
    CHECK(thermal(thermal_board("rect", "", "yes")).violations.empty());
    CHECK(thermal(thermal_board("rect", "", "thru_hole_only")).violations.empty());
    CHECK(thermal(thermal_board("rect", "", "no"), relief).violations.size() == 1);
    CHECK(thermal(thermal_board("rect", "(zone_connect 1)", "yes"), solid).violations.size() == 1);
    CHECK(thermal(thermal_board("rect", "", "", "(zone_connect 2)")).violations.empty());
    CHECK(thermal(thermal_board("rect", "", "", "(zone_connect 2)"), relief).violations.size() == 1);
    CHECK(thermal(normal, wide).violations.empty());
    CHECK(thermal(thermal_board("rect", "(thermal_gap 0.4)"), wide).violations.size() == 1);
    CHECK(thermal(normal, "(rule zero (constraint min_resolved_spokes 0))").violations.empty());
    CHECK(thermal(normal, "(rule ignore (severity ignore) (constraint min_resolved_spokes 4))").violations.empty());
    auto r = thermal(normal, "(rule n (constraint min_resolved_spokes 4))"
                             "(rule g (severity warning) (constraint thermal_relief_gap (min 0.4mm)))");
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].severity == "warning");
    CHECK(r.violations[0].rule == 1);
    CHECK(r.violations[0].required == 4);
    CHECK_FALSE(parse_rule_file("(version 1) (rule a (constraint min_resolved_spokes 2mm))", names(normal)).errors.empty());
}

TEST_CASE("a custom pad uses the number of spoke proxies", "[zones][thermal]") {
    const std::string options = "(options (clearance outline) (anchor circle)) (primitives ";
    const std::string poly = "(gr_poly (pts (xy -1 -1) (xy 1 -1) (xy 1 1) (xy -1 1)) (width 0) (fill yes))";
    const std::string proxies = "(gr_vector (start 0 0) (end 1 0)) (gr_vector (start 0 0) (end -1 0)))";
    const Board b = thermal_board("custom", options + poly + proxies, "", "", "0.5 0.5");
    CHECK(b.pads[0].copper[0].custom_spokes == 2);
    auto r = thermal(b, "(rule low (constraint min_resolved_spokes 1))");
    REQUIRE_FALSE(r.thermals_unchecked);
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].required == 2);
    CHECK(r.violations[0].actual == 0);
    CHECK(r.violations[0].ignored_spokes == 1);
    CHECK_THAT(describe(b, r.violations[0]), ContainsSubstring("isolated island"));
    CHECK(thermal(thermal_board("custom", options + proxies)).violations.size() == 1);
}

TEST_CASE("thermal spokes use the union of custom pad primitives", "[zones][thermal]") {
    const std::string options = "(options (clearance outline) (anchor circle)) (primitives ";
    auto complex = thermal_board("custom", options + "(gr_line (start 0 0) (end 2 0) (width 1)))");
    const auto merged = thermal(complex);
    CHECK_FALSE(merged.thermals_unchecked);
    CHECK(merged.violations.empty());  // the entire fill lies inside the expanded line
    const auto narrow = thermal_board("custom", options + "(gr_line (start 0 0) (end 0.9 0) (width 0.2)))");
    const auto one = thermal(narrow);
    REQUIRE_FALSE(one.thermals_unchecked);
    REQUIRE(one.violations.size() == 1);
    CHECK(one.violations[0].actual == 1);

    auto& c = complex.pads.at(0).copper.at(0);
    auto unsupported = std::make_shared<PadGeom>(*c.custom);
    unsupported->primitives.at(0).approximate = true;
    c.custom = unsupported;
    CHECK(thermal(complex).thermals_unchecked);
    c.custom.reset();
    CHECK(thermal(complex).thermals_unchecked);
}
