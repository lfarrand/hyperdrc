// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9, pcbnew/length_delay_calculation and drc_test_provider_matched_length.
#include "hd/length.hpp"
#include "hd/dru.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <numbers>
#include <stdexcept>
#include <tuple>

#include "kicad_arc.hpp"
#include "kicad_arc_collide.hpp"
#include "track_checks.hpp"

namespace hd {
namespace {

using kicad_int::P;
using kicad_arc::ArcShape;
using Id = std::uint32_t;
constexpr double degree = std::numbers::pi / 180;

bool same(Vec a, Vec b) { return a.x == b.x && a.y == b.y; }
P whole(Vec p) { return {std::llround(p.x), std::llround(p.y)}; }
Vec point(P p) { return {static_cast<double>(p.x), static_cast<double>(p.y)}; }
double square(Vec p) { return dot(p, p); }

// The same safe range as joint_in_reach, for the integer intersections below.
bool in_reach(Vec p) { return std::abs(p.x) <= 1e9 && std::abs(p.y) <= 1e9; }

// BOARD_STACKUP::GetLayerDistance counts the whole outer foil and half of
// each inner endpoint foil. Odd foil thicknesses lose half a nm at each end.
std::optional<std::int64_t> layer_distance(const Board& b, int first, int last) {
    const int n = static_cast<int>(b.copper_layers.size());
    if (first < 0 || first > last || last >= n) return std::nullopt;
    if (first == last) return 0;
    if (!b.stackup.empty() && b.stackup.size() != b.copper_layers.size()) return std::nullopt;
    const std::int64_t dielectric = (std::llround(b.thickness) - 35000LL * n - 10000LL * b.mask_layers) / (n - 1);
    std::int64_t distance = 0;
    for (int i = first; i <= last; ++i) {
        const Board::Foil foil = b.stackup.empty() ? Board::Foil{35000, dielectric} : b.stackup[i];
        if (i != first) distance += foil.above;
        const bool half = (i == first && first != 0) || (i == last && last != n - 1);
        distance += half ? foil.thickness / 2 : foil.thickness;
    }
    if (distance < 0 || distance > 2147483647) return std::nullopt;
    return distance;
}

// The vertices decide where a pad or via cuts an arc. SHAPE_LINE_CHAIN::Length
// still uses the arc itself unless ConvertToPolyline produced just one chord.
struct Piece {
    std::vector<Vec> vertices;
    std::optional<ArcShape> arc;

    Piece(Vec a, Vec b) : vertices{a, b} {}
    explicit Piece(const Track& t) : Piece(t.a, t.b) {
        if (!t.arc) return;
        const ArcShape shape(t.a, t.mid, t.b, t.width);
        const double outer = shape.radius() + t.width / 2;
        // SHAPE_ARC::DefaultAccuracyForPCB() / 5 is 1000 nm.
        if (outer < 500 || kicad_int::squared_distance(whole(t.a), whole(t.b), whole(t.mid)) < 500 * 500) return;
        const double sweep = shape.sweep_degrees();
        if (sweep == 0) return;
        const double r = std::trunc(outer);
        const double step = std::min(45.0, std::acos(1 - 1000 / r) * 2 / degree);
        const int count = std::max(2, static_cast<int>(std::round(std::abs(sweep) / step)));
        const double full = std::max(3.0, std::trunc(count * 360.0 / std::abs(sweep)));
        const double radius = shape.radius() + std::round(std::abs(r * (1 - 1 / std::cos(std::numbers::pi / full)))) / 2;
        const Vec c = shape.centre();
        double start = kicad_angle_deg(t.a - c);
        if (start < 0) start += 360;
        vertices.resize(1);
        for (int i = 1; i < count * 2; i += 2) {
            const double angle = start + sweep * i / (2 * count);
            vertices.push_back({std::round(c.x + radius * kicad_cos(angle)), std::round(c.y + radius * kicad_sin(angle))});
        }
        vertices.push_back(t.b);
        arc = shape;
    }

    std::int64_t nm() const {
        if (arc) return static_cast<std::int64_t>(arc->radius() * std::abs(arc->sweep_degrees() * degree));
        return std::llround(kicad_norm(vertices.back() - vertices.front()));
    }
};

struct Line {
    int layer;
    std::deque<Piece> pieces;
    Vec first() const { return pieces.front().vertices.front(); }
    Vec last() const { return pieces.back().vertices.back(); }
};

// mergeLines joins exactly two lines on the same layer. The original endpoint
// counts stay fixed, so a branch never turns into a simple joint.
std::vector<Line> merge_lines(const Board& b, const std::vector<int>& tracks) {
    using Joint = std::tuple<int, double, double>;
    std::map<Joint, std::vector<int>> ends;
    for (int i : tracks) {
        const Track& t = b.tracks[i];
        ends[{t.layer, t.a.x, t.a.y}].push_back(i);
        if (!same(t.a, t.b)) ends[{t.layer, t.b.x, t.b.y}].push_back(i);
    }
    std::vector<bool> used(b.tracks.size());
    std::vector<Line> lines;
    for (int i : tracks) {
        if (used[i]) continue;
        used[i] = true;
        const Track& t = b.tracks[i];
        Line line{t.layer, {Piece(t)}};
        for (bool front : {true, false}) {
            for (;;) {
                const Vec at = front ? line.first() : line.last();
                const auto& joint = ends.at({line.layer, at.x, at.y});
                if (joint.size() != 2) break;
                const int j = used[joint[0]] ? joint[1] : joint[0];
                if (used[j]) break;
                used[j] = true;
                Piece next(b.tracks[j]);
                if (same(at, next.vertices.front()) == front) std::reverse(next.vertices.begin(), next.vertices.end());
                if (front) line.pieces.push_front(std::move(next));
                else line.pieces.push_back(std::move(next));
            }
        }
        lines.push_back(std::move(line));
    }
    return lines;
}

// A pad uses its inner polygon. A via uses its full circular shape, even on a
// layer where its unused annulus is absent.
struct Terminal {
    Vec at;
    double radius;
    std::vector<P> polygon;

    bool contains(Vec p) const {
        return polygon.empty() ? square(p - at) < radius * radius : inside_pad_polygon(polygon, whole(p));
    }

    std::optional<Vec> crossing(Vec outside, Vec inside, const std::optional<ArcShape>& arc) const {
        std::array<Vec, 2> pts;
        if (polygon.empty()) {
            const int n = kicad_arc::circle_intersections(at, radius, outside, inside, pts);
            if (!n) return std::nullopt;
            if (n == 2 && square(pts[1] - outside) < square(pts[0] - outside)) return pts[1];
            return pts[0];
        }
        // findArcPadIntersection takes the crossing nearest the inside vertex.
        std::optional<Vec> best;
        if (arc) {
            Vec a = point(polygon.back());
            for (P p : polygon) {
                const Vec b = point(p);
                const int n = kicad_arc::circle_intersections(arc->centre(), std::trunc(arc->radius()), a, b, pts);
                for (int i = 0; i < n; ++i)
                    if (arc->in_slice(pts[i]) && (!best || square(pts[i] - inside) < square(*best - inside))) best = pts[i];
                a = b;
            }
            if (best) return best;
        }
        for (std::size_t i = 0; i < polygon.size(); ++i) {
            if (auto p = kicad_int::intersection(polygon[i], polygon[(i + 1) % polygon.size()], whole(outside), whole(inside)))
                return point(*p);
        }
        return std::nullopt;
    }
};

// clipLineToPad / clipLineToVia. A chain wholly inside the terminal is unchanged.
// A cut through an arc rebuilds the remaining arc from the first outside vertex.
void clip(Line& line, const Terminal& terminal) {
    const bool front = terminal.contains(line.first());
    if (!front && !terminal.contains(line.last())) return;
    auto& pieces = line.pieces;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        Piece& cut = pieces[front ? i : pieces.size() - 1 - i];
        auto& v = cut.vertices;
        const auto at = [&](std::size_t j) { return v[front ? j : v.size() - 1 - j]; };
        std::size_t j = 1;
        while (j < v.size() && terminal.contains(at(j))) ++j;
        if (j == v.size()) continue;
        const Vec outside = at(j);
        const auto hit = terminal.crossing(outside, at(j - 1), cut.arc);
        if (j + 1 == v.size()) {
            ++i;
        } else {
            const auto& arc = *cut.arc;
            const Vec c = arc.centre();
            const bool reverse = cross(v.front() - c, v[1] - c) < 0;
            if (front) v.erase(v.begin(), v.begin() + j);
            else v.resize(v.size() - j);
            double sweep = kicad_angle_deg(v.back() - c) - kicad_angle_deg(v.front() - c);
            if (sweep < 0) sweep += 360;
            if (reverse) sweep -= 360;
            const Vec mid = c + kicad_rotate(v.front() - c, -sweep / 2);
            cut.arc.emplace(v.front(), mid, v.back(), 0);
        }
        if (front) pieces.erase(pieces.begin(), pieces.begin() + i);
        else pieces.erase(pieces.end() - i, pieces.end());
        auto add = [&](Vec a, Vec b) {
            if (same(a, b)) return;
            if (front) pieces.emplace_front(a, b);
            else pieces.emplace_back(b, a);
        };
        add(hit.value_or(terminal.at), outside);
        if (hit) add(terminal.at, *hit);
        // An offset pad can leave just its centre.
        if (pieces.empty()) pieces.emplace_back(terminal.at, terminal.at);
        return;
    }
}

}  // namespace

int TuningProfile::rate(std::string_view layer) const {
    if (time_domain)
        for (auto it = layers.rbegin(); it != layers.rend(); ++it)
            if (it->signal == layer) return it->delay;
    return 0;
}

std::int64_t length_for_delay(const TuningProfile& profile, std::string_view layer, std::int64_t delay) {
    const int rate = profile.rate(layer);
    if (rate <= 0) return 0;
    const double nm = static_cast<double>(delay) / rate * 1e6;
    if (nm < -0x1p63 || nm >= 0x1p63) throw std::overflow_error("track length outside the integer range");
    return static_cast<std::int64_t>(nm);
}

std::optional<NetLength> measure_length(const Board& b, const Connectivity& c, const Rules& rules,
                                        std::span<const Id> nodes) {
    const auto& g = c.graph;
    std::vector<Id> items(nodes.begin(), nodes.end());
    std::sort(items.begin(), items.end());
    items.erase(std::unique(items.begin(), items.end()), items.end());
    std::vector<int> tracks, vias, pads;
    int net = -1;
    for (Id id : items) {
        if (id >= g.nodes.size()) return std::nullopt;
        const auto& node = g.nodes[id];
        if (net != -1 && node.net != net) return std::nullopt;
        net = node.net;
        if (node.kind == CopperKind::Track) {
            const Track& t = b.tracks[node.index];
            if (!joint_in_reach(t) || t.layer < 0 || t.layer >= 64) return std::nullopt;
            if (t.arc && (!in_reach(t.mid) || t.width > 1e9 || ArcShape(t.a, t.mid, t.b, t.width).large()))
                return std::nullopt;
            tracks.push_back(node.index);
        } else if (node.kind == CopperKind::Via) {
            vias.push_back(node.index);
        } else if (node.kind == CopperKind::Pad) {
            pads.push_back(node.index);
        }
    }

    NetLength result;
    const auto* profile = net >= 0 && static_cast<std::size_t>(net) < b.nets.size()
                              ? rules.profile_for(rules.classes_by_priority(b.nets[net]), true) : nullptr;
    // KiCad truncates each merged line and each via separately.
    auto add = [](std::int64_t& total, std::int64_t delta) {
        if ((delta > 0 && total > std::numeric_limits<std::int64_t>::max() - delta) ||
            (delta < 0 && total < std::numeric_limits<std::int64_t>::min() - delta)) return false;
        total += delta;
        return true;
    };
    auto add_delay = [&](std::int64_t& total, double time) {
        return time >= -0x1p63 && time < 0x1p63 && add(total, static_cast<std::int64_t>(time));
    };
    auto lines = merge_lines(b, tracks);
    for (const Line& line : lines)
        for (const Piece& piece : line.pieces)
            if (piece.arc && !std::all_of(piece.vertices.begin(), piece.vertices.end(), in_reach)) return std::nullopt;
    for (int i : vias) {
        const Via& via = b.vias[i];
        if (via.complex_bore || !in_reach(via.at) || via.size > 1e9) return std::nullopt;
        const Terminal circle{via.at, half_of(via.size), {}};
        if (rules.use_height_for_length_calcs) {
            // optimiseVias uses the original endpoints, before merging. Neither
            // a zone nor a trace that crosses the via adds a layer to the span.
            std::uint64_t layers = 0;
            for (int j : tracks) {
                const auto& t = b.tracks[j];
                if (same(via.at, t.a) || same(via.at, t.b) || circle.contains(t.a) || circle.contains(t.b))
                    layers |= std::uint64_t{1} << t.layer;
            }
            // GetConnectedPads uses all adjacent pads, even outside the rule.
            // KiCad picks one by address. Different sides have no stable answer.
            int side = -1;
            for (Id id : g.neighbours(g.via(i))) {
                const auto& node = g.nodes[id];
                if (node.kind != CopperKind::Pad) continue;
                const Pad& pad = b.pads[node.index];
                if (!pad.layers) return std::nullopt;
                const int layer = pad.attr == PadAttr::SMD || pad.attr == PadAttr::Connector
                                      ? std::countr_zero(pad.layers)
                                      : (b.footprints[pad.footprint].back ? static_cast<int>(b.copper_layers.size()) - 1 : 0);
                if (layer < 0 || layer >= 64 || (side >= 0 && side != layer)) return std::nullopt;
                side = layer;
            }
            if (side >= 0) layers |= std::uint64_t{1} << side;
            const int first = layers ? std::countr_zero(layers) : via.drill_start;
            const int last = layers ? 63 - std::countl_zero(layers) : first;
            const auto height = layer_distance(b, first, last);
            if (!height) return std::nullopt;
            result.height += *height;
            if (profile && profile->time_domain) {
                const int top = std::min(via.drill_start, via.drill_end);
                const int bottom = std::max(via.drill_start, via.drill_end);
                const auto& names = b.copper_layers;
                if (top < 0 || bottom >= static_cast<int>(names.size())) return std::nullopt;
                auto it = profile->overrides.find({names[first], names[last], names[top], names[bottom]});
                double time = it == profile->overrides.end() ? profile->via_delay * (static_cast<double>(*height) / 1e6) : it->second;
                if (!add_delay(result.via_delay, time)) return std::nullopt;
            }
            ++result.via_count;
        }
        for (Line& line : lines) clip(line, circle);
    }
    for (int i : pads) {
        const Pad& pad = b.pads[i];
        result.pad_to_die += pad.die_length;
        if (profile && !add(result.pad_delay, pad.die_delay)) return std::nullopt;
        for (Line& line : lines) {
            if (!same(line.first(), pad.at) && !same(line.last(), pad.at)) continue;
            if (!(c.pad[i] & (std::uint64_t{1} << line.layer))) continue;
            const auto& copper = pad.copper_on(line.layer);
            if (!in_reach(copper.size) || !in_reach(copper.offset) || !in_reach(copper.delta)) return std::nullopt;
            auto poly = pad_polygon(copper, pad.at, pad.angle, rules.max_error);
            if (poly.size() < 3 || !std::all_of(poly.begin(), poly.end(), [](P p) { return in_reach(point(p)); }))
                return std::nullopt;
            clip(line, {pad.at, 0, std::move(poly)});
        }
    }
    for (const Line& line : lines) {
        std::int64_t nm = 0;
        for (const Piece& piece : line.pieces) nm += piece.nm();
        result.route += nm;
        if (profile) {
            if (line.layer >= static_cast<int>(b.copper_layers.size())) return std::nullopt;
            const int rate = profile->rate(b.copper_layers[line.layer]);
            if (!add_delay(result.route_delay, rate * (static_cast<double>(nm) / 1e6))) return std::nullopt;
        }
    }
    auto total = result.route_delay;
    if (!add(total, result.via_delay) || !add(total, result.pad_delay)) return std::nullopt;
    return result;
}

std::optional<NetLength> net_length(const Board& b, const Connectivity& c, const Rules& rules, int net) {
    std::vector<Id> nodes;
    for (Id i = 0; i < c.graph.nodes.size(); ++i)
        if (c.graph.nodes[i].net == net) nodes.push_back(i);
    return measure_length(b, c, rules, nodes);
}

std::vector<Id> length_path(const CopperGraph& g, std::size_t from, std::size_t to) {
    if (from == to || from >= g.pads || to >= g.pads) return {};
    const Id start = g.pad(from), end = g.pad(to);
    const int net = g.nodes[start].net;
    if (!net || g.nodes[end].net != net) return {};
    // FROM_TO_CACHE finds candidate pads without going through zones.
    std::vector<bool> seen(g.nodes.size());
    std::vector<Id> queue{start};
    seen[start] = true;
    for (std::size_t i = 0; i < queue.size() && !seen[end]; ++i) {
        for (Id next : g.neighbours(queue[i])) {
            if (seen[next] || g.nodes[next].net != net || g.nodes[next].kind == CopperKind::Island) continue;
            seen[next] = true;
            queue.push_back(next);
        }
    }
    if (!seen[end]) return {};

    // KiCad 10.0.9 evaluates the second argument first. uniquePathBetweenNodes
    // now includes zones. Only the current and queued paths mark a vertex as
    // visited. A second arrival replaces the first path. Use graph order for
    // ties, where KiCad visits neighbours in pointer order.
    // Store the paths as a tree. A queued tip holds all its ancestors
    // active. Drop a branch as soon as its last tip leaves the queue.
    const auto none = static_cast<Id>(g.nodes.size());
    std::vector<Id> parent(g.nodes.size(), none), children(g.nodes.size());
    std::deque<Id> tips{end};
    parent[end] = end;
    std::vector<Id> found;
    while (!tips.empty()) {
        Id here = tips.front();
        tips.pop_front();
        if (here == start) {
            const bool second = !found.empty();
            found.clear();
            for (Id id = start; id != end; id = parent[id]) found.push_back(id);
            found.push_back(end);
            if (second) break;
        }
        for (Id next : g.neighbours(here)) {
            if (parent[next] != none || g.nodes[next].net != net) continue;
            tips.push_back(next);
            parent[next] = here;
            ++children[here];
        }
        while (!children[here] && here != end) {
            const Id previous = parent[here];
            parent[here] = none;
            here = previous;
            --children[here];
        }
    }
    return found;
}

std::vector<bool> length_paths(const Board& b, const CopperGraph& g, std::string_view from, std::string_view to) {
    // FROM_TO_CACHE starts at each pad that matches the second argument.
    // Search each connected component once. Zones cannot supply a destination.
    std::vector<bool> selected(g.nodes.size()), seen(g.nodes.size());
    std::vector<Id> component, starts, ends;
    for (std::size_t i = 0; i < g.pads; ++i) {
        const Id root = g.pad(i);
        const int net = g.nodes[root].net;
        if (seen[root] || !net) continue;
        component.assign(1, root);
        starts.clear();
        ends.clear();
        seen[root] = true;
        for (std::size_t j = 0; j < component.size(); ++j) {
            const Id id = component[j];
            for (Id next : g.neighbours(id)) {
                if (seen[next] || g.nodes[next].net != net || g.nodes[next].kind == CopperKind::Island) continue;
                seen[next] = true;
                component.push_back(next);
            }
            if (g.nodes[id].kind != CopperKind::Pad) continue;
            const auto index = g.nodes[id].index;
            const auto& pad = b.pads[index];
            if (pad.footprint < 0) continue;
            const auto& ref = b.footprints[pad.footprint].reference;
            const auto name = ref + "-" + pad.number;
            if (kicad_matches(to, ref, false) || kicad_matches(to, name, false)) starts.push_back(index);
            // KiCad counts both names, even when they name the same pad.
            if (kicad_matches(from, ref, false)) ends.push_back(index);
            if (kicad_matches(from, name, false)) ends.push_back(index);
        }
        // At most two matches can refer to the starting pad itself.
        if (ends.empty() || ends.size() > 3) continue;
        for (Id start : starts) {
            if (ends.size() - std::count(ends.begin(), ends.end(), start) != 1) continue;
            const Id end = *std::find_if(ends.begin(), ends.end(), [start](Id id) { return id != start; });
            for (Id id : length_path(g, end, start)) selected[id] = true;
        }
    }
    return selected;
}

}  // namespace hd
