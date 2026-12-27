// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Backdrills and post-machining (counterbores and countersinks) of vias and pads: the copper
// layers each bore reaches and how wide it is there, as KiCad 10.0.9 works it out
// (PADSTACK::MachiningKnockout in pcbnew/padstack.cpp, BOARD_STACKUP::GetLayerDistance).
//
// Every length is a whole number of nanometres, and divisions truncate, as in KiCad.

#include <cstdint>
#include <string>
#include <vector>

namespace hd {

// The bores of one via or pad, worked out for this board.
struct Bores {
    std::uint64_t layers = 0;       // copper layers a bore reaches: bit i is Board::copper_layers[i]
    std::int64_t size = 0;          // the diameter KiCad's DRC uses on all of them; 0: it uses the drill
    std::vector<std::int64_t> cut;  // per copper layer, the diameter cut there (empty: no bore)

    bool on(int layer) const { return layer >= 0 && layer < 64 && ((layers >> layer) & 1u); }
};

// (backdrill ...) or (tertiary_drill ...): a second drill from layer `start` to `end`.
struct SecondDrill {
    std::int64_t size = 0;
    bool given = false;       // both layers are given, on this board or not
    int start = -1, end = -1; // copper layer indices; -1: not a layer of this board
};

// (front_post_machining ...) or (back_post_machining ...).
struct SurfaceBore {
    enum class Mode { None, Counterbore, Countersink };
    Mode mode = Mode::None;
    std::int64_t size = 0;    // diameter at the surface
    std::int64_t depth = 0;   // 0: not given
    std::int64_t angle = 0;   // tenths of a degree
};

// The bore fields of a via or pad as the file gives them.
struct Machining {
    SecondDrill secondary, tertiary;
    SurfaceBore front, back;
};

// The copper and dielectric items of the board's stackup, in file order.
struct Stackup {
    struct Item {
        int copper = -1;                    // copper layer index, or -1: a dielectric
        std::vector<std::int64_t> sublayers;  // the thickness of each
    };
    std::vector<Item> items;

    // The stackup of a file that gives none: equal dielectrics between 35 um copper layers,
    // with 10 um for each solder mask.
    static Stackup standard(int copper_layers, int masks, std::int64_t board_thickness);

    // The depth from one copper layer to another: half of an inner copper layer at each end,
    // and the whole of everything between (an outer layer counts whole).
    std::int64_t distance(int first, int second, int copper_layers) const;
};

Bores bores_of(const Machining& m, const Stackup& stackup, int copper_layers);

// The radius KiCad gives a round pad when it asks if a bore removes all of it: that of the
// polygon round the circle (TransformCircleToPolygon, ERROR_OUTSIDE), so a bore of exactly the
// pad's size leaves the pad.
std::int64_t round_pad_reach(std::int64_t radius, std::int64_t max_error);

}  // namespace hd
