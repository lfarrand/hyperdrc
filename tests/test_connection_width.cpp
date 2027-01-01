// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "connection_width.hpp"
#include "fixtures.hpp"
#include "hd/cli.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/project.hpp"

using namespace hd;

namespace {
const auto fixture = std::filesystem::path(__FILE__).parent_path() / "kicad" / "connection_width.kicad_pcb";

Rules widths(const Board& b, double minimum, std::string custom = {}) {
    Rules r;
    r.min_connection = minimum;
    std::vector<std::vector<std::string>> layers;
    for (auto& name : b.copper_layers) layers.push_back({name});
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + custom, layers));
    REQUIRE(r.custom->errors.empty());
    return r;
}

std::vector<Violation> necks(const Board& b, const Rules& rules) {
    auto result = run_drc(b, rules);
    REQUIRE_FALSE(result.connection_width_unchecked);
    std::erase_if(result.violations, [](const Violation& v) { return v.type != vt::kConnectionWidth; });
    return result.violations;
}
}  // namespace

TEST_CASE("Connection width uses scan lines from the same net and layer", "[connection_width]") {
    Board b = load_board(fixture.parent_path() / "connection_scanline.kicad_pcb");
    const auto rules = widths(b, 212000);
    const auto hits = necks(b, rules);
    REQUIRE(hits.size() == 1);
    CHECK(hits.front().layer == 1);
    CHECK(hits.front().actual == 200000);

    REQUIRE(b.tracks.back().arc);
    b.tracks.back().net = 0;
    CHECK(necks(b, rules).size() == 2);
}

TEST_CASE("A vertical hole edge keeps the cut that exposes the third neck", "[connection_width]") {
    const auto b = load_board(fixture.parent_path() / "connection_bridge.kicad_pcb");
    const auto hits = necks(b, widths(b, 162001));
    REQUIRE(hits.size() == 3);
    CHECK(hits.back().actual == 145680);
}

TEST_CASE("Copper text can name a narrow connection between tracks", "[connection_width]") {
    const auto path = fixture.parent_path() / "neck_copper_text.kicad_pcb";
    const Board b = load_board(path);
    const auto rules = widths(b, 212001);
    const auto hits = necks(b, rules);
    REQUIRE(hits.size() == 1);
    REQUIRE(hits.front().items.size() == 3);
    CHECK(hits.front().items.back().kind == ItemKind::Text);

    DrcOptions only;
    only.checks = CheckSet::none();
    only.checks.add(vt::kConnectionWidth);
    const auto result = run_drc(load_board(path, nullptr, 0, only.checks.reads()), rules, only);
    REQUIRE(result.violations.size() == 1);
    REQUIRE(result.violations.front().items.size() == 3);
    CHECK(result.violations.front().items.back().kind == ItemKind::Text);
}

TEST_CASE("A disabled via start can leave copper but no witness on the back", "[connection_width]") {
    Board b = load_board(fixture.parent_path() / "neck_disabled_via.kicad_pcb");
    const auto rules = widths(b, 212001);
    REQUIRE(b.vias.size() == 4);
    for (const auto mode : {UnusedLayers::KeepAll, UnusedLayers::RemoveExceptStartEnd, UnusedLayers::StartEndOnly}) {
        b.vias[0].unused = mode;
        const auto hits = necks(b, rules);
        REQUIRE(hits.size() == 1);
        CHECK(hits.front().layer == 1);
        REQUIRE(hits.front().items.size() == 1);
        CHECK(hits.front().items.front().index == 1);
    }
    b.vias[0].unused = UnusedLayers::RemoveAll;
    CHECK(necks(b, rules).empty());
}

TEST_CASE("A custom arc can put a neck beyond the nominal pad box", "[connection_width]") {
    const Board b = load_board(fixture.parent_path() / "neck_custom_arc.kicad_pcb");
    const auto hits = necks(b, widths(b, 211999));
    // The arc has 13 hits and one neck outside both search boxes.
    // The second pad adds a 170 um neck.
    CHECK(hits.size() == 14);
    CHECK(std::any_of(hits.begin(), hits.end(), [](const auto& v) { return v.actual == 170000; }));
    CHECK(std::any_of(hits.begin(), hits.end(), [](const auto& v) { return v.actual == 74701; }));
    CHECK(std::none_of(hits.begin(), hits.end(), [](const auto& v) { return v.actual == 66161; }));
}

TEST_CASE("Connection width rounds half the pad height up to a whole nm", "[connection_width]") {
    const Board b = load_board(fixture.parent_path() / "connection_odd_pads.kicad_pcb");
    const auto hits = necks(b, widths(b, 200000));
    REQUIRE(hits.size() == 2);
    for (const auto& v : hits) CHECK(v.actual == 187998);
}

TEST_CASE("Custom pad rectangles give the same widths from all four starting corners", "[connection_width]") {
    for (const auto* corners : {"(start 0.35 -0.77) (end -0.4 0.321922)", "(start -0.4 -0.77) (end 0.35 0.321922)",
                                "(start 0.35 0.321922) (end -0.4 -0.77)", "(start -0.4 0.321922) (end 0.35 -0.77)"}) {
        CAPTURE(corners);
        hd::test::Pcb p(false);
        p.raw(std::string(R"((footprint "L:P1" (layer "F.Cu") (at 25 45 290)
              (pad "1" smd custom (at 0 0 290) (size 0.7 0.7) (layers "F.Cu")
              (options (clearance outline) (anchor circle)) (primitives (gr_rect )") +
              corners + " (width 0.1) (fill no)))))");
        const auto b = read_board(p.str());
        const auto hits = necks(b, widths(b, 222000));
        REQUIRE(hits.size() == 4);
        CHECK(hits.back().actual == 181337);
    }
}

TEST_CASE("A turned custom pad uses normalized rectangle corners", "[connection_width]") {
    const Board b = load_board(fixture.parent_path() / "connection_rect_rotated.kicad_pcb");
    const auto hits = necks(b, widths(b, 112001));
    REQUIRE(hits.size() == 2);
    for (const auto& v : hits) CHECK(v.actual == 63135);
}

TEST_CASE("A custom pad polygon can have an arc beyond its narrow connection", "[connection_width]") {
    const Board b = load_board(fixture.parent_path() / "connection_polygon_arc.kicad_pcb");
    const auto hits = necks(b, widths(b, 200000));
    REQUIRE(hits.size() == 1);
    CHECK(hits.front().actual == 160000);
    REQUIRE(hits.front().items.size() == 1);
    CHECK(hits.front().items.front().kind == ItemKind::Pad);
}

TEST_CASE("Arc witnesses keep half a nanometre at the connection limit", "[connection_width]") {
    const Board b = load_board(fixture.parent_path() / "connection_witnesses.kicad_pcb");
    const auto hits = necks(b, widths(b, 200000));
    REQUIRE(hits.size() == 5);
    for (const auto& v : hits) {
        if (v.pos.x < 10000000) {
            REQUIRE(v.items.size() == 1);
            CHECK(v.items.front().kind == ItemKind::Zone);
        } else {
            REQUIRE(v.items.size() == 2);
            CHECK(v.items.front().kind == ItemKind::Track);
        }
    }
}

TEST_CASE("Copper necks at pads, fills and thermal spokes", "[connection_width]") {
    const Board b = load_board(fixture);
    REQUIRE(necks(b, Rules{}).empty());
    const auto all = necks(b, widths(b, 200000, R"((rule back (layer "B.Cu") (severity error)
                                                          (constraint connection_width (min 0.3mm))))"));
    REQUIRE(all.size() == 11);
    int spokes = 0, back = 0, below = 0, track = 0, corner = 0, bridge = 0;
    for (const auto& v : all) {
        REQUIRE(v.path.size() == 2);
        CHECK(length(v.path[0] - v.path[1]) == v.actual);
        CHECK(v.pos.x == std::trunc((v.path[0].x + v.path[1].x) / 2));
        CHECK(v.pos.y == std::trunc((v.path[0].y + v.path[1].y) / 2));
        if (v.layer == 1) {
            ++back;
            CHECK(v.severity == "error");
            CHECK(v.rule == 0);
            CHECK(v.required == 300000);
            CHECK(std::abs(v.actual - 188000) <= 1);
            continue;
        }
        CHECK(v.severity == "warning");
        CHECK(v.required == 200000);
        CHECK(v.rule_label == "board setup constraints");
        if (v.actual == 120000) ++spokes;
        if (v.actual == 187999) ++below;  // 200000 - 2*(500 + 5000 + 500) - 1
        if (v.actual == 150000) {
            ++track;
            REQUIRE(v.items.size() == 2);
            CHECK(v.items.front().kind == ItemKind::Track);
            CHECK(v.items.back().kind == ItemKind::Pad);
        }
        if (v.actual == 100000 || v.actual == 130000) {
            REQUIRE(v.items.size() == 2);
            CHECK(v.items.back().kind == ItemKind::Zone);
            if (v.items.front().kind == ItemKind::Pad) ++corner;
            else ++bridge;
        }
    }
    CHECK(spokes == 4);
    CHECK(back == 3);
    CHECK(below == 1);
    CHECK(track == 1);
    CHECK(corner == 1);
    CHECK(bridge == 1);
}

TEST_CASE("The minimum applies after union on one layer of one net", "[connection_width]") {
    Board b = load_board(fixture);
    b.zones.clear();
    auto r = widths(b, 162000);
    CHECK(necks(b, r).empty());
    r.min_connection++;
    CHECK(necks(b, r).size() == 1);
    r.max_error++;
    CHECK(necks(b, r).empty());
    r.max_error--;
    r.severities["connection_width"] = "ignore";
    CHECK(necks(b, r).empty());
    r = widths(b, 0, R"((rule neck (condition "A.NetName == 'N'") (constraint connection_width (min 0.2mm))))");
    CHECK(necks(b, r).size() == 1);
    auto wider = b.tracks[0];
    wider.width = 400000;
    wider.layer = 1;
    b.tracks.push_back(wider);
    CHECK(necks(b, r).size() == 1);
    b.tracks.back().layer = 0;
    CHECK(necks(b, r).empty());
    b.tracks.pop_back();
    b.tracks.front().layer = 1;
    CHECK(necks(b, r).empty());
    b.tracks.front().layer = 0;
    b.pads.front().net = b.pads[1].net = 0;
    DrcOptions opt;
    opt.propagate_nets = false;
    for (const auto& v : run_drc(b, r, opt).violations) CHECK(v.type != vt::kConnectionWidth);
}

TEST_CASE("A fractured outline follows each hole and preserves area", "[connection_width]") {
    using namespace polyset;
    const Ring outer{{0, 0}, {1000, 0}, {1000, 900}, {0, 900}};
    const Ring a{{100, 100}, {300, 100}, {300, 700}, {100, 700}};
    const Ring b{{400, 100}, {600, 100}, {600, 700}, {400, 700}};
    const auto joined = fracture({{outer, {b, a}}});
    REQUIRE(joined.size() == 1);
    CHECK(signed_area(joined[0]) == 660000);
    CHECK_FALSE(copper_necks(joined[0], 150).empty());
    CHECK(copper_necks(joined[0], 100).empty());
    CHECK(copper_necks({}, 100).empty());
    CHECK(copper_necks({{0, 1}, {0, 2}, {0, 3}}, 10).empty());
    Ring reversed = joined.front();
    std::reverse(reversed.begin(), reversed.end());
    CHECK(copper_necks(reversed, 150).size() == copper_necks(joined.front(), 150).size());
}

TEST_CASE("A neck across grid cells uses Morton order at a tie", "[connection_width]") {
    // The bottom notch lies at the same distance from both top corners.
    // The left corner comes first in the upward Morton search.
    const polyset::Ring ring{{-500, -500}, {-100, -500}, {0, -30}, {100, -500}, {500, -500},
                             {500, 500}, {100, 500}, {20, 30}, {-20, 30}, {-100, 500}, {-500, 500}};
    for (const auto offset : {0, -65536, INT32_MIN + 500, INT32_MAX - 500}) {
        auto shifted = ring;
        for (auto& p : shifted) {
            p.x += offset;
            p.y += offset;
        }
        const auto cuts = copper_necks(shifted, 64);
        REQUIRE(cuts.size() == 1);
        CHECK(cuts[0].a.x == offset);
        CHECK(cuts[0].a.y == offset - 30);
        CHECK(cuts[0].b.x == offset - 20);
        CHECK(cuts[0].b.y == offset + 30);
        CHECK(copper_necks(shifted, 63).empty());
    }
}

TEST_CASE("Outer polygons for copper curves and pads", "[connection_width]") {
    Track t;
    t.a = {1000000, 0};
    t.b = {-1000000, 0};
    t.width = 100000;
    for (const auto p : track_outline(t)) CHECK(std::abs(p.y) <= 50000);
    t.arc = true;
    t.mid = {0, -1000000};
    const auto arc = track_outline(t);
    REQUIRE(arc.size() > 24);
    std::swap(t.a, t.b);
    CHECK(track_outline(t) == arc);
    t.mid = {0, 0};
    CHECK_FALSE(track_outline(t).empty());
    Via via;
    via.size = 600000;
    const auto round = via_outline(via);
    CHECK(round.size() == 24);
    CHECK_THROWS_AS(copper_ring({{3e9, 0}}), std::overflow_error);
    for (auto kind : {PadShapeKind::RoundRect, PadShapeKind::Circle, PadShapeKind::Oval, PadShapeKind::ChamferedRect}) {
        Pad pad;
        PadGeom g;
        g.size = {1200000, 800000};
        g.shape = kind;
        g.rratio = 0.2;
        g.chamfer_ratio = 0.15;
        g.chamfers = 1;
        pad.copper.push_back(build_pad_copper(g, {}, 0));
        const auto rings = pad_outlines(pad, 0, 5000);
        REQUIRE(rings.size() == 1);
        CHECK(rings.front().size() > 8);
    }
}

TEST_CASE("Connection width uses placed custom pad primitives", "[connection_width]") {
    auto b = load_board(fixture);
    auto& pad = b.pads[0];
    PadGeom g;
    g.shape = PadShapeKind::Custom;
    g.anchor = PadShapeKind::Rect;
    g.size = {2000000, 2000000};
    PadPrimitive p;
    p.kind = PadPrimitive::Kind::Rect;
    p.a = {-400000, -400000};
    p.b = {400000, 400000};
    p.width = 200000;
    g.primitives.push_back(p);
    p.kind = PadPrimitive::Kind::Line;
    g.primitives.push_back(p);
    p.kind = PadPrimitive::Kind::Poly;
    p.pts = {{0, 0}, {400000, 0}, {0, 400000}};
    p.filled = true;
    g.primitives.push_back(p);
    p.kind = PadPrimitive::Kind::Circle;
    p.a = {0, 0};
    p.filled = false;
    g.primitives.push_back(p);
    pad.copper[0] = build_pad_copper(g, pad.at, pad.angle);
    CHECK_FALSE(pad_outlines(pad, 0, 5000).empty());
    CHECK_FALSE(custom_outlines(g, pad.at, 45, 5000, false).empty());
    g.anchor = PadShapeKind::Circle;
    pad.copper[0] = build_pad_copper(g, pad.at, pad.angle);
    CHECK_FALSE(pad_outlines(pad, 0, 5000).empty());
    p.kind = PadPrimitive::Kind::Arc;
    p.mid = {0, 400000};
    g.primitives.push_back(p);
    pad.copper[0] = build_pad_copper(g, pad.at, pad.angle);
    CHECK_FALSE(run_drc(b, widths(b, 200000)).connection_width_unchecked);
    g.primitives.back().mid = {200000, 200000};  // straight, as in SetArcOrSegment
    pad.copper[0] = build_pad_copper(g, pad.at, pad.angle);
    CHECK_FALSE(pad_outlines(pad, 0, 5000).empty());
    g.primitives.back().b = {1000000001, 400000};
    pad.copper[0] = build_pad_copper(g, pad.at, pad.angle);
    CHECK(run_drc(b, widths(b, 200000)).connection_width_unchecked);
}

TEST_CASE("A reversed custom pad arc contributes necks on every flashed layer", "[connection_width]") {
    const auto b = load_board(fixture.parent_path() / "connection_width_custom.kicad_pcb");
    const auto hits = necks(b, widths(b, 211999));
    REQUIRE(hits.size() == 72);
    for (int layer = 0; layer < 6; ++layer)
        CHECK(std::count_if(hits.begin(), hits.end(), [layer](const auto& v) { return v.layer == layer; }) == 12);
    for (const auto& v : hits) {
        REQUIRE(v.items.size() == 1);
        CHECK(v.items.front().kind == ItemKind::Pad);
        CHECK(v.items.front().index == 0);
    }
}

TEST_CASE("Connection width CLI override and project", "[connection_width]") {
    std::ostringstream out, err;
    CHECK(run_cli({"--input", fixture.string(), "--no-custom-rules"}, out, err) == 2);
    CHECK(out.str().find("connection_width: 9") != std::string::npos);
    CHECK(run_cli({"--input", fixture.string(), "--no-custom-rules", "--min-connection-um", "0", "--only", "connection_width"}, out, err) == 3);
    CHECK(out.str().find("0 violations") != std::string::npos);
    CHECK(run_cli({"--input", fixture.string(), "--min-connection-um", "-1"}, out, err) == 64);
}

TEST_CASE("A neck can have several contributors from different nets", "[connection_width]") {
    auto b = load_board(fixture);
    test::Pcb pcb(false);
    pcb.via(9, 5, 0.3, 0.15, "OTHER")
       .arc(9, 5, 10, 4, 11, 5, 0.1, "F.Cu", "OTHER");
    const auto extra = read_board(pcb.str());
    b.vias.push_back(extra.vias.front());
    b.tracks.push_back(extra.tracks.front());
    b.tracks.back().net = b.vias.back().net = b.net_id("OTHER");
    DrcOptions opt;
    opt.propagate_nets = false;
    auto r = widths(b, 200000);
    auto result = run_drc(b, r, opt);
    CHECK_FALSE(result.connection_width_unchecked);
    auto track = std::find_if(result.violations.begin(), result.violations.end(), [](const Violation& v) {
        return v.type == vt::kConnectionWidth && v.actual == 150000;
    });
    REQUIRE(track != result.violations.end());
    CHECK(track->items.size() == 4);
    auto rule = widths(b, 200000, R"((rule other (condition "A.NetName == 'OTHER'")
                                     (constraint connection_width (min 0.25mm))))");
    CHECK(run_drc(b, rule, opt).connection_width_unchecked);
    // Neither choice reports the neck. The ignored rule has a different
    // minimum, and the board minimum is below the geometric width.
    auto silent = widths(b, 100000, R"((rule other (condition "A.NetName == 'OTHER'") (severity ignore)
                                       (constraint connection_width (min 0.25mm))))");
    CHECK_FALSE(run_drc(b, silent, opt).connection_width_unchecked);
    // Equal requirements still give different report labels.
    auto named = widths(b, 200000, R"((rule other (condition "A.NetName == 'OTHER'")
                                      (constraint connection_width (min 0.2mm))))");
    CHECK(run_drc(b, named, opt).connection_width_unchecked);
    CHECK(std::string(constraint_name(Constraint::ConnectionWidth)) == "connection_width");
}

TEST_CASE("An offset SMD pad contributes at its anchor", "[connection_width]") {
    // Seed 100. The copper misses both necks. PAD::HitTest also checks the
    // hole, which is a point at the pad anchor for an SMD pad.
    test::Pcb pcb;
    pcb.segment(3.5, 33.5, 6.5, 36.5, 0.1, "F.Cu", "SIG")
       .segment(3.5, 35, 5, 35, 0.1, "F.Cu", "SIG")
       .raw(R"((footprint "J37" (layer "F.Cu") (at 5 35 45)
                 (pad "1" smd circle (at 0 0 45) (size 1.5 1.5) (drill (offset 1.2 0.1))
                    (layers "F.Cu" "F.Mask") (net 3 "SIG"))))");
    const auto b = read_board(pcb.str());
    const auto hits = necks(b, widths(b, 162001));
    REQUIRE(hits.size() == 2);
    for (const auto& hit : hits) {
        REQUIRE(hit.items.size() == 3);
        CHECK(hit.items.back().kind == ItemKind::Pad);
    }
}

TEST_CASE("Custom pad hit-test, approximate curves, and incomplete CLI report", "[connection_width]") {
    // Valid custom pad contributes to a neck via custom_outlines hit-testing.
    test::Pcb valid;
    valid.segment(5, 5, 10, 5, 0.15, "F.Cu", "N")
         .raw(R"((footprint "J1" (layer "F.Cu") (at 5 5 0)
                   (pad "1" smd custom (at 0 0 0) (size 1 1) (layers "F.Cu") (net 1 "N")
                     (options (clearance outline) (anchor rect))
                     (primitives (gr_poly (pts (xy -1 -1) (xy 1 -1) (xy 1 1) (xy -1 1)) (width 0) (fill yes))))
                   (pad "2" smd rect (at 5 0 0) (size 2 2) (layers "F.Cu") (net 1 "N"))))");
    const auto b_valid = read_board(valid.str());
    const auto hits = necks(b_valid, widths(b_valid, 200000));
    REQUIRE(hits.size() == 1);
    CHECK(hits.front().items.size() == 2);

    // Custom pads with approximated rounded rectangles or Beziers are still incomplete.
    for (const char* prim : {
             R"((gr_rect (start -1 -1) (end 1 1) (radius 0.2) (width 0) (fill yes)))",
             R"((gr_curve (pts (xy -1 -1) (xy 0 -1.5) (xy 1 -1.5) (xy 1 -1)) (width 0.1)))"}) {
        test::Pcb approx;
        approx.raw(std::string(R"((footprint "J1" (layer "F.Cu") (at 5 5 0)
                     (pad "1" smd custom (at 0 0 0) (size 1 1) (layers "F.Cu") (net 1 "N")
                       (options (clearance outline) (anchor rect))
                       (primitives )") +
                   prim + R"())))");
        const auto b_approx = read_board(approx.str());
        const auto r = run_drc(b_approx, widths(b_approx, 200000));
        CHECK(r.connection_width_unchecked);
    }

    // CLI reports connection_width_unchecked (exit 3) and writes JSON stats and min_connection.
    const auto tmp = std::filesystem::temp_directory_path() / "hd_test_cw_incomplete.kicad_pcb";
    {
        test::Pcb approx;
        approx.raw(R"((footprint "J1" (layer "F.Cu") (at 5 5 0)
                     (pad "1" smd custom (at 0 0 0) (size 1 1) (layers "F.Cu") (net 1 "N")
                       (options (clearance outline) (anchor rect))
                       (primitives (gr_rect (start -1 -1) (end 1 1) (radius 0.2) (width 0) (fill yes))))))");
        std::ofstream(tmp) << approx.str();
    }
    std::ostringstream out, err;
    const int rc = run_cli({"--input", tmp.string(), "--no-project", "--no-custom-rules", "--min-connection-um", "200",
                            "--report", "-"},
                           out, err);
    std::filesystem::remove(tmp);
    CHECK(rc == 3);
    CHECK(out.str().find("\"connection_width_unchecked\": 1") != std::string::npos);
    CHECK(out.str().find("\"min_connection\": 0.2") != std::string::npos);
}

TEST_CASE("Equal planes use their own width rules and zone witnesses", "[connection_width]") {
    auto b = load_board(fixture);
    b.tracks.clear();
    b.pads.clear();
    b.footprints.clear();
    b.vias.clear();
    b.zones.resize(1);
    Zone& plane = b.zones.front();
    REQUIRE(plane.fills.size() == 1);
    plane.layers = 3;
    plane.fills.push_back({1, plane.fills.front().poly});
    const auto rules = widths(b, 200000, R"((rule back (layer "B.Cu") (severity error)
                                             (constraint connection_width (min 0.3mm))))");
    const auto both = necks(b, rules);
    REQUIRE(both.size() == 2);
    for (int i : {0, 1}) {
        CHECK(both[i].layer == i);
        CHECK(both[i].required == (i ? 300000 : 200000));
        CHECK(both[i].severity == (i ? "error" : "warning"));
        REQUIRE(both[i].items.size() == 1);
        CHECK(both[i].items[0].kind == ItemKind::Zone);
    }
    // The bounding box and vertex count stay the same when the neck widens.
    auto rings = plane.fills.back().poly.rings();
    for (auto& pt : rings.front())
        if (pt.y == 11187999) pt.y = 11300000;
    plane.fills.back().poly = Polygon(std::move(rings));
    const auto front = necks(b, rules);
    REQUIRE(front.size() == 1);
    CHECK(front[0].layer == 0);
}

TEST_CASE("Local copper outlines keep the Clipper vertex order after placement", "[connection_width]") {
    OutlineCache cache;
    Track t;
    t.a = {1500000, -800000};
    for (auto delta : {Vec{300000, 400000}, Vec{-400000, 300000}, Vec{0, -500000}, Vec{0, 0}}) {
        t.b = t.a + delta;
        for (auto width : {100001, 120000}) {
            t.width = width;
            CHECK(track_outline(t, &cache) == track_outline(t));
        }
    }
    CHECK(cache.tracks.size() == 2);
    CHECK(cache.tracks_zero.size() == 2);
    Via v;
    v.size = 600001;
    for (Vec centre : {t.a, Vec{-5000000, 1500000}}) {
        v.at = centre;
        CHECK(via_outline(v, &cache) == via_outline(v));
    }
    CHECK(cache.vias.size() == 1);
    v.at = {INT32_MAX, 0};
    CHECK_THROWS_AS(via_outline(v, &cache), std::overflow_error);
}

TEST_CASE("An empty neck search only applies to the same flashed items", "[connection_width]") {
    test::Pcb p(false);
    p.raw(R"((footprint "J1" (layer "F.Cu") (at 5 5)
               (pad "1" thru_hole rect (at 0 0) (size 2 2) (drill 0.4) (layers "*.Cu") (net "N"))
               (pad "2" thru_hole rect (at 5 0) (size 2 2) (drill 0.4) (layers "*.Cu") (net "N"))))");
    // The planes differ even when all the copper on N is the same.
    p.segment(1, 10, 2, 10, 0.4, "F.Cu", "OTHER").via(20, 5, 0.5, 0.2, "N");
    Board b = read_board(p.str());
    const auto rules = widths(b, 200000);
    CHECK(necks(b, rules).empty());

    SECTION("A track joins the pads on the back only") {
        p.segment(5, 5, 10, 5, 0.15, "B.Cu", "N");
        b = read_board(p.str());
    }
    SECTION("A new pad joins the pads on the back only") {
        p.raw(R"((footprint "J2" (layer "B.Cu") (at 7.5 5)
                   (pad "3" smd rect (at 0 0) (size 5 0.15) (layers "B.Cu") (net "N"))))");
        b = read_board(p.str());
    }
    SECTION("A wide pad covers the bridge on the front only") {
        p.raw(R"((footprint "J2" (layer "F.Cu") (at 7.5 5)
                   (pad "3" smd rect (at 0 0) (size 5 0.15) (layers "*.Cu") (net "N"))
                   (pad "4" smd rect (at 0 0) (size 5 0.4) (layers "F.Cu") (net "N"))))");
        b = read_board(p.str());
    }
    SECTION("An unsupported pad on the back keeps the check incomplete") {
        p.raw(R"((footprint "J2" (layer "B.Cu") (at 7.5 5)
                   (pad "3" smd custom (at 0 0) (size 1 1) (layers "B.Cu") (net "N")
                     (options (anchor rect))
                     (primitives (gr_rect (start -1 -1) (end 1 1) (radius 0.2) (width 0) (fill yes))))))");
        b = read_board(p.str());
        CHECK(run_drc(b, rules).connection_width_unchecked);
        return;
    }
    SECTION("A padstack is wide on the front and narrow on the back") {
        p.raw(R"((footprint "J2" (layer "F.Cu") (at 7.5 5)
                   (pad "3" smd rect (at 0 0) (size 5 0.4) (layers "*.Cu") (net "N"))))");
        b = read_board(p.str());
        auto& pad = b.pads.back();
        PadGeom g;
        g.shape = PadShapeKind::Rect;
        g.size = {5000000, 150000};
        pad.copper.push_back(build_pad_copper(g, pad.at, pad.angle));
        pad.layer_shape = {0, 1};
    }
    SECTION("The same neck has a rule on the back only") {
        p.raw(R"((footprint "J2" (layer "F.Cu") (at 7.5 5)
                   (pad "3" smd rect (at 0 0) (size 5 0.15) (layers "*.Cu") (net "N"))))");
        b = read_board(p.str());
        CHECK(necks(b, rules).size() == 2);
        const auto back = widths(b, 0, R"((rule back (layer "B.Cu") (constraint connection_width (min 0.2mm))))");
        const auto hits = necks(b, back);
        REQUIRE(hits.size() == 1);
        CHECK(hits.front().layer == 1);
        return;
    }
    const auto hits = necks(b, rules);
    REQUIRE(hits.size() == 1);
    CHECK(hits.front().layer == 1);
    CHECK(hits.front().actual == 150000);
}

TEST_CASE("connection_width flashes a via beyond its layer set but only names indexed items", "[connection_width]") {
    test::Pcb p(false, 4);
    p.via(4.675, 15, 0.45, 0.4, "A").via(5, 15, 0.2, 0.12, "A", "In17.Cu", "B.Cu", "micro");
    const Board b = read_board(p.str());
    const auto hits = necks(b, widths(b, 111999));
    REQUIRE(hits.size() == 1);
    CHECK(hits.front().layer == 5);
    CHECK(hits.front().actual == 39782);
    REQUIRE(hits.front().items.size() == 1);
    CHECK(hits.front().items.front().index == 0);
}

TEST_CASE("connection_width uses per-layer via padstack diameter", "[connection_width]") {
    // narrowback: 2 mm on F.Cu, 0.4 mm on B.Cu; 0.12 mm track on B.Cu forms a neck.
    {
        test::Pcb p(false);
        p.raw(R"((via (at 5 5) (size 2) (drill 0.2) (padstack (mode custom) (layer "B.Cu" (size 0.4))) (layers "F.Cu" "B.Cu") (net 1))
                 (via (at 6 5) (size 2) (drill 0.2) (padstack (mode custom) (layer "B.Cu" (size 0.4))) (layers "F.Cu" "B.Cu") (net 1))
                 (segment (start 5 5) (end 6 5) (width 0.12) (layer "B.Cu") (net 1)))");
        const Board b = read_board(p.str());
        const auto hits = necks(b, widths(b, 200000));
        REQUIRE(hits.size() == 1);
        CHECK(hits.front().layer == 1);
        CHECK(hits.front().actual == 120000);
        // Via padstack widest() covers both vias in HitTest even though B.Cu pad is smaller.
        CHECK(hits.front().items.size() == 3);
    }
    // wideback: 0.4 mm on F.Cu, 2 mm on B.Cu; the two B.Cu via pads overlap and cover the track.
    {
        test::Pcb p(false);
        p.raw(R"((via (at 5 5) (size 0.4) (drill 0.2) (padstack (mode custom) (layer "B.Cu" (size 2))) (layers "F.Cu" "B.Cu") (net 1))
                 (via (at 6 5) (size 0.4) (drill 0.2) (padstack (mode custom) (layer "B.Cu" (size 2))) (layers "F.Cu" "B.Cu") (net 1))
                 (segment (start 5 5) (end 6 5) (width 0.12) (layer "B.Cu") (net 1)))");
        const Board b = read_board(p.str());
        CHECK(necks(b, widths(b, 200000)).empty());
    }
}

TEST_CASE("connection_width contributors include board and footprint copper graphics", "[connection_width]") {
    const std::string neck_zone =
        R"((zone (net 1) (net_name "N") (layer "F.Cu") (uuid "06895143-20b6-5881-b8b7-be81de4a0529")
             (hatch edge 0.5) (priority 0) (connect_pads (clearance 0.2)) (min_thickness 0.25)
             (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))
             (polygon (pts (xy 5 10) (xy 7 10) (xy 7 11) (xy 9 11) (xy 9 10) (xy 11 10)
                           (xy 11 13) (xy 9 13) (xy 9 11.187999) (xy 7 11.187999) (xy 7 13) (xy 5 13)))
             (filled_polygon (layer "F.Cu")
               (pts (xy 5 10) (xy 7 10) (xy 7 11) (xy 9 11) (xy 9 10) (xy 11 10)
                    (xy 11 13) (xy 9 13) (xy 9 11.187999) (xy 7 11.187999) (xy 7 13) (xy 5 13)))))";
    const char* rule = R"((rule graphic_min (condition "A.Type == 'Graphic' || B.Type == 'Graphic'") (constraint connection_width (min 0.2mm))))";
    const std::vector<const char*> shapes = {
        R"((gr_line (start 6.95 11.09) (end 9.05 11.09) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
        R"((gr_circle (center 9.0 11.09) (end 9.05 11.09) (stroke (width 0.04) (type default)) (fill no) (layer "F.Cu")))",
        R"((gr_circle (center 9.0 11.09) (end 9.5 11.09) (stroke (width 0) (type default)) (fill yes) (layer "F.Cu")))",
        R"((gr_arc (start 8.8 11.09) (mid 9.0 11.0) (end 9.2 11.09) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
        R"((gr_rect (start 8.8 11.0) (end 9.2 11.2) (stroke (width 0.04) (type default)) (fill yes) (layer "F.Cu")))",
        R"((gr_rect (start 8.8 11.0) (end 9.2 11.2) (stroke (width 0.04) (type default)) (fill no) (layer "F.Cu")))",
        R"((gr_poly (pts (xy 8.8 11.0) (xy 9.2 11.0) (xy 9.2 11.2) (xy 8.8 11.2)) (stroke (width 0.04) (type default)) (fill yes) (layer "F.Cu")))",
        R"((gr_poly (pts (xy 8.8 11.0) (xy 9.2 11.0) (xy 9.2 11.2) (xy 8.8 11.2)) (stroke (width 0.04) (type default)) (fill no) (layer "F.Cu")))",
        R"((gr_curve (pts (xy 8.5 11.09) (xy 8.8 11.05) (xy 9.2 11.12) (xy 9.5 11.09)) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
        R"((footprint "G1" (layer "F.Cu") (at 9.0 11.09)
             (fp_line (start -1 0) (end 1 0) (stroke (width 0.04) (type default)) (layer "F.Cu"))))",
    };
    for (const char* shape : shapes) {
        CAPTURE(shape);
        test::Pcb p(false);
        p.raw(neck_zone).raw(shape);
        const Board b = read_board(p.str());
        const auto hits = necks(b, widths(b, 100000, rule));
        REQUIRE(hits.size() == 1);
        CHECK(hits.front().required == 200000);
        CHECK(std::any_of(hits.front().items.begin(), hits.front().items.end(),
                          [](const ItemRef& r) { return r.kind == ItemKind::Graphic; }));
    }
    // Graphic far from the neck does not trigger graphic_min.
    test::Pcb far(false);
    far.raw(neck_zone).raw(R"((gr_line (start 20 20) (end 22 20) (stroke (width 0.04) (type default)) (layer "F.Cu")))");
    const Board bfar = read_board(far.str());
    CHECK(necks(bfar, widths(bfar, 100000, rule)).empty());
}

TEST_CASE("connection_width graphic hit boundaries match KiCad 10.0.9 TestSegmentHit and Collide", "[connection_width]") {
    auto zone_with = [](const char* neck_y) {
        return std::string(
            R"((zone (net 1) (net_name "N") (layer "F.Cu") (uuid "06895143-20b6-5881-b8b7-be81de4a0529")
                 (hatch edge 0.5) (priority 0) (connect_pads (clearance 0.2)) (min_thickness 0.25)
                 (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))
                 (polygon (pts (xy 5 10) (xy 7 10) (xy 7 11) (xy 9 11) (xy 9 10) (xy 11 10)
                               (xy 11 13) (xy 9 13) (xy 9 )") +
            neck_y + ") (xy 7 " + neck_y +
            R"() (xy 7 13) (xy 5 13)))
                 (filled_polygon (layer "F.Cu")
                   (pts (xy 5 10) (xy 7 10) (xy 7 11) (xy 9 11) (xy 9 10) (xy 11 10)
                        (xy 11 13) (xy 9 13) (xy 9 )" +
            neck_y + ") (xy 7 " + neck_y + R"() (xy 7 13) (xy 5 13)))))";
    };
    const std::string neck_188 = zone_with("11.187999");
    const std::string neck_150 = zone_with("11.150000");
    const char* rule_200 = R"((rule graphic_min (condition "A.Type == 'Graphic' || B.Type == 'Graphic'") (constraint connection_width (min 0.2mm))))";
    const char* rule_100 = R"((rule graphic_min (condition "A.Type == 'Graphic' || B.Type == 'Graphic'") (constraint connection_width (min 0.1mm))))";

    // Segment TestSegmentHit boundaries (diag, near, segdiag): distance < (maxdist + 1).
    for (const char* line : {
             R"((gr_line (start 9.22 11.0946) (end 9.8 12) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
             R"((gr_line (start 9.22 11.094099) (end 9.8 12) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
             R"((gr_line (start 9.155564 11.249563) (end 10 12) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
         }) {
        CAPTURE(line);
        test::Pcb p(false);
        p.raw(neck_188).raw(line);
        const Board b = read_board(p.str());
        CHECK(necks(b, widths(b, 100000, rule_200)).size() == 1);
    }

    // segdeep: diagonal segment at distance 220000.72 nm from the 0.150 mm neck hits (< 220001 nm).
    {
        test::Pcb p(false);
        p.raw(neck_150).raw(
            R"((gr_line (start 9.155564 11.230564) (end 10 12) (stroke (width 0.04) (type default)) (layer "F.Cu")))");
        const Board b = read_board(p.str());
        CHECK(necks(b, widths(b, 100000, rule_200)).size() == 1);
    }

    // Copper arc radius uses KiCad's post-swap start endpoint (offset6rev0/rev1 hit, offset-6rev0/rev1 miss).
    for (const char* arc : {
             R"((gr_arc (start 10.22 10.075006) (mid 9.22 11.075) (end 10.22 12.075006) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
             R"((gr_arc (start 10.22 12.075006) (mid 9.22 11.075) (end 10.22 10.075006) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
             R"((gr_arc (start 10.22 10.074992) (mid 9.22 11.075) (end 10.22 12.074992) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
             R"((footprint "F" (layer "F.Cu") (at 0 0) (fp_arc (start 10.22 10.075006) (mid 9.22 11.075) (end 10.22 12.075006) (stroke (width 0.04) (type default)) (layer "F.Cu"))))",
         }) {
        CAPTURE(arc);
        test::Pcb p(false);
        p.raw(neck_150).raw(arc);
        const Board b = read_board(p.str());
        CHECK(necks(b, widths(b, 100000, rule_200)).size() == 1);
    }
    for (const char* arc : {
             R"((gr_arc (start 10.22 10.074994) (mid 9.22 11.075) (end 10.22 12.074994) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
             R"((gr_arc (start 10.22 12.074994) (mid 9.22 11.075) (end 10.22 10.074994) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
             R"((gr_arc (start 10.22 10.075008) (mid 9.22 11.075) (end 10.22 12.075008) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
             R"((footprint "F" (layer "F.Cu") (at 0 0) (fp_arc (start 10.22 10.074994) (mid 9.22 11.075) (end 10.22 12.074994) (stroke (width 0.04) (type default)) (layer "F.Cu"))))",
         }) {
        CAPTURE(arc);
        test::Pcb p(false);
        p.raw(neck_150).raw(arc);
        const Board b = read_board(p.str());
        CHECK(necks(b, widths(b, 100000, rule_200)).empty());
    }

    // Filled rect/poly Collide boundaries (rectedge, rectout, polyedge): exact dist == maxdist misses.
    for (const char* shape : {
             R"((gr_rect (start 9.22 10) (end 10 12) (fill yes) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
             R"((gr_rect (start 9.220001 10) (end 10 12) (fill yes) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
             R"((gr_poly (pts (xy 9.22 10) (xy 10 10) (xy 10 12) (xy 9.22 12)) (fill yes) (stroke (width 0.04) (type default)) (layer "F.Cu")))",
         }) {
        CAPTURE(shape);
        test::Pcb p(false);
        p.raw(neck_188).raw(shape);
        const Board b = read_board(p.str());
        CHECK(necks(b, widths(b, 100000, rule_200)).empty());
    }

    // rectdeep: filled rect at exact maxdist does not trigger graphic_min (0.1 mm), so board min (0.2 mm) reports.
    {
        test::Pcb p(false);
        p.raw(neck_150).raw(R"((gr_rect (start 9.22 10) (end 10 12) (fill yes) (stroke (width 0.04) (type default)) (layer "F.Cu")))");
        const Board b = read_board(p.str());
        const auto hits = necks(b, widths(b, 200000, rule_100));
        REQUIRE(hits.size() == 1);
        CHECK(hits.front().required == 200000);
    }

    // Unfilled poly uses CollideEdge (<= maxdist), so exact dist == maxdist hits while maxdist + 1 nm misses.
    {
        test::Pcb hit_p(false), miss_p(false);
        hit_p.raw(neck_188).raw(R"((gr_poly (pts (xy 9.22 10) (xy 10 10) (xy 10 12) (xy 9.22 12)) (fill no) (stroke (width 0.04) (type default)) (layer "F.Cu")))");
        miss_p.raw(neck_188).raw(R"((gr_poly (pts (xy 9.220001 10) (xy 10 10) (xy 10 12) (xy 9.220001 12)) (fill no) (stroke (width 0.04) (type default)) (layer "F.Cu")))");
        const Board bhit = read_board(hit_p.str()), bmiss = read_board(miss_p.str());
        CHECK(necks(bhit, widths(bhit, 100000, rule_200)).size() == 1);
        CHECK(necks(bmiss, widths(bmiss, 100000, rule_200)).empty());
    }
}
