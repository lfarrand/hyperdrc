// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <array>
#include <memory>
#include <sstream>
#include "hd/dru.hpp"
#include "hd/report.hpp"
#include "incremental.hpp"

namespace hd::test {

inline std::string canonical(const Board& b, const Rules& rules, DrcResult r) {
    r.seconds = 0;
    r.threads_used = 1;
    std::ostringstream text;
    write_json(text, b, rules, r, "edit");
    return text.str();
}

// Each byte replaces, moves, changes the net of or deletes one item.
// Give every item a stable UUID and keep the number of items bounded.
struct EditSequence {
    BoardSession session;
    Rules rules;
    DrcOptions options;
    std::array<std::string, 10> items;

    EditSequence() {
        rules.min_track_width = 250000;
        rules.min_via_diameter = 700000;
        options.threads = 1;
    }

    std::string change(unsigned byte) {
        const auto i = byte % items.size();
        std::ostringstream s;
        const auto x = (byte / 10) % 5;
        const auto net = 1 + (byte / 50) % 2;
        if (byte < 220) {
            if (i < 4)
                s << "(segment (start " << x << " 0) (end " << x + 1 << " 1) (width 0.2) (layer F.Cu)";
            else if (i < 6)
                s << "(via (at " << x << " 0) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (remove_unused_layers yes)";
            else if (i < 8)
                s << "(footprint \"Lib:P\" (layer \"F.Cu\") (at " << x << " 0) (uuid \"f" << i
                  << "\") (pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net " << net
                  << ") (uuid \"p" << i << "\")))";
            else if (i == 8)
                s << "(arc (start " << x << " 0) (mid " << x + 1 << " 1) (end " << x + 2 << " 0) (width 0.3) (layer F.Cu)";
            else
                s << "(zone (net " << net << ") (layer F.Cu) (uuid z) (polygon (pts (xy -1 -1) (xy 6 -1) (xy 6 2) (xy -1 2)))"
                  << (byte >= 160 ? "" : " (filled_polygon (layer F.Cu) (pts (xy -1 -1) (xy 2 -1) (xy 2 2) (xy -1 2)))") << ")";
            if (i < 6 || i == 8) s << " (net " << net << ") (uuid \"t" << i << "\"))";
        }
        items[i] = s.str();
        std::string board = "(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal)) (net 1 A) (net 2 B)\n";
        for (const auto& item : items) if (!item.empty()) board += item + "\n";
        return board + ")";
    }

    bool compare(const std::string& text, Edits edits) {
        auto result = session.check(rules, options, std::move(edits));
        const auto full = read_board(text);
        auto one = options;
        one.threads = 1;
        return canonical(session.board, rules, std::move(result)) == canonical(full, rules, run_drc(full, rules, one));
    }
};

// Richer edit sequence with outline, 4-layer stackup, keepout, filled copper zone and
// custom rules (track_angle, track_segment_length, creepage) so fuzzing exercises
// PairDistance, Net, and FullBoard reaches across local edits.
struct ReachFuzzSequence {
    BoardSession session;
    Rules rules;
    DrcOptions options;
    std::array<std::string, 8> items;

    ReachFuzzSequence() {
        rules.min_track_width = 250000;
        rules.min_via_diameter = 600000;
        rules.min_drill = 300000;
        rules.min_microvia_drill = 150000;
        rules.min_annular = 150000;
        rules.hole_clearance = 250000;
        rules.hole_to_hole = 250000;
        rules.edge_clearance = 500000;
        rules.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1)\n"
            "(rule ang (condition \"A.NetName == 'A'\") (constraint track_angle (min 90)))\n"
            "(rule seg (condition \"A.NetName == 'B'\") (constraint track_segment_length (max 2mm)))\n"
            "(rule crp (condition \"A.NetName == 'A' && B.NetName == 'B'\") (constraint creepage (min 1.5mm)))\n",
            {{"F.Cu"}, {"In1.Cu"}, {"In2.Cu"}, {"B.Cu"}}));
        options.threads = 1;
    }

    std::string change(unsigned byte) {
        const auto i = byte % items.size();
        std::ostringstream s;
        const auto x = 1 + (byte / 8) % 6;
        const auto y = 1 + (byte / 48) % 3;
        const auto net = 1 + (byte / 144) % 2;
        if (byte < 224) {
            if (i < 3) {
                const double w = (byte & 4) ? 0.15 : 0.3;
                const int dx = (byte & 2) ? 3 : 1;
                const int dy = (byte & 1) ? 1 : 0;
                s << "(segment (start " << x << " " << y << ") (end " << (x + dx) << " " << (y + dy) << ") (width " << w
                  << ") (layer F.Cu) (net " << net << ") (uuid \"rt" << i << "\"))";
            } else if (i < 5) {
                const bool micro = (byte & 4) != 0;
                if (micro)
                    s << "(via micro (at " << x << " " << y << ") (size 0.5) (drill 0.1) (layers F.Cu In1.Cu) (net "
                      << net << ") (uuid \"rv" << i << "\"))";
                else
                    s << "(via (at " << x << " " << y << ") (size 0.55) (drill 0.25) (layers F.Cu B.Cu) (net "
                      << net << ") (uuid \"rv" << i << "\"))";
            } else if (i == 5) {
                s << "(arc (start " << x << " " << y << ") (mid " << (x + 1) << " " << (y + 1) << ") (end " << (x + 2)
                  << " " << y << ") (width 0.3) (layer F.Cu) (net " << net << ") (uuid \"ra5\"))";
            } else {
                const int zc = (byte & 2) ? 1 : 2;
                s << "(footprint \"Lib:P\" (layer \"F.Cu\") (at " << x << " " << y << ") (uuid \"rf" << i
                  << "\") (pad \"1\" smd rect (at 0 0) (size 0.6 0.6) (layers \"F.Cu\") (zone_connect " << zc
                  << ") (net " << net << ") (uuid \"rp" << i << "\")))";
            }
        }
        items[i] = s.str();
        std::string board =
            "(kicad_pcb (layers (0 F.Cu signal) (1 In1.Cu signal) (2 In2.Cu signal) (31 B.Cu signal) (44 Edge.Cuts user))\n"
            "(net 0 \"\") (net 1 \"A\") (net 2 \"B\")\n"
            "(gr_rect (start 0 0) (end 12 8) (stroke (width 0.05)) (fill no) (layer Edge.Cuts) (uuid \"re0\"))\n"
            "(zone (net 0) (net_name \"\") (layers F.Cu) (uuid \"rk0\") (hatch edge 0.5) (connect_pads (clearance 0)) "
            "(min_thickness 0.25) (filled_areas_thickness no) "
            "(keepout (tracks not_allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed)) "
            "(fill (thermal_gap 0.5) (thermal_bridge_width 0.5)) "
            "(polygon (pts (xy 4 1) (xy 6 1) (xy 6 3) (xy 4 3))))\n"
            "(zone (net 1) (net_name \"A\") (layer F.Cu) (uuid \"rz0\") (hatch edge 0.5) (connect_pads (clearance 0.2)) "
            "(min_thickness 0.25) (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5)) "
            "(polygon (pts (xy 1 4) (xy 5 4) (xy 5 7) (xy 1 7))) "
            "(filled_polygon (layer F.Cu) (pts (xy 1 4) (xy 4 4) (xy 4 7) (xy 1 7))))\n";
        for (const auto& item : items) if (!item.empty()) board += item + "\n";
        return board + ")";
    }

    bool compare(const std::string& text, Edits edits) {
        auto result = session.check(rules, options, std::move(edits));
        const auto full = read_board(text);
        auto one = options;
        one.threads = 1;
        return canonical(session.board, rules, std::move(result)) == canonical(full, rules, run_drc(full, rules, one));
    }
};

// Randomized sequence focused on zone refills: formatting/offset shifts, single island add/remove/
// resize/shift, fractured island hole changes, island reordering, zone net/layer/fill changes,
// multi-zone interaction, and combined track + zone refill edits.
struct ZoneEditSequence {
    BoardSession session;
    Rules rules;
    DrcOptions options;

    struct ZoneState {
        int net = 1;
        bool back = false;
        bool filled = true;
        bool reversed_order = false;
        int indent = 1;
        int island0_mode = 0;  // 0..3: geometry / hole / absent
        int island1_mode = 0;  // 0..3: geometry / shifted / absent
    };

    ZoneState z0{1, false, true, false, 1, 0, 0};
    ZoneState z1{2, false, true, false, 1, 0, 1};
    double track_x = 1.0;
    int track_net = 1;
    double via_x = 4.0;
    int via_net = 1;
    bool extra_blank_lines = false;

    ZoneEditSequence() {
        rules.clearance = 200000;
        rules.min_track_width = 150000;
        rules.edge_clearance = 250000;
        options.threads = 1;
    }

    static std::string pad_spaces(int n) { return std::string(static_cast<std::size_t>(n), ' '); }

    static std::string rect_fill(const char* layer, double x0, double y0, double x1, double y1, int indent, bool decimal) {
        std::ostringstream s;
        auto fmt = [&](double v) {
            std::ostringstream n;
            if (decimal) {
                n.setf(std::ios::fixed);
                n.precision(4);
            }
            n << v;
            return n.str();
        };
        s << pad_spaces(indent) << "(filled_polygon (layer " << layer << ") (pts"
          << " (xy " << fmt(x0) << " " << fmt(y0) << ")"
          << " (xy " << fmt(x1) << " " << fmt(y0) << ")"
          << " (xy " << fmt(x1) << " " << fmt(y1) << ")"
          << " (xy " << fmt(x0) << " " << fmt(y1) << ")))";
        return s.str();
    }

    // Fractured polygon with a keyhole slit forming an inner hole around (cx, cy).
    static std::string holed_fill(const char* layer, double x0, double y0, double x1, double y1, double hx0, double hy0,
                                  double hx1, double hy1, int indent) {
        std::ostringstream s;
        s << pad_spaces(indent) << "(filled_polygon (layer " << layer << ") (pts"
          << " (xy " << x0 << " " << y0 << ")"
          << " (xy " << x1 << " " << y0 << ")"
          << " (xy " << x1 << " " << y1 << ")"
          << " (xy " << x0 << " " << y1 << ")"
          << " (xy " << x0 << " " << hy0 << ")"
          << " (xy " << hx0 << " " << hy0 << ")"
          << " (xy " << hx0 << " " << hy1 << ")"
          << " (xy " << hx1 << " " << hy1 << ")"
          << " (xy " << hx1 << " " << hy0 << ")"
          << " (xy " << x0 << " " << hy0 << ")))";
        return s.str();
    }

    std::string render_zone(const char* uuid, double ox, const ZoneState& z) const {
        const char* layer = z.back ? "B.Cu" : "F.Cu";
        std::ostringstream s;
        s << "(zone (net " << z.net << ") (layer " << layer << ") (uuid \"" << uuid << "\")\n"
          << pad_spaces(z.indent) << "(fill" << (z.filled ? " yes" : "") << " (thermal_gap 0.3))\n"
          << pad_spaces(z.indent) << "(polygon (pts (xy " << ox << " -2) (xy " << (ox + 8) << " -2) (xy " << (ox + 8)
          << " 4) (xy " << ox << " 4)))";
        if (z.filled) {
            std::vector<std::string> fills;
            const bool dec = (z.indent % 2 == 0);
            if (z.island0_mode == 0)
                fills.push_back(rect_fill(layer, ox, -1, ox + 3, 2, z.indent, dec));
            else if (z.island0_mode == 1)
                fills.push_back(rect_fill(layer, ox, -1, ox + 3.4, 2, z.indent, dec));
            else if (z.island0_mode == 2)
                fills.push_back(holed_fill(layer, ox, -1, ox + 3, 2, ox + 0.6, -0.4, ox + 1.4, 0.4, z.indent));
            else if (z.island0_mode == 3)
                fills.push_back(holed_fill(layer, ox, -1, ox + 3, 2, ox + 0.4, -0.6, ox + 1.6, 0.6, z.indent));

            if (z.island1_mode == 0)
                fills.push_back(rect_fill(layer, ox + 4.5, -1, ox + 7.5, 2, z.indent, dec));
            else if (z.island1_mode == 1)
                fills.push_back(rect_fill(layer, ox + 4.2, -1, ox + 7.8, 2, z.indent, dec));
            else if (z.island1_mode == 2)
                fills.push_back(rect_fill(layer, ox + 4.5, -0.5, ox + 7.5, 2.5, z.indent, dec));
            // island1_mode == 3 removes island 1

            if (z.reversed_order && fills.size() == 2) std::swap(fills[0], fills[1]);
            for (const auto& f : fills) s << "\n" << f;
        }
        s << "\n)";
        return s.str();
    }

    std::string render() const {
        std::ostringstream s;
        s << "(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal)) (net 1 A) (net 2 B)\n";
        s << "(gr_rect (start -2 -3) (end 16 5) (stroke (width 0.1)) (layer \"Edge.Cuts\") (uuid \"edge0\"))\n";
        s << "(footprint \"Lib:P\" (layer \"F.Cu\") (at 1 0) (uuid \"fp0\") "
             "(pad \"1\" thru_hole circle (at 0 0) (size 0.8 0.8) (drill 0.4) (layers \"*.Cu\") (net 1) (uuid \"pad0\")))\n";
        s << "(footprint \"Lib:P\" (layer \"F.Cu\") (at 11 0) (uuid \"fp1\") "
             "(pad \"1\" thru_hole circle (at 0 0) (size 0.8 0.8) (drill 0.4) (layers \"*.Cu\") (net 2) (uuid \"pad1\")))\n";
        s << render_zone("zone0", 0.0, z0) << "\n";
        if (extra_blank_lines) s << "\n\n";
        s << render_zone("zone1", 6.5, z1) << "\n";
        // Place track and via AFTER zones so line shifts exercise in-place line relocation.
        s << "(segment (start " << track_x << " 0) (end " << (track_x + 2.5) << " 0.5) (width 0.2) (layer F.Cu) (net "
          << track_net << ") (uuid \"trk0\"))\n";
        s << "(via (at " << via_x << " 0.5) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net " << via_net
          << ") (uuid \"via0\"))\n";
        s << ")";
        return s.str();
    }

    std::string change(unsigned byte) {
        ZoneState& z = (byte & 1) ? z1 : z0;
        const unsigned op = (byte >> 1) % 12;
        switch (op) {
            case 0: z.indent = 1 + (z.indent % 4); break;                              // formatting / unchanged refill
            case 1: z.reversed_order = !z.reversed_order; break;                       // reorder islands
            case 2: z.island0_mode = (z.island0_mode + 1) % 4; z.filled = true; break; // resize / hole change on island 0
            case 3: z.island1_mode = (z.island1_mode + 1) % 4; z.filled = true; break; // add / remove / shift island 1
            case 4: z.filled = !z.filled; break;                                       // fill / unfill toggle
            case 5: z.net = 1 + (z.net % 2); break;                                    // zone net change (fallback)
            case 6: z.back = !z.back; break;                                           // zone layer change (fallback)
            case 7: extra_blank_lines = !extra_blank_lines; break;                     // line shift only
            case 8: track_x = 0.5 + static_cast<double>((byte >> 4) % 10); break;      // track move
            case 9:                                                                    // combined track + zone refill
                track_x = 0.5 + static_cast<double>((byte >> 4) % 10);
                z.island1_mode = (z.island1_mode + 1) % 4;
                z.filled = true;
                break;
            case 10: via_x = 2.0 + static_cast<double>((byte >> 4) % 8); break;        // via move
            case 11: track_net = 1 + (track_net % 2); via_net = 1 + (via_net % 2); break;
        }
        return render();
    }

    bool compare(const std::string& text, Edits edits) {
        auto result = session.check(rules, options, std::move(edits));
        const auto full = read_board(text);
        auto one = options;
        one.threads = 1;
        return canonical(session.board, rules, std::move(result)) == canonical(full, rules, run_drc(full, rules, one));
    }
};

// Edit sequence on a board with creepage rules, a slot/hole, multiple layers,
// barriers, floating copper and arc tracks.
struct CreepEditSequence {
    BoardSession session;
    Rules rules;
    DrcOptions options;
    std::array<std::string, 12> items;
    bool slot_present = true;

    CreepEditSequence(bool kicad_mode, bool conditional) {
        options.threads = 1;
        options.creepage = true;
        options.creepage_kicad = kicad_mode;
        const std::string dru = conditional
                                    ? "(version 1)\n(rule all (constraint creepage (min 4mm)))\n"
                                      "(rule hv (layer F.Cu) (condition \"A.NetName == 'HV*'\") (constraint creepage (min 6mm)))\n"
                                    : "(version 1)\n(rule all (constraint creepage (min 5mm)))\n";
        rules.custom = std::make_shared<RuleFile>(parse_rule_file(dru, {{"F.Cu"}, {"In1.Cu"}, {"B.Cu"}}));
    }

    std::string change(unsigned byte) {
        if (byte == 254 || byte == 255) {
            slot_present = (byte == 255);
        } else {
            const auto i = byte % items.size();
            const double x = 4.0 + static_cast<double>((byte / 12) % 7) * 2.5;
            const double y = 4.0 + static_cast<double>((byte / 24) % 4) * 2.5;
            const int net = static_cast<int>((byte / 50) % 5);  // 0 = floating, 1..4 = HV1, HV2, LV1, LV2
            const char* layer = (byte & 1u) ? "F.Cu" : ((byte & 2u) ? "B.Cu" : "In1.Cu");
            std::ostringstream s;
            if (byte < 224) {
                if (i < 6) {
                    s << "(segment (start " << x << " " << y << ") (end " << x + 2.0 << " " << y + 1.0
                      << ") (width 0.25) (layer " << layer << ") (net " << net << ") (uuid \"cs" << i << "\"))";
                } else if (i < 8) {
                    s << "(via (at " << x << " " << y << ") (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net "
                      << net << ") (uuid \"cv" << i << "\"))";
                } else if (i < 10) {
                    s << "(footprint \"Lib:P\" (layer \"F.Cu\") (at " << x << " " << y << ") (uuid \"cf" << i
                      << "\") (pad \"1\" smd rect (at 0 0) (size 0.8 0.8) (layers \"" << layer << "\") (net "
                      << net << ") (uuid \"cp" << i << "\")))";
                } else if (i == 10) {
                    s << "(arc (start " << x << " " << y << ") (mid " << x + 1.0 << " " << y - 0.5 << ") (end "
                      << x + 2.0 << " " << y << ") (width 0.25) (layer " << layer << ") (net " << net
                      << ") (uuid \"ca10\"))";
                } else {
                    // Barrier / bridge track spanning across the middle of the board.
                    s << "(segment (start " << (x + 1.0) << " 2) (end " << (x + 1.0) << " 14) (width 0.2) (layer "
                      << layer << ") (net " << net << ") (uuid \"cb11\"))";
                }
            }
            items[i] = s.str();
        }
        std::string board =
            "(kicad_pcb (general (thickness 1.6))\n"
            " (layers (0 F.Cu signal) (1 In1.Cu signal) (2 B.Cu signal) (25 Edge.Cuts user))\n"
            " (net 0 \"\") (net 1 HV1) (net 2 HV2) (net 3 LV1) (net 4 LV2)\n"
            " (gr_rect (start 0 0) (end 45 20) (stroke (width 0.05)) (fill no) (layer Edge.Cuts) (uuid e0))\n"
            " (segment (start 30 6) (end 34 6) (width 0.25) (layer F.Cu) (net 3) (uuid fixed_lv1))\n"
            " (segment (start 30 9) (end 34 9) (width 0.25) (layer F.Cu) (net 4) (uuid fixed_lv2))\n";
        if (slot_present)
            board += " (footprint \"Lib:H\" (layer \"F.Cu\") (at 10 8) (uuid \"fh0\")"
                     " (pad \"\" np_thru_hole oval (at 0 0) (size 1.2 3.0) (drill oval 1.2 3.0) (layers \"*.Cu\") (uuid \"ph0\")))\n";
        for (const auto& item : items)
            if (!item.empty()) board += " " + item + "\n";
        return board + ")";
    }

    bool compare(const std::string& text, Edits edits) {
        auto result = session.check(rules, options, std::move(edits));
        const auto full = read_board(text);
        auto one = options;
        one.threads = 1;
        return canonical(session.board, rules, std::move(result)) == canonical(full, rules, run_drc(full, rules, one));
    }
};

}  // namespace hd::test
