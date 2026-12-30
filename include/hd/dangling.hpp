// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Dangling tracks and vias, as KiCad finds them (CONNECTIVITY_DATA::TestTrackEndpointDangling).
//
// A track or arc dangles when nothing it is connected to lies within half its width of one of
// its ends. An item that lies at both ends counts for one end only, so a short track beside a
// single other track or graphic still dangles. A pad, via or zone can connect both ends.
//
// A via dangles when it is connected to nothing (and has a net), or when everything it is
// connected to starts on the same copper layer. A plated pad and a through via start on the
// front layer, whichever layer the via meets them on.

#include <vector>

#include "hd/board.hpp"
#include "hd/connectivity.hpp"

namespace hd {

struct Dangling {
    bool via = false;
    int index = 0;  // into Board::vias or Board::tracks
    Vec pos;        // the end that is not connected (the start when neither is), or the via
};

// Every dangling track, then every dangling via, in board order. `c` is the board's own
// connectivity.
std::vector<Dangling> find_dangling(const Board& b, const Connectivity& c, double max_error = kDefaultMaxError);

}  // namespace hd
