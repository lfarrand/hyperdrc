// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/machining.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

#include "hd/pad.hpp"

namespace hd {

namespace {

constexpr std::int64_t kCopperThickness = 35000;  // BOARD_STACKUP_ITEM::GetCopperDefaultThickness
constexpr std::int64_t kMaskThickness = 10000;    // GetMaskDefaultThickness

// Truncated to a whole number, within KiCad's 32 bits: near a half angle of 90 or 180 degrees a
// taper has no bound.
std::int64_t whole(double nm) {
    constexpr double kMax = std::numeric_limits<std::int32_t>::max();
    return static_cast<std::int64_t>(std::clamp(nm, -kMax, kMax));
}

// KiCad's surfaceKnockout: the diameter a counterbore or countersink from outer layer `surface`
// cuts on `layer`.
std::int64_t surface_cut(const SurfaceBore& s, int surface, int layer, const Stackup& stackup, int copper_layers) {
    if (s.mode == SurfaceBore::Mode::None || s.size <= 0) return 0;
    const bool tapered = s.mode == SurfaceBore::Mode::Countersink && s.angle > 0;
    const double tan_half = tapered ? std::tan((static_cast<double>(s.angle) / 10.0) * std::numbers::pi / 360.0) : 0.0;
    std::int64_t depth = s.depth;
    // A countersink with no depth ends where its taper closes.
    if (depth <= 0 && tapered) depth = whole((static_cast<double>(s.size) / 2.0) / tan_half);
    if (depth <= 0) return 0;
    const std::int64_t down = stackup.distance(surface, layer, copper_layers);
    if (down >= depth) return 0;
    return std::max<std::int64_t>(0, s.size - whole(2.0 * static_cast<double>(down) * tan_half));
}

}  // namespace

Stackup Stackup::standard(int copper_layers, int masks, std::int64_t board_thickness) {
    const std::int64_t dielectric =
        (board_thickness - kCopperThickness * copper_layers - kMaskThickness * masks) / std::max(1, copper_layers - 1);
    Stackup s;
    for (int l = 0; l < copper_layers; ++l) {
        if (l > 0) s.items.push_back({-1, {dielectric}});
        s.items.push_back({l, {kCopperThickness}});
    }
    return s;
}

std::int64_t Stackup::distance(int first, int second, int copper_layers) const {
    if (first == second) return 0;
    if (second < first) std::swap(first, second);
    auto inner = [&](int l) { return l != 0 && l != copper_layers - 1; };
    std::int64_t total = 0;
    bool started = false;
    for (const Item& item : items) {
        const bool starts = !started && item.copper == first;
        if (!started && !starts) continue;
        started = true;
        const bool ends = item.copper == second;
        const bool half = (starts && inner(first)) || (ends && inner(second));
        for (std::int64_t t : item.sublayers) total += half ? t / 2 : t;
        if (ends) break;
    }
    return total;
}

Bores bores_of(const Machining& m, const Stackup& stackup, int copper_layers) {
    Bores b;
    const int n = std::min(copper_layers, 64);
    std::vector<std::int64_t> cut(static_cast<std::size_t>(std::max(n, 0)), 0);
    for (int l = 0; l < n; ++l) {
        std::int64_t& d = cut[static_cast<std::size_t>(l)];
        d = std::max(surface_cut(m.front, 0, l, stackup, copper_layers), surface_cut(m.back, copper_layers - 1, l, stackup, copper_layers));
        for (const SecondDrill* drill : {&m.secondary, &m.tertiary}) {
            if (drill->size <= 0 || drill->start < 0 || drill->end < 0) continue;
            if (l >= std::min(drill->start, drill->end) && l <= std::max(drill->start, drill->end)) d = std::max(d, drill->size);
        }
        if (d > 0) b.layers |= std::uint64_t{1} << l;
    }
    if (!b.layers) return b;
    b.cut = std::move(cut);
    // One size on every layer a bore reaches, whichever bore that is: the widest, but not the
    // tertiary drill (PCB_VIA::GetEffectiveShape and PAD::GetEffectiveShape).
    if (m.front.mode != SurfaceBore::Mode::None) b.size = std::max(b.size, m.front.size);
    if (m.back.mode != SurfaceBore::Mode::None) b.size = std::max(b.size, m.back.size);
    if (m.secondary.given) b.size = std::max(b.size, m.secondary.size);
    return b;
}

std::int64_t round_pad_reach(std::int64_t radius, std::int64_t max_error) {
    // GetArcToSegmentCount for a full circle, at least 8 segments; the pad asks for 16.
    const double r = static_cast<double>(std::max<std::int64_t>(1, radius)), e = static_cast<double>(std::max<std::int64_t>(1, max_error));
    const double step = std::min(360.0 / 8, 180 / std::numbers::pi * std::acos(1.0 - e / r) * 2);
    std::int64_t segments = std::max<std::int64_t>(16, std::isfinite(step) ? std::llround(360.0 / step) : 0);
    segments = (segments + 7) / 8 * 8;
    // CircleToEndSegmentDeltaRadius, then the corners, each rounded to whole nanometres.
    const double out = static_cast<double>(radius) +
                       std::round(std::abs(static_cast<double>(radius) * (1 - 1 / std::cos(std::numbers::pi / static_cast<double>(segments)))));
    const double delta = 360.0 / static_cast<double>(segments);
    double reach = 0;
    for (double angle = delta / 2; angle < 360; angle += delta) reach = std::max(reach, kicad_rotated_distance({}, {out, 0}, angle));
    return std::llround(reach);
}

}  // namespace hd
