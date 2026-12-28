// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <deque>
#include <limits>
#include <utility>
#include <vector>

#include "hd/geometry.hpp"

namespace hd {

// The edge provider in KiCad 10.0.9 stops at the first hit for a silk item.
// The grid finds the candidates. Recover their visit order from the quadratic
// split and tie rules in thirdparty/rtree/geometry/rtree.h. Search visits the
// children in order, so a traversal of the whole tree gives the same ranks
// for every query. No intersection test or pointer order enters these ranks.
class EdgeOrder {
    struct Entry {
        BBox box;
        std::size_t index;  // part in a leaf, child node otherwise
    };
    struct Node {
        bool leaf;
        std::vector<Entry> entries;
    };
    std::deque<Node> nodes_{{true, {}}};
    std::size_t root_ = 0;

    static BBox combine(const BBox& a, const BBox& b) {
        return {std::min(a.minx, b.minx), std::min(a.miny, b.miny), std::max(a.maxx, b.maxx), std::max(a.maxy, b.maxy)};
    }

    static double area(const BBox& a) {
        const double x = (a.maxx - a.minx) * 0.5;
        const double y = (a.maxy - a.miny) * 0.5;
        return (x * x + y * y) * 3.141593f;  // KiCad's float constant matters at ties.
    }

    static double growth(const BBox& box, const BBox& extra) {
        return area(combine(box, extra)) - area(box);
    }

    // Nine entries split into groups of four and five. Start with the last
    // pair that wastes the most area. Choose the most decisive entry next.
    Entry split(Node& node, BBox& cover) {
        auto entries = std::move(node.entries);
        node.entries.clear();
        std::array<int, 9> side;
        side.fill(-1);
        std::size_t a = 0, b = 1;
        double worst = -std::numeric_limits<double>::infinity();
        for (std::size_t i = 0; i < 8; ++i) {
            for (std::size_t j = i + 1; j < 9; ++j) {
                const double waste = growth(entries[i].box, entries[j].box) - area(entries[j].box);
                if (waste >= worst) {
                    worst = waste;
                    a = i;
                    b = j;
                }
            }
        }
        side[a] = 0;
        side[b] = 1;
        BBox bounds[] = {entries[a].box, entries[b].box};
        int count[] = {1, 1};
        for (int left = 7; left > 0; --left) {
            double largest = -1;
            std::size_t chosen = 0;
            int group = 0;
            for (std::size_t i = 0; i < 9; ++i) {
                if (side[i] >= 0) continue;
                const auto& box = entries[i].box;
                const double diff = growth(bounds[1], box) - growth(bounds[0], box);
                const int prefer = diff < 0 ? 1 : 0;
                if (std::abs(diff) > largest || (std::abs(diff) == largest && count[prefer] < count[group])) {
                    largest = std::abs(diff);
                    chosen = i;
                    group = prefer;
                }
            }
            if (count[group] == 5) group = 1 - group;
            side[chosen] = group;
            ++count[group];
            bounds[group] = combine(bounds[group], entries[chosen].box);
        }
        nodes_.push_back({node.leaf, {}});
        for (std::size_t i = 0; i < 9; ++i)
            (side[i] ? nodes_.back() : node).entries.push_back(entries[i]);
        cover = bounds[0];
        return {bounds[1], nodes_.size() - 1};
    }

    bool insert(Node& node, Entry entry, BBox& cover, Entry& sibling) {
        // After a child splits, the inserted entry can be in either half.
        // Grow the parent with the original box before choosing a child.
        cover = node.entries.empty() ? entry.box : combine(cover, entry.box);
        if (!node.leaf) {
            auto cost = [&](const Entry& e) { return std::pair{growth(e.box, entry.box), area(e.box)}; };
            auto best = std::min_element(node.entries.begin(), node.entries.end(),
                                         [&](const Entry& a, const Entry& b) { return cost(a) < cost(b); });
            Entry child{};
            if (!insert(nodes_[best->index], entry, best->box, child)) return false;
            entry = child;
        }
        node.entries.push_back(entry);
        if (node.entries.size() <= 8) return false;
        sibling = split(node, cover);
        return true;
    }

    void visit(const Node& node, std::vector<std::size_t>& ranks, std::size_t& next) const {
        for (const Entry& e : node.entries) {
            if (node.leaf) ranks[e.index] = std::min(ranks[e.index], next++);
            else visit(nodes_[e.index], ranks, next);
        }
    }

public:
    void add(BBox box, std::size_t index) {
        BBox cover{};
        Entry sibling{};
        if (insert(nodes_[root_], {box, index}, cover, sibling)) {
            nodes_.push_back({false, {{cover, root_}, sibling}});
            root_ = nodes_.size() - 1;
        }
    }

    void rank(std::vector<std::size_t>& ranks) const {
        std::size_t next = 0;
        visit(nodes_[root_], ranks, next);
    }
};

}  // namespace hd
