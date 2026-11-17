// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
//
// Developer tool: print the pads HyperDRC reads from a board, one JSON object per line, in
// board units (nm). tests/kicad/check_pads.py compares them with KiCad's own pads.
//
//   hd_dump_pads board.kicad_pcb > pads.jsonl

#include <cstdio>
#include <exception>
#include <iostream>
#include <string>

#include "hd/board.hpp"
#include "hd/report.hpp"

namespace {

void vec(std::ostream& o, hd::Vec v) { o << "[" << v.x << "," << v.y << "]"; }

void part(std::ostream& o, const hd::PadCopper& c, const hd::PadPart& p) {
    if (p.poly >= 0) {
        o << "{\"t\":\"poly\",\"r\":" << p.radius << ",\"pts\":[";
        const auto& ring = c.polys[static_cast<std::size_t>(p.poly)].rings()[0];
        for (std::size_t i = 0; i < ring.size(); ++i) {
            if (i) o << ",";
            vec(o, ring[i]);
        }
        o << "]}";
    } else if (p.curved) {
        o << "{\"t\":\"arc\",\"r\":" << p.radius << ",\"c\":";
        vec(o, p.geom.c);
        o << ",\"ar\":" << p.geom.r << ",\"a0\":" << p.geom.a0 << ",\"sweep\":" << p.geom.sweep << "}";
    } else {
        o << "{\"t\":\"seg\",\"r\":" << p.radius << ",\"a\":";
        vec(o, p.a);
        o << ",\"b\":";
        vec(o, p.b);
        o << "}";
    }
}

const char* attr_name(hd::PadAttr a) {
    switch (a) {
        case hd::PadAttr::PTH: return "PTH";
        case hd::PadAttr::SMD: return "SMD";
        case hd::PadAttr::Connector: return "CONN";
        case hd::PadAttr::NPTH: return "NPTH";
    }
    return "?";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: hd_dump_pads board.kicad_pcb\n";
        return 2;
    }
    try {
        hd::Board b = hd::load_board(argv[1]);
        std::ostream& o = std::cout;
        o.precision(17);
        for (const auto& p : b.pads) {
            const auto& fp = b.footprints[static_cast<std::size_t>(p.footprint)];
            o << "{\"fp\":" << p.footprint << ",\"ref\":" << hd::json_string(fp.reference)
              << ",\"num\":" << hd::json_string(p.number) << ",\"uuid\":" << hd::json_string(p.uuid)
              << ",\"attr\":\"" << attr_name(p.attr) << "\",\"net\":" << hd::json_string(b.nets.empty() ? "" : b.nets[static_cast<std::size_t>(p.net)])
              << ",\"at\":";
            vec(o, p.at);
            o << ",\"angle\":" << p.angle << ",\"layers\":[";
            bool first = true;
            for (std::size_t l = 0; l < b.copper_layers.size(); ++l) {
                if (!p.on_layer(static_cast<int>(l))) continue;
                o << (first ? "" : ",") << hd::json_string(b.copper_layers[l]);
                first = false;
            }
            o << "],\"hole\":";
            if (p.has_hole()) {
                o << "{\"a\":";
                vec(o, p.hole.a);
                o << ",\"b\":";
                vec(o, p.hole.b);
                o << ",\"r\":" << p.hole.radius << "}";
            } else {
                o << "null";
            }
            o << ",\"copper\":{";
            first = true;
            for (std::size_t l = 0; l < b.copper_layers.size(); ++l) {
                if (!p.on_layer(static_cast<int>(l))) continue;
                const hd::PadCopper& c = p.copper_on(static_cast<int>(l));
                o << (first ? "" : ",") << hd::json_string(b.copper_layers[l]) << ":[";
                first = false;
                for (std::size_t i = 0; i < c.parts.size(); ++i) {
                    if (i) o << ",";
                    part(o, c, c.parts[i]);
                }
                o << "]";
            }
            o << "}}\n";
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "hd_dump_pads: " << e.what() << "\n";
        return 1;
    }
}
