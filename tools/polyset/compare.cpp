// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "compare.hpp"

#include <algorithm>
#include <charconv>
#include <istream>
#include <random>
#include <stdexcept>

#include "polyset_oracle.hpp"

namespace hd::polyset {
namespace {

// A count in the file is not a reason to reserve memory: a wrong file must fail, not allocate.
template <class T>
T read(std::istream& in, const char* what) {
    T v{};
    if (!(in >> v)) throw std::runtime_error(std::string("cases: expected ") + what);
    return v;
}

// Stream extraction into an unsigned integer accepts a leading minus sign.
std::uint32_t count(std::istream& in, const char* what) {
    const auto token = read<std::string>(in, what);
    std::uint32_t n{};
    const char* end = token.data() + token.size();
    const auto result = std::from_chars(token.data(), end, n);
    if (result.ec != std::errc{} || result.ptr != end) throw std::runtime_error(std::string("cases: invalid ") + what);
    return n;
}

void expect(std::istream& in, const std::string& word) {
    if (read<std::string>(in, word.c_str()) != word) throw std::runtime_error("cases: expected " + word);
}

PolySet read_set(std::istream& in, const std::string& tag) {
    expect(in, "set");
    expect(in, tag);
    PolySet s;
    for (std::uint32_t n = count(in, "region count"); n > 0; --n) {
        expect(in, "region");
        Region g;
        const auto rings = count(in, "ring count");
        if (rings == 0) throw std::runtime_error("cases: a region with no outline");
        for (std::uint32_t k = 0; k < rings; ++k) {
            Ring r;
            for (std::uint32_t p = count(in, "point count"); p > 0; --p) {
                const auto x = read<std::int32_t>(in, "x");
                r.push_back({x, read<std::int32_t>(in, "y")});
            }
            if (k == 0) g.outline = std::move(r);
            else g.holes.push_back(std::move(r));
        }
        s.push_back(std::move(g));
    }
    return s;
}

void rotate_to_lowest(Ring& r) {
    // A ring can touch itself, so its lowest point can be there twice: take the lowest sequence.
    if (r.empty()) return;
    const Point low = *std::min_element(r.begin(), r.end());
    Ring best;
    for (std::size_t i = 0; i < r.size(); ++i) {
        if (!(r[i] == low)) continue;
        Ring c(r.begin() + static_cast<std::ptrdiff_t>(i), r.end());
        c.insert(c.end(), r.begin(), r.begin() + static_cast<std::ptrdiff_t>(i));
        if (best.empty() || c < best) best = std::move(c);
    }
    r = std::move(best);
}

std::vector<Point> all_points(const PolySet& s) {
    std::vector<Point> out;
    for (const Region& g : s) {
        out.insert(out.end(), g.outline.begin(), g.outline.end());
        for (const Ring& h : g.holes) out.insert(out.end(), h.begin(), h.end());
    }
    return out;
}

std::vector<Point> points_not_in(const PolySet& a, const PolySet& b) {
    std::vector<Point> known = all_points(b), out = all_points(a);
    std::sort(known.begin(), known.end());
    std::erase_if(out, [&](const Point& p) { return std::binary_search(known.begin(), known.end(), p); });
    return out;
}

}  // namespace

std::vector<Case> read_cases(std::istream& in) {
    expect(in, "polyset-cases");
    if (read<int>(in, "a version") != 1) throw std::runtime_error("cases: unknown version");
    std::vector<Case> out;
    for (;;) {
        const auto word = read<std::string>(in, "case or end");
        if (word == "end") return out;
        if (word != "case") throw std::runtime_error("cases: expected case or end");
        Case c;
        c.name = read<std::string>(in, "a name");
        c.items = count(in, "item count");
        c.input = read_set(in, "input");
        c.kicad_union = read_set(in, "union");
        c.kicad_simplify = read_set(in, "simplify");
        out.push_back(std::move(c));
    }
}

PolySet canonical(PolySet s) {
    for (Region& g : s) {
        rotate_to_lowest(g.outline);
        for (Ring& h : g.holes) rotate_to_lowest(h);
        std::sort(g.holes.begin(), g.holes.end());
    }
    std::sort(s.begin(), s.end(), [](const Region& a, const Region& b) {
        return a.outline != b.outline ? a.outline < b.outline : a.holes < b.holes;
    });
    return s;
}

Match match(const PolySet& a, const PolySet& b) {
    if (a == b) return Match::Identical;
    return canonical(a) == canonical(b) ? Match::SameRings : Match::Different;
}

double difference_area(const PolySet& a, const PolySet& b) {
    return area(combine(Op::Difference, a, b)) + area(combine(Op::Difference, b, a));
}

double max_shift(const PolySet& a, const PolySet& b) {
    double most = 0;
    const auto one_way = [&](const PolySet& from, const PolySet& to) {
        for (const Point& p : points_not_in(from, to)) most = std::max(most, oracle::edge_distance(to, p.x, p.y));
    };
    one_way(a, b);
    one_way(b, a);
    return most;
}

std::size_t calculated_points(const PolySet& input, const PolySet& result) { return points_not_in(result, input).size(); }

PolySet shuffled(PolySet s, std::uint32_t seed) {
    // Not std::shuffle: its result is different from one standard library to the next.
    std::mt19937 rng(seed);
    for (std::size_t i = s.size(); i > 1; --i) std::swap(s[i - 1], s[rng() % i]);
    return s;
}

}  // namespace hd::polyset
