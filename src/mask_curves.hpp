// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <optional>

#include "hd/pad.hpp"
#include "hd/polyset.hpp"

namespace hd {

// One custom opening before the web check. A missing result means that
// the caller must keep the face incomplete. A closed opening is an empty set.
std::optional<PolySet> custom_mask_opening(const PadGeom& pad, Vec at, double angle, int clearance, int max_error);

}  // namespace hd
