// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "thermal.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "kicad_int.hpp"

namespace hd {
namespace {

// PAD::TransformShapeToPolygon uses ARC_LOW_DEF and ERROR_OUTSIDE for this test.
// Circles and ovals align edges at 45 degrees. Rectangular corners use the
// unrounded segment count and clip the arc to the two extended sides.
constexpr double kError = 20000;
constexpr double kPi = std::numbers::pi;

int segments(double radius, double error = kError, int minimum = 16) {
    const double step = std::acos(1 - error / std::max(error, radius));
    return std::max(minimum, static_cast<int>(std::round(kPi / step)));
}

double extension(double radius, int n) {
    return std::round(radius * (1 / std::cos(kPi / n) - 1));
}

Vec rounded(Vec v) { return {std::round(v.x), std::round(v.y)}; }
Vec normal(Vec v) { return {-v.y, v.x}; }
Vec resize(Vec v, double size) { return rounded(v * (std::trunc(size) / length(v))); }

struct Corner {
    Vec at;
    double radius;
};

void append_corner(std::vector<Vec>& points, Corner c, Vec in, Vec out, double inflate) {
    const double radius = c.radius + inflate;
    if (!radius) {
        points.push_back(c.at);
        return;
    }
    const double turn = std::atan2(cross(in, out), dot(in, out));
    const double tangent = dot(in, out) == 0 ? 1 : std::tan(turn / 2);
    const Vec corner = c.at + resize(in, inflate * tangent) - resize(normal(in), inflate);
    const Vec start = corner - resize(in, radius * tangent);
    const Vec center = start + resize(normal(in), radius);
    const int n = segments(radius);
    const Vec first = start - resize(normal(in), extension(radius, n));
    const double step = 360.0 / n;
    double end = turn * 180 / kPi;
    double last = end;
    while (last > step) last -= step;
    Vec prev = first, finish = corner;
    bool clipped = false;
    for (double a = (step + last) / 2; a < end; a += step) {
        const Vec p = center + kicad_rotate(first - center, -a);
        if (!clipped) {
            if (cross(in, p - corner) <= 0) {
                prev = p;
                end -= step;
                continue;
            }
            const Vec hit = prev + rounded((p - prev) * (cross(in, corner - prev) / cross(in, p - prev)));
            points.push_back(hit);
            const Vec axis = center - corner;
            if (dot(axis, axis))
                finish = corner + rounded(axis * (dot(hit - corner, axis) / dot(axis, axis))) * 2 - (hit - corner);
            clipped = true;
        }
        points.push_back(p);
    }
    points.push_back(finish);
}

std::vector<Vec> corners(const PadCopper& c, double x, double y, double inflate) {
    const double dx = c.kind == PadShapeKind::Trapezoid ? half_of(c.delta.x) : 0;
    const double dy = c.kind == PadShapeKind::Trapezoid ? half_of(c.delta.y) : 0;
    const double side = std::min(c.size.x, c.size.y);
    const bool round = c.kind == PadShapeKind::RoundRect || c.kind == PadShapeKind::ChamferedRect;
    const double r = round ? std::round(side * c.rratio) : 0;
    const double cut = std::round(side * c.chamfer_ratio);
    const Vec vertex[] = {{-x + dy, -y - dx}, {x - dy, -y + dx}, {x + dy, y - dx}, {-x - dy, y + dx}};
    const unsigned mask[] = {1, 2, 8, 4};
    const Vec direction[] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
    std::vector<Corner> cs;
    auto add = [&](Vec p, double radius) {
        if (cs.empty() || length(p - cs.back().at)) cs.push_back({p, radius});
    };
    for (int i = 0; i < 4; ++i) {
        if (c.kind == PadShapeKind::ChamferedRect && (c.chamfers & mask[i])) {
            add(vertex[i] - direction[(i + 3) % 4] * cut, 0);
            add(vertex[i] + direction[i] * cut, 0);
        } else add(vertex[i], r);
    }
    if (cs.size() > 1 && !length(cs.front().at - cs.back().at)) cs.pop_back();
    std::vector<Vec> points;
    if (cs.size() < 3) return points;
    Vec in = cs.front().at - cs.back().at;
    for (std::size_t i = 0; i < cs.size(); ++i) {
        const Vec out = cs[(i + 1) % cs.size()].at - cs[i].at;
        if (cross(in, out) <= 0) return {};
        append_corner(points, cs[i], in, out, inflate);
        in = out;
    }
    return points;
}

// PAD::MergePrimitivesAsPolygon. If one convex polygon contains the rest,
// it is the union. Other custom pads need a polygon union and fracture.
Polygon custom_outline(const Pad& p, const PadCopper& c, double inflate, double error) {
    std::vector<std::vector<Vec>> contours;
    for (const auto& part : c.parts) {
        if (part.poly >= 0 && !part.radius) {
            contours.push_back(c.polys[part.poly].rings().front());
        } else if (contours.empty() && !part.curved && part.radius > 0) {
            auto& circle = contours.emplace_back();
            const int n = (segments(part.radius, error, 8) + 7) / 8 * 8;
            const double r = part.radius + extension(part.radius, n);
            for (int i = n - 1; i >= 0; --i)
                circle.push_back(part.a + kicad_rotate(kicad_rotate({r, 0}, (i + 0.5) * 360 / n), p.angle));
        } else return {};
    }
    if (contours.empty()) return {};
    auto& path = contours.back();
    if (path.size() < 3) return {};
    double area = 0;
    Vec prev = path.back();
    for (auto v : path) {
        area += cross(prev, v);
        prev = v;
    }
    if (area < 0) std::reverse(path.begin(), path.end());
    // ClipperOffset::DoRound. KiCad adds the full polygon error to the
    // half-gap before it offsets the merged shape.
    const double distance = inflate + kError;
    const int n = segments(distance, kError, 8);
    const double step = 2 * kPi / n;
    std::vector<Vec> points;
    Vec in = path.front() - path.back();
    for (std::size_t i = 0; i < path.size(); ++i) {
        const Vec v = path[i], out = path[(i + 1) % path.size()] - v;
        if (!length(in) || cross(in, out) < 0) return {};
        for (std::size_t k = 0; k + 1 < contours.size(); ++k)
            for (Vec q : contours[k])
                if (cross(out, q - v) < 0) return {};
        const double turn = std::atan2(cross(in, out), dot(in, out));
        Vec offset = normal(in) * (-distance / length(in));
        for (int j = 0; j * step < turn; ++j) {
            points.push_back(rounded(v + offset));
            offset = offset * std::cos(step) + normal(offset) * std::sin(step);
        }
        if (!length(out)) return {};
        points.push_back(rounded(v - normal(out) * (distance / length(out))));
        in = out;
    }
    return Polygon({std::move(points)});
}

Polygon pad_outline(const Pad& p, const PadCopper& c, double inflate) {
    const double x = half_of(c.size.x), y = half_of(c.size.y);
    const Vec center = p.at + kicad_rotate(c.offset, p.angle);
    std::vector<Vec> points;
    if (c.kind == PadShapeKind::Circle || c.kind == PadShapeKind::Oval) {
        const double half = c.kind == PadShapeKind::Circle ? x : std::min(x, y);
        const double radius = half + inflate;
        const int n = (segments(radius) + 7) / 8 * 8;
        const double outer = radius + extension(radius, n);
        const double step = 360.0 / n;
        if (x == y || c.kind == PadShapeKind::Circle) {
            for (int i = 0; i < n; ++i) points.push_back(center + kicad_rotate({outer, 0}, (i + 0.5) * step));
        } else {
            Vec d = kicad_rotate({x - half, y - half}, p.angle);
            if (d.x < 0) d = d * -1;
            const double angle = -std::atan2(d.y, d.x) * 180 / kPi;
            for (int i = 0; i < n; ++i) {
                Vec v = kicad_rotate({0, outer}, (i + 0.5) * step);
                v.y = std::clamp(v.y, -radius, radius);
                if (i < n / 2) v.x += std::trunc(2 * length(d));
                points.push_back(center - d + kicad_rotate(v, angle));
            }
        }
    } else {
        points = corners(c, x, y, inflate);
        for (auto& v : points) v = center + kicad_rotate(v, p.angle);
    }
    return Polygon({std::move(points)});
}

// SHAPE_LINE_CHAIN::Intersect rounds on the second segment. A fractured
// hole has two edges along its slit. Count a shared point just once per fill.
std::vector<kicad_int::P> crossings(const Polygon& fill, const Polygon& pad, bool& unchecked) {
    auto point = [](Vec p) { return kicad_int::P{static_cast<std::int64_t>(p.x), static_cast<std::int64_t>(p.y)}; };
    std::vector<kicad_int::P> hits;
    std::vector<std::uint32_t> edges;
    fill.edges_near(pad.box(), edges);
    std::sort(edges.begin(), edges.end());
    // Keep the differences in each integer cross product within 2 m.
    const Vec origin = pad.edge_a(0);
    auto in_range = [&](Vec p) { return std::abs(p.x - origin.x) <= 1e9 && std::abs(p.y - origin.y) <= 1e9; };
    for (std::size_t j = 0; j < pad.edge_count(); ++j)
        if (!in_range(pad.edge_a(j))) unchecked = true;
    for (auto i : edges) {
        if (!in_range(fill.edge_a(i)) || !in_range(fill.edge_b(i))) unchecked = true;
        if (unchecked) return {};
        const auto a = point(fill.edge_a(i)), b = point(fill.edge_b(i));
        for (std::size_t j = 0; j < pad.edge_count(); ++j) {
            auto hit = kicad_int::intersection(a, b, point(pad.edge_a(j)), point(pad.edge_b(j)));
            if (hit && std::find(hits.begin(), hits.end(), *hit) == hits.end()) hits.push_back(*hit);
        }
    }
    return hits;
}

}  // namespace

Spokes count_spokes(const Board& b, const CopperGraph& graph, std::size_t pad, const Zone& zone,
                    const std::vector<IslandState>& states, int layer, double gap, double minimum, double error) {
    if (pad >= b.pads.size() || pad >= graph.pads || states.size() != zone.fills.size())
        return Spokes{0, 0, {}, true};
    const auto& p = b.pads[pad];
    const auto& copper = p.copper_on(layer);
    Spokes result;
    result.pos = p.at;
    if (!(gap >= 0 && gap <= 1e9) || copper.size.x > 1e9 || copper.size.y > 1e9) {
        result.unchecked = true;
        return result;
    }
    const Polygon outline = copper.kind == PadShapeKind::Custom ? custom_outline(p, copper, half_of(gap), error)
                                                                : pad_outline(p, copper, half_of(gap));
    if (outline.empty()) {
        result.unchecked = true;
        return result;
    }
    Vec ignored_pos;
    for (std::size_t f = 0; f < zone.fills.size(); ++f) {
        const auto& fill = zone.fills[f];
        if (fill.layer != layer || !fill.poly.box().overlaps(outline.box())) continue;
        const auto hits = crossings(fill.poly, outline, result.unchecked);
        if (result.unchecked) return Spokes{0, 0, p.at, true};
        const int n = static_cast<int>(hits.size() / 2);
        if (!n) continue;
        if (states[f] == IslandState::Single) {
            result.ignored += n;
            ignored_pos = {static_cast<double>((hits[0].x + hits[1].x) / 2), static_cast<double>((hits[0].y + hits[1].y) / 2)};
        } else result.count += n;
    }
    if (!result.count && !result.ignored) return result;
    if (!copper.custom_spokes && result.count < minimum) {
        // GetConnectedTracks includes arcs and vias on any layer.
        auto on_fill = [&](Vec v) {
            for (const auto& f : zone.fills)
                if (f.layer == layer && f.poly.contains(v)) return true;
            return false;
        };
        for (auto id : graph.neighbours(graph.pad(pad))) {
            const auto& node = graph.nodes[id];
            if (node.kind != CopperKind::Track && node.kind != CopperKind::Via) continue;
            const bool via = node.kind == CopperKind::Via;
            const Vec a = via ? b.vias.at(node.index).at : b.tracks.at(node.index).a;
            const Vec end = via ? a : b.tracks[node.index].b;
            if (outline.contains(a) ? on_fill(end) : outline.contains(end) && on_fill(a)) ++result.count;
        }
        if (!result.count) {
            result.count = result.ignored;
            result.ignored = 0;
        }
    }
    if (result.ignored) result.pos = ignored_pos;
    return result;
}

}  // namespace hd
