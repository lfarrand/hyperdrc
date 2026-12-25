// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: resolved constraints of one worker thread, by (constraint, layer, item, item).
//
// A flat table finds an answer with two array reads. A table over every combination would be
// too large on a board with thousands of kinds of item, and most of it would never be used, so
// it is made row by row: one row, all second items, for each (constraint, layer, first item)
// that is asked for. When the rows reach `max_cells`, or the row index alone would be larger
// than that, the rest goes to a hash map. So does a question the table has no place for: a
// copper layer that the board does not use can have an index after the enabled ones. The key of
// the map is the question itself, not a place in the table, so two questions never share an
// answer. The answers are the same in every case.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <unordered_map>
#include <vector>

#include "hd/constraints.hpp"
#include "hd/dru.hpp"

namespace hd {

class ResolveCache {
public:
    // For each thread: at most 8 MB of rows, and as much again for the row index.
    static constexpr std::size_t kMaxCells = std::size_t{1} << 21;

    // `items`: how many kinds of item there are; `layers`: enabled copper layers.
    ResolveCache(std::size_t items, int layers, std::size_t max_cells = kMaxCells)
        : items_(items), layers_(static_cast<std::size_t>(layers) + 1), max_cells_(max_cells) {}

    // The answer for constraint c between items ka and kb (-1: ka alone) on `layer` (-1: none in
    // particular), made by `make` the first time. The reference stays good.
    template <class F>
    const Resolved& get(Constraint c, int ka, int kb, int layer, F&& make) {
        // -1 becomes 0; anything less wraps to a very large number, which is out of range too.
        const std::size_t plane = static_cast<std::size_t>(layer) + 1, first = static_cast<std::size_t>(ka), col = static_cast<std::size_t>(kb) + 1;
        if (rows_.empty() && index_size() <= max_cells_) rows_.assign(index_size(), 0);
        if (!rows_.empty() && plane < layers_ && first < items_ && col <= items_) {
            std::uint32_t& r = rows_[(static_cast<std::size_t>(c) * layers_ + plane) * items_ + first];
            if (!r && cells_.size() + items_ + 1 <= max_cells_) {
                cells_.resize(cells_.size() + items_ + 1, 0);
                r = static_cast<std::uint32_t>(cells_.size() / (items_ + 1));  // the row's number, from 1
            }
            if (r) {
                std::uint32_t& cell = cells_[(r - 1) * (items_ + 1) + col];
                if (!cell) cell = add(make());
                return values_[cell - 1];
            }
        }
        const Question key{c, ka, kb, layer};
        auto it = map_.find(key);
        if (it == map_.end()) it = map_.emplace(key, add(make())).first;
        return values_[it->second - 1];
    }

    std::size_t size() const { return values_.size(); }
    std::size_t in_map() const { return map_.size(); }

private:
    struct Question {
        Constraint c;
        int ka, kb, layer;
        bool operator==(const Question&) const = default;
    };
    struct Hash {
        std::size_t operator()(const Question& q) const {
            std::uint64_t h = 0;
            for (int v : {static_cast<int>(q.c), q.layer, q.ka, q.kb}) {
                h = (h ^ static_cast<std::uint32_t>(v)) * 0x9E3779B97F4A7C15u;
                h ^= h >> 32;
            }
            return static_cast<std::size_t>(h);
        }
    };

    std::size_t items_, layers_, max_cells_;  // layers_: with one more, for no particular layer
    std::vector<std::uint32_t> rows_;   // 1 + the row's place in cells_; 0: no row yet
    std::vector<std::uint32_t> cells_;  // 1 + the answer's place in values_; 0: not asked yet
    std::deque<Resolved> values_;       // never moved, so references stay good
    std::unordered_map<Question, std::uint32_t, Hash> map_;

    std::size_t index_size() const { return (static_cast<std::size_t>(Constraint::Other) + 1) * layers_ * items_; }
    std::uint32_t add(Resolved&& r) {
        values_.push_back(std::move(r));
        return static_cast<std::uint32_t>(values_.size());
    }
};

}  // namespace hd
