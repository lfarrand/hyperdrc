// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <array>
#include <optional>
#include <vector>

#include "hd/board.hpp"

namespace hd {

// Common part of two tracks on the positive and negative nets. The cross
// section from p to n must be clear of other copper before the gap counts.
struct Coupling {
    Vec p, n;
    std::array<Vec, 4> ends{};  // ends of the clipped straight tracks
    double gap = 0, length = 0;  // edge gap and length on the negative track, nm
};

// Whether the track touches an end of a clipped pair (PCB_TRACK::HitTest).
bool track_hits(const Track& t, Vec at);

// KiCad 10.0.9's commonParallelProjection and nearest points. The caller
// selects the nets and excludes tracks in tuning patterns. For straight
// tracks the caller checks the integer coordinate range (joint_in_reach).
std::optional<Coupling> coupled_tracks(const Track& positive, const Track& negative);

// Track indices exclude vias and tuning patterns. No result if a sum
// exceeds the range of KiCad's signed 32-bit counters.
std::optional<double> uncoupled_length(const Board& board, const std::vector<int>& positive,
                                       const std::vector<int>& negative, double coupled);

}  // namespace hd
