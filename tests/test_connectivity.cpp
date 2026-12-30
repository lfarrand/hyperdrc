// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The copper graph (hd/connectivity.hpp): zone islands as nodes, KiCad's rules for what they
// connect to, the net a via takes from zones, and the graph against a brute-force search.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <deque>
#include <filesystem>
#include <iterator>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "pad_outlines.hpp"
#include "thermal.hpp"
#include "hd/board.hpp"
#include "hd/connectivity.hpp"
#include "hd/dangling.hpp"
#include "hd/report.hpp"
#include "hd/polygon.hpp"

using namespace hd;
using hd::test::Pcb;

namespace {

std::string square(double x0, double y0, double x1, double y1) {
    std::ostringstream s;
    s << "(pts (xy " << x0 << " " << y0 << ") (xy " << x1 << " " << y0 << ") (xy " << x1 << " " << y1 << ") (xy " << x0 << " " << y1 << "))";
    return s.str();
}

// A zone with the given rectangles as its fill on `layer`.
std::string zone(const std::string& net, const std::string& layer, const std::vector<std::array<double, 4>>& fills) {
    std::array<double, 4> all = fills[0];
    std::string islands;
    for (const auto& f : fills) {
        all = {std::min(all[0], f[0]), std::min(all[1], f[1]), std::max(all[2], f[2]), std::max(all[3], f[3])};
        islands += " (filled_polygon (layer \"" + layer + "\") " + square(f[0], f[1], f[2], f[3]) + ")";
    }
    return "(zone " + net + " (layer \"" + layer + "\") (hatch edge 0.5) (connect_pads (clearance 0.2)) (min_thickness 0.25) (fill yes)"
           " (polygon " + square(all[0], all[1], all[2], all[3]) + ")" + islands + ")";
}
const std::string kGnd = "(net 1) (net_name \"GND\")", k5V = "(net 2) (net_name \"+5V\")", kSig = "(net 3) (net_name \"SIG\")",
                  kNone = "(net 0) (net_name \"\")";

std::string footprint(const std::string& pads) {
    return "(footprint \"t:t\" (layer \"F.Cu\") (at 0 0) " + pads + ")";
}

std::uint32_t island(const CopperGraph& g, int zone, int fill) {
    for (std::uint32_t i = 0; i < g.nodes.size(); ++i)
        if (g.nodes[i].kind == CopperKind::Island && g.nodes[i].index == zone && g.nodes[i].fill == fill) return i;
    FAIL("no such island");
    return 0;
}

bool linked(const CopperGraph& g, std::uint32_t a, std::uint32_t b) {
    const auto n = g.neighbours(a), m = g.neighbours(b);
    const bool ab = std::binary_search(n.begin(), n.end(), b);
    CHECK(ab == std::binary_search(m.begin(), m.end(), a));
    return ab;
}

}  // namespace

TEST_CASE("a large arc uses both chords to connect a segment", "[connectivity][kicad_arc]") {
    for (const double y : {9.86, 9.84, 9.88, 9.30}) {
        for (bool arc_first : {false, true}) {
            CAPTURE(y, arc_first);
            Pcb p;
            const std::string arc = "(arc (start 10 10) (mid 30 10.1) (end 50 10) (width 0.2) (layer F.Cu) (net 1))";
            if (arc_first) p.raw(arc);
            p.segment(19.99, y, 20.01, y, 0.2, "F.Cu", "GND");
            if (!arc_first) p.raw(arc);
            const auto c = compute_connectivity(read_board(p.str()));
            CHECK(linked(c.graph, c.graph.track(0), c.graph.track(1)) == (y != 9.30));
        }
    }
}

TEST_CASE("connectivity uses the arc box without a clearance in either UUID order", "[connectivity][kicad_arc]") {
    for (bool reverse : {false, true}) {
        for (int gap : {300002, 300003}) {
            CAPTURE(reverse, gap);
            Pcb p;
            p.raw(std::string("(arc (start 10 10) (mid 30 10.1) (end 50 10) (width 0.2) (layer F.Cu) (net 1) (uuid ") +
                  (reverse ? "b" : "a") + "))");
            const std::string y = gap == 300002 ? "9.699998" : "9.699997";
            p.raw("(segment (start 19.99 " + y + ") (end 20.01 " + y + ") (width 0.2) (layer F.Cu) (net 1) (uuid " +
                  (reverse ? "a" : "b") + "))");
            const auto c = compute_connectivity(read_board(p.str()));
            CHECK(linked(c.graph, c.graph.track(0), c.graph.track(1)) == (gap == 300002));
        }
    }
}

TEST_CASE("a zone cannot connect a via or pad on a machined layer", "[connectivity][machining]") {
    for (const std::string layer : {"In1.Cu", "In2.Cu"}) {
        CAPTURE(layer);
        Pcb p(true, 2);
        const std::string bore = "(backdrill (size 0.4) (layers B.Cu In2.Cu))";
        p.raw("(via (at 0 0) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net 1) " + bore + ")");
        p.raw(footprint("(pad 1 thru_hole circle (at 4 0) (size 0.6 0.6) (drill 0.3) (layers *.Cu) (net 1 GND) " + bore + ")"));
        p.raw(zone(kGnd, layer, {{-1, -1, 5, 1}}));
        const auto c = compute_connectivity(read_board(p.str()));
        const auto& g = c.graph;
        CHECK(linked(g, g.via(0), island(g, 0, 0)) == (layer == "In1.Cu"));
        CHECK(linked(g, g.pad(0), island(g, 0, 0)) == (layer == "In1.Cu"));
    }
}

TEST_CASE("each island of a zone is a node, connected on its own layer only", "[connectivity]") {
    Pcb p(true, 2);
    p.segment(1, 1, 20, 1, 0.2, "F.Cu", "GND").segment(1, 2, 5, 2, 0.2, "B.Cu", "GND");
    p.via(2, 5, 0.6, 0.3, "GND").via(12, 5, 0.6, 0.3, "GND");
    p.raw(zone(kGnd, "F.Cu", {{0, 0, 10, 10}, {11, 3, 20, 10}}));
    const Board b = read_board(p.str());
    const CopperGraph g = compute_connectivity(b).graph;
    REQUIRE(g.nodes.size() == 6);
    const auto left = island(g, 0, 0), right = island(g, 0, 1);
    CHECK(g.nodes[left].layers == 1u);
    CHECK(g.nodes[left].first_layer == 0);
    CHECK(linked(g, g.track(0), left));
    CHECK_FALSE(linked(g, g.track(0), right));
    CHECK_FALSE(linked(g, g.track(1), left));  // another layer
    CHECK(linked(g, g.via(0), left));
    CHECK(linked(g, g.via(1), right));
    CHECK_FALSE(linked(g, left, right));  // islands of one zone
    // Copper of one net joined together: the track, the first via and the left island.
    CHECK(g.clusters == 3);
    CHECK(g.nodes[g.track(0)].cluster == g.nodes[left].cluster);
    CHECK(g.nodes[g.via(0)].cluster == g.nodes[left].cluster);
    CHECK(g.nodes[g.via(1)].cluster == g.nodes[right].cluster);
    CHECK(g.nodes[right].cluster != g.nodes[left].cluster);
}

TEST_CASE("copper that only touches an island's outline isn't connected to it", "[connectivity]") {
    Pcb p;
    // Exactly touching, and 1 nm into it.
    for (const char* x : {"10.1", "10.099999"})
        p.raw("(segment (start " + std::string(x) + " 1) (end 15 1) (width 0.2) (layer \"F.Cu\") (net 1))");
    for (const char* x : {"10.3", "10.299999"})
        p.raw("(via (at " + std::string(x) + " 5) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 1))");
    p.raw(zone(kGnd, "F.Cu", {{0, 0, 10, 10}}));
    const CopperGraph g = compute_connectivity(read_board(p.str())).graph;
    const auto z = island(g, 0, 0);
    CHECK_FALSE(linked(g, g.track(0), z));
    CHECK(linked(g, g.track(1), z));
    CHECK_FALSE(linked(g, g.via(0), z));
    CHECK(linked(g, g.via(1), z));
}

TEST_CASE("a zone connects a pad or a free via of its own net only, a track or a via of any", "[connectivity]") {
    Pcb p;
    p.segment(1, 1, 3, 1, 0.2, "F.Cu", "SIG");
    p.via(2, 4, 0.6, 0.3, "SIG").raw("(via (at 4 4) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (free yes) (net 3))");
    p.raw("(via (at 6 4) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (free yes) (net 1))");
    p.raw(footprint("(pad \"1\" smd rect (at 2 7) (size 1 1) (layers \"F.Cu\") (net 1 \"GND\"))"
                    " (pad \"2\" smd rect (at 5 7) (size 1 1) (layers \"F.Cu\") (net 3 \"SIG\"))"));
    p.raw(zone(kGnd, "F.Cu", {{0, 0, 10, 10}}));
    // A footprint's own zone and a rule area are not in KiCad's graph.
    p.raw(footprint(zone(kGnd, "F.Cu", {{0, 0, 10, 10}})));
    const Board b = read_board(p.str());
    const CopperGraph g = compute_connectivity(b, false).graph;
    REQUIRE(g.nodes.size() == 1 + 3 + 2 + 1);
    const auto z = static_cast<std::uint32_t>(g.nodes.size() - 1);
    CHECK(linked(g, g.track(0), z));
    CHECK(linked(g, g.via(0), z));
    CHECK_FALSE(linked(g, g.via(1), z));
    CHECK(linked(g, g.via(2), z));
    CHECK(linked(g, g.pad(0), z));
    CHECK_FALSE(linked(g, g.pad(1), z));
}

TEST_CASE("zones of one net connect where a corner of one is in the other", "[connectivity]") {
    Pcb p;
    p.raw(zone(kGnd, "F.Cu", {{0, 0, 10, 10}}));
    p.raw(zone(kGnd, "F.Cu", {{8, 8, 20, 20}}));   // a corner in the first
    p.raw(zone(k5V, "F.Cu", {{9, 9, 12, 12}}));    // another net
    p.raw(zone(kGnd, "B.Cu", {{0, 0, 10, 10}}));   // another layer
    p.raw(zone(kGnd, "F.Cu", {{-2, 4, 12, 6}}));   // crosses the first with no corner in it
    p.raw(zone(kGnd, "F.Cu", {{30, 0, 40, 10}}));  // apart
    const CopperGraph g = compute_connectivity(read_board(p.str())).graph;
    REQUIRE(g.nodes.size() == 6);
    CHECK(linked(g, 0, 1));
    for (std::uint32_t k : {2u, 3u, 4u, 5u}) CHECK_FALSE(linked(g, 0, k));
    CHECK(g.nodes[0].cluster == g.nodes[1].cluster);
}

TEST_CASE("zone connections round the nearest point on a sloping edge to whole nm", "[connectivity]") {
    Board b = load_board(std::filesystem::path(HD_TEST_KICAD) / "zone_vertex.kicad_pcb");
    auto& fill = b.zones.at(1).fills.at(0).poly;
    auto rings = fill.rings();
    // The edge has slope 5/16. Moving right 1 nm puts the tip 0.298 nm outside.
    auto check = [&](int dx, int dy, bool connected) {
        CAPTURE(dx, dy);
        rings.at(0).at(2) = {10000000.0 + dx, 6562500.0 + dy};
        fill = Polygon(rings);
        const auto g = compute_connectivity(b).graph;
        CHECK(linked(g, island(g, 0, 0), island(g, 1, 0)) == connected);
        CHECK((island_states(b, g).at(1).at(0) == IslandState::Isolated) == !connected);
    };
    check(0, -1, false);
    check(0, 0, true);
    check(1, 0, true);
    check(2, 0, false);
    check(0, 1, true);
}

TEST_CASE("a via that touches zones only takes the net of one of them", "[connectivity]") {
    Pcb p(true, 2);
    p.via(2, 2, 0.6, 0.3, "").via(4, 2, 0.6, 0.3, "SIG").via(6, 2, 0.6, 0.3, "+5V").via(8, 2, 0.6, 0.3, "SIG");
    p.segment(8, 2, 8, 6, 0.2, "F.Cu", "SIG");
    p.raw(zone(k5V, "In1.Cu", {{0, 0, 10, 10}}));
    p.raw(zone(kGnd, "In2.Cu", {{3, 0, 10, 10}}));
    const Board b = read_board(p.str());
    const Connectivity c = compute_connectivity(b);
    CHECK(c.via_net == std::vector<int>{2, 1, 2, 3});  // +5V; the first of the two; its own; it has a track
    CHECK(c.renetted == 2);
    CHECK(c.graph.nodes[c.graph.via(1)].net == 1);
    CHECK(compute_connectivity(b, false).via_net == std::vector<int>{0, 3, 2, 3});
}

TEST_CASE("zone connections don't flash a via's unused layers, and a list of them can bar a zone", "[connectivity]") {
    Pcb p(true, 2);
    const std::string at = "(size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (remove_unused_layers yes) (keep_end_layers yes)";
    p.raw("(via (at 2 2) " + at + " (net 1))");
    p.raw("(via (at 4 2) " + at + " (zone_layer_connections) (net 1))");
    p.raw("(via (at 6 2) " + at + " (zone_layer_connections \"In1.Cu\") (net 1))");
    p.raw(footprint("(pad \"1\" thru_hole circle (at 8 2) (size 1 1) (drill 0.5) (layers \"*.Cu\") (remove_unused_layers yes)"
                    " (zone_layer_connections) (net 1 \"GND\"))"));
    p.raw(zone(kGnd, "In1.Cu", {{0, 0, 10, 10}}));
    const Board b = read_board(p.str());
    REQUIRE(b.vias[1].zone_connections == 0u);
    CHECK_FALSE(b.vias[0].zone_connections);
    const Connectivity c = compute_connectivity(b);
    const auto z = island(c.graph, 0, 0);
    CHECK(linked(c.graph, c.graph.via(0), z));
    CHECK_FALSE(linked(c.graph, c.graph.via(1), z));
    CHECK(linked(c.graph, c.graph.via(2), z));
    CHECK_FALSE(linked(c.graph, c.graph.pad(0), z));
    CHECK(c.via == std::vector<std::uint64_t>{0b1001, 0b1001, 0b1011});
}

TEST_CASE("a surface pad is connected through its first copper layer only", "[connectivity]") {
    Pcb p;
    p.raw(footprint("(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\" \"B.Cu\") (net 1 \"GND\"))"));
    p.segment(0, 0, 5, 0, 0.2, "F.Cu", "GND").segment(0, 0, 5, 0, 0.2, "B.Cu", "GND");
    p.raw(zone(kGnd, "B.Cu", {{-2, -2, 2, 2}}));
    const CopperGraph g = compute_connectivity(read_board(p.str())).graph;
    CHECK(linked(g, g.pad(0), g.track(0)));
    CHECK_FALSE(linked(g, g.pad(0), g.track(1)));
    CHECK_FALSE(linked(g, g.pad(0), island(g, 0, 0)));
}

TEST_CASE("a padstack's shape centre on any layer connects it to an island", "[connectivity]") {
    // B.Cu's shape is 3 mm to the right; the F.Cu island there has no copper of the pad.
    Pcb p;
    p.raw(footprint("(pad \"1\" thru_hole circle (at 0 0) (size 1 1) (drill 0.4) (layers \"*.Cu\") (net 1 \"GND\")"
                    " (padstack (mode front_inner_back) (layer \"B.Cu\" (shape circle) (size 1 1) (offset 3 0))))"));
    p.raw(zone(kGnd, "F.Cu", {{2.8, -0.2, 3.2, 0.2}}));
    const Board b = read_board(p.str());
    REQUIRE(b.pads[0].copper.size() == 2);
    const CopperGraph g = compute_connectivity(b).graph;
    CHECK(linked(g, g.pad(0), island(g, 0, 0)));
}

TEST_CASE("an empty board has an empty graph", "[connectivity]") {
    const CopperGraph g = compute_connectivity(read_board(Pcb().str())).graph;
    CHECK(g.nodes.empty());
    CHECK(g.clusters == 0);
    // Islands and nothing else: no grid to search.
    Pcb p;
    p.raw(zone(kNone, "F.Cu", {{0, 0, 1, 1}}));
    const CopperGraph z = compute_connectivity(read_board(p.str())).graph;
    REQUIRE(z.nodes.size() == 1);
    CHECK(z.nodes[0].cluster == -1);  // no net
}

TEST_CASE("the graph matches a brute-force search on random boards", "[connectivity]") {
    std::mt19937 rng(7);
    auto real = [&](double a, double b) { return a + (b - a) * static_cast<double>(rng() % 1000003) / 1000003.0; };
    std::size_t with_islands = 0;
    for (int round = 0; round < 30; ++round) {
        Pcb p(true, 1);
        const std::vector<std::string> layers = {"F.Cu", "In1.Cu", "B.Cu"}, nets = {"", "GND", "+5V", "SIG"};
        const std::vector<std::string> zone_nets = {kNone, kGnd, k5V, kSig};
        const double size = round % 2 ? 20 : 8;
        for (int i = 0; i < 60; ++i) {
            const double x = real(0, size), y = real(0, size);
            p.segment(x, y, x + real(-3, 3), y + real(-3, 3), real(0.1, 0.6), layers[rng() % 3], nets[rng() % 4]);
        }
        for (int i = 0; i < 40; ++i) p.via(real(0, size), real(0, size), 0.6, 0.3, nets[rng() % 4]);
        for (int i = 0; i < 6; ++i) {
            std::vector<std::array<double, 4>> fills;
            for (int k = 0; k < 3; ++k) {
                const double x = real(0, size), y = real(0, size);
                fills.push_back({x, y, x + real(0.1, 6), y + real(0.1, 6)});
            }
            p.raw(zone(zone_nets[rng() % 4], layers[rng() % 3], fills));
        }
        const Board b = read_board(p.str());
        const CopperGraph g = compute_connectivity(b).graph;

        // Every pair of nodes, by distance to every edge.
        struct Shape { Vec a, c; double r; const Polygon* poly; };
        std::vector<Shape> s;
        for (const auto& n : g.nodes) {
            const auto i = static_cast<std::size_t>(n.index);
            if (n.kind == CopperKind::Track) s.push_back({b.tracks[i].a, b.tracks[i].b, b.tracks[i].width / 2, nullptr});
            else if (n.kind == CopperKind::Via) s.push_back({b.vias[i].at, b.vias[i].at, b.vias[i].size / 2, nullptr});
            else s.push_back({{}, {}, 0, &b.zones[i].fills[static_cast<std::size_t>(n.fill)].poly});
        }
        auto inside = [](Vec v, const Polygon& q) { return v.x >= q.box().minx && v.x <= q.box().maxx && v.y >= q.box().miny && v.y <= q.box().maxy; };
        std::set<std::pair<std::uint32_t, std::uint32_t>> want, got;
        for (std::uint32_t i = 0; i < s.size(); ++i)
            for (std::uint32_t j = i + 1; j < s.size(); ++j) {
                if (!(g.nodes[i].layers & g.nodes[j].layers)) continue;
                bool meet = false;
                if (s[i].poly) {
                    if (g.nodes[i].index == g.nodes[j].index || g.nodes[i].net != g.nodes[j].net) continue;
                    for (Vec v : s[i].poly->rings()[0]) meet = meet || inside(v, *s[j].poly);
                    for (Vec v : s[j].poly->rings()[0]) meet = meet || inside(v, *s[i].poly);
                } else if (s[j].poly) {
                    meet = inside(s[i].a, *s[j].poly) || inside(s[i].c, *s[j].poly);
                    for (std::size_t e = 0; e < s[j].poly->edge_count(); ++e)
                        meet = meet || closest_segments(s[i].a, s[i].c, s[j].poly->edge_a(e), s[j].poly->edge_b(e)).dist < s[i].r;
                } else {
                    meet = closest_segments(s[i].a, s[i].c, s[j].a, s[j].c).dist < s[i].r + s[j].r;
                }
                if (meet) want.insert({i, j});
            }
        for (std::uint32_t i = 0; i < g.nodes.size(); ++i)
            for (std::uint32_t j : g.neighbours(i)) got.insert({std::min(i, j), std::max(i, j)});
        CHECK(got == want);
        with_islands += static_cast<std::size_t>(std::count_if(want.begin(), want.end(), [&](const auto& e) { return s[e.second].poly; }));
        // A cluster is one net, and holds every neighbour of that net.
        for (std::uint32_t i = 0; i < g.nodes.size(); ++i) {
            CHECK((g.nodes[i].cluster >= 0) == (g.nodes[i].net > 0));
            for (std::uint32_t j : g.neighbours(i))
                if (g.nodes[i].net > 0) CHECK((g.nodes[i].cluster == g.nodes[j].cluster) == (g.nodes[i].net == g.nodes[j].net));
        }
    }
    CHECK(with_islands > 500);
}

TEST_CASE("ratsnest counts populated islands and keeps the original net of a free pad", "[connectivity]") {
    Pcb p(true, 2);
    p.raw(zone(kGnd, "In1.Cu", {{0, 0, 10, 10}, {15, 0, 20, 10}, {25, 0, 30, 10}}));
    p.via(2, 2, 0.6, 0.3, "GND").via(8, 2, 0.6, 0.3, "GND").via(18, 2, 0.6, 0.3, "GND");
    p.raw("(net 4 \"unconnected-(P1-Pad1)\")");
    p.raw(footprint("(pad \"1\" smd circle (at 0 20) (size 1 1) (layers \"F.Cu\") (pintype \"free\") (net 4 \"unconnected-(P1-Pad1)\"))"
                    " (pad \"2\" smd circle (at 6 20) (size 1 1) (layers \"F.Cu\") (net 4 \"unconnected-(P1-Pad1)\"))"));
    p.segment(0, 20, 3, 20, 0.2, "F.Cu", "SIG");
    p.segment(0, 23, 3, 23, 0.2, "F.Cu", "").segment(0, 25, 3, 25, 0.2, "F.Cu", "");
    const Board b = read_board(p.str());
    const auto c = compute_connectivity(b);
    const auto& g = c.graph;
    const auto r = find_unconnected(b, g);
    REQUIRE(r.edges.size() == 2);
    REQUIRE(r.clusters.size() == 4);
    CHECK(r.clusters[0] == std::vector<std::uint32_t>{g.via(0), g.via(1), island(g, 0, 0)});
    CHECK(r.clusters[1] == std::vector<std::uint32_t>{g.via(2), island(g, 0, 1)});
    CHECK(g.nodes[r.edges[0].source].kind == CopperKind::Island);
    CHECK(g.nodes[r.edges[0].target].kind == CopperKind::Island);
    CHECK(g.nodes[r.edges[1].source].kind == CopperKind::Pad);
    CHECK(g.nodes[r.edges[1].target].kind == CopperKind::Pad);
    CHECK(c.free_pad_net[0] == b.tracks[0].net);
}

TEST_CASE("a ratsnest edge uses the closer zone vertex and respects the layer", "[connectivity]") {
    for (const auto layer : {"F.Cu", "B.Cu"}) {
        Pcb p;
        p.raw(zone(kGnd, "F.Cu", {{0, 0, 10, 10}}));
        p.segment(1, 1, 2, 1, 0.2, "F.Cu", "GND").segment(15, 0, 16, 0, 0.2, layer, "GND");
        const Board b = read_board(p.str());
        auto rules = Rules{};
        rules.severities["track_dangling"] = "ignore";
        rules.severities[vt::kIsolated] = "ignore";  // The fill has no pad. Test the ratsnest separately.
        const auto r = run_drc(b, rules);
        REQUIRE(r.violations.size() == 1);
        const auto& v = r.violations.front();
        CHECK(v.type == vt::kUnconnected);
        CHECK(v.layer == -1);
        CHECK(v.severity == "error");
        CHECK(describe(b, v).find("missing connection") != std::string::npos);
        CHECK((v.items[0].kind == ItemKind::Zone || v.items[1].kind == ItemKind::Zone) == (std::string(layer) == "F.Cu"));
        std::ostringstream json;
        write_json(json, b, rules, r, "board");
        CHECK(json.str().find("\"zone_links\"") != std::string::npos);
        rules.severities[vt::kUnconnected] = "warning";
        CHECK(run_drc(b, rules).violations.front().severity == "warning");
        rules.severities[vt::kUnconnected] = "ignore";
        CHECK(run_drc(b, rules).violations.empty());
    }
}

TEST_CASE("ratsnest has minimum weight, including ties and coincident anchors", "[connectivity]") {
    std::mt19937 random(48);
    for (int pass = 0; pass < 70; ++pass) {
        Board b;
        CopperGraph g;
        const int n = pass + 2;
        for (int i = 0; i < n; ++i) {
            Via v;
            if (pass) v.at = {double(random() % 50) * 1000, double(random() % 50) * 1000};
            b.vias.push_back(v);
            g.nodes.push_back({CopperKind::Via, i, -1, 1, 0, 1, i});
        }
        g.start.resize(n + 1);
        g.clusters = n;
        const auto r = find_unconnected(b, g);
        REQUIRE(r.edges.size() == static_cast<std::size_t>(n - 1));
        auto weight = [&](int i, int j) { return std::max(1.0, std::round(length(b.vias[i].at - b.vias[j].at))); };
        double got = 0, want = 0;
        for (const auto& edge : r.edges) got += weight(edge.source, edge.target);
        // Prim's algorithm on the complete graph.
        std::vector<double> best(n, kNoLimit);
        best[0] = 0;
        for (int step = 0; step < n; ++step) {
            int next = -1;
            for (int i = 0; i < n; ++i)
                if (best[i] >= 0 && (next < 0 || best[i] < best[next])) next = i;
            REQUIRE(next >= 0);
            want += best[next];
            best[next] = -1;
            for (int i = 0; i < n; ++i) best[i] = std::min(best[i], weight(next, i));
        }
        CHECK(got == want);
    }
}

TEST_CASE("filled board rectangles join the ratsnest but do not flash a via", "[connectivity]") {
    Pcb p;
    p.raw(R"((gr_rect (start 1 1) (end 5 3) (stroke (width 0.2) (type solid)) (fill yes) (layer "F.Cu") (net 1) (uuid "bridge"))
             (gr_rect (start -15.000001 1) (end -11 3.000001) (stroke (width 0) (type solid)) (fill solid) (layer "F.Cu") (net 1) (uuid "alone"))
             (via (at 3 2) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (remove_unused_layers yes) (keep_end_layers no) (net 1)))");
    p.raw(footprint(R"((pad "1" smd rect (at 0.5 2) (size 0.9 1) (layers "F.Cu") (net 1 "GND")))"));
    p.segment(4, 2, 6, 2, 0.2, "F.Cu", "GND");
    p.raw(zone(kGnd, "F.Cu", {{4.5, 2.5, 5.5, 3.5}}));
    const Board b = read_board(p.str());
    REQUIRE(b.graphics.size() == 2);
    CHECK_FALSE(b.unread_connections);
    CHECK(graphic_anchors(b.graphics[1].geom).front().x == -13000001);
    CHECK(graphic_anchors(b.graphics[1].geom).front().y == 2000000);
    const auto c = compute_connectivity(b);
    CHECK(c.via[0] == 0);
    const auto& g = c.graph;
    REQUIRE(g.clusters == 2);
    const auto bridge = g.pad(0) + 1;
    REQUIRE(g.nodes[bridge].kind == CopperKind::Graphic);
    for (auto id : {g.pad(0), g.track(0), g.via(0), island(g, 0, 0)}) CHECK(linked(g, id, bridge));
    const auto r = find_unconnected(b, g);
    REQUIRE(r.edges.size() == 1);
    CHECK((r.edges[0].source == bridge + 1 || r.edges[0].target == bridge + 1));
    std::ostringstream json;
    write_json(json, b, Rules{}, run_drc(b, Rules{}), "rectangles");
    CHECK(json.str().find("\"alone\"") != std::string::npos);
}

TEST_CASE("board graphics connect tracks and vias only on their layer", "[connectivity][graphic]") {
    Pcb p;
    p.raw(footprint(R"((property "Reference" "U1")
        (pad "A" smd circle (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "GND"))
        (pad "B" smd circle (at 10 0) (size 1 1) (layers "B.Cu") (net 1 "GND"))
        (fp_line (start 0 0) (end 10 0) (width 0.2) (layer F.Cu)))"));
    p.segment(0, 0, 3, 0, 0.2, "F.Cu", "+5V").via(7, 0, 0.6, 0.3, "+5V");
    p.segment(7, 0, 10, 0, 0.2, "B.Cu", "GND");
    p.raw("(gr_line (start 3 0) (end 7 0) (width 0.2) (layer F.Cu) (net 2))");
    p.raw(zone(kGnd, "B.Cu", {{4, -1, 6, 1}}));
    const Board b = read_board(p.str());
    const auto c = compute_connectivity(b);
    const auto& g = c.graph;
    REQUIRE(g.nodes.size() == 7);
    const auto line = g.pad(1) + 1;
    REQUIRE(g.nodes[line].kind == CopperKind::Graphic);
    CHECK(g.nodes[line].index == 1);  // the footprint line has no node
    CHECK(linked(g, line, g.track(0)));
    CHECK(linked(g, line, g.via(0)));
    CHECK_FALSE(linked(g, line, g.track(1)));
    CHECK_FALSE(linked(g, line, island(g, 0, 0)));
    CHECK(c.track_net == std::vector<int>{1, 1});
    CHECK(c.graphic_net == std::vector<int>{0, 1});
    CHECK(c.via_net == std::vector<int>{1});
    CHECK(c.renetted == 3);
    CHECK(find_dangling(b, c).empty());
    CHECK(from_to(b, g, "U1-A", "U1-B") == std::vector<std::uint32_t>{0, 1, 2, 3, 4, line});
    CHECK(compute_connectivity(b, false).graphic_net == std::vector<int>{0, 2});
}

TEST_CASE("graphic anchors follow the shape and its fill", "[connectivity][graphic]") {
    Pcb p;
    p.raw(R"((gr_circle (center 3 2) (end 5 2) (width 0.1) (fill no) (layer F.Cu))
             (gr_arc (start 0 0) (mid 1 1) (end 2 0) (width 0.1) (layer F.Cu))
             (gr_rect (start 0 0) (end 5 3) (width 0.2) (fill no) (layer F.Cu))
             (gr_poly (pts (xy 0 0) (xy 1 0) (xy 1 1)) (width 0.2) (fill no) (layer F.Cu))
             (gr_curve (pts (xy 0 0) (xy 1 0) (xy 2 2) (xy 3 2)) (width 0.2) (layer F.Cu))
             (gr_circle (center 3 2) (end 5 2) (width 0.1) (fill yes) (layer F.Cu)))");
    const Board b = read_board(p.str());
    REQUIRE(b.graphics.size() == 6);
    auto check = [&](std::size_t i, std::vector<Vec> expected) {
        CAPTURE(i);
        const auto actual = graphic_anchors(b.graphics[i].geom);
        REQUIRE(actual.size() == expected.size());
        for (std::size_t j = 0; j < actual.size(); ++j) {
            CHECK(actual[j].x == expected[j].x * 1e6);
            CHECK(actual[j].y == expected[j].y * 1e6);
        }
    };
    check(0, {{3, 4}, {5, 2}, {3, 0}, {1, 2}});
    check(1, {{1, 1}, {0, 0}, {2, 0}});
    check(2, {{0, 0}, {5, 0}, {5, 3}, {0, 3}});
    check(3, {{0, 0}, {1, 0}, {1, 1}});
    check(4, {{0, 0}, {3, 2}});
    check(5, {{3, 2}});
}

TEST_CASE("disabled graphics stay separate even where their ends touch", "[connectivity][graphic]") {
    Pcb p;
    p.raw(R"((gr_line (start 0 0) (end 5 0) (layers "*In.Cu") (net 1) (uuid "a"))
             (gr_line (start 5 0) (end 7 0) (layers "*In.Cu") (net 1) (uuid "b")))");
    p.segment(0, 0, 5, 0, 0.2, "F.Cu", "GND");
    const Board b = read_board(p.str());
    const auto c = compute_connectivity(b);
    CHECK(c.graph.clusters == 3);
    CHECK(find_unconnected(b, c.graph).edges.size() == 2);
    CHECK(find_dangling(b, c).size() == 1);
    std::ostringstream json;
    write_json(json, b, Rules{}, run_drc(b, Rules{}), "disabled");
    CHECK(json.str().find("In30.Cu") != std::string::npos);
}

TEST_CASE("a zone can reach the centre of a concave graphic without touching its outline", "[connectivity][graphic]") {
    Pcb p;
    p.raw(R"((gr_poly (pts (xy 0 0) (xy 6 0) (xy 6 1) (xy 1 1) (xy 1 6) (xy 0 6))
             (width 0.1) (fill yes) (layer F.Cu) (net 1)))");
    p.raw(zone(kGnd, "F.Cu", {{2, 2, 4, 4}, {4.5, 4.5, 5, 5}}));
    const auto c = compute_connectivity(read_board(p.str()));
    REQUIRE(c.graph.nodes.size() == 3);
    CHECK(linked(c.graph, 0, island(c.graph, 0, 0)));
    CHECK_FALSE(linked(c.graph, 0, island(c.graph, 0, 1)));
}

TEST_CASE("a graphic with no geometry cannot prove connectivity", "[connectivity][graphic]") {
    const auto b = read_board(Pcb().raw("(gr_poly (pts) (layer F.Cu) (net 1))").str());
    CHECK(b.graphics.empty());
    CHECK(b.unread_connections);
    CHECK(b.unread_copper == 1);
}

TEST_CASE("bare or list fill on a copper rectangle is unread without error", "[connectivity][board]") {
    Pcb p;
    p.raw(R"((gr_rect (start 2 2) (end 12 8) (stroke (width 0.2) (type solid)) (fill) (layer "F.Cu") (uuid "bare"))
             (gr_rect (start 2 10) (end 12 16) (stroke (width 0.2) (type solid)) (fill (solid)) (layer "F.Cu") (uuid "nested"))
             (via (at 5 5) (size 0.8) (drill 0.4) (layers "F.Cu" "B.Cu") (net 1) (uuid "v1"))
             (via (at 9 5) (size 0.8) (drill 0.4) (layers "F.Cu" "B.Cu") (net 1) (uuid "v2")))");
    const Board b = read_board(p.str());
    CHECK(b.graphics.empty());
    CHECK(b.unread_copper == 2);
    CHECK(b.unread_connections);
    // KiCad 10.0.9 parses a bare (fill) as unfilled, so the two vias stay split.
    const auto c = compute_connectivity(b);
    const auto r = find_unconnected(b, c.graph);
    REQUIRE(r.edges.size() == 1);
}

TEST_CASE("fromTo follows a branch and changes layers through a via", "[connectivity]") {
    Pcb p;
    p.raw(footprint(R"((property "Reference" "U1")
        (pad "A" smd circle (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "GND"))
        (pad "B" smd circle (at 10 0) (size 1 1) (layers "B.Cu") (net 1 "GND"))
        (pad "C" smd circle (at 5 5) (size 1 1) (layers "F.Cu") (net 1 "GND"))
        (pad "B" smd circle (at 20 0) (size 1 1) (layers "B.Cu") (net 1 "GND")))"));
    p.segment(0, 0, 5, 0, 0.2, "F.Cu", "GND").via(5, 0, 0.6, 0.3, "GND");
    p.segment(5, 0, 10, 0, 0.2, "B.Cu", "GND").segment(5, 0, 5, 5, 0.2, "F.Cu", "GND");
    Board b = read_board(p.str());
    CopperGraph g = compute_connectivity(b).graph;
    REQUIRE(g.pads == 4);
    using Nodes = std::vector<std::uint32_t>;
    const Nodes ab{0, 1, g.via(0), g.pad(0), g.pad(1)};
    CHECK(from_to(b, g, "u1-a", "U1-B") == ab);
    CHECK(from_to(b, g, "U?-B", "U*-A") == ab);  // the other B is disconnected
    CHECK(from_to(b, g, "U1-A", "U1-C") == Nodes{0, 2, g.pad(0), g.pad(2)});
    CHECK(from_to(b, g, "U1", "U1-A") == Nodes{0, 1, 2, g.via(0), g.pad(0), g.pad(1), g.pad(2)});
    CHECK(from_to(b, g, "U1-*", "U1-A") == from_to(b, g, "U1", "U1-A"));
    CHECK(from_to(b, g, "U1-A", "U1-A").empty());
    CHECK(from_to(b, g, "U1-A", "U1").empty());  // two destinations
    CHECK(from_to(b, g, "U1-A", "U1-?").empty());
    CHECK(from_to(b, g, "missing", "*").empty());
    CHECK(from_to(b, g, "*", "missing").empty());
    b.footprints[0].reference = "J1";
    b.pads[2].footprint = static_cast<int>(b.footprints.size());
    CHECK(from_to(b, g, "J1-A", "J1") == ab);
    b.pads[2].footprint = -1;
    CHECK(from_to(b, g, "J1-A", "J1") == ab);  // omit the start pad and pads without a parent
    CHECK(from_to(b, g, "J1-A", "J1*").empty());  // J1 and J1-B both match
    g.nodes[g.via(0)].net = 2;
    CHECK(from_to(b, g, "J1-A", "J1-B").empty());
    for (auto& node : g.nodes) node.net = 0;
    CHECK(from_to(b, g, "J1-A", "J1-B").empty());
}

TEST_CASE("fromTo needs a connection without zones before it can take a zone", "[connectivity]") {
    Pcb p;
    p.raw(footprint(R"((property "Reference" "U1")
        (pad "1" smd circle (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "GND"))
        (pad "2" smd circle (at 10 0) (size 1 1) (layers "F.Cu") (net 1 "GND")))"));
    p.raw(zone(kGnd, "F.Cu", {{-1, -1, 11, 1}}));
    auto b = read_board(p.str());
    CHECK(from_to(b, compute_connectivity(b).graph, "U1-1", "U1-2").empty());
    for (int x = 0; x < 10; x += 2) p.segment(x, 0, x + 2, 0, 0.2, "F.Cu", "GND");
    b = read_board(p.str());
    auto g = compute_connectivity(b).graph;
    auto path = from_to(b, g, "U1-1", "U1-2");
    CHECK(std::binary_search(path.begin(), path.end(), island(g, 0, 0)));
}

// A direct search with a queue of complete paths. Check the shared prefix tree
// against this search on all 1,024 undirected graphs of two pads and three tracks.
TEST_CASE("fromTo agrees with the path queue on every five-node graph", "[connectivity]") {
    Board b;
    b.footprints.resize(1);
    b.footprints[0].reference = "U";
    b.pads.resize(2);
    b.pads[0].footprint = b.pads[1].footprint = 0;
    b.pads[0].number = "1";
    b.pads[1].number = "2";
    using Path = std::vector<std::uint32_t>;
    for (unsigned mask = 0; mask < 1024; ++mask) {
        CAPTURE(mask);
        CopperGraph g;
        g.tracks = 3;
        g.pads = 2;
        g.nodes.resize(5);
        for (auto& n : g.nodes) n.net = 1;
        g.nodes[3].kind = g.nodes[4].kind = CopperKind::Pad;
        g.nodes[4].index = 1;
        std::array<Path, 5> edges;
        unsigned bit = 1;
        for (unsigned u = 0; u < 5; ++u) {
            for (unsigned v = u + 1; v < 5; ++v, bit <<= 1) {
                if (!(mask & bit)) continue;
                edges[u].push_back(v);
                edges[v].push_back(u);
            }
            g.start.push_back(g.links.size());
            g.links.insert(g.links.end(), edges[u].begin(), edges[u].end());
        }
        g.start.push_back(g.links.size());
        // The reference queue does not use the checker's order or path cache.
        auto reference = [&] {
            Path expected;
            std::deque<Path> queue{{3}};
            while (!queue.empty()) {
                Path path = queue.front();
                queue.pop_front();
                if (path.back() == 4) {
                    bool second = !expected.empty();
                    expected = path;
                    if (second) break;
                }
                for (auto v : edges[path.back()]) {
                    auto contains = [v](const Path& p) { return std::find(p.begin(), p.end(), v) != p.end(); };
                    if (contains(path) || std::any_of(queue.begin(), queue.end(), contains)) continue;
                    queue.push_back(path);
                    queue.back().push_back(v);
                }
            }
            std::sort(expected.begin(), expected.end());
            return expected;
        };
        const Path expected = reference();
        Path changed{1};
        CHECK(from_to(b, g, "U-1", "U-2", &changed) == expected);
        // Include every changed item, even after an earlier order disagreed.
        std::array<unsigned, 5> rank{0, 1, 2, 3, 4};
        std::set<std::uint32_t> changes;
        do {
            for (auto& list : edges)
                std::sort(list.begin(), list.end(), [&](auto x, auto y) { return rank[x] < rank[y]; });
            const Path other = reference();
            std::set_symmetric_difference(expected.begin(), expected.end(), other.begin(), other.end(),
                                          std::inserter(changes, changes.end()));
        } while (std::next_permutation(rank.begin(), rank.end()));
        CHECK(changed == Path(changes.begin(), changes.end()));
    }
}

TEST_CASE("fromTo combines pad pairs before comparing orders in a component", "[connectivity]") {
    Board b;
    b.footprints.resize(1);
    b.footprints[0].reference = "U";
    b.pads.resize(3);
    for (auto& pad : b.pads) pad.footprint = 0;
    b.pads[0].number = "A1";
    b.pads[1].number = "A2";
    b.pads[2].number = "B";
    // A1 (2) can reach B (4) directly or through track 0. A2 (3)
    // always needs track 0 but can also take A1. Their union is fixed.
    CopperGraph g;
    g.tracks = 2;
    g.pads = 3;
    g.nodes = {{CopperKind::Track}, {CopperKind::Track, 1}, {CopperKind::Pad},
               {CopperKind::Pad, 1}, {CopperKind::Pad, 2}};
    for (auto& n : g.nodes) n.net = 1;
    g.start = {0, 4, 5, 7, 8, 10};
    g.links = {1, 2, 3, 4, 0, 0, 4, 0, 0, 2};
    std::vector<std::uint32_t> changed;
    from_to(b, g, "U-A1", "U-B", &changed);
    CHECK(changed == std::vector<std::uint32_t>{0});
    from_to(b, g, "U-A2", "U-B", &changed);
    CHECK(changed == std::vector<std::uint32_t>{2});
    const std::vector<std::uint32_t> path{0, 2, 3, 4};
    CHECK(from_to(b, g, "U-A?", "U-B", &changed) == path);
    CHECK(changed.empty());
    CHECK(from_to(b, g, "U-A?", "U-B") == path);
}

TEST_CASE("fromTo keeps a zone selected by another disconnected route", "[connectivity]") {
    Board b;
    b.footprints.resize(2);
    b.footprints[0].reference = "J";
    b.footprints[1].reference = "K";
    b.pads.resize(4);
    b.zones.resize(2);
    CopperGraph g;
    g.tracks = 3;
    g.pads = 4;
    g.nodes.resize(10);
    for (auto& n : g.nodes) n.net = 1;
    for (int i = 0; i < 4; ++i) {
        b.pads[i].footprint = i / 2;
        b.pads[i].number = i % 2 ? "2" : "1";
        g.nodes[g.pad(i)].kind = CopperKind::Pad;
        g.nodes[g.pad(i)].index = i;
    }
    // J can take track 0 or island 7. K takes island 8 or 9 ahead of
    // tracks 1 and 2. All three islands belong to the same zone.
    g.nodes[7].kind = g.nodes[8].kind = g.nodes[9].kind = CopperKind::Island;
    g.start = {0, 2, 4, 6, 8, 10, 13, 16, 18, 20, 22};
    g.links = {3, 4, 2, 5, 1, 6, 0, 7, 0, 7, 1, 8, 9, 2, 8, 9, 3, 4, 5, 6, 5, 6};
    std::vector<std::uint32_t> changed;
    const std::vector<std::uint32_t> path{0, 3, 4, 5, 6, 8};
    CHECK(from_to(b, g, "?-1", "?-2", &changed) == path);
    CHECK(changed == std::vector<std::uint32_t>{0});
    g.nodes[8].index = g.nodes[9].index = 1;
    CHECK(from_to(b, g, "?-1", "?-2", &changed) == path);
    CHECK(changed == std::vector<std::uint32_t>{0, 7});
}

TEST_CASE("fromTo compares zone parents when paths use different islands", "[connectivity]") {
    Board b;
    b.footprints.resize(1);
    b.footprints[0].reference = "U";
    b.pads.resize(2);
    b.pads[0].footprint = b.pads[1].footprint = 0;
    b.pads[0].number = "1";
    b.pads[1].number = "2";
    b.zones.resize(2);
    // Pads 2 and 3 connect through tracks 0 and 1. The search can take
    // a shorter path through either island 4 or island 5.
    CopperGraph g;
    g.tracks = g.pads = 2;
    g.nodes.resize(6);
    for (auto& n : g.nodes) n.net = 1;
    g.nodes[2].kind = g.nodes[3].kind = CopperKind::Pad;
    g.nodes[3].index = 1;
    g.nodes[4].kind = g.nodes[5].kind = CopperKind::Island;
    g.start = {0, 2, 4, 7, 10, 12, 14};
    g.links = {1, 2, 0, 3, 0, 4, 5, 1, 4, 5, 2, 3, 2, 3};
    std::vector<std::uint32_t> changed{1};
    const std::vector<std::uint32_t> path{2, 3, 4};
    CHECK(from_to(b, g, "U-1", "U-2", &changed) == path);
    CHECK(changed.empty());
    g.nodes[5].index = 1;
    CHECK(from_to(b, g, "U-1", "U-2", &changed) == path);
    CHECK(changed == std::vector<std::uint32_t>{4, 5});
    b.zones[1].teardrop = true;
    CHECK(from_to(b, g, "U-1", "U-2", &changed) == path);
    CHECK(changed == std::vector<std::uint32_t>{4, 5});
}

TEST_CASE("fromTo combines all alternate islands under each zone parent", "[connectivity]") {
    Board b;
    b.footprints.resize(1);
    b.footprints[0].reference = "U";
    b.pads.resize(2);
    b.pads[0].footprint = b.pads[1].footprint = 0;
    b.pads[0].number = "1";
    b.pads[1].number = "2";
    b.zones.resize(2);
    // Track 0 and islands 3, 4 and 5 each connect the two pads.
    // The track also connects them when the component search skips zones.
    CopperGraph g;
    g.tracks = 1;
    g.pads = 2;
    g.nodes.resize(6);
    for (auto& n : g.nodes) n.net = 1;
    g.nodes[1].kind = g.nodes[2].kind = CopperKind::Pad;
    g.nodes[2].index = 1;
    for (unsigned i = 3; i < 6; ++i) g.nodes[i].kind = CopperKind::Island;
    g.start = {0, 2, 6, 10, 12, 14, 16};
    g.links = {1, 2, 0, 3, 4, 5, 0, 3, 4, 5, 1, 2, 1, 2, 1, 2};
    std::vector<std::uint32_t> changed;
    const std::vector<std::uint32_t> path{0, 1, 2};
    CHECK(from_to(b, g, "U-1", "U-2", &changed) == path);
    CHECK(changed == std::vector<std::uint32_t>{0, 3});
    // Reverse order already selects another route. A later order adds zone 1.
    g.nodes[4].index = 1;
    CHECK(from_to(b, g, "U-1", "U-2", &changed) == path);
    CHECK(changed == std::vector<std::uint32_t>{0, 3, 4});
}

TEST_CASE("fromTo identifies the items that change with the order", "[connectivity]") {
    Board b;
    b.footprints.resize(1);
    b.footprints[0].reference = "U";
    b.pads.resize(3);
    b.pads[0].footprint = b.pads[1].footprint = 0;
    b.pads[0].number = "1";
    b.pads[1].number = "2";
    // Nodes 1 and 2 are the endpoints. The first path uses via 0.
    // The other path uses either pad 3 or graphic 4.
    CopperGraph g;
    g.vias = 1;
    g.pads = 3;
    g.nodes = {{CopperKind::Via}, {CopperKind::Pad}, {CopperKind::Pad, 1},
               {CopperKind::Pad, 2}, {CopperKind::Graphic}};
    for (auto& n : g.nodes) n.net = 1;
    g.start = {0, 2, 4, 6, 8, 8};
    g.links = {1, 2, 0, 3, 0, 3, 1, 2};
    std::vector<std::uint32_t> changed;
    const std::vector<std::uint32_t> path{0, 1, 2};
    CHECK(from_to(b, g, "U-1", "U-2", &changed) == path);
    CHECK(changed == std::vector<std::uint32_t>{0, 3});
    g.start[4] = 6;
    g.links[3] = g.links[5] = 4;
    CHECK(from_to(b, g, "U-1", "U-2", &changed) == path);
    CHECK(changed == std::vector<std::uint32_t>{0, 4});
}

TEST_CASE("Parallel contact searches keep graph order and propagated nets", "[connectivity]") {
    Pcb pcb;
    // Enough items for several workers. Each track pair crosses a cell
    // boundary and touches a via. Some pairs start on different nets.
    for (int row = 0; row < 37; ++row) {
        for (int col = 0; col < 40; ++col) {
            const double x = col * 4, y = row * 4;
            pcb.segment(x, y, x + 1, y, 0.2, "F.Cu", "GND")
               .segment(x + 1, y, x + 2, y, 0.2, "F.Cu", col % 3 ? "GND" : "SIG")
               .via(x + 1, y, 0.6, 0.3, "GND");
        }
        pcb.raw(zone(kGnd, "F.Cu", {{-1, row * 4.0 - 1, 52, row * 4.0 + 1},
                                    {57, row * 4.0 - 1, 161, row * 4.0 + 1}}));
    }
    pcb.raw(footprint("(pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu) (net 3 SIG))"));
    const auto board = read_board(pcb.str());
    const auto outlines = pad_outlines(board, 5000);
    for (bool propagate : {true, false}) {
        const auto serial = compute_connectivity(board, propagate, true, outlines, false, 1);
        REQUIRE(serial.track_links.size() == 37 * 40);
        REQUIRE(serial.graph.links.size() > 6 * serial.track_links.size());
        for (unsigned threads : {2u, 3u, 8u}) {
            CAPTURE(propagate, threads);
            const auto c = compute_connectivity(board, propagate, true, outlines, false, threads);
            CHECK(c.track_net == serial.track_net);
            CHECK(c.via_net == serial.via_net);
            CHECK(c.via == serial.via);
            CHECK(c.pad == serial.pad);
            CHECK(c.renetted == serial.renetted);
            CHECK(c.ambiguous == serial.ambiguous);
            CHECK(c.track_links == serial.track_links);
            CHECK(c.graph.start == serial.graph.start);
            CHECK(c.graph.links == serial.graph.links);
            CHECK(c.graph.clusters == serial.graph.clusters);
            REQUIRE(c.graph.nodes.size() == serial.graph.nodes.size());
            for (std::size_t i = 0; i < c.graph.nodes.size(); ++i) {
                CHECK(c.graph.nodes[i].cluster == serial.graph.nodes[i].cluster);
                CHECK(c.graph.nodes[i].net == serial.graph.nodes[i].net);
            }
        }
    }
}

TEST_CASE("A dense range can replay without missing or duplicating contacts", "[connectivity]") {
    Pcb pcb;
    // 2048 tracks allow two workers. The 44850 pairs at the origin
    // exceed the temporary space for one of the 32 grid ranges.
    for (int i = 0; i < 300; ++i) pcb.segment(0, 0, 1, 0, 0.2, "F.Cu", "GND");
    for (int i = 300; i < 2048; ++i) pcb.segment(i * 2, 0, i * 2 + 1, 0, 0.2, "F.Cu", "GND");
    const auto board = read_board(pcb.str());
    const PadOutlines outlines;
    const auto serial = compute_connectivity(board, true, true, outlines, false, 1);
    const auto parallel = compute_connectivity(board, true, true, outlines, false, 2);
    REQUIRE(serial.track_links.size() == 44850);
    CHECK(parallel.track_links == serial.track_links);
    CHECK(parallel.graph.start == serial.graph.start);
    CHECK(parallel.graph.links == serial.graph.links);
}

TEST_CASE("Island searches can replay either side of a full contact list", "[connectivity]") {
    Pcb pcb;
    for (int i = 0; i < 8257; ++i) pcb.segment(i * 0.1, 0, i * 0.1, 1, 0.04, "F.Cu", "GND");
    // Eight workers and 127 islands give one island per range and room
    // for 8256 contacts each. Only the middle strip misses the last track.
    std::vector<std::array<double, 4>> fills = {
        {-0.05, 0.1, 825.65, 0.2}, {-0.05, 0.3, 825.55, 0.4}, {-0.05, 0.5, 825.65, 0.6}};
    for (int i = 0; i < 124; ++i) fills.push_back({i - 0.03, 0.8, i + 0.03, 0.9});
    pcb.raw(zone(kGnd, "F.Cu", fills));
    const auto board = read_board(pcb.str());
    const PadOutlines outlines;
    const auto serial = compute_connectivity(board, true, false, outlines, false, 1);
    REQUIRE(serial.graph.links.size() == 2 * (8257 + 8256 + 8257 + 124));
    const auto parallel = compute_connectivity(board, true, false, outlines, false, 8);
    CHECK(parallel.track_net == serial.track_net);
    CHECK(parallel.graph.start == serial.graph.start);
    CHECK(parallel.graph.links == serial.graph.links);
    CHECK(parallel.graph.clusters == serial.graph.clusters);
}

TEST_CASE("connectivity after board vectors are shortened", "[connectivity][bounds]") {
    Pcb p;
    p.raw(footprint(R"((property "Reference" "U1")
        (pad "1" smd circle (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "GND"))
        (pad "2" smd circle (at 2 0) (size 1 1) (layers "F.Cu") (net 1 "GND")))"));
    p.raw(zone(kGnd, "F.Cu", {{-1, -1, 3, 1}}));
    p.segment(0, 0, 2, 0, 0.2, "F.Cu", "GND");
    auto b = read_board(p.str());
    const auto c = compute_connectivity(b);
    const auto& g = c.graph;
    REQUIRE_FALSE(from_to(b, g, "U1-1", "U1-2").empty());
    SECTION("missing parent cannot supply an endpoint name") {
        b.footprints.clear();
        CHECK(from_to(b, g, "*", "U1-2").empty());
    }
    SECTION("stale zone") {
        b.zones.clear();
        CHECK_THROWS_AS(island_states(b, g), std::out_of_range);
        std::vector<std::uint32_t> changed;
        CHECK_THROWS_AS(from_to(b, g, "U1-1", "U1-2", &changed), std::out_of_range);
    }
    SECTION("stale fill") {
        b.zones.at(0).fills.clear();
        CHECK_THROWS_AS(island_states(b, g), std::out_of_range);
    }
    SECTION("stale pad") {
        const auto states = island_states(b, g);
        b.pads.clear();
        CHECK(count_spokes(b, g, 0, b.zones.at(0), states.at(0), 0, 0, 0, 5000).unchecked);
        CHECK_THROWS_AS(from_to(b, g, "*", "*"), std::invalid_argument);
        CHECK_THROWS_AS(island_states(b, g), std::out_of_range);
        CHECK_THROWS_AS(find_dangling(b, c), std::out_of_range);
    }
    SECTION("stale track") {
        b.tracks.clear();
        CHECK_THROWS_AS(find_dangling(b, c), std::invalid_argument);
    }
    SECTION("free pad with no net name") {
        b.pads[0].free = true;
        b.nets.clear();
        CHECK_NOTHROW(compute_connectivity(b));
    }
}

TEST_CASE("rounded gr_rect connectivity uses EDA_SHAPE::getBoundingBox", "[connectivity][graphic]") {
    // Seed 2225: gr_line is 1 nm right of gr_rect's right edge; CalcArcCenter snaps the corner arc
    // +27 nm right, but CN_ITEM::BBox uses the exact rectangle corners inflated by width / 2.
    auto connected = [](const std::string& line) {
        hd::test::Pcb p;
        p.raw("(net 1 \"N2\")");
        p.raw(line);
        p.raw(R"((gr_rect (start 43.650962 55.531065) (end 46.349038 54.468935) (radius 0.531065)
            (stroke (width 0.15) (type solid)) (fill yes) (layer "B.Cu") (net 1)))");
        const CopperGraph g = compute_connectivity(read_board(p.str())).graph;
        REQUIRE(g.nodes.size() == 2);
        return !g.neighbours(0).empty();
    };
    CHECK_FALSE(connected(R"((gr_line (start 46.499039 55.201246) (end 46.499039 54.798754) (stroke (width 0.15)) (layer "B.Cu") (net 1)))"));
    CHECK(connected(R"((gr_line (start 46.499038 55.201246) (end 46.499038 54.798754) (stroke (width 0.15)) (layer "B.Cu") (net 1)))"));
    // When bounding boxes do overlap, KiCad tests the snapped arc and connects across the 1 nm gap.
    CHECK(connected(R"((gr_line (start 46.499039 55.0) (end 46.4 57.0) (stroke (width 0.15)) (layer "B.Cu") (net 1)))"));
}

TEST_CASE("fromTo live-queue explores five parallel tracks and marks overflow uncertain", "[connectivity]") {
    Board b;
    b.footprints.resize(2);
    b.footprints[0].reference = "U1";
    b.footprints[1].reference = "J1";
    b.pads.resize(2);
    b.pads[0].footprint = 0;
    b.pads[1].footprint = 1;
    b.pads[0].number = b.pads[1].number = "1";

    auto make_parallel = [&](unsigned n_tracks) {
        CopperGraph g;
        g.tracks = n_tracks;
        g.pads = 2;
        g.nodes.resize(n_tracks + 2);
        for (auto& n : g.nodes) n.net = 1;
        for (unsigned i = 0; i < n_tracks; ++i) g.nodes[i].index = i;
        g.nodes[n_tracks].kind = g.nodes[n_tracks + 1].kind = CopperKind::Pad;
        g.nodes[n_tracks].index = 0;
        g.nodes[n_tracks + 1].index = 1;
        for (unsigned i = 0; i < n_tracks; ++i) {
            g.start.push_back(g.links.size());
            g.links.push_back(n_tracks);
            g.links.push_back(n_tracks + 1);
        }
        for (unsigned p = 0; p < 2; ++p) {
            g.start.push_back(g.links.size());
            for (unsigned i = 0; i < n_tracks; ++i) g.links.push_back(i);
        }
        g.start.push_back(g.links.size());
        return g;
    };

    // Five parallel tracks (route0 geometry): all 5 tracks change without hitting the cap.
    std::vector<std::uint32_t> changed, uncertain;
    const auto g5 = make_parallel(5);
    const auto path5 = from_to(b, g5, "U1-1", "J1-1", &changed, &uncertain);
    CHECK(path5 == std::vector<std::uint32_t>{0, 5, 6});
    CHECK(changed == std::vector<std::uint32_t>{0, 1, 2, 3, 4});
    CHECK(uncertain.empty());

    // Nine parallel tracks exceed the 8-competitor limit and populate uncertain so callers fail closed.
    const auto g9 = make_parallel(9);
    const auto path9 = from_to(b, g9, "U1-1", "J1-1", &changed, &uncertain);
    CHECK(path9 == std::vector<std::uint32_t>{0, 9, 10});
    CHECK(changed == std::vector<std::uint32_t>{0, 8});
    const std::vector<std::uint32_t> tracks{0, 1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(uncertain == tracks);
    uncertain.clear();
    CHECK(from_to(b, g9, "U1-1", "J1-1", nullptr, &uncertain) == path9);
    CHECK(uncertain == tracks);
    CHECK(from_to(b, g9, "missing", "J1-1", &changed, &uncertain).empty());
    CHECK(changed.empty());
    CHECK(uncertain.empty());
}

TEST_CASE("fromTo discards a trial when competitors exceed eight across two forks", "[connectivity]") {
    Board b;
    b.footprints.resize(1);
    b.footprints[0].reference = "U";
    b.pads.resize(2);
    b.pads[0].footprint = b.pads[1].footprint = 0;
    b.pads[0].number = "1";
    b.pads[1].number = "2";
    CopperGraph g;
    g.tracks = 11;
    g.pads = 2;
    g.nodes.resize(13);
    for (auto& n : g.nodes) n.net = 1;
    for (std::uint32_t i = 0; i < 11; ++i) g.nodes[i].index = i;
    g.nodes[11].kind = g.nodes[12].kind = CopperKind::Pad;
    g.nodes[11].index = 0;
    g.nodes[12].index = 1;
    auto link = [&](std::initializer_list<std::uint32_t> adj) {
        g.start.push_back(g.links.size());
        g.links.insert(g.links.end(), adj.begin(), adj.end());
    };
    for (unsigned i = 0; i < 4; ++i) link({4, 9});
    link({0, 1, 2, 3, 11});
    for (unsigned i = 5; i < 9; ++i) link({10, 11});
    link({0, 1, 2, 3, 12});
    link({5, 6, 7, 8, 12});
    link({4, 5, 6, 7, 8});
    link({9, 10});
    g.start.push_back(g.links.size());
    std::vector<std::uint32_t> changed, uncertain;
    const std::vector<std::uint32_t> path{5, 10, 11, 12};
    CHECK(from_to(b, g, "U-1", "U-2", &changed, &uncertain) == path);
    CHECK(changed == std::vector<std::uint32_t>{3, 4, 5, 9, 10});
    CHECK(uncertain == std::vector<std::uint32_t>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
}

TEST_CASE("fromTo keeps fixed endpoints and a shared zone when the trial limit stops one component", "[connectivity]") {
    Board b;
    b.footprints.resize(2);
    b.footprints[0].reference = "P";
    b.footprints[1].reference = "Q";
    b.pads.resize(4);
    b.zones.resize(2);
    CopperGraph g;
    g.tracks = 6;
    g.pads = 4;
    g.nodes.resize(13);
    for (auto& node : g.nodes) node.net = 1;
    for (int i = 0; i < 4; ++i) {
        b.pads[i].footprint = i / 2;
        b.pads[i].number = i % 2 ? "2" : "1";
        g.nodes[g.pad(i)].kind = CopperKind::Pad;
        g.nodes[g.pad(i)].index = i;
    }
    // P has four tracks in a chain. Island 10 touches all four and
    // both pads. There are only seven nodes, but more than 24 trials.
    // Q always takes island 11 or 12 ahead of its two-track chain.
    g.nodes[10].kind = g.nodes[11].kind = g.nodes[12].kind = CopperKind::Island;
    g.start = {0, 3, 6, 9, 12, 14, 16, 18, 20, 23, 26, 32, 34, 36};
    g.links = {1, 6, 10, 0, 2, 10, 1, 3, 10, 2, 7, 10, 5, 8, 4, 9,
               0, 10, 3, 10, 4, 11, 12, 5, 11, 12, 0, 1, 2, 3, 6, 7, 8, 9, 8, 9};
    std::vector<std::uint32_t> changed, uncertain;
    const std::vector<std::uint32_t> path{6, 7, 8, 9, 10, 11};
    CHECK(from_to(b, g, "?-1", "?-2", &changed, &uncertain) == path);
    CHECK(uncertain == std::vector<std::uint32_t>{0, 1, 2, 3});
    g.nodes[11].index = g.nodes[12].index = 1;
    CHECK(from_to(b, g, "?-1", "?-2", &changed, &uncertain) == path);
    CHECK(uncertain == std::vector<std::uint32_t>{0, 1, 2, 3, 10});
}
