// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/drc.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <tuple>

namespace hd {

const char* kind_name(ItemKind k) {
    switch (k) {
        case ItemKind::Track: return "track";
        case ItemKind::Via: return "via";
        case ItemKind::Edge: return "edge";
    }
    return "?";
}

namespace {

// Board values are whole nanometres: sizes closer than half of one are equal, and centre
// lines closer than that touch.
constexpr double kEps = 0.5;

enum class SKind : std::uint8_t { Copper, Hole, Edge };

struct Shape {
    SKind kind = SKind::Copper;
    ItemKind src = ItemKind::Track;
    int src_index = 0;  // index into the board vector of `src`
    int item = 0;       // identity of the source item within `src` (outline pieces share one)
    Vec a, b;
    bool curved = false;
    Arc arc;            // when curved
    double r = 0;
    std::uint64_t layers = 0;
    int net = 0;
    bool straight = false;  // a straight track (not an arc, via or outline)
    BBox box;
};

std::uint64_t span_mask(int from, int to) {
    std::uint64_t m = 0;
    for (int l = from; l <= to && l < 64; ++l) m |= std::uint64_t{1} << l;
    return m;
}

int lowest_layer(std::uint64_t m) { return m ? std::countr_zero(m) : -1; }

ItemRef ref_of(const Shape& s, const std::vector<int>& first_edge) {
    if (s.src == ItemKind::Edge) return {ItemKind::Edge, first_edge[static_cast<std::size_t>(s.item)]};
    return {s.src, s.src_index};
}

// Exact distance between two shapes' centre lines, closest points in (p, q) order.
Closest closest(const Shape& p, const Shape& q) {
    if (!p.curved && !q.curved) return closest_segments(p.a, p.b, q.a, q.b);
    if (p.curved && q.curved) return closest_arcs(p.arc, q.arc);
    if (q.curved) return closest_segment_arc(p.a, p.b, q.arc);
    Closest c = closest_segment_arc(q.a, q.b, p.arc);
    return {c.dist, c.pb, c.pa};
}

auto ref_key(const ItemRef& r) { return std::make_tuple(static_cast<int>(r.kind), r.index); }

class Grid {
public:
    Grid(const std::vector<Shape>& shapes) {
        BBox all = shapes.front().box;
        double extent = 0;
        for (const auto& s : shapes) {
            all.minx = std::min(all.minx, s.box.minx);
            all.miny = std::min(all.miny, s.box.miny);
            all.maxx = std::max(all.maxx, s.box.maxx);
            all.maxy = std::max(all.maxy, s.box.maxy);
            extent += std::max(s.box.maxx - s.box.minx, s.box.maxy - s.box.miny);
        }
        // A cell about the size of a typical shape keeps both the cell count and the shapes
        // per cell small. Cap the cell count so huge sparse boards don't blow memory.
        cell_ = std::max(extent / static_cast<double>(shapes.size()), 50000.0);
        double w = all.maxx - all.minx, h = all.maxy - all.miny;
        const double max_cells = std::max(4096.0, 4.0 * static_cast<double>(shapes.size()));
        // Grow the cell until the grid fits (doubling also handles very long, thin boards).
        while ((std::floor(w / cell_) + 1) * (std::floor(h / cell_) + 1) > max_cells) cell_ *= 2;
        ox_ = all.minx;
        oy_ = all.miny;
        nx_ = static_cast<std::size_t>(std::floor(w / cell_)) + 1;
        ny_ = static_cast<std::size_t>(std::floor(h / cell_)) + 1;

        start_.assign(nx_ * ny_ + 1, 0);
        for (const auto& s : shapes) for_cells(s.box, [&](std::size_t c) { ++start_[c + 1]; });
        for (std::size_t c = 0; c < nx_ * ny_; ++c) start_[c + 1] += start_[c];
        entries_.resize(start_.back());
        std::vector<std::size_t> fill(start_.begin(), start_.end() - 1);
        for (std::size_t i = 0; i < shapes.size(); ++i)
            for_cells(shapes[i].box, [&](std::size_t c) { entries_[fill[c]++] = static_cast<std::uint32_t>(i); });
    }

    std::size_t cells() const { return nx_ * ny_; }
    std::size_t cell_of(double x, double y) const { return iy(y) * nx_ + ix(x); }
    const std::uint32_t* begin(std::size_t c) const { return entries_.data() + start_[c]; }
    const std::uint32_t* end(std::size_t c) const { return entries_.data() + start_[c + 1]; }

private:
    double cell_ = 1, ox_ = 0, oy_ = 0;
    std::size_t nx_ = 1, ny_ = 1;
    std::vector<std::size_t> start_;
    std::vector<std::uint32_t> entries_;

    std::size_t ix(double x) const {
        double v = std::floor((x - ox_) / cell_);
        return static_cast<std::size_t>(std::clamp(v, 0.0, static_cast<double>(nx_ - 1)));
    }
    std::size_t iy(double y) const {
        double v = std::floor((y - oy_) / cell_);
        return static_cast<std::size_t>(std::clamp(v, 0.0, static_cast<double>(ny_ - 1)));
    }
    template <class F>
    void for_cells(const BBox& b, F&& f) const {
        std::size_t x0 = ix(b.minx), x1 = ix(b.maxx), y0 = iy(b.miny), y1 = iy(b.maxy);
        for (std::size_t y = y0; y <= y1; ++y)
            for (std::size_t x = x0; x <= x1; ++x) f(y * nx_ + x);
    }
};

struct Checker {
    const Board& board;
    const Rules& rules;
    std::vector<Shape> shapes;
    std::vector<double> net_clearance;
    std::vector<int> partner;                          // diff pair partner net id, or -1
    std::vector<std::optional<double>> pair_gap;       // diff pair clearance override
    std::vector<int> first_edge;

    Checker(const Board& b, const Rules& r) : board(b), rules(r) {
        net_clearance.resize(std::max<std::size_t>(b.nets.size(), 1));
        net_clearance[0] = std::max(r.clearance, r.min_clearance);
        for (std::size_t n = 1; n < b.nets.size(); ++n) net_clearance[n] = r.clearance_for(b.nets[n]);
        partner.assign(net_clearance.size(), -1);
        pair_gap.assign(net_clearance.size(), std::nullopt);
        std::map<std::string, int> ids;
        for (std::size_t n = 1; n < b.nets.size(); ++n) ids.emplace(b.nets[n], static_cast<int>(n));
        for (std::size_t n = 1; n < b.nets.size(); ++n) {
            std::string other;
            if (!diff_pair_partner(b.nets[n], other)) continue;
            auto it = ids.find(other);
            if (it == ids.end()) continue;
            partner[n] = it->second;
            pair_gap[n] = r.diff_pair_gap_for(b.nets[n]);
        }
        build_shapes();
    }

    void build_shapes() {
        const double margin = rules.max_distance() / 2 + kEps;
        const int nl = static_cast<int>(board.copper_layers.size());
        const std::uint64_t all_layers = span_mask(0, nl - 1);
        for (std::size_t i = 0; i < board.tracks.size(); ++i) {
            const Track& t = board.tracks[i];
            Shape s;
            s.kind = SKind::Copper;
            s.src = ItemKind::Track;
            s.src_index = static_cast<int>(i);
            s.item = static_cast<int>(i);
            s.a = t.a;
            s.b = t.b;
            s.curved = t.curved;
            s.arc = t.geom;
            s.r = t.width / 2;
            s.layers = span_mask(t.layer, t.layer);
            s.net = t.net;
            s.straight = !t.arc;
            shapes.push_back(s);
        }
        for (std::size_t i = 0; i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            Shape s;
            s.src = ItemKind::Via;
            s.src_index = static_cast<int>(i);
            s.item = static_cast<int>(i);
            s.a = s.b = v.at;
            s.layers = span_mask(v.layer_from, v.layer_to);
            s.net = v.net;
            s.kind = SKind::Copper;
            s.r = v.size / 2;
            shapes.push_back(s);
            s.kind = SKind::Hole;
            s.r = v.drill / 2;
            shapes.push_back(s);
        }
        for (std::size_t i = 0; i < board.edges.size(); ++i) {
            const EdgeSeg& e = board.edges[i];
            if (static_cast<std::size_t>(e.item) >= first_edge.size()) first_edge.resize(static_cast<std::size_t>(e.item) + 1, -1);
            if (first_edge[static_cast<std::size_t>(e.item)] < 0) first_edge[static_cast<std::size_t>(e.item)] = static_cast<int>(i);
            Shape s;
            s.kind = SKind::Edge;
            s.src = ItemKind::Edge;
            s.src_index = static_cast<int>(i);
            s.item = e.item;
            s.a = e.a;
            s.b = e.b;
            s.curved = e.curved;
            s.arc = e.geom;
            s.layers = all_layers;
            shapes.push_back(s);
        }
        for (auto& s : shapes) s.box = s.curved ? arc_box(s.arc, s.r + margin) : segment_box(s.a, s.b, s.r + margin);
    }

    double copper_clearance(int na, int nb) const {
        auto ua = static_cast<std::size_t>(na), ub = static_cast<std::size_t>(nb);
        // Within a diff pair, a class's smaller pair gap replaces the clearance.
        std::optional<double> g;
        if (partner[ua] == nb && pair_gap[ua]) g = pair_gap[ua];
        if (partner[ub] == na && pair_gap[ub]) g = std::max(g.value_or(0.0), *pair_gap[ub]);
        if (g) return *g;
        return std::max(net_clearance[ua], net_clearance[ub]);
    }

    // Narrow phase for one pair; appends at most one violation. Follows KiCad's DRC: distance
    // rules are relaxed by the DRC epsilon, items of the same net (no net included) never
    // conflict, and overlapping copper is a short (or, for two straight tracks whose centre
    // lines meet, a crossing) rather than a clearance violation.
    void test(const Shape& p, const Shape& q, std::vector<Violation>& out) const {
        const Shape* a = &p;
        const Shape* b = &q;
        if (a->kind > b->kind) std::swap(a, b);
        if (a->src == b->src && a->item == b->item) return;  // same source item
        std::uint64_t common = a->layers & b->layers;
        if (!common) return;
        auto limit = [&](double required) { return std::max(0.0, required - rules.epsilon); };
        const char* type = nullptr;
        double required = 0;
        Closest c;
        double gap = 0;
        auto measure = [&] {
            c = closest(*a, *b);
            gap = c.dist - a->r - b->r;
        };
        if (a->kind == SKind::Copper && b->kind == SKind::Copper) {
            if (a->net == b->net) return;
            required = copper_clearance(a->net, b->net);
            if (required <= 0) return;
            measure();
            if (gap >= limit(required)) return;
            if (a->straight && b->straight && c.dist < kEps) type = vt::kTracksCrossing;
            else if (gap <= 0) type = vt::kShorting;
            else type = vt::kClearance;
        } else if (a->kind == SKind::Copper && b->kind == SKind::Hole) {
            if (a->net == b->net) return;
            required = rules.hole_clearance;
            measure();
            if (gap >= limit(required)) return;
            type = vt::kHoleClearance;
        } else if (a->kind == SKind::Copper && b->kind == SKind::Edge) {
            required = rules.edge_clearance;
            measure();
            if (gap >= limit(required)) return;
            type = vt::kEdgeClearance;
            common = a->layers;
        } else if (a->kind == SKind::Hole && b->kind == SKind::Hole) {
            measure();
            if (c.dist < rules.epsilon) {
                type = vt::kHolesColocated;
            } else {
                required = rules.hole_to_hole;
                if (required <= 0 || std::max(0.0, gap) >= limit(required)) return;
                type = vt::kHoleToHole;
            }
        } else {
            return;  // hole-edge and edge-edge are not checked
        }
        Violation v;
        v.type = type;
        v.actual = std::max(0.0, gap);
        v.required = required;
        v.layer = std::popcount(common) == 1 ? lowest_layer(common) : -1;
        v.pos = (c.pa + c.pb) * 0.5;
        ItemRef ra = ref_of(*a, first_edge), rb = ref_of(*b, first_edge);
        if (ref_key(rb) < ref_key(ra)) std::swap(ra, rb);
        v.items = {ra, rb};
        out.push_back(std::move(v));
    }

    void single_item_checks(std::vector<Violation>& out) const {
        if (rules.min_track_width > 0) {
            for (std::size_t i = 0; i < board.tracks.size(); ++i) {
                const Track& t = board.tracks[i];
                if (t.width < rules.min_track_width - kEps)
                    out.push_back({vt::kTrackWidth, t.width, rules.min_track_width, t.layer, (t.a + t.b) * 0.5,
                                   {{ItemKind::Track, static_cast<int>(i)}}});
            }
        }
        for (std::size_t i = 0; i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            if (v.micro) continue;
            ItemRef r{ItemKind::Via, static_cast<int>(i)};
            if (rules.min_via_diameter > 0 && v.size < rules.min_via_diameter - kEps)
                out.push_back({vt::kViaDiameter, v.size, rules.min_via_diameter, -1, v.at, {r}});
            if (rules.min_drill > 0 && v.drill < rules.min_drill - kEps)
                out.push_back({vt::kDrill, v.drill, rules.min_drill, -1, v.at, {r}});
            double annular = (v.size - v.drill) / 2;
            if (rules.min_annular > 0 && annular < rules.min_annular - kEps)
                out.push_back({vt::kAnnular, annular, rules.min_annular, -1, v.at, {r}});
        }
    }
};

// Clearance, short and crossing are one finding per item pair: group them so only the worst
// survives (an outline is several pieces, which may land in different ones).
std::string type_group(const std::string& t) {
    if (t == vt::kShorting || t == vt::kTracksCrossing) return vt::kClearance;
    return t;
}

auto violation_key(const Violation& v) {
    ItemRef none{ItemKind::Track, -1};
    const ItemRef& a = v.items.empty() ? none : v.items[0];
    const ItemRef& b = v.items.size() < 2 ? none : v.items[1];
    return std::make_tuple(type_group(v.type), ref_key(a), ref_key(b));
}

}  // namespace

DrcResult run_drc(const Board& board, const Rules& rules, const DrcOptions& opt) {
    auto t0 = std::chrono::steady_clock::now();
    DrcResult res;
    Checker ck(board, rules);
    ck.single_item_checks(res.violations);
    res.shapes = ck.shapes.size();

    if (!ck.shapes.empty()) {
        Grid grid(ck.shapes);
        const std::size_t ncells = grid.cells();
        unsigned hw = std::max(1u, std::thread::hardware_concurrency());
        std::size_t want = opt.threads > 0 ? static_cast<std::size_t>(opt.threads) : hw;
        // About 8 chunks per thread for load balance, at most 256 cells each.
        const std::size_t kChunk = std::clamp<std::size_t>(ncells / (want * 8), 1, 256);
        const std::size_t nchunks = (ncells + kChunk - 1) / kChunk;
        int nthreads = static_cast<int>(std::clamp<std::size_t>(want, 1, nchunks));
        res.threads_used = nthreads;

        std::atomic<std::size_t> next{0};
        std::vector<std::vector<Violation>> found(static_cast<std::size_t>(nthreads));
        std::vector<std::size_t> tested(static_cast<std::size_t>(nthreads), 0);
        std::exception_ptr error;
        std::mutex error_mu;
        auto work = [&](int w) {
            try {
                auto& out = found[static_cast<std::size_t>(w)];
                std::size_t n = 0;
                for (;;) {
                    std::size_t chunk = next.fetch_add(1);
                    if (chunk >= nchunks) break;
                    std::size_t c1 = std::min(ncells, (chunk + 1) * kChunk);
                    for (std::size_t c = chunk * kChunk; c < c1; ++c) {
                        const std::uint32_t* b = grid.begin(c);
                        const std::uint32_t* e = grid.end(c);
                        for (const std::uint32_t* i = b; i != e; ++i) {
                            const Shape& si = ck.shapes[*i];
                            for (const std::uint32_t* j = i + 1; j != e; ++j) {
                                const Shape& sj = ck.shapes[*j];
                                if (!si.box.overlaps(sj.box)) continue;
                                // Each overlapping pair shares several cells; test it only in
                                // the cell holding the low corner of the overlap.
                                if (grid.cell_of(std::max(si.box.minx, sj.box.minx), std::max(si.box.miny, sj.box.miny)) != c)
                                    continue;
                                ++n;
                                ck.test(si, sj, out);
                            }
                        }
                    }
                }
                tested[static_cast<std::size_t>(w)] = n;
            } catch (...) {
                std::lock_guard<std::mutex> lock(error_mu);
                if (!error) error = std::current_exception();
            }
        };
        if (nthreads == 1) {
            work(0);
        } else {
            std::vector<std::thread> pool;
            pool.reserve(static_cast<std::size_t>(nthreads));
            for (int w = 0; w < nthreads; ++w) pool.emplace_back(work, w);
            for (auto& t : pool) t.join();
        }
        if (error) std::rethrow_exception(error);
        for (std::size_t w = 0; w < found.size(); ++w) {
            res.pairs_tested += tested[w];
            for (auto& v : found[w]) res.violations.push_back(std::move(v));
        }
    }

    // One violation per item pair and type (an outline is several pieces): keep the worst,
    // then sort so the output doesn't depend on the thread count.
    std::sort(res.violations.begin(), res.violations.end(), [](const Violation& x, const Violation& y) {
        auto kx = violation_key(x), ky = violation_key(y);
        if (kx != ky) return kx < ky;
        if (x.actual != y.actual) return x.actual < y.actual;
        return std::tie(x.pos.x, x.pos.y) < std::tie(y.pos.x, y.pos.y);
    });
    res.violations.erase(std::unique(res.violations.begin(), res.violations.end(),
                                     [](const Violation& x, const Violation& y) { return violation_key(x) == violation_key(y); }),
                         res.violations.end());
    std::stable_sort(res.violations.begin(), res.violations.end(),
                     [](const Violation& x, const Violation& y) { return x.type < y.type; });

    // Like KiCad, report a hole clearance only when the same two items have no copper
    // violation: one finding per pair (unless all track errors are wanted).
    std::set<std::pair<std::tuple<int, int>, std::tuple<int, int>>> copper_pairs;
    for (const auto& v : res.violations)
        if (v.items.size() == 2 && (v.type == std::string(vt::kClearance) || v.type == std::string(vt::kShorting) ||
                                    v.type == std::string(vt::kTracksCrossing)))
            copper_pairs.insert({ref_key(v.items[0]), ref_key(v.items[1])});
    if (!copper_pairs.empty() && !opt.all_track_errors)
        res.violations.erase(std::remove_if(res.violations.begin(), res.violations.end(),
                                            [&](const Violation& v) {
                                                return v.type == std::string(vt::kHoleClearance) &&
                                                       copper_pairs.count({ref_key(v.items[0]), ref_key(v.items[1])});
                                            }),
                             res.violations.end());

    // Severities: drop ignored types, label the rest.
    res.violations.erase(std::remove_if(res.violations.begin(), res.violations.end(),
                                        [&](const Violation& v) { return rules.severity(v.type) == "ignore"; }),
                         res.violations.end());
    for (auto& v : res.violations) v.severity = rules.severity(v.type);

    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

}  // namespace hd
