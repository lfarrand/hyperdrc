// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: KiCad's board outline test (invalid_outline), ported step for step from 10.0.9:
// DRC_TEST_PROVIDER_MISC::testOutline (pcbnew/drc/drc_test_provider_misc.cpp) and the outline
// build it calls (pcbnew/convert_shape_list_to_polygon.cpp). The items and the position of a
// finding come from the order KiCad joins the graphics in, so the build is reproduced, not
// only its answer.

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "hd/board.hpp"
#include "kicad_shapes.hpp"

namespace hd {

struct OutlineFault {
    std::string what;             // KiCad's text: "(not a closed shape)", ...
    Vec pos;
    int a = -1, b = -1;           // indices into Board::outline; b is -1 for one item
    double gap = -1;              // nm between the two items where KiCad gives it, else -1
};

struct OutlineResult {
    std::vector<OutlineFault> faults;
    // When requested for silk clipping, the board outlines followed by their holes.
    std::vector<std::vector<Vec>> rings;
    std::size_t outer_count = 0;
    // Present when footprint holes were subtracted for the silk check.
    std::optional<PolySet> clipped;
    bool build_failed = false;    // A failed polygon build can still leave contours with holes.
    bool no_outline = false;      // nothing on Edge.Cuts: the finding is about the board
    std::vector<std::string> not_checked;  // parts of the test not evaluated, and why
};

// max_error: the project's largest arc to chord error, nm (Rules::max_error).
OutlineResult check_outline(const Board& board, int max_error, bool collect_rings = false);

// nanoflann's k nearest points, as KiCad's outline build calls it (exposed for tests): equal
// distances come in the order the search meets them, which picks the items of a finding.
class NearestEnds {
public:
    explicit NearestEnds(std::vector<kicad_int::P> points);
    std::vector<std::size_t> nearest(kicad_int::P p, std::size_t k) const;  // indices, nearest first

private:
    struct Node {
        std::size_t from = 0, to = 0;       // a leaf: its range of order_
        int child[2] = {-1, -1};
        int axis = 0;
        double low = 0, high = 0;           // the split's sides
    };
    struct Range {
        double low[2] = {0, 0}, high[2] = {0, 0};
    };
    struct Search;
    std::vector<kicad_int::P> points_;
    std::vector<std::size_t> order_;
    std::vector<Node> nodes_;
    Range root_;
    double at(std::size_t i, int axis) const;
    int divide(std::size_t from, std::size_t to, Range& box);
    std::size_t split(std::size_t from, std::size_t count, const Range& box, int& axis, double& value);
    void search(Search& s, int node, double min_dist) const;
};

}  // namespace hd
