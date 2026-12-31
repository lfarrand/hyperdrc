// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include "hd/creepage.hpp"

namespace hd::creep {
// Test reference for the physical model. Keep all boundary vertices, circular
// arcs and visible tangents, including those that cannot shorten a path.
Result shortest_unpruned(const Surface& surface, double limit);
}  // namespace hd::creep
