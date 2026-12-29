// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The track_angle and track_segment_length constraints as KiCad 10.0.9 checks them
// (src/track_checks.cpp, docs/PLAN.md item 53). tests/kicad/track_shape has the same cases with
// kicad-cli's own answers.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <sstream>
#include <string>

#include "../src/kicad_arc.hpp"
#include "../src/track_checks.hpp"
#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/cli.hpp"
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/pad.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;
using kicad_int::P;

namespace {

constexpr double MM = 1e6;

Track track(double x0, double y0, double x1, double y1) {
    Track t;
    t.a = {std::round(x0 * MM), std::round(y0 * MM)};
    t.b = {std::round(x1 * MM), std::round(y1 * MM)};
    return t;
}

Track arc(Vec start, Vec mid, Vec end) {
    Track t;
    t.arc = true;
    t.a = start * MM;
    t.mid = mid * MM;
    t.b = end * MM;
    return t;
}

// The angle of a joint, the same whichever way each track is drawn and whichever comes first.
double angle(Track a, Track b) {
    const std::optional<TrackJoint> first = track_joint(a, b);
    REQUIRE(first);
    for (int i = 0; i < 8; ++i) {
        Track p = a, q = b;
        if (i & 1) std::swap(p.a, p.b);
        if (i & 2) std::swap(q.a, q.b);
        const std::optional<TrackJoint> j = i & 4 ? track_joint(q, p) : track_joint(p, q);
        REQUIRE(j);
        CHECK(j->at == first->at);
        CHECK(j->angle == Approx(first->angle).margin(1e-9));
    }
    return first->angle;
}

Rules with_rules(const Board& b, const std::string& text) {
    std::vector<std::vector<std::string>> names;
    for (const auto& l : b.copper_layers) names.push_back({l});
    Rules r;
    r.severities[vt::kInvalidOutline] = "ignore";
    hd::test::ignore_dangling(r);  // most tracks here end in air
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + text, names));
    REQUIRE(r.custom->errors.empty());
    return r;
}

// The findings of one type, for a board and its custom rules.
std::vector<Violation> found(const Board& b, const Rules& r, const std::string& type) {
    DrcOptions o;
    o.threads = 1;
    std::vector<Violation> out;
    for (const Violation& v : run_drc(b, r, o).violations)
        if (v.type == type) out.push_back(v);
    return out;
}
std::vector<Violation> angles(const Pcb& p, const std::string& rules) {
    const Board b = read_board(p.str());
    return found(b, with_rules(b, rules), vt::kTrackAngle);
}

// Two tracks that leave (x, y) at 45 degrees to each other.
Pcb& vee(Pcb& p, double x, double y, const std::string& layer = "F.Cu", const std::string& net = "SIG") {
    return p.segment(x, y, x + 3, y, 0.2, layer, net).segment(x + 3, y + 3, x, y, 0.2, layer, net);
}

std::string pad_at(double x, double y, const std::string& shape, const std::string& body, const std::string& layer = "F.Cu") {
    std::ostringstream s;
    s << "(footprint \"L:J\" (layer \"F.Cu\") (at " << x << " " << y << ") (property \"Reference\" \"J\") (pad \"1\" smd " << shape
      << " (at 0 0) " << body << " (layers \"" << layer << "\") (net \"SIG\")))";
    return s.str();
}

const char* const kCustom = "(size 0.6 0.6) (options (clearance outline) (anchor rect)) (primitives (gr_poly (pts (xy 0 0) (xy 2 0) "
                            "(xy 2 1) (xy 0 1)) (width 0) (fill yes)))";

PadGeom geom(PadShapeKind kind, double w, double h) {
    PadGeom g;
    g.shape = kind;
    g.size = {w, h};
    return g;
}

Pad pad_of(const PadGeom& g, Vec at = {}, double turn = 0) {
    Pad p;
    p.at = at;
    p.angle = turn;
    p.layers = 1;
    p.copper.push_back(build_pad_copper(g, at, turn));
    return p;
}

// How deep a point is in the part of the exact copper that holds it best (negative: outside).
double depth(const PadCopper& c, Vec p) {
    double best = -std::numeric_limits<double>::infinity();
    for (const PadPart& part : c.parts) {
        double d = 0;
        if (part.poly >= 0) {
            const Polygon& poly = c.polys[static_cast<std::size_t>(part.poly)];
            double edge = kNoLimit;
            for (const auto& ring : poly.rings())
                for (std::size_t i = 0; i < ring.size(); ++i)
                    edge = std::min(edge, closest_segments(p, p, ring[i], ring[(i + 1) % ring.size()]).dist);
            d = poly.contains(p) ? edge : -edge;
        } else {
            d = -closest_segments(p, p, part.a, part.b).dist;
        }
        best = std::max(best, d + part.radius);
    }
    return best;
}

}  // namespace

TEST_CASE("track_angle: the angle where two ends meet", "[track_checks]") {
    CHECK(angle(track(0, 0, 3, 0), track(0, 0, 3, 3)) == Approx(45));
    // A right angle is exactly 90, so a minimum of 90 allows it; one nanometre less does not pass.
    CHECK(angle(track(6, 0, 9, 0), track(9, 0, 9, 3)) == 90);
    const double less = angle(track(12, 0, 15, 0), track(15, 0, 14.999999, 3));
    CHECK(less < 90);
    CHECK(less > 89.9999);
    CHECK(angle(track(0, 0, 3, 0), track(0, 0, -3, 3)) == Approx(135));
    CHECK(angle(track(27, 0, 30, 0), track(30, 0, 33, 0)) == 180);     // straight on
    CHECK(angle(track(36, 0, 36, 0), track(36, 0, 39, 0)) == 90);      // a track of no length has no direction
    CHECK(track_joint(track(27, 0, 30, 0), track(30, 0, 33, 0))->at == P{30000000, 0});
}

TEST_CASE("track_angle: tracks that lie on each other", "[track_checks]") {
    // The joint is the middle of the overlap, an end of neither: each track's own direction counts.
    const auto on = track_joint(track(18, 0, 21, 0), track(19, 0, 24, 0));
    REQUIRE(on);
    CHECK(on->at == P{20000000, 0});
    CHECK(on->angle == 0);
    const auto against = track_joint(track(18, 0, 21, 0), track(24, 0, 19, 0));
    REQUIRE(against);
    CHECK(against->angle == 90);  // 180 less 90
    // Identical endpoints and subsegments, same and reversed directions.
    const auto same = track_joint(track(0, 0, 3, 0), track(0, 0, 3, 0));
    REQUIRE(same);
    CHECK(same->at == P{1500000, 0});
    CHECK(same->angle == 0);
    const auto rev = track_joint(track(0, 0, 3, 0), track(3, 0, 0, 0));
    REQUIRE(rev);
    CHECK(rev->at == P{1500000, 0});
    CHECK(rev->angle == 90);
    const auto sub_same = track_joint(track(0, 0, 4, 0), track(0, 0, 2, 0));
    REQUIRE(sub_same);
    CHECK(sub_same->at == P{1000000, 0});
    CHECK(sub_same->angle == 0);
    const auto sub_rev = track_joint(track(0, 0, 4, 0), track(2, 0, 0, 0));
    REQUIRE(sub_rev);
    CHECK(sub_rev->at == P{1000000, 0});
    CHECK(sub_rev->angle == 90);
    // 1 nm collinear gap or perpendicular offset: centre lines do not meet.
    CHECK_FALSE(track_joint(track(0, 0, 3, 0), track(3.000001, 0, 6, 0)));
    CHECK_FALSE(track_joint(track(0, 0, 3, 0), track(0, 0.000001, 3, 0.000001)));
    // Zero-length tracks: 90 degrees when touching; off-diagonal inside the bbox matches only
    // when the zero-length track comes first (SEG::intersects).
    const auto zero_zero = track_joint(track(0, 0, 0, 0), track(0, 0, 0, 0));
    REQUIRE(zero_zero);
    CHECK(zero_zero->angle == 90);
    const auto zero_mid = track_joint(track(1.5, 0, 1.5, 0), track(0, 0, 3, 0));
    REQUIRE(zero_mid);
    CHECK(zero_mid->angle == 90);
    const auto zero_off_a = track_joint(track(0.05, 0.06, 0.05, 0.06), track(0, 0, 3, 3));
    REQUIRE(zero_off_a);
    CHECK(zero_off_a->angle == 90);
    CHECK_FALSE(track_joint(track(0, 0, 3, 3), track(0.05, 0.06, 0.05, 0.06)));
    // The dot product of equal unit vectors can exceed 1 without clamping. Its arc cosine is then
    // NaN, so no limit fails. HyperDRC compiles with -ffp-contract=off and matches KiCad 10.0.9 on
    // x86-64 deterministically across platforms:
    // - (3, 3) (45 deg) and (1, 5): |dot| > 1 on both x86-64 and ARM64 -> NaN.
    // - (3, 2) and (1, 2): |dot| <= 1 on both x86-64 and ARM64 -> 0 deg and ~8.538e-7 deg.
    // - (12, 5) and (3.812566, -1.210102) (seed 27000401): |dot| > 1 without FMA -> NaN.
    // - (2, 3): |dot| == 1 without FMA -> 0 deg.
    CHECK(std::isnan(track_joint(track(0, 0, 3, 3), track(0, 0, 3, 3))->angle));
    CHECK(std::isnan(track_joint(track(0, 0, 1, 5), track(0, 0, 1, 5))->angle));
    CHECK(track_joint(track(0, 0, 3, 2), track(0, 0, 3, 2))->angle == 0);
    CHECK(track_joint(track(0, 0, 3, 2), track(6, 4, 3, 2))->angle == 180);
    CHECK(track_joint(track(0, 0, 1, 2), track(0, 0, 1, 2))->angle == Approx(8.5377364625e-7).margin(1e-12));
    CHECK(std::isnan(track_joint(track(0, 0, 12, 5), track(0, 0, 12, 5))->angle));
    CHECK(std::isnan(track_joint(track(23.093717, 35.605051, 26.906283, 34.394949),
                                 track(23.093717, 35.605051, 26.906283, 34.394949))
                         ->angle));
    CHECK(track_joint(track(0, 0, 2, 3), track(0, 0, 2, 3))->angle == 0);
    for (int x = 1; x < 60; ++x)
        for (int y = 0; y < 60; ++y) {
            const auto j = track_joint(track(0, 0, x, y), track(0, 0, 2 * x, 2 * y));
            REQUIRE(j);
            CHECK((std::isnan(j->angle) || j->angle < 1e-5));
        }

    // DRC integration: different nets, different widths, different layers, and NaN cases.
    const std::string min95 = "(rule a (constraint track_angle (min 95)))";
    Pcb diff_net(false);
    diff_net.segment(0, 0, 3, 0, 0.2, "F.Cu", "A").segment(0, 0, 3, 0, 0.2, "F.Cu", "B");
    CHECK(angles(diff_net, min95).size() == 2);
    Pcb diff_width(false);
    diff_width.segment(0, 0, 3, 0, 0.1, "F.Cu", "A").segment(0, 0, 3, 0, 0.5, "F.Cu", "A");
    CHECK(angles(diff_width, min95).size() == 2);
    Pcb diff_layer(false);
    diff_layer.segment(0, 0, 3, 0, 0.2, "F.Cu", "A").segment(0, 0, 3, 0, 0.2, "B.Cu", "A");
    CHECK(angles(diff_layer, min95).empty());
    Pcb nan_pair(false);
    nan_pair.raw(R"((segment (start 23.093717 35.605051) (end 26.906283 34.394949) (width 0.25) (layer "F.Cu") (net 1)))");
    nan_pair.raw(R"((segment (start 23.093717 35.605051) (end 26.906283 34.394949) (width 0.3) (layer "F.Cu") (net 2)))");
    CHECK(angles(nan_pair, min95).empty());
    Pcb ok_pair(false);
    ok_pair.segment(0, 0, 3, 2, 0.25, "F.Cu", "A").segment(0, 0, 3, 2, 0.3, "F.Cu", "A");
    CHECK(angles(ok_pair, min95).size() == 2);
}

TEST_CASE("track_angle: a track that meets another along its length", "[track_checks]") {
    CHECK(track_joint(track(0, 6, 6, 6), track(3, 6, 5, 8))->angle == Approx(45));     // a T
    CHECK(track_joint(track(9, 8, 15, 8), track(11, 6, 13, 10))->angle == Approx(63.4349488));  // a crossing
    // An obtuse angle between the directions as drawn: KiCad subtracts 90 degrees.
    CHECK(track_joint(track(18, 8, 24, 8), track(22, 6, 20, 10))->angle == Approx(26.5650512));
    CHECK(track_joint(track(27, 8, 33, 8), track(30, 6, 30, 10))->angle == 90);
    CHECK(track_joint(track(9, 8, 15, 8), track(11, 6, 13, 10))->at == P{12000000, 8000000});
    // Copper can meet where the centre lines do not.
    CHECK_FALSE(track_joint(track(36, 8, 39, 8), track(39.05, 8, 38, 10)));
    CHECK_FALSE(track_joint(track(0, 0, 3, 0), track(0, 0.1, 3, 0.1)));
}

TEST_CASE("track_angle: joints near the end of the integers are not measured", "[track_checks]") {
    CHECK(joint_in_reach(track(0, 0, 1000, -1000)));
    for (int i = 0; i < 4; ++i) {
        double c[4] = {0, 0, 0, 0};
        c[i] = i % 2 ? 1000.1 : -1000.1;
        CHECK_FALSE(joint_in_reach(track(c[0], c[1], c[2], c[3])));
    }
    // Such a joint is counted as not checked, and is not a finding.
    Pcb p(false);
    vee(p, 1001, 0);
    const Board b = read_board(p.str());
    const DrcResult r = run_drc(b, with_rules(b, "(rule a (constraint track_angle (min 90)))"));
    CHECK(r.violations.empty());
    CHECK(r.track_joints_unchecked == 1);
}

TEST_CASE("track_segment_length: the length of tracks and arcs", "[track_checks]") {
    CHECK(track_length(track(0, 40, 0.5, 40)) == 500000);
    CHECK(track_length(track(3, 40, 3.499999, 40)) == 499999);
    CHECK(track_length(track(36, 40, 36, 40)) == 0);
    CHECK(track_length(track(20, 40, 22.4, 43.2)) == 4000000);
    CHECK(track_length(track(25, 40, 27.4, 43.200001)) == 4000000);  // 4000000.8: the fraction is dropped
    CHECK(track_length(track(30, 40, 32.4, 43.200002)) == 4000001);
    CHECK(track_length(track(0, 0, 1, 1)) == 1414213);
    CHECK(track_length(arc({0, 50}, {1, 49}, {2, 50})) == 3141592);
    CHECK(track_length(arc({6, 50}, {7, 48.99}, {8, 50})) == Approx(3161700).margin(100));
    // Three quarters of a turn on 2.5 mm: right when the mid is within half a turn of both ends, else
    // KiCad's length is that of a quarter turn.
    const double quarter = 2.5 * MM * std::numbers::pi / 2;
    auto on = [](double deg) { return Vec{std::round(2.5 * MM * std::cos(deg * std::numbers::pi / 180)) / MM,
                                          std::round(2.5 * MM * std::sin(deg * std::numbers::pi / 180)) / MM}; };
    CHECK(track_length(arc(on(0), on(135), on(270))) == Approx(3 * quarter).margin(5));
    CHECK(track_length(arc(on(0), on(200), on(270))) == Approx(quarter).margin(5));
    CHECK(track_length(arc(on(270), on(135), on(0))) == Approx(3 * quarter).margin(5));  // drawn the other way

    // The mid opposite an end: the last bit of KiCad's two directions decides if that half turn is
    // 180 or -179.99999999999997 degrees. The lengths are those of kicad-cli 10.0.9, in mm.
    struct Half {
        Vec d;  // from the centre to the start, in nm
        // The mid opposite the start and the end a quarter turn on; the end a quarter turn back; the
        // end opposite the mid; and the end at the start.
        double on, back, last, whole;
    };
    const Half halves[] = {{{2400000, -1700000}, 4.6198, 13.8596, 4.6198, 18.4794},
                           {{2250000, -2000000}, 4.7287, 14.1862, 4.7287, 18.9149},
                           {{2900000, -400000}, 13.7953, 4.5984, 13.7953, 0.0000},
                           {{2800000, -1000000}, 14.0109, 4.6703, 14.0109, 0.0000},
                           {{2775000, 1275000}, 4.7970, 14.3911, 4.7970, 0.0000},
                           {{-2400000, 1700000}, 4.6198, 13.8596, 4.6198, 18.4794}};
    const Vec c{6 * MM, 5 * MM};
    for (const Half& h : halves) {
        const Vec p = c + h.d, opposite = c - h.d, side{c.x - h.d.y, c.y + h.d.x}, other{c.x + h.d.y, c.y - h.d.x};
        INFO("from the centre to the start: " << h.d.x << ", " << h.d.y);
        CHECK(kicad_arc_length(p, opposite, side) == Approx(h.on * MM).margin(100));
        CHECK(kicad_arc_length(p, opposite, other) == Approx(h.back * MM).margin(100));
        CHECK(kicad_arc_length(side, p, opposite) == Approx(h.last * MM).margin(100));
        CHECK(kicad_arc_length(p, opposite, p) == Approx(h.whole * MM).margin(100));
    }
}

TEST_CASE("kicad_arc: norms, directions, centres and straight arcs", "[track_checks]") {
    CHECK(kicad_norm({3, -4}) == 5);
    CHECK(kicad_norm({0, -4}) == 4);
    CHECK(kicad_norm({-3, 0}) == 3);
    CHECK(kicad_norm({-3, 3}) == 3 * std::numbers::sqrt2);
    CHECK(kicad_angle_deg({0, 0}) == 0);
    CHECK(kicad_angle_deg({2, 0}) == 0);
    CHECK(kicad_angle_deg({-2, 0}) == -180);
    CHECK(kicad_angle_deg({0, 2}) == 90);
    CHECK(kicad_angle_deg({0, -2}) == -90);
    CHECK(kicad_angle_deg({2, 2}) == 45);
    CHECK(kicad_angle_deg({-2, -2}) == -135);
    CHECK(kicad_angle_deg({2, -2}) == -45);
    CHECK(kicad_angle_deg({-2, 2}) == 135);
    CHECK(kicad_angle_deg({1, 2}) == Approx(63.4349488));

    const Vec c = kicad_arc_center({0, 0}, {1000000, -1000000}, {2000000, 0});
    CHECK(c.x == 1000000);
    CHECK(c.y == 0);
    CHECK(kicad_arc_center({0, 0}, {3, 0}, {0, 3}).x == 1);  // three points within 5 nm: their mean

    CHECK(kicad_straight_arc({6 * MM, 14 * MM}, {8 * MM, 14 * MM}, {9 * MM, 14 * MM}));
    CHECK(kicad_straight_arc({12 * MM, 14 * MM}, {15 * MM, 14.0001 * MM}, {18 * MM, 14 * MM}));  // centre 45 m away
    CHECK_FALSE(kicad_straight_arc({12 * MM, 14 * MM}, {15 * MM, 14.01 * MM}, {18 * MM, 14 * MM}));
    CHECK_FALSE(kicad_straight_arc({0, 0}, {2 * MM, 0}, {0, 0}));  // a whole circle
    // Such an arc is a straight track on the board too.
    Pcb p(false);
    p.arc(6, 14, 8, 14, 9, 14, 0.2, "F.Cu", "SIG").arc(0, 0, 1, 1, 2, 0, 0.2, "F.Cu", "SIG");
    const Board b = read_board(p.str());
    CHECK_FALSE(b.tracks[0].arc);
    CHECK_FALSE(b.tracks[0].curved);
    CHECK(b.tracks[1].arc);
    CHECK(b.tracks[1].curved);
}

TEST_CASE("pad polygons are the ones KiCad draws", "[track_checks]") {
    auto poly = [](const PadGeom& g, double turn = 0, Vec at = {}) {
        return pad_polygon(build_pad_copper(g, at, turn), at, turn, 5000);
    };
    // 1 mm: 22 chords keep to 5 um, 24 is the next multiple of 8, and none starts on an axis.
    const std::vector<P> circle = poly(geom(PadShapeKind::Circle, 1 * MM, 1 * MM));
    REQUIRE(circle.size() == 24);
    CHECK(circle[0] == P{495722, -65263});
    CHECK(poly(geom(PadShapeKind::Circle, 0.1 * MM, 0.1 * MM)).size() == 16);
    CHECK(poly(geom(PadShapeKind::Oval, 1 * MM, 1 * MM)).size() == 24);  // as long as wide: a circle
    CHECK(poly(geom(PadShapeKind::Oval, 2 * MM, 1 * MM)).size() == 28);  // two half circles and four corners
    CHECK(poly(geom(PadShapeKind::Rect, 2 * MM, 1 * MM), 90, {5, 0}) ==
          std::vector<P>{{5 - 500000, 1000000}, {5 - 500000, -1000000}, {5 + 500000, -1000000}, {5 + 500000, 1000000}});
    PadGeom t = geom(PadShapeKind::Trapezoid, 1 * MM, 1 * MM);
    t.delta = {0, 0.4 * MM};
    CHECK(poly(t) == std::vector<P>{{-300000, -500000}, {300000, -500000}, {700000, 500000}, {-700000, 500000}});
    PadGeom ch = geom(PadShapeKind::ChamferedRect, 1 * MM, 1 * MM);
    ch.chamfer_ratio = 0.4;
    ch.chamfers = 8;
    CHECK(poly(ch) == std::vector<P>{{-500000, -500000}, {500000, -500000}, {500000, 100000}, {100000, 500000}, {-500000, 500000}});
    ch.chamfer_ratio = 0;  // a chamfer of nothing is a corner
    CHECK(poly(ch).size() == 4);
    CHECK(poly(geom(PadShapeKind::Custom, 1 * MM, 1 * MM)).empty());
}

TEST_CASE("a point is in a pad when it is in the pad's polygon", "[track_checks]") {
    const Pad sq = pad_of(geom(PadShapeKind::Rect, 1 * MM, 1 * MM));
    CHECK(pad_hit(sq, {0, 0}, 5000) == PadHit::Yes);
    // The left and the bottom edge are in the pad, the right and the top one are not.
    CHECK(pad_hit(sq, {-500000, 1}, 5000) == PadHit::Yes);
    CHECK(pad_hit(sq, {500000, 1}, 5000) == PadHit::No);
    CHECK(pad_hit(sq, {1, 500000}, 5000) == PadHit::Yes);
    CHECK(pad_hit(sq, {1, -500000}, 5000) == PadHit::No);
    // The far corner is at 707106.8 nm and KiCad's bounding radius is 707107, or 1414 for 1414.2.
    CHECK(pad_hit(sq, {-500000, 500000}, 5000) == PadHit::Yes);
    CHECK(pad_hit(pad_of(geom(PadShapeKind::Rect, 2000, 2000)), {-1000, 1000}, 5000) == PadHit::No);
    // In the circle and past its polygon.
    const Pad circle = pad_of(geom(PadShapeKind::Circle, 1 * MM, 1 * MM));
    CHECK(pad_hit(circle, {499000, 0}, 5000) == PadHit::No);
    CHECK(pad_hit(circle, {490000, 0}, 5000) == PadHit::Yes);
    CHECK(pad_hit(circle, {499000, 0}, 500) == PadHit::Yes);  // a smaller max error, more chords
    // The pad's position, off its copper, and a hole.
    PadGeom off = geom(PadShapeKind::Rect, 1 * MM, 1 * MM);
    off.offset = {1 * MM, 0};
    CHECK(pad_hit(pad_of(off), {0, 0}, 5000) == PadHit::Yes);
    CHECK(pad_hit(pad_of(off), {1, 0}, 5000) == PadHit::No);
    Pad hole = pad_of(off);
    hole.drill = {0.4 * MM, 0.4 * MM};
    hole.hole.radius = 0.2 * MM;
    CHECK(pad_hit(hole, {199999, 0}, 5000) == PadHit::Yes);
    CHECK(pad_hit(hole, {200000, 0}, 5000) == PadHit::No);
}

TEST_CASE("a custom pad is decided off its edges only", "[track_checks]") {
    Pcb p(false);
    p.raw(pad_at(0, 0, "custom", kCustom));
    p.raw(pad_at(10, 0, "custom", "(size 0.6 0.6) (options (clearance outline) (anchor circle)) (primitives (gr_line (start 0 0) "
                                  "(end 2 0) (width 0.4)) (gr_arc (start 2 0) (mid 3 1) (end 4 0) (width 0.4)))"));
    const Board b = read_board(p.str());
    REQUIRE(b.pads.size() == 2);
    CHECK(pad_hit(b.pads[0], {1500000, 500000}, 5000) == PadHit::Yes);
    CHECK(pad_hit(b.pads[0], {1500000, -200000}, 5000) == PadHit::No);
    CHECK(pad_hit(b.pads[0], {2000000, 500000}, 5000) == PadHit::Unsure);
    CHECK(pad_hit(b.pads[0], {1999997, 500000}, 5000) == PadHit::Yes);  // straight sides: 2 nm
    CHECK(pad_hit(b.pads[0], {2000003, 500000}, 5000) == PadHit::No);
    CHECK(pad_hit(b.pads[1], {11000000, 0}, 5000) == PadHit::Yes);      // on the line
    CHECK(pad_hit(b.pads[1], {11000000, 195000}, 5000) == PadHit::Unsure);  // round ends: the chord error
    CHECK(pad_hit(b.pads[1], {13000000, 1000000}, 5000) == PadHit::Yes);    // on the arc
    CHECK(pad_hit(b.pads[1], {13000000, 500000}, 5000) == PadHit::No);
    // A filled circle and its thin stroke are one disc of 1.01 mm.
    Pcb q(false);
    q.raw(pad_at(0, 0, "custom", "(size 0.6 0.6) (options (clearance outline) (anchor circle)) (primitives (gr_circle (center 0 0) "
                                 "(end 1 0) (width 0.02) (fill yes)))"));
    const Board disc = read_board(q.str());
    REQUIRE(disc.pads.size() == 1);
    CHECK(pad_hit(disc.pads[0], {998000, 0}, 5000) == PadHit::Yes);
    CHECK(pad_hit(disc.pads[0], {1005000, 0}, 5000) == PadHit::Unsure);
    CHECK(pad_hit(disc.pads[0], {1021000, 0}, 5000) == PadHit::No);
}

TEST_CASE("pad polygons agree with the exact copper away from its edge", "[track_checks]") {
    std::mt19937 rng(53);
    auto pick = [&](int lo, int hi) { return lo + static_cast<int>(rng() % static_cast<unsigned>(hi - lo + 1)); };
    const PadShapeKind kinds[] = {PadShapeKind::Circle, PadShapeKind::Rect, PadShapeKind::Oval,
                                  PadShapeKind::Trapezoid, PadShapeKind::RoundRect, PadShapeKind::ChamferedRect};
    int in = 0, out = 0;
    for (int i = 0; i < 6000; ++i) {
        PadGeom g = geom(kinds[pick(0, 5)], pick(200, 2000) * 1000.0, pick(200, 2000) * 1000.0);
        g.offset = {pick(-1, 1) * 300000.0, pick(-1, 1) * 100000.0};
        if (g.shape == PadShapeKind::Trapezoid) (pick(0, 1) ? g.delta.x : g.delta.y) = pick(-8, 8) * std::min(g.size.x, g.size.y) / 10;
        g.rratio = pick(0, 5) / 10.0;
        g.chamfer_ratio = pick(0, 5) / 10.0;
        g.chamfers = static_cast<unsigned>(pick(0, 15));
        // The exact copper keeps the whole circle of a round corner, so a larger one would go past a chamfer.
        if (g.shape == PadShapeKind::ChamferedRect) g.rratio = std::min(g.rratio, (1 - g.chamfer_ratio) / 1.5);
        const double turn = pick(0, 3) ? pick(-1800, 1800) / 10.0 : pick(-2, 2) * 90.0;
        const double max_error = pick(0, 1) ? 5000 : 500;
        const Pad pad = pad_of(g, {pick(-5, 5) * MM, pick(-5, 5) * MM}, turn);
        const P p{static_cast<std::int64_t>(pad.at.x) + pick(-800000, 800000), static_cast<std::int64_t>(pad.at.y) + pick(-800000, 800000)};
        if (p.x == static_cast<std::int64_t>(pad.at.x) && p.y == static_cast<std::int64_t>(pad.at.y)) continue;
        const double d = depth(pad.copper[0], {static_cast<double>(p.x), static_cast<double>(p.y)});
        const PadHit hit = pad_hit(pad, p, max_error);
        INFO(i << ": shape " << static_cast<int>(g.shape) << ", depth " << d);
        if (d > 1.2 * max_error + 3) {
            CHECK(hit == PadHit::Yes);
            ++in;
        } else if (d < -3) {
            CHECK(hit == PadHit::No);
            ++out;
        }
    }
    CHECK(in > 1000);
    CHECK(out > 1000);
}

TEST_CASE("the pad at a point, on a layer", "[track_checks]") {
    Pcb p(false);
    for (int i = 0; i < 20; ++i) p.raw(pad_at(3 * i, 0, "rect", "(size 1 1)", i % 2 ? "B.Cu" : "F.Cu"));
    p.raw(pad_at(6, 0, "rect", "(size 40 0.2)"));  // a long one over the others
    Board b = read_board(p.str());
    const PadFinder pads(b, 5000);
    CHECK(pads.at({0, 0}, 0) == PadHit::Yes);
    CHECK(pads.at({0, 0}, 1) == PadHit::No);
    CHECK(pads.at({3000000, 400000}, 1) == PadHit::Yes);
    CHECK(pads.at({3000000, 400000}, 0) == PadHit::No);
    CHECK(pads.at({25000000, 50000}, 0) == PadHit::Yes);
    CHECK(pads.at({27000000, 400000}, 1) == PadHit::Yes);
    CHECK(pads.at({-20000000, 0}, 0) == PadHit::No);
    CHECK(pads.at({90000000, 0}, 0) == PadHit::No);
    b.pads.clear();
    CHECK(pads.at({0, 0}, 0) == PadHit::Unsure);
}

TEST_CASE("connectivity lists the pairs of tracks that meet when asked", "[track_checks]") {
    Pcb p(false);
    p.segment(0, 0, 3, 0, 0.2, "F.Cu", "SIG").segment(9, 9, 12, 9, 0.2, "F.Cu", "SIG");
    p.segment(3, 0, 3, 3, 0.2, "F.Cu", "SIG").segment(3, 3, 0, 0, 0.2, "F.Cu", "SIG").segment(3, 0, 6, 0, 0.2, "B.Cu", "SIG");
    const Board b = read_board(p.str());
    CHECK(compute_connectivity(b).track_links.empty());
    CHECK(compute_connectivity(b, true, true).track_links == std::vector<std::pair<int, int>>{{0, 2}, {0, 3}, {2, 3}});
}

TEST_CASE("track_angle: what is reported", "[track_checks][drc]") {
    const std::string min90 = "(rule sharp (constraint track_angle (min 90)))";
    Pcb v(false);
    vee(v, 0, 0);
    const std::vector<Violation> both = angles(v, min90);
    REQUIRE(both.size() == 2);  // KiCad lists the pair two times, once from each track
    CHECK(both[0].actual == Approx(45));
    CHECK(both[0].required == 90);
    CHECK(both[0].layer == 0);
    CHECK(both[0].severity == "error");
    CHECK(both[0].pos.x == 0);
    CHECK(both[0].pos.y == 0);
    REQUIRE(both[0].items.size() == 2);
    CHECK(both[0].items[0].index == 0);
    CHECK(both[0].items[1].index == 1);
    CHECK(both[1].items[0].index == 1);
    CHECK(both[1].items[1].index == 0);

    CHECK(angles(v, "(rule a (constraint track_angle (min 45)))").empty());
    CHECK(angles(v, "(rule a (constraint track_angle (max 45)))").empty());
    const std::vector<Violation> over = angles(v, "(rule a (constraint track_angle (max 30)))");
    REQUIRE(over.size() == 2);
    CHECK(over[0].required == 30);
    const auto conflict = angles(v, min90 + " (rule b (constraint track_angle (max 30)))");
    REQUIRE(conflict.size() == 2);
    CHECK(conflict[0].required == 30);
    CHECK(conflict[0].under_min);
    CHECK_FALSE(over[0].under_min);
    CHECK_FALSE(both[0].under_min);
    CHECK(angles(v, "(rule a (constraint track_angle (opt 90)))").empty());  // no limit
    CHECK(angles(v, "(rule a (layer \"B.Cu\") (constraint track_angle (min 90)))").empty());
    CHECK(angles(v, "(rule a (condition \"A.NetName == 'GND'\") (constraint track_angle (min 90)))").empty());
    CHECK(angles(v, "(rule a (severity ignore) (constraint track_angle (min 90)))").empty());
    CHECK(angles(v, "(rule a (severity warning) (constraint track_angle (min 90)))").at(0).severity == "warning");

    // The type set to ignore in the project: KiCad does not run the test.
    const Board b = read_board(v.str());
    Rules quiet = with_rules(b, min90);
    quiet.severities[vt::kTrackAngle] = "ignore";
    CHECK(found(b, quiet, vt::kTrackAngle).empty());

    // Not tested: arcs, two layers, tracks that do not meet. Tested: two nets that touch, a via.
    Pcb none(false);
    none.arc(0, 0, 1, -1, 2, 0, 0.2, "F.Cu", "SIG").segment(2, 0, 0, 2, 0.2, "F.Cu", "SIG");
    none.segment(10, 0, 13, 0, 0.2, "F.Cu", "SIG").segment(13, 0, 10, 2, 0.2, "B.Cu", "SIG");
    none.segment(20, 0, 23, 0, 0.2, "F.Cu", "SIG").segment(23.05, 0, 22, 2, 0.2, "F.Cu", "SIG");
    CHECK(angles(none, min90).empty());
    Pcb nets(false);
    nets.segment(0, 0, 3, 0, 0.2, "F.Cu", "GND").segment(3, 0, 0, 2, 0.2, "F.Cu", "SIG");
    CHECK(angles(nets, min90).size() == 2);
    Pcb via(false);
    via.via(0, 0, 0.6, 0.3, "SIG");
    vee(via, 0, 0);
    CHECK(angles(via, min90).size() == 2);
}

TEST_CASE("track_angle keeps the angle and track order of each direction", "[track_checks][drc]") {
    Pcb p(false);
    p.raw(R"((segment (start 5 10) (end 12 10) (width 0.2) (layer "F.Cu") (net 1)))");
    p.raw(R"((segment (start 12 9.999999) (end 11.5 10.999999) (width 0.2) (layer "F.Cu") (net 1)))");
    const auto both = angles(p, "(rule a (constraint track_angle (min 120)))");
    REQUIRE(both.size() == 2);
    CHECK(both[0].actual == Approx(26.565).margin(0.0005));
    CHECK(both[1].actual == Approx(63.435).margin(0.0005));
    const auto low = angles(p, "(rule a (constraint track_angle (min 45)))");
    const auto high = angles(p, "(rule a (constraint track_angle (max 45)))");
    REQUIRE(low.size() == 1);
    REQUIRE(high.size() == 1);
    CHECK(low[0].items[0].index == 0);
    CHECK(high[0].items[0].index == 1);
    CHECK(angles(p, "(rule a (constraint track_angle (max 90)))").empty());
}

TEST_CASE("track_segment_length outside the range of a KiCad int", "[track_checks][drc]") {
    Pcb p(false);
    p.segment(-800, -800, 800, 800, 0.2, "F.Cu", "SIG");
    const Board b = read_board(p.bare());
    const Rules rule = with_rules(b, "(rule a (constraint track_segment_length (max 1000mm)))");
    const DrcResult r = run_drc(b, rule);
    CHECK(r.track_lengths_unchecked == 1);
    CHECK(r.violations.empty());
    CHECK(run_drc(b, with_rules(b, "(rule a (layer \"B.Cu\") (constraint track_segment_length (max 1mm)))")).track_lengths_unchecked == 0);
}

TEST_CASE("track_angle: joints in pads", "[track_checks][drc]") {
    const std::string min90 = "(rule sharp (constraint track_angle (min 90)))";
    auto joint = [&](double x, const std::string& pad) {
        Pcb p(false);
        p.raw(pad);
        vee(p, x, 0);
        return angles(p, min90).size();
    };
    CHECK(joint(0, pad_at(0, 0, "rect", "(size 1 1)")) == 0);
    CHECK(joint(0, pad_at(0, 0, "rect", "(size 1 1)", "B.Cu")) == 2);
    CHECK(joint(0.5, pad_at(0, 0, "rect", "(size 1 1)")) == 2);
    CHECK(joint(0.499, pad_at(0, 0, "circle", "(size 1 1)")) == 2);
    CHECK(joint(0.49, pad_at(0, 0, "circle", "(size 1 1)")) == 0);
}

TEST_CASE("track_segment_length: what is reported", "[track_checks][drc]") {
    Pcb p(false);
    p.segment(0, 0, 0.5, 0, 0.2, "F.Cu", "SIG").segment(3, 0, 3.4, 0, 0.2, "F.Cu", "SIG").segment(6, 0, 11, 0, 0.2, "B.Cu", "SIG");
    p.arc(20, 0, 21, -1, 22, 0, 0.2, "F.Cu", "SIG");
    const Board b = read_board(p.str());
    auto lengths = [&](const std::string& rule) { return found(b, with_rules(b, rule), vt::kTrackSegmentLength); };
    const std::vector<Violation> both = lengths("(rule a (constraint track_segment_length (min 0.5mm) (max 4mm)))");
    REQUIRE(both.size() == 2);
    const auto conflict = lengths("(rule a (constraint track_segment_length (min 6mm))) "
                                  "(rule b (constraint track_segment_length (max 4mm)))");
    REQUIRE(conflict.size() == 4);
    CHECK(conflict[2].required == 4000000);
    CHECK(conflict[2].under_min);
    CHECK_FALSE(both[0].under_min);
    CHECK_FALSE(both[1].under_min);
    CHECK(both[0].actual == 400000);
    CHECK(both[0].required == 500000);
    CHECK(both[1].actual == 5000000);
    CHECK(both[1].required == 4000000);
    CHECK(lengths("(rule a (constraint track_segment_length (max 3.141592mm)))").size() == 1);
    CHECK(lengths("(rule a (constraint track_segment_length (max 3.141591mm)))").size() == 2);  // the arc too
    CHECK(lengths("(rule a (layer \"B.Cu\") (constraint track_segment_length (max 0.1mm)))").size() == 1);
    CHECK(lengths("(rule a (constraint track_width (min 0.1mm)))").empty());
}

TEST_CASE("track_angle and track_segment_length in a rule file", "[track_checks][dru]") {
    auto parse = [](const std::string& c) { return parse_rule_file("(version 1) (rule a (constraint " + c + "))", {{"F.Cu"}, {"B.Cu"}}); };
    auto min = [&](const std::string& v) {
        const RuleFile f = parse("track_angle (min " + v + ")");
        REQUIRE(f.errors.empty());
        CHECK(f.rules[0].constraints[0].type == Constraint::TrackAngle);
        return *f.rules[0].constraints[0].min;
    };
    CHECK(min("90") == 90);
    CHECK(min("45*2") == 90);
    CHECK(min("89.6") == 90);  // whole degrees
    // KiCad rejects the whole file for a unit on an angle, or for a length without one.
    CHECK_THAT(parse("track_angle (min 90deg)").errors.at(0), ContainsSubstring("an angle takes no units: '90deg'"));
    CHECK_THAT(parse("track_angle (max 90mm)").errors.at(0), ContainsSubstring("an angle takes no units"));
    CHECK_THAT(parse("track_segment_length (min 1)").errors.at(0), ContainsSubstring("missing units"));
    const RuleFile f = parse("track_segment_length (min 1mm) (max 2mm)");
    CHECK(f.errors.empty());
    CHECK(f.rules[0].constraints[0].type == Constraint::TrackSegmentLength);
    CHECK(*f.rules[0].constraints[0].max == 2000000);
    CHECK(std::string(constraint_name(Constraint::TrackAngle)) == "track_angle");
    CHECK(std::string(constraint_name(Constraint::TrackSegmentLength)) == "track_segment_length");
}

TEST_CASE("track_angle in the report and on the command line", "[track_checks][cli]") {
    Pcb p(false);
    p.edge_rect(-10, -10, 30, 30);
    vee(p, 0, 0);
    const Board b = read_board(p.str());
    const Rules low = with_rules(b, "(rule sharp (constraint track_angle (min 90)))");
    CHECK_THAT(describe(b, found(b, low, vt::kTrackAngle).at(0)), ContainsSubstring("track_angle: 45.000 deg < 90.000 deg on F.Cu"));
    const Rules high = with_rules(b, "(rule flat (constraint track_angle (max 30)))");
    CHECK_THAT(describe(b, found(b, high, vt::kTrackAngle).at(0)), ContainsSubstring("45.000 deg > 30.000 deg"));
    const Rules length = with_rules(b, "(rule len (constraint track_segment_length (max 4mm)))");
    CHECK_THAT(describe(b, found(b, length, vt::kTrackSegmentLength).at(0)), ContainsSubstring("4.243 mm > 4.000 mm"));

    auto run = [](const std::string& name, const std::string& board, const std::string& extra = "") {
        const auto in = hd::test::write_tmp(name + ".kicad_pcb", board);
        hd::test::write_tmp(name + ".kicad_pro", hd::test::kIgnoreDanglingProject);
        hd::test::write_tmp(name + ".kicad_dru", "(version 1)\n(rule sharp (constraint track_angle (min 90)))\n" + extra);
        std::ostringstream o, e;
        const int rc = run_cli({"--input", in.string(), "--report", "-", "-v"}, o, e);
        return std::make_pair(rc, o.str() + e.str());
    };
    const auto [rc, text] = run("track_angle", p.str());
    CHECK(rc == kExitViolations);
    CHECK_THAT(text, ContainsSubstring("\"type\": \"track_angle\""));
    CHECK_THAT(text, ContainsSubstring("\"actual\": 45.000000"));
    CHECK_THAT(text, ContainsSubstring("\"required\": 90.000000"));
    Pcb precise(false);
    precise.edge_rect(-10, -10, 30, 30);
    precise.raw(R"((segment (start 5 10) (end 12 10) (width 0.2) (layer "F.Cu") (net 1)))");
    precise.raw(R"((segment (start 12 10) (end 11.5 10.052583) (width 0.2) (layer "F.Cu") (net 1)))");
    const auto [code, report] = run("track_angle_precise", precise.str());
    REQUIRE(code == kExitViolations);
    CHECK_THAT(report, ContainsSubstring("\"actual\": 6.0035001"));
    CHECK_THAT(text, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(text, ContainsSubstring("\"track_joints_unchecked\": 0"));
    CHECK_THAT(text, ContainsSubstring("\"track_lengths_unchecked\": 0"));

    // On the edge of a custom pad: not decided, so the board is not proven clean.
    Pcb c(false);
    c.edge_rect(-10, -10, 30, 30);
    c.raw(pad_at(0, 0, "custom", kCustom));
    vee(c, 2, 0.5);
    const auto [rc2, text2] = run("track_angle_custom", c.str());
    CHECK(rc2 == kExitIncomplete);
    CHECK_THAT(text2, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(text2, ContainsSubstring("track_angle not fully checked: 1 track joint(s)"));
    CHECK_THAT(text2, ContainsSubstring("\"track_joints_unchecked\": 1"));

    // A width violation takes precedence over the incomplete exit code.
    Pcb far(false);
    far.edge_rect(1000, -10, 1020, 30);
    vee(far, 1001, 0);
    vee(far, 1001, 10);
    const auto [rc3, text3] = run("track_angle_far", far.str(), "(rule w (constraint track_width (min 0.3mm)))");
    CHECK(rc3 == kExitViolations);
    CHECK_THAT(text3, ContainsSubstring("\"type\": \"track_width\""));
    CHECK_THAT(text3, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(text3, ContainsSubstring("\"track_joints_unchecked\": 2"));
    CHECK_THAT(text3, ContainsSubstring("\"track_lengths_unchecked\": 0"));

    Pcb diagonal(false);
    diagonal.edge_rect(-950, -950, 950, 950);
    diagonal.segment(-800, -800, 800, 800, 0.2, "F.Cu", "SIG");
    const auto [rc4, text4] = run("track_length_range", diagonal.str(),
                                  "(rule len (constraint track_segment_length (max 1000mm)))");
    CHECK(rc4 == kExitIncomplete);
    CHECK_THAT(text4, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(text4, ContainsSubstring("\"track_joints_unchecked\": 0"));
    CHECK_THAT(text4, ContainsSubstring("\"track_lengths_unchecked\": 1"));
}
