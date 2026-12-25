// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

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

TEST_CASE("Connection width uses placed custom pads and reports unsupported curves", "[connection_width]") {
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
    CHECK_FALSE(custom_outlines(pad.copper[0], pad.at, 45, 5000, false).empty());
    g.anchor = PadShapeKind::Circle;
    pad.copper[0] = build_pad_copper(g, pad.at, pad.angle);
    CHECK_FALSE(pad_outlines(pad, 0, 5000).empty());
    p.kind = PadPrimitive::Kind::Arc;
    p.mid = {0, 400000};
    g.primitives.push_back(p);
    pad.copper[0] = build_pad_copper(g, pad.at, pad.angle);
    CHECK(run_drc(b, widths(b, 200000)).connection_width_unchecked);
}

TEST_CASE("Connection width CLI override and project", "[connection_width]") {
    std::ostringstream out, err;
    CHECK(run_cli({"--input", fixture.string(), "--no-custom-rules"}, out, err) == 2);
    CHECK(out.str().find("connection_width: 9") != std::string::npos);
    CHECK(run_cli({"--input", fixture.string(), "--no-custom-rules", "--min-connection-um", "0"}, out, err) == 0);
    CHECK(run_cli({"--input", fixture.string(), "--min-connection-um", "-1"}, out, err) == 64);
}

TEST_CASE("A neck can have several contributors from different nets", "[connection_width]") {
    auto b = load_board(fixture);
    Via via;
    via.at = {9000000, 5000000};
    via.size = 300000;
    via.drill = 150000;
    via.net = b.net_id("OTHER");
    via.layer_to = 1;
    b.vias.push_back(via);
    test::Pcb pcb;
    pcb.arc(9, 5, 10, 4, 11, 5, 0.1, "F.Cu", "+5V");
    auto t = read_board(pcb.str()).tracks.front();
    t.net = via.net;
    b.tracks.push_back(t);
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

    // Custom pads with rounded rect, arc in gr_poly, or gr_curve mark the check incomplete.
    for (const char* prim : {
             R"((gr_rect (start -1 -1) (end 1 1) (radius 0.2) (width 0) (fill yes)))",
             R"((gr_poly (pts (xy -1 -1) (arc (start 1 -1) (mid 1.2 0) (end 1 1)) (xy -1 1)) (width 0) (fill yes)))",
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
