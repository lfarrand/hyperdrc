// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// KiCad's track_not_centered_on_via (DRC_TEST_PROVIDER_CONNECTIVITY::Run at the tag 10.0.9).
//
// A finding is a track or arc with an end that is in a via it is connected to, but not at the via's
// centre. KiCad has no tolerance: 1 nm is a finding. There is no finding when any track connected
// to the via on the same layer has an end at the centre. KiCad's default severity is "ignore".

#include <utility>
#include <vector>

#include "hd/board.hpp"
#include "hd/drc.hpp"

namespace hd {

// `track_vias`: the connected (track, via) index pairs, sorted (Connectivity::track_vias).
// Each track gets one finding at most, as in KiCad. When a track is off the centre of more than one
// via, KiCad takes the one that comes first in memory. That changes from run to run. HyperDRC takes
// the first in the file.
void via_centre_checks(const Board& board, const std::vector<std::pair<int, int>>& track_vias, std::vector<Violation>& out);

}  // namespace hd
