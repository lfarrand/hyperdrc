// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Internal: tests of a point against a polygon, for the creepage engines.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "hd/geometry.hpp"

namespace hd::creep {

inline bool inside_polygon(const std::vector<Vec>& poly, Vec p) {
    bool in = false;
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const Vec a = poly[i], b = poly[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) in = !in;
    }
    return in;
}

// Point in polygon for big rings (zone fills, chorded outlines): the ring's edges by horizontal
// band, so a test looks only at the edges crossing the point's band.
class PolyIndex {
public:
    explicit PolyIndex(const std::vector<Vec>& poly) : poly_(poly) {
        y0_ = std::numeric_limits<double>::infinity();
        double y1 = -std::numeric_limits<double>::infinity();
        for (Vec v : poly) {
            y0_ = std::min(y0_, v.y);
            y1 = std::max(y1, v.y);
        }
        n_ = std::max<std::size_t>(1, static_cast<std::size_t>(std::sqrt(static_cast<double>(poly.size()))));
        h_ = std::max((y1 - y0_) / static_cast<double>(n_), 1e-9);
        bands_.assign(n_, {});
        for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
            const double lo = std::min(poly[i].y, poly[j].y), hi = std::max(poly[i].y, poly[j].y);
            for (std::size_t b = band(lo); b <= band(hi); ++b) bands_[b].push_back(static_cast<std::uint32_t>(i));
        }
    }
    bool inside(Vec p) const {
        if (p.y < y0_ || p.y > y0_ + h_ * static_cast<double>(n_)) return false;
        bool in = false;
        const std::size_t m = poly_.size();
        for (std::uint32_t i : bands_[band(p.y)]) {
            const Vec a = poly_[i], b = poly_[(i + m - 1) % m];
            if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) in = !in;
        }
        return in;
    }

private:
    const std::vector<Vec>& poly_;
    double y0_ = 0, h_ = 1;
    std::size_t n_ = 1;
    std::vector<std::vector<std::uint32_t>> bands_;
    std::size_t band(double y) const {
        return std::min(n_ - 1, static_cast<std::size_t>(std::max(0.0, (y - y0_) / h_)));
    }
};

inline double polygon_boundary_distance(const std::vector<Vec>& poly, Vec p) {
    double d = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++)
        d = std::min(d, closest_point_segment(p, poly[j], poly[i]).dist);
    return d;
}

}  // namespace hd::creep
