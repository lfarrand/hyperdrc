// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for the board outline check (src/outline.cpp over src/kicad_shapes.cpp): any
// bytes become graphics on Edge.Cuts, on a coarse grid so that ends meet, nearly meet and
// coincide, on the board and in turned footprints with a pad. The check ends without a fault,
// gives the same answer twice, names items that exist, and says when there is no outline only
// if there is none. The nearest ends found are the nearest.
//   build-fuzz/fuzz/fuzz_outline
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "outline.hpp"

namespace {

struct Bytes {
    const std::uint8_t* p;
    std::size_t n, i = 0;
    int byte() { return i < n ? p[i++] : 0; }
    bool more() const { return i < n; }
    // Whole steps of 1 mm, and sometimes a few um off one.
    double coord() {
        const int v = byte();
        static constexpr int kOff[] = {0, 0, 0, 0, 1, 5000, 10000, 10001};
        return (v % 24 - 12) * 1e6 + kOff[v / 32];
    }
    hd::Vec point() {
        const double x = coord();
        return {x, coord()};
    }
};

bool same(const hd::OutlineResult& a, const hd::OutlineResult& b) {
    if (a.no_outline != b.no_outline || a.not_checked != b.not_checked || a.faults.size() != b.faults.size()) return false;
    for (std::size_t i = 0; i < a.faults.size(); ++i) {
        const auto &x = a.faults[i], &y = b.faults[i];
        if (x.what != y.what || x.pos.x != y.pos.x || x.pos.y != y.pos.y || x.a != y.a || x.b != y.b || x.gap != y.gap) return false;
    }
    return true;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using K = hd::OutlineGraphic::Kind;
    using F = hd::OutlineGraphic::Fill;
    if (size > 600) return 0;  // (every pair of graphics is compared)
    Bytes in{data, size};
    hd::Board b;
    std::vector<hd::kicad_int::P> ends;
    const int footprints = in.byte() % 3;
    for (int f = 0; f <= footprints; ++f) {
        const bool on_board = f == footprints;
        const int count = on_board ? 1 << 20 : 1 + in.byte() % 4;
        hd::Footprint fp;
        fp.at = in.point();
        const int turn = in.byte();
        fp.angle = turn % 2 ? turn * 1.5 : turn % 8 * 45.0;
        if (!on_board) {
            hd::Pad pad;
            hd::PadPart part;
            part.a = part.b = in.point();
            part.radius = 1e6;
            hd::PadCopper copper;
            copper.parts.push_back(part);
            pad.copper.push_back(copper);
            fp.first_pad = static_cast<int>(b.pads.size());
            fp.pad_count = 1;
            b.pads.push_back(pad);
        }
        for (int i = 0; i < count && in.more(); ++i) {
            hd::OutlineGraphic g;
            const int kind = in.byte(), style = in.byte();
            g.kind = static_cast<K>(kind % 7);
            g.a = in.point();
            g.b = in.point();
            if (g.kind == K::Arc || g.kind == K::Bezier) g.c1 = in.point();
            if (g.kind == K::Bezier) g.c2 = in.point();
            g.sweep = kind * 5 - 640;
            g.corner_radius = style % 5 * 500000.0;
            g.width = style % 3 * 50000.0;
            g.fill = static_cast<F>(style / 16 % 3);
            if (g.kind == K::Poly)
                for (int n = kind / 32; n >= 0; --n) {
                    const bool arc = n == 2;
                    hd::OutlineGraphic::Node node{arc, in.point(), {}, {}};
                    if (arc) node.mid = in.point(), node.b = in.point();
                    g.nodes.push_back(node);
                }
            if (!on_board) {
                g.footprint = f;
                g.at = fp.at;
                g.angle = fp.angle;
            }
            for (const hd::Vec& v : {g.a, g.b}) ends.push_back({std::llround(v.x), std::llround(v.y)});
            b.outline.push_back(std::move(g));
        }
        if (!on_board) b.footprints.push_back(std::move(fp));
    }

    const hd::OutlineResult r = hd::check_outline(b, 5000);
    if (!same(r, hd::check_outline(b, 5000))) std::abort();
    if (r.no_outline && !b.outline.empty() && r.faults.empty() && b.footprints.empty()) std::abort();
    if (b.outline.empty() && !r.no_outline) std::abort();
    const int n = static_cast<int>(b.outline.size());
    for (const auto& f : r.faults) {
        if (f.a < -1 || f.a >= n || f.b < -1 || f.b >= n || f.what.empty() || !std::isfinite(f.pos.x) || !std::isfinite(f.pos.y)) std::abort();
        // KiCad names no graphic, at (0, 0), where no two of them have a distance.
        if (f.a < 0 && (f.b >= 0 || f.gap >= 0 || f.pos.x != 0 || f.pos.y != 0)) std::abort();
    }

    if (ends.empty()) return 0;
    const hd::kicad_int::P q = ends.front();
    const auto d2 = [&](const hd::kicad_int::P& p) { return (p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y); };
    const auto found = hd::NearestEnds(ends).nearest(q, 8);
    std::vector<std::int64_t> want, got;
    for (const auto& p : ends) want.push_back(d2(p));
    std::sort(want.begin(), want.end());
    want.resize(std::min<std::size_t>(want.size(), 8));
    for (const std::size_t i : found) got.push_back(d2(ends[i]));
    if (got != want) std::abort();
    return 0;
}
