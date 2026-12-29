// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Builds small synthetic .kicad_pcb texts for the tests. Coordinates are in mm.

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "hd/rules.hpp"

namespace hd::test {

class Pcb {
public:
    // KiCad 9 style: numbered layers and a net table. `net_table = false` writes KiCad 10
    // style items with net names instead of numbers.
    explicit Pcb(bool net_table = true, int inner_layers = 0) : net_table_(net_table) {
        s_ << "(kicad_pcb (version 20241229) (generator \"pcbnew\")\n (layers (0 \"F.Cu\" signal)";
        for (int i = 1; i <= inner_layers; ++i) s_ << " (" << (2 + 2 * i) << " \"In" << i << ".Cu\" signal)";
        s_ << " (2 \"B.Cu\" signal) (25 \"Edge.Cuts\" user))\n";
        if (net_table_) s_ << " (net 0 \"\") (net 1 \"GND\") (net 2 \"+5V\") (net 3 \"SIG\")\n";
    }
    Pcb& raw(const std::string& text) {
        s_ << " " << text << "\n";
        return *this;
    }
    Pcb& segment(double x0, double y0, double x1, double y1, double w, const std::string& layer, const std::string& net,
                 const std::string& uuid = "") {
        s_ << " (segment (start " << x0 << " " << y0 << ") (end " << x1 << " " << y1 << ") (width " << w << ") (layer \""
           << layer << "\") " << net_ref(net) << uuid_of(uuid) << ")\n";
        return *this;
    }
    Pcb& arc(double x0, double y0, double xm, double ym, double x1, double y1, double w, const std::string& layer,
             const std::string& net) {
        s_ << " (arc (start " << x0 << " " << y0 << ") (mid " << xm << " " << ym << ") (end " << x1 << " " << y1
           << ") (width " << w << ") (layer \"" << layer << "\") " << net_ref(net) << ")\n";
        return *this;
    }
    // A via between layers l0 and l1. KiCad treats a via as through-hole (every copper layer)
    // unless it is marked: pass type "blind", "buried" or "micro" for one that isn't.
    Pcb& via(double x, double y, double size, double drill, const std::string& net, const std::string& l0 = "F.Cu",
             const std::string& l1 = "B.Cu", const std::string& type = "") {
        s_ << " (via" << (type.empty() ? "" : " " + type) << " (at " << x << " " << y << ") (size " << size << ") (drill " << drill
           << ") (layers \"" << l0 << "\" \"" << l1 << "\") " << net_ref(net) << ")\n";
        return *this;
    }
    Pcb& edge_rect(double x0, double y0, double x1, double y1) {
        s_ << " (gr_rect (start " << x0 << " " << y0 << ") (end " << x1 << " " << y1
           << ") (stroke (width 0.05) (type default)) (fill none) (layer \"Edge.Cuts\") (uuid \"edge-rect\"))\n";
        return *this;
    }
    // The board. One with nothing on Edge.Cuts gets an outline 0.4 m away from everything, last in
    // the file: without any, each check would also give invalid_outline. bare() leaves it out.
    std::string str() const {
        const std::string text = s_.str();
        const bool has_edges = text.find("\"Edge.Cuts\")") != std::string::npos || text.find(" Edge.Cuts)") != std::string::npos;
        return text + (has_edges ? "" : " (gr_rect (start -400 -400) (end 400 400) (fill no) (layer \"Edge.Cuts\"))\n") + ")\n";
    }
    std::string bare() const { return s_.str() + ")\n"; }

private:
    std::ostringstream s_;
    bool net_table_;

    std::string net_ref(const std::string& net) const {
        if (!net_table_) return "(net \"" + net + "\")";
        if (net.empty()) return "(net 0)";
        if (net == "GND") return "(net 1)";
        if (net == "+5V") return "(net 2)";
        return "(net 3)";
    }
    static std::string uuid_of(const std::string& u) { return u.empty() ? "" : " (uuid \"" + u + "\")"; }
};

inline std::filesystem::path tmp_dir() {
    std::filesystem::path p = HD_TEST_TMP;
    std::filesystem::create_directories(p);
    return p;
}

inline std::filesystem::path write_tmp(const std::string& name, const std::string& text) {
    auto p = tmp_dir() / name;
    std::ofstream(p, std::ios::binary) << text;
    return p;
}

// Most test boards are a few loose tracks and vias, so every end is dangling. A test of another
// check can ignore dangling items and missing connections in the rules or the project.
inline Rules& ignore_dangling(Rules& r) {
    r.severities["track_dangling"] = "ignore";
    r.severities["via_dangling"] = "ignore";
    r.severities["unconnected_items"] = "ignore";
    r.severities["isolated_copper"] = "ignore";
    r.severities["starved_thermal"] = "ignore";
    return r;
}
inline const char* const kIgnoreDanglingProject =
    R"({"board": {"design_settings": {"rule_severities": {"track_dangling": "ignore", "via_dangling": "ignore", "unconnected_items": "ignore", "isolated_copper": "ignore", "starved_thermal": "ignore"}}}})";

inline std::filesystem::path project_path(std::filesystem::path board) { return board.replace_extension(".kicad_pro"); }

inline std::string read_file(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream s;
    s << f.rdbuf();
    return s.str();
}

}  // namespace hd::test
