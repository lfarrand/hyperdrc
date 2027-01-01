// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: KiCad's checks of a pad's own definition (PAD::CheckPad, which gives the types
// padstack, padstack_invalid and through_hole_pad_without_hole) and of the copper drawn in a
// net-tie footprint (FOOTPRINT::CheckNetTies, which gives shorting_items).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "kicad_poly.hpp"

namespace hd {

struct PadFault {
    const char* type;      // vt::kPadstack, vt::kPadstackInvalid or vt::kPadWithoutHole
    const char* message;   // KiCad's text in the brackets, or ""
};

struct PadFaults {
    std::vector<PadFault> found;   // in KiCad's order; one message can come once for each layer
    // False: a shape was too large or too complex to check, or KiCad's answer comes from how
    // Clipper rounds a rest of less than 1 nm.
    bool complete = true;
};

// PAD::GetEffectiveHoleShape rounds both half sizes before rotating the slot.
HoleShape effective_pad_hole(const Pad& pad);

// `max_error`: how far KiCad's polygons may be from a round shape (Rules::max_error), nm.
PadFaults check_pad(const Pad& pad, double max_error);

// The annulus uses the inside outline. For thermal spokes KiCad draws
// outside the copper and expands the result by half the thermal gap.
std::optional<kicad_poly::Rings> custom_pad_rings(const Pad& pad, const PadGeom& g, double max_error,
                                                 std::optional<std::int32_t> half_gap = std::nullopt);

// KiCad's annular width around the hole of a pad with the shape `g` (kicad_poly::annulus): 0 when
// the pad's position isn't in the copper. Nothing when the shape can't be drawn as KiCad does.
std::optional<double> pad_annulus(const Pad& pad, const PadGeom& g, double max_error);

// Two pads of a net-tie footprint that one piece of its drawn copper joins without a net-tie
// group that allows it.
struct TieShort {
    std::optional<ItemRef> copper;  // the graphic or zone at `pos`, when KiCad finds one
    int first_pad = 0, pad = 0;     // indices into Board::pads
    int layer = 0;                  // copper layer index
    Vec pos;
};

struct TieShorts {
    std::vector<TieShort> found;
    bool complete = true;
};

// `pad_copper`: per pad of the board, the copper layers where it has copper
// (Connectivity::pad); on another layer a plated pad counts as its hole.
TieShorts check_net_tie(const Board& board, const Footprint& f, const std::vector<std::uint64_t>& pad_copper, double max_error);

}  // namespace hd
