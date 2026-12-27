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

// Same semantics as simplify(input), reusing or populating PlaneCache entries
// for input[i] whenever cache_ids[i] != SIZE_MAX.
PolySet simplify_cached(PolySet input, PlaneCache* cache, const std::vector<std::size_t>& cache_ids);

// Same semantics as fracture(input), reusing PlaneCache entries where available.
std::vector<Ring> fracture_cached(PolySet input, PlaneCache* cache, const std::vector<std::size_t>& cache_ids);

}  // namespace hd::polyset
