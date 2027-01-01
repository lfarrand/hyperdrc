// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <cstddef>
#include <memory>
#include <vector>

#include "hd/polyset.hpp"

namespace hd::polyset {

struct VerifiedPlane;

// Per-board cache of verified un-fractured zone fill rings, indexed by a
// deterministic ring slot id. Each slot belongs to one copper layer, so
// parallel per-layer sliver passes write disjoint slots without locks, and
// connection_width reads the completed cache afterwards.
struct PlaneCache {
    struct Slot {
        bool tried = false;
        std::shared_ptr<const VerifiedPlane> plane;
    };
    std::vector<Slot> slots;

    explicit PlaneCache(std::size_t count = 0) : slots(count) {}
};

// The sliver check shares scan lines across components and reuses verified
// planes. Use simplify() if the order of contours also matters.
PolySet simplify_cached(PolySet input, PlaneCache* cache, const std::vector<std::size_t>& cache_ids);

// Connection width shares scan lines across all components of one net
// on one layer. A distant edge can change the rounding at a neck.
std::vector<Ring> fracture_cached(PolySet input, PlaneCache* cache, const std::vector<std::size_t>& cache_ids);

}  // namespace hd::polyset
