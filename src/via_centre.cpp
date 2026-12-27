// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "via_centre.hpp"

#include <cmath>
#include <cstdint>

namespace hd {
namespace {

bool same(const Vec& p, const Vec& q) { return p.x == q.x && p.y == q.y; }

// PCB_VIA::HitTest with no accuracy: in the via's circle or on it, on any layer. The radius is a
// whole number of nm.
bool in_via(const Via& v, const Vec& p) {
    const double r = std::floor(v.widest() / 2), dx = p.x - v.at.x, dy = p.y - v.at.y;
    return dx * dx + dy * dy <= r * r;
}

}  // namespace

void via_centre_checks(const Board& board, const std::vector<std::pair<int, int>>& track_vias, std::vector<Violation>& out) {
    // Per via: the layers on which a connected track has an end at the centre.
    std::vector<std::uint64_t> centred(board.vias.size(), 0);
    for (const auto& [ti, vi] : track_vias) {
        const Track& t = board.tracks[static_cast<std::size_t>(ti)];
        const Via& v = board.vias[static_cast<std::size_t>(vi)];
        if (same(t.a, v.at) || same(t.b, v.at)) centred[static_cast<std::size_t>(vi)] |= std::uint64_t{1} << t.layer;
    }
    int last = -1;  // the track of the last finding
    for (const auto& [ti, vi] : track_vias) {
        if (ti == last) continue;
        const Track& t = board.tracks[static_cast<std::size_t>(ti)];
        const Via& v = board.vias[static_cast<std::size_t>(vi)];
        // From here on, no end of the track is at the centre.
        if (centred[static_cast<std::size_t>(vi)] >> t.layer & 1u) continue;
        const bool start = in_via(v, t.a);
        if (!start && !in_via(v, t.b)) continue;
        Violation f;
        f.type = vt::kViaCentre;
        f.pos = start ? t.a : t.b;
        f.actual = f.gap = length(f.pos - v.at);
        f.layer = t.layer;
        f.items = {{ItemKind::Track, ti}, {ItemKind::Via, vi}};
        out.push_back(std::move(f));
        last = ti;
    }
}

}  // namespace hd
