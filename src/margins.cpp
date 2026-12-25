// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "margins.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>

namespace hd {

namespace {

// One way to share a rule's distance out: how much an item of its A side, of its B side (an
// item on both gets the larger) gets for its copper and for its holes.
struct Share {
    double copper[2] = {0, 0};
    double hole[2] = {0, 0};
};

double amount(const double (&side)[2], const ConstraintResolver::Reach& r, std::size_t i) {
    return std::max(r.side[0][i] ? side[0] : 0.0, r.side[1][i] ? side[1] : 0.0);
}

// The sum of (m(a) + m(b))^2 over all pairs of shapes, but for a factor: how many pairs of
// boxes meet, for small shapes spread evenly.
double cost(const Share& s, const ConstraintResolver::Reach& r, const Margins& m, const MarginItems& in) {
    double n = 0, sum = 0, squares = 0;
    auto add = [&](std::size_t count, double margin) {
        const double w = static_cast<double>(count);
        n += w;
        sum += w * margin;
        squares += w * margin * margin;
    };
    for (std::size_t i = 0; i < in.items.size(); ++i) {
        add(in.copper[i], std::max(m.copper[i], amount(s.copper, r, i)));
        add(in.holes[i], std::max(m.hole[i], amount(s.hole, r, i)));
    }
    return n * squares + sum * sum;
}

}  // namespace

double Margins::pad_copper(std::size_t item, double own) const {
    return std::max({copper[item], own - copper_rest, own - hole_rest});
}

// Copper has nothing for hole clearance, so the hole gets all of the pad's clearance.
double Margins::pad_hole(std::size_t item, double own) const { return std::max(hole[item], own); }

Margins item_margins(const Rules& rules, const ConstraintResolver& resolver, const MarginItems& in) {
    const std::size_t n = in.items.size();
    Margins m;
    double least = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < n; ++i)
        if (in.copper[i]) least = std::min(least, in.clearance[i]);
    if (least == std::numeric_limits<double>::infinity()) least = 0;
    m.copper_rest = std::max(least, 0.0) / 2;
    m.hole_rest = std::max(rules.hole_clearance, 0.0);
    m.edge = std::max({0.0, rules.edge_clearance, resolver.worst(Constraint::EdgeClearance)});
    const double hole_half = std::max(rules.hole_to_hole, 0.0) / 2;
    m.copper.resize(n);
    for (std::size_t i = 0; i < n; ++i) m.copper[i] = std::max(in.clearance[i] - m.copper_rest, m.copper_rest);
    m.hole.assign(n, std::max(m.hole_rest, hole_half));

    struct Part {
        Constraint constraint;
        ConstraintResolver::Reach reach;
    };
    std::vector<Part> parts;
    auto collect = [&](Constraint c, double had) {  // `had`: what every pair has in any case
        for (auto& r : resolver.reaches(c, in.items, had)) parts.push_back({c, std::move(r)});
    };
    collect(Constraint::Clearance, 2 * m.copper_rest);
    collect(Constraint::HoleClearance, m.hole_rest);
    collect(Constraint::HoleToHole, 2 * hole_half);
    // The widest first: narrower rules then often need nothing more.
    std::stable_sort(parts.begin(), parts.end(), [](const Part& x, const Part& y) { return x.reach.distance > y.reach.distance; });

    for (const Part& p : parts) {
        const double d = p.reach.distance;
        std::vector<Share> ways;
        switch (p.constraint) {
            case Constraint::Clearance:
                ways.push_back({{d / 2, d / 2}, {0, 0}});
                ways.push_back({{d - m.copper_rest, 0}, {0, 0}});
                ways.push_back({{0, d - m.copper_rest}, {0, 0}});
                break;
            case Constraint::HoleClearance:
                // A pair is one copper shape and one hole, and either may be item A.
                ways.push_back({{d / 2, d / 2}, {d / 2, d / 2}});
                ways.push_back({{d - m.hole_rest, 0}, {d, 0}});
                ways.push_back({{0, d - m.hole_rest}, {0, d}});
                ways.push_back({{0, 0}, {d, d}});
                break;
            default:  // hole to hole
                ways.push_back({{0, 0}, {d / 2, d / 2}});
                ways.push_back({{0, 0}, {d - hole_half, 0}});
                ways.push_back({{0, 0}, {0, d - hole_half}});
                break;
        }
        const Share* best = nullptr;
        double least_cost = 0;
        for (const Share& s : ways) {
            const double c = cost(s, p.reach, m, in);
            if (!best || c < least_cost) {
                best = &s;
                least_cost = c;
            }
        }
        for (std::size_t i = 0; i < n; ++i) {
            m.copper[i] = std::max(m.copper[i], amount(best->copper, p.reach, i));
            m.hole[i] = std::max(m.hole[i], amount(best->hole, p.reach, i));
        }
    }
    return m;
}

}  // namespace hd
