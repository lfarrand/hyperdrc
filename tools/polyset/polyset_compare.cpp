// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
//
// Compare each union and simplification with KiCad. Write one JSON object to standard output.
//
//   polyset_compare cases.txt [--repeat N] [--orders N] [--list]
//
// --repeat N  make each union N times and use the lowest time (default 1)
// --orders N  make each union again with the regions in N other orders, and count the cases that
//             get other points
// --list      name each case that differs, on standard error
//
// Exit with 0 for the same rings, 1 for a difference and 2 for a comparison error.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

#include "compare.hpp"

namespace {

using namespace hd::polyset;

struct Against {
    std::size_t identical = 0, same_rings = 0, different = 0, other_count = 0;
    double max_area = 0, sum_area = 0;  // covered by one set only, nm^2
    double shift = 0;                   // the largest max_shift(), nm
    double kicad_area = 0;
    std::size_t kicad_points = 0;

    Match add(const PolySet& ours, const PolySet& kicad) {
        kicad_area += area(kicad);
        const std::size_t n = point_count(kicad);
        kicad_points += n;
        const Match m = match(ours, kicad);
        if (m == Match::Identical) ++identical;
        else if (m == Match::SameRings) ++same_rings;
        else {
            ++different;
            other_count += point_count(ours) != n;
            const double d = difference_area(ours, kicad);
            max_area = std::max(max_area, d);
            sum_area += d;
            shift = std::max(shift, max_shift(ours, kicad));
        }
        return m;
    }
    void print(std::ostream& o, const char* name) const {
        o << "  \"" << name << "\": {\"identical\": " << identical << ", \"same_rings\": " << same_rings
          << ", \"different\": " << different << ", \"different_point_count\": " << other_count
          << ", \"points\": " << kicad_points << ", \"area_mm2\": " << kicad_area * 1e-12
          << ", \"difference_area_um2\": " << sum_area * 1e-6 << ", \"max_difference_area_um2\": " << max_area * 1e-6
          << ", \"max_shift_nm\": ";
        if (std::isinf(shift)) o << "null}";  // one of the two unions is empty
        else o << shift << "}";
    }
};

int usage() {
    std::cerr << "usage: polyset_compare cases.txt [--repeat N] [--orders N] [--list]\n";
    return 2;
}

bool number(const char* s, int low, int& out) {
    char* end = nullptr;
    const long v = std::strtol(s, &end, 10);
    if (end == s || *end || v < low || v > 1000) return false;
    out = static_cast<int>(v);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::string path;
    int repeat = 1, orders = 0;
    bool list = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--repeat" && i + 1 < argc) {
            if (!number(argv[++i], 1, repeat)) return usage();
        } else if (a == "--orders" && i + 1 < argc) {
            if (!number(argv[++i], 0, orders)) return usage();
        } else if (a == "--list") {
            list = true;
        } else if (path.empty() && a.rfind("--", 0) != 0) {
            path = a;
        } else {
            return usage();
        }
    }
    if (path.empty()) return usage();
    try {
        std::ifstream in(path);
        if (!in) throw std::runtime_error("cannot read " + path);
        const std::vector<Case> cases = read_cases(in);
        if (cases.empty()) throw std::runtime_error("no cases in " + path);
        Against with_union, with_simplify;
        bool measured = false;
        std::size_t items = 0, input_points = 0, points = 0, calculated = 0, order_cases = 0, order_other_count = 0;
        double total_area = 0, wall_ms = 0, cpu_ms = 0, order_shift = 0;
        for (const Case& c : cases) {
            PolySet u;
            double wall = 0, cpu = 0;
            for (int r = 0; r < repeat; ++r) {
                const auto t0 = std::chrono::steady_clock::now();
                const std::clock_t c0 = std::clock();
                u = unite(c.input);
                const std::clock_t c1 = std::clock();
                const std::chrono::duration<double, std::milli> w = std::chrono::steady_clock::now() - t0;
                const double p = 1000.0 * static_cast<double>(c1 - c0) / CLOCKS_PER_SEC;
                wall = r ? std::min(wall, w.count()) : w.count();
                cpu = r ? std::min(cpu, p) : p;
            }
            wall_ms += wall;
            cpu_ms += cpu;
            items += c.items;
            const std::size_t n = point_count(c.input);
            const double result_area = area(u);
            // An individual shape can collapse. At least one case in this file
            // must measure a union against both KiCad results.
            if (!measured && c.items && n && result_area > 0 && area(c.kicad_union) > 0 && area(c.kicad_simplify) > 0)
                measured = true;
            input_points += n;
            points += point_count(u);
            total_area += result_area;
            calculated += calculated_points(c.input, u);
            if (with_union.add(u, c.kicad_union) == Match::Different && list)
                std::cerr << c.name << ": " << point_count(u) << " points, KiCad " << point_count(c.kicad_union) << "\n";
            if (with_simplify.add(simplify(c.input), c.kicad_simplify) == Match::Different && list)
                std::cerr << c.name << ": Simplify differs from KiCad\n";
            bool moved = false, recounted = false;
            const PolySet base = orders ? canonical(u) : PolySet{};
            for (int k = 1; k <= orders; ++k) {
                const PolySet v = unite(shuffled(c.input, static_cast<std::uint32_t>(k)));
                if (canonical(v) == base) continue;
                moved = true;
                recounted |= point_count(v) != point_count(u);
                order_shift = std::max(order_shift, max_shift(u, v));
            }
            order_cases += moved;
            order_other_count += recounted;
        }
        if (!measured) throw std::runtime_error("no measurable polygon union in " + path);
        std::ostream& o = std::cout;
        o << std::setprecision(12) << "{\n  \"cases\": " << cases.size() << ", \"items\": " << items
          << ",\n  \"input_points\": " << input_points << ", \"points\": " << points
          << ", \"calculated_points\": " << calculated << ",\n  \"area_mm2\": " << total_area * 1e-12
          << ",\n  \"wall_ms\": " << wall_ms << ", \"cpu_ms\": " << cpu_ms << ", \"repeat\": " << repeat << ",\n";
        with_union.print(o, "kicad_union");
        o << ",\n";
        with_simplify.print(o, "kicad_simplify");
        o << ",\n  \"orders\": " << orders << ", \"cases_changed_by_order\": " << order_cases
          << ", \"point_count_changed_by_order\": " << order_other_count
          << ", \"max_order_shift_nm\": ";
        if (std::isinf(order_shift)) o << "null";
        else o << order_shift;
        o << "\n}\n";
        return with_union.different || with_simplify.different ? 1 : 0;
    } catch (const std::exception& e) {
        std::cerr << "polyset_compare: " << e.what() << "\n";
        return 2;
    }
}
