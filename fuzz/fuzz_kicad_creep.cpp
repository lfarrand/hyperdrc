// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for KiCad's creepage connections (src/kicad_creep.cpp, docs/PLAN.md item 15)
// and the network in KiCad's model that uses them: any bytes become segments, circles, arcs and
// points, each paired with each. Every connection is finite with a weight of at least 0, and
// the same input gives the same connections. An arc made from three points has a radius of at
// least 1 nm, its start angle in [-180, 180] and its end after it by at most a turn. Then the
// shapes become conductors of a network with `Surface::kicad`, beside a round hole, a slot, a
// cutout and a barrier: its answer is the same twice
// and as a fresh network's, no longer than the limit, and its steps add up to it and join end
// to end.
//   build-fuzz/fuzz/fuzz_kicad_creep
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "hd/creepage.hpp"
#include "kicad_creep.hpp"

namespace {
namespace kc = hd::creep::kicad;

struct Bytes {
    const std::uint8_t* p;
    std::size_t n, i = 0;
    double coord() {  // in a +-3.2768 mm box, on a whole 100 nm
        if (i + 2 > n) return 0;
        std::int16_t v = static_cast<std::int16_t>(p[i] | (p[i + 1] << 8));
        i += 2;
        return v * 100.0;
    }
    double size() { return i < n ? (p[i++] % 64) * 10000.0 : 0; }
    int small(int m) { return i < n ? p[i++] % m : 0; }
};

hd::Vec pt(Bytes& b) { return {b.coord(), b.coord()}; }

void check(const std::vector<kc::Connection>& v, const std::vector<kc::Connection>& again) {
    if (v.size() != again.size()) std::abort();
    for (std::size_t k = 0; k < v.size(); ++k) {
        const kc::Connection& c = v[k];
        if (!std::isfinite(c.a1.x) || !std::isfinite(c.a1.y) || !std::isfinite(c.a2.x) || !std::isfinite(c.a2.y)) std::abort();
        if (!std::isfinite(c.weight) || c.weight < 0) std::abort();
        const kc::Connection& d = again[k];
        if (c.a1.x != d.a1.x || c.a1.y != d.a1.y || c.a2.x != d.a2.x || c.a2.y != d.a2.y || c.weight != d.weight) std::abort();
    }
}

template <class F>
void twice(F f) {
    check(f(), f());
}

hd::creep::KicadArc arc(Bytes& b) {
    const hd::Vec s = pt(b), m = pt(b), e = pt(b);
    const hd::creep::KicadArc a = kc::arc_of_track(s, m, e, b.size());
    if (!(a.r >= 1) || !std::isfinite(a.c.x) || !std::isfinite(a.c.y)) std::abort();
    // CalcArcAngles: the start as EDA_ANGLE(vector) gives it, in [-180, 180] (not normalised),
    // the end after it by at most a turn.
    if (!(a.start >= -180 && a.start <= 180) || !(a.end > a.start && a.end <= a.start + 360)) std::abort();
    return a;
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    Bytes b{data, size};
    const kc::Segment s1{pt(b), pt(b), b.size()}, s2{pt(b), pt(b), b.size()};
    const kc::Circle c1{pt(b), b.size()}, c2{pt(b), b.size()};
    const hd::creep::KicadArc a1 = arc(b), a2 = arc(b);
    const hd::Vec p = pt(b);
    const double w = b.small(64) * 50000.0;
    for (hd::Vec v : {s1.a, s1.b, c1.c, p}) {
        const double d = kc::angle_of_deg(v - c1.c);
        if (!(d >= -180 && d <= 180)) std::abort();  // EDA_ANGLE(vector): not normalised
    }
    twice([&] { return kc::circle_circle(c1, c2, w); });
    twice([&] { return kc::segment_segment(s1, s2, w); });
    twice([&] { return kc::segment_circle(s1, c1, w); });
    twice([&] { return kc::circle_segment(c1, s1, w); });
    twice([&] { return kc::circle_arc(c1, a1, w); });
    twice([&] { return kc::arc_circle(a1, c1, w); });
    twice([&] { return kc::segment_arc(s1, a1, w); });
    twice([&] { return kc::arc_segment(a1, s1, w); });
    twice([&] { return kc::arc_arc(a1, a2, w); });
    twice([&] { return kc::circle_point(c1, p, w); });
    twice([&] { return kc::arc_point(a1, p, w); });
    twice([&] { return kc::segment_point(s1, p, w); });
    for (const auto& v : {kc::circle_hole(c1, c2, w), kc::segment_hole(s1, c2, w)})
        if (v.size() > 2) std::abort();  // at most one for each side of the hole
    twice([&] { return kc::circle_hole(c1, c2, w); });
    twice([&] { return kc::segment_hole(s1, c2, w); });
    if (!std::isfinite(kc::radius_of(s1)) || kc::radius_of(s1) < 0) std::abort();
    // KiCad's polygons of round walls stay within its error of them, and whether a step crosses a
    // wall is the same twice.
    for (hd::Vec v : kc::cutout_polygon(c2.c, c2.r))
        if (std::abs(hd::length(v - c2.c) - c2.r) > kc::kMaxError) std::abort();
    for (double tolerance : {kc::kMaxError, 1000000.0}) {
        const auto hole = kc::hole_polygon(s2.a, s2.b, c2.r, tolerance);
        if (c2.r >= 1 && hole.empty()) std::abort();
        for (hd::Vec v : hole)
            if (std::abs(hd::closest_point_segment(v, s2.a, s2.b).dist - c2.r) > tolerance) std::abort();
    }
    if (kc::crosses_wall(s1.a, s1.b, s2.a, s2.b, c2.r) != kc::crosses_wall(s1.a, s1.b, s2.a, s2.b, c2.r)) std::abort();

    // The same shapes as conductors in KiCad's model.
    hd::creep::Surface body;
    body.kicad = true;
    if (b.small(2)) body.outline = {{-4e6, -4e6}, {4e6, -4e6}, {4e6, 4e6}, {-4e6, 4e6}};
    auto seg = [](const kc::Segment& s) {
        hd::creep::Piece q;
        q.a = s.a;
        q.b = s.b;
        q.r = s.width / 2;
        return q;
    };
    auto circ = [](const kc::Circle& c) {
        hd::creep::Piece q;
        q.a = q.b = c.c;
        q.r = c.r;
        return q;
    };
    auto arcp = [](const hd::creep::KicadArc& a) {
        hd::creep::Piece q;
        q.kicad_arc = true;
        q.arc = a;
        q.a = a.p0;
        q.b = a.p1;
        q.r = a.width / 2 + 2 * a.r;  // a capsule round the whole arc
        return q;
    };
    std::vector<std::vector<hd::creep::Piece>> cs = {{seg(s1), arcp(a1)}, {circ(c1), arcp(a2)}, {seg(s2), circ(c2)}};
    for (auto& g : cs)
        for (auto& q : g) q.face = b.small(2);
    // Then a round hole, a slot, a cutout and a track of another net in the way, as chosen.
    const double limit = 1 + b.small(100) * 100000.0;
    const int extras = b.small(16);
    const double tolerance = b.small(2) ? 1000000.0 : kc::kMaxError;  // at 1 mm a small cutout has no polygon
    if (extras & 1) {
        const hd::Vec c = pt(b);
        const double r = 1 + b.size();
        body.obstacles.push_back({c, c, r, {}, kc::cutout_polygon(c, r, tolerance), tolerance});
    }
    if (extras & 2) {
        const hd::Vec p0 = pt(b), p1 = pt(b);
        const double r = 1 + b.size();
        body.obstacles.push_back({p0, p1, r, {}, kc::hole_polygon(p0, p1, r, tolerance), tolerance});
    }
    if (extras & 4) {
        const hd::Vec c = pt(b);
        const double w2 = 1 + b.size(), h2 = 1 + b.size();
        body.obstacles.push_back({{}, {}, 0, {{c.x - w2, c.y - h2}, {c.x + w2, c.y - h2}, {c.x + w2, c.y + h2}, {c.x - w2, c.y + h2}}});
    }
    if (extras & 8) {
        const hd::Vec p0 = pt(b), p1 = pt(b);
        body.barriers.push_back({p0, p1});
    }
    const hd::creep::Network net(body, cs, limit);
    const hd::creep::Network fresh(body, cs, limit);
    for (std::size_t t = 1; t < cs.size(); ++t) {
        const hd::creep::Result r = net.shortest(0, t, limit, false);
        const hd::creep::Result again = net.shortest(0, t, limit, false);
        const hd::creep::Result other = fresh.shortest(0, t, limit, false);
        for (const auto* x : {&again, &other})
            if (x->found != r.found || (r.found && x->distance != r.distance)) std::abort();
        if (!r.found) continue;
        if (!(r.distance >= 0) || r.distance > limit + 1) std::abort();
        double sum = 0;
        for (const auto& st : r.path) sum += st.length;
        if (std::abs(sum - r.distance) > 1e-6 * (1 + r.distance)) std::abort();
        for (std::size_t k = 1; k < r.path.size(); ++k)
            if (hd::length(r.path[k].from - r.path[k - 1].to) > 1) std::abort();
    }
    return 0;
}
