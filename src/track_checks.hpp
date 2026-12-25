// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: what KiCad 10.0.9 measures for the track_angle and track_segment_length constraints
// (pcbnew/drc/drc_test_provider_track_angle.cpp and drc_test_provider_track_segment_length.cpp).
//
// The angle is between two straight tracks that connect, at the point where their centre lines
// meet: 180 degrees for a track that runs straight on, and near 0 for one that folds back. A
// joint in a pad is not tested. KiCad finds the pad with BOARD::GetPad, which looks at the
// polygon it draws for the pad, not at the exact shape; those polygons are ported here.

#include <optional>
#include <vector>

#include "hd/board.hpp"
#include "kicad_int.hpp"

namespace hd {

// Where two tracks meet, and the angle between them in degrees. KiCad takes the arc cosine of a
// product of two rounded unit vectors, which can be a little more than 1 for parallel tracks:
// the angle is then not a number, and KiCad reports nothing for it.
struct TrackJoint {
    kicad_int::P at;
    double angle = 0;
};

// The joint KiCad finds from track a to track b, both straight; nothing when their centre lines do
// not meet. From b to a the point can differ by 1 nm, and with it the angle.
std::optional<TrackJoint> track_joint(const Track& a, const Track& b);

// Within +-1 m of the origin, where the integer arithmetic of the joint cannot overflow.
bool joint_in_reach(const Track& t);

// PCB_TRACK::GetLength and PCB_ARC::GetLength, in whole nm (the fraction is dropped).
double track_length(const Track& t);

// Unsure: the point is so near the edge of a custom pad that KiCad's polygon operations decide.
enum class PadHit { No, Yes, Unsure };

// The polygon KiCad draws for a pad's copper that is not a custom shape
// (PAD::TransformShapeToPolygon, error inside), for a board with this max error in nm. Empty when
// the shape is custom, or is one that KiCad cannot make in its pad editor.
std::vector<kicad_int::P> pad_polygon(const PadCopper& c, Vec at, double angle, double max_error);

// SHAPE_LINE_CHAIN_BASE::PointInside with zero accuracy.
bool inside_pad_polygon(const std::vector<kicad_int::P>& poly, kicad_int::P p);

// PAD::HitTest: the point is in the pad's polygon on any layer, or in its hole. A pad with no hole
// has a hole of size 0 in KiCad, so its position is always a hit.
PadHit pad_hit(const Pad& pad, kicad_int::P p, double max_error);

// BOARD::GetPad for one copper layer: is there a pad on that layer that the point hits?
class PadFinder {
public:
    PadFinder(const Board& board, double max_error);
    PadHit at(kicad_int::P p, int layer) const;

private:
    struct Entry {
        BBox box;
        double max_before = 0;  // the largest maxx of this entry and the ones before it
        int pad = 0;
    };
    const Board& board_;
    double max_error_;
    std::vector<Entry> entries_;  // sorted by box.minx
};

}  // namespace hd
