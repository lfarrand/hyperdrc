// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// track_not_centered_on_via: a track end in a via, but not at its centre.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {

Rules rules(const std::string& severity = "error") {
    Rules r;
    r.clearance = 0;
    r.hole_to_hole = 0;
    r.hole_clearance = 0;
    r.edge_clearance = 0;
    if (!severity.empty()) r.severities[vt::kViaCentre] = severity;
    return r;
}

std::vector<Violation> findings(const Board& b, const Rules& r = rules(), int threads = 1) {
    DrcOptions o;
    o.threads = threads;
    std::vector<Violation> out;
    for (const Violation& v : run_drc(b, r, o).violations)
        if (v.type == vt::kViaCentre) out.push_back(v);
    return out;
}

// A 0.6 mm via at (0, 0) on four layers, with `items` around it.
Board with_via(const std::string& items, const std::string& via_extra = "") {
    return read_board(Pcb(true, 2)
                          .raw("(via (at 0 0) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") " + via_extra + " (net 1))")
                          .raw(items)
                          .str());
}

std::string seg(const std::string& start, const std::string& end, const std::string& layer = "F.Cu") {
    return "(segment (start " + start + ") (end " + end + ") (width 0.2) (layer \"" + layer + "\") (net 1))\n";
}

std::size_t found(const std::string& items, const std::string& via_extra = "") { return findings(with_via(items, via_extra)).size(); }

}  // namespace

TEST_CASE("a track end off the centre of its via is a finding with no tolerance", "[via_centre]") {
    CHECK(found(seg("0 0", "5 0")) == 0);
    CHECK(found(seg("5 0", "0 0")) == 0);
    CHECK(found(seg("0.000001 0", "5 0")) == 1);  // 1 nm
    CHECK(found(seg("0.3 0", "5 0")) == 1);       // on the edge of the via
    CHECK(found(seg("0.300001 0", "5 0")) == 0);  // connected, but the end is not in the via
    CHECK(found(seg("-5 0.1", "5 0.1")) == 0);    // goes across the via: no end in it
    CHECK(found("") == 0);

    const Board b = with_via(seg("5 0", "0.03 0.04", "B.Cu"));
    const auto v = findings(b);
    REQUIRE(v.size() == 1);
    CHECK(v[0].severity == "error");
    CHECK(v[0].layer == 3);
    CHECK(v[0].actual == Approx(50000));
    CHECK(v[0].gap == Approx(50000));
    CHECK(v[0].required == 0);
    CHECK(v[0].pos.x == 30000);
    CHECK(v[0].pos.y == 40000);
    REQUIRE(v[0].items.size() == 2);
    CHECK(v[0].items[0].kind == ItemKind::Track);
    CHECK(v[0].items[1].kind == ItemKind::Via);
}

TEST_CASE("an odd via size: the radius is a whole number of nm", "[via_centre]") {
    auto count = [](const std::string& x) {
        return findings(read_board(Pcb().raw("(via (at 0 0) (size 0.600001) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 1))")
                                       .raw(seg(x + " 0", "5 0")).str())).size();
    };
    CHECK(count("0.3") == 1);
    CHECK(count("0.300001") == 0);
}

TEST_CASE("one centred track makes its layer of the via good", "[via_centre]") {
    const std::string off = seg("0.1 0", "5 0");
    CHECK(found(off + seg("0 0", "0 5")) == 0);
    CHECK(found(seg("0 5", "0 0") + off) == 0);
    CHECK(found(off + seg("0 0", "0 5", "B.Cu")) == 1);  // on a different layer
    CHECK(found(off + seg("0 0.1", "0 5")) == 2);        // no track is centred
    // An arc counts as a track, for the finding and as the centred one.
    const std::string arc_off = "(arc (start 0 0.1) (mid 1 1) (end 0 2) (width 0.2) (layer \"F.Cu\") (net 1))\n";
    const std::string arc_on = "(arc (start 0 0) (mid 1 1) (end 0 2) (width 0.2) (layer \"F.Cu\") (net 1))\n";
    CHECK(found(arc_off) == 1);
    CHECK(found(arc_on) == 0);
    CHECK(found(off + arc_on) == 0);
}

TEST_CASE("a track gets one finding at most, at its start when both ends are off", "[via_centre]") {
    const auto both = findings(with_via(seg("0.1 0", "-0.2 0")));
    REQUIRE(both.size() == 1);
    CHECK(both[0].pos.x == 100000);
    // Off the centre of two vias: the first via in the file, whichever end is in it.
    auto two = [](const std::string& x0, const std::string& x1) {
        return read_board(Pcb().via(x0 == "0" ? 0 : 5, 0, 0.6, 0.3, "GND").via(x1 == "0" ? 0 : 5, 0, 0.6, 0.3, "GND")
                              .raw(seg("0.1 0", "4.9 0")).str());
    };
    for (const auto& [b, x] : {std::pair{two("0", "5"), 100000}, std::pair{two("5", "0"), 4900000}}) {
        const auto v = findings(b);
        REQUIRE(v.size() == 1);
        CHECK(v[0].items[1].index == 0);
        CHECK(v[0].pos.x == x);
    }
    // The first via has a centred track, so the finding is for the second.
    const auto second = findings(read_board(Pcb().via(0, 0, 0.6, 0.3, "GND").via(5, 0, 0.6, 0.3, "GND")
                                                .raw(seg("0.1 0", "4.9 0") + seg("0 0", "0 5")).str()));
    REQUIRE(second.size() == 1);
    CHECK(second[0].items[1].index == 1);
}

TEST_CASE("only a via that is connected to the track counts", "[via_centre]") {
    // A blind via F.Cu to In1.Cu: a track below it is not connected.
    auto blind = [](const std::string& layer) {
        return findings(read_board(Pcb(true, 2).via(0, 0, 0.6, 0.3, "GND", "F.Cu", "In1.Cu", "blind")
                                       .raw(seg("0.1 0", "5 0", layer)).str())).size();
    };
    CHECK(blind("In1.Cu") == 1);
    CHECK(blind("In2.Cu") == 0);
    // Where a via can lose its pad, KiCad connects a track to the bare hole only.
    const std::string removed = "(remove_unused_layers yes)";
    const std::string thin = "(segment (start 0.25 0) (end 5 0) (width 0.1) (layer \"In1.Cu\") (net 1))";
    CHECK(found(thin) == 1);
    CHECK(found(thin, removed) == 0);
    CHECK(found(seg("0.1 0", "5 0", "In1.Cu"), removed) == 1);
}

TEST_CASE("the check is off unless the project gives it a severity", "[via_centre]") {
    const Board b = with_via(seg("0.1 0", "5 0"));
    CHECK(findings(b, rules("")).empty());
    CHECK(findings(b, rules("ignore")).empty());
    const auto w = findings(b, rules("warning"));
    REQUIRE(w.size() == 1);
    CHECK(w[0].severity == "warning");
    CHECK(compute_connectivity(b).track_vias.empty());
    CHECK(compute_connectivity(b, true, false, true).track_vias == std::vector<std::pair<int, int>>{{0, 0}});
}

TEST_CASE("the report gives the distance to the nanometre", "[via_centre]") {
    const Board b = with_via(seg("0.000001 0", "5 0"));
    const auto v = findings(b);
    REQUIRE(v.size() == 1);
    CHECK_THAT(describe(b, v[0]), ContainsSubstring("track_not_centered_on_via: a track end is 0.000001 mm from the centre of the via on F.Cu"));
    DrcOptions o;
    std::ostringstream s;
    write_json(s, b, rules(), run_drc(b, rules(), o), "b.kicad_pcb");
    CHECK_THAT(s.str(), ContainsSubstring("\"type\": \"track_not_centered_on_via\""));
}

TEST_CASE("the findings do not depend on the number of threads", "[via_centre]") {
    Pcb p;
    for (int i = 0; i < 60; ++i) {
        p.via(2 * i, 0, 0.6, 0.3, "GND").via(2 * i, 5, 0.6, 0.3, "GND");
        p.segment(2 * i + 0.1, 0, 2 * i, 5.1, 0.2, i % 2 ? "F.Cu" : "B.Cu", "GND");
    }
    const Board b = read_board(p.str());
    const auto one = findings(b);
    REQUIRE(one.size() == 60);
    for (int threads : {2, 7}) {
        const auto many = findings(b, rules(), threads);
        REQUIRE(many.size() == one.size());
        for (std::size_t i = 0; i < one.size(); ++i) CHECK(describe(b, many[i]) == describe(b, one[i]));
    }
}

TEST_CASE("arc-to-via connectivity follows KiCad SHAPE_ARC::Collide", "[via_centre][connectivity]") {
    // Seed 104064735: an arc strictly inside a via's circle at >= width/2 from the rim is not
    // connected in KiCad, so it produces no track_not_centered_on_via finding (in either order).
    const std::string via_str = "(via (at 55 45) (size 0.8) (drill 0.4) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const std::string arc_inside = "(arc (start 55.103603 44.825922) (mid 55.03455 44.95644) (end 55 45.1) (width 0.25) (layer \"F.Cu\") (net 1))\n";
    CHECK(findings(read_board(Pcb().raw(via_str).raw(arc_inside).str())).empty());
    CHECK(findings(read_board(Pcb().raw(arc_inside).raw(via_str).str())).empty());

    // Seed 104062284: clockwise arc ending 1 nm inside the via rim is disconnected in KiCad; the
    // same arc drawn counter-clockwise connects and reports track_not_centered_on_via.
    const std::string via2 = "(via (at 65 5) (size 0.45) (drill 0.4) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const std::string cw = "(arc (start 65.947277 4.402009) (mid 65.492481 4.587882) (end 65.224999 5) (width 0.3) (layer \"F.Cu\") (net 1))\n";
    const std::string ccw = "(arc (start 65.224999 5) (mid 65.492481 4.587882) (end 65.947277 4.402009) (width 0.3) (layer \"F.Cu\") (net 1))\n";
    CHECK(findings(read_board(Pcb().raw(via2).raw(cw).str())).empty());
    CHECK(findings(read_board(Pcb().raw(via2).raw(ccw).str())).size() == 1);
    CHECK(findings(read_board(Pcb().raw(ccw).raw(via2).str())).size() == 1);
}

TEST_CASE("the track contacts its own layer but the via hit test uses the widest pad", "[via_centre]") {
    const std::string custom = R"((padstack (mode custom) (layer "In1.Cu" (size 0.900001)) (layer "B.Cu" (size 0.4))))";
    CHECK(found(seg("0.45 0", "4 0", "In1.Cu"), custom) == 1);
    CHECK(found(seg("0.450001 0", "4 0", "In1.Cu"), custom) == 0);
    CHECK(found(seg("0.45 0", "4 0", "In2.Cu"), custom) == 0);
    CHECK(found(seg("0.3 0", "4 0", "B.Cu"), custom) == 0);
    CHECK(found(seg("0.299999 0", "4 0", "B.Cu"), custom) == 1);
    CHECK(found(seg("0 0", "4 0", "B.Cu"), custom) == 0);
    CHECK(found(seg("0.000001 0", "4 0", "B.Cu"), custom) == 1);
    CHECK(found(seg("0.25 0", "4 0", "B.Cu") + seg("0 0", "0 4", "B.Cu"), custom) == 0);
    CHECK(found(seg("0.25 0", "4 0", "B.Cu") + seg("0 0", "0 4", "F.Cu"), custom) == 1);

    // A backdrill takes the place of the smaller B.Cu pad for the connection.
    const std::string bored = custom + R"( (backdrill (size 1) (layers "B.Cu" "In2.Cu")))";
    CHECK(found(seg("0.45 0", "4 0", "B.Cu"), bored) == 1);
    CHECK(found(seg("0.450001 0", "4 0", "B.Cu"), bored) == 0);
}

TEST_CASE("via padstack entries select the layers for diameter and ring rules", "[via_centre]") {
    const auto grouped = with_via("", R"((padstack (mode front_inner_back) (layer Inner (size 0.4))))");
    const auto& v = grouped.vias.at(0);
    REQUIRE(v.stack);
    CHECK(v.stack->sizes == std::vector<double>{600000, 400000, 400000, 400000});
    CHECK(v.stack->rule_layers == 0b1011);
    CHECK(v.widest() == 600000);
    Rules r = rules();
    r.min_via_diameter = 500000;
    r.min_annular = 100000;
    std::vector<int> rings, diameters;
    for (const auto& f : run_drc(grouped, r).violations) {
        if (f.type == vt::kViaDiameter) diameters.push_back(f.layer);
        if (f.type == vt::kAnnular) rings.push_back(f.layer);
    }
    CHECK(rings == std::vector<int>{1, 3});
    CHECK(diameters == rings);

    const auto custom = with_via("", R"((padstack (mode custom) (layer F.Cu (size 0.7))
        (layer B.Cu (size 0.9)) (layer B.Cu (size 0.4))))");
    const auto& changed = custom.vias.at(0);
    REQUIRE(changed.stack);
    CHECK(changed.stack->sizes == std::vector<double>{700000, 700000, 700000, 400000});
    CHECK(changed.stack->rule_layers == 0b1001);
    CHECK(changed.widest() == 700000);
    CHECK_FALSE(custom.incomplete_geometry);
    const auto outside = with_via("", "(padstack (mode custom) (layer In30.Cu (size 1)))");
    CHECK_FALSE(outside.incomplete_geometry);
    CHECK(outside.vias.at(0).widest() == 1000000);
    const auto disabled = with_via("", "(padstack (mode custom) (layer In3.Cu (size 0.4)))");
    const int off = disabled.layer_index("In3.Cu");
    REQUIRE(disabled.disabled(off));
    CHECK_FALSE(disabled.incomplete_geometry);
    CHECK(disabled.vias.at(0).layers == 0xF);
    CHECK(disabled.vias.at(0).size_on(off) == 400000);
    rings.clear();
    diameters.clear();
    for (const auto& f : run_drc(disabled, r).violations) {
        if (f.type == vt::kViaDiameter) diameters.push_back(f.layer);
        if (f.type == vt::kAnnular) rings.push_back(f.layer);
    }
    CHECK(rings == std::vector<int>{off});
    CHECK(diameters == rings);
    CHECK(with_via("", "(padstack (mode other))").incomplete_geometry);
    CHECK_THROWS_WITH(with_via("", "(padstack (mode custom) (layer Inner (size 1)))"),
                      ContainsSubstring("invalid via padstack layer"));
}

TEST_CASE("via size and layer fields take effect in file order", "[via_centre][board]") {
    const auto before = with_via("", R"((padstack (mode custom) (layer F.Cu (size 0.4))) (size 0.9))");
    CHECK(before.vias.at(0).size_on(0) == 900000);
    CHECK(before.vias.at(0).size_on(2) == 900000);
    const auto normal = with_via("", R"((padstack (layer B.Cu (size 0.9))))");
    CHECK_FALSE(normal.vias.at(0).stack);
    CHECK(normal.vias.at(0).size_on(0) == 900000);
    const auto late = with_via("", R"((padstack (layer B.Cu (size 0.9)) (mode custom)))");
    CHECK(late.vias.at(0).size_on(0) == 900000);
    const auto two = with_via("", R"((padstack (mode custom) (layer In1.Cu (size 0.9)))
        (padstack (layer B.Cu (size 0.4))))");
    CHECK(two.vias.at(0).size_on(1) == 900000);
    CHECK(two.vias.at(0).size_on(3) == 400000);
    const auto grouped = with_via("", R"((padstack (mode custom) (layer In2.Cu (size 1.2))
        (mode front_inner_back) (layer In1.Cu (size 0.8))))");
    CHECK(grouped.vias.at(0).widest() == 800000);
    CHECK(grouped.vias.at(0).size_on(2) == 800000);
}
