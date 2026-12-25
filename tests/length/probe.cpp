// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Test driver for check.py. Each input line selects a net or a pad-to-pad path.
#include <algorithm>
#include <iostream>
#include <sstream>
#include <stdexcept>

#include "hd/length.hpp"
#include "hd/project.hpp"

int main(int argc, char** argv) try {
    if (argc != 2) return 64;
    const auto board = hd::load_board(argv[1]);
    hd::Rules rules;
    std::vector<std::string> notes;
    hd::load_project(hd::project_for(argv[1]), rules, notes);
    const auto c = hd::compute_connectivity(board);
    const auto& g = c.graph;
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream request(line);
        std::string name, from, to;
        request >> name;
        const auto it = std::find(board.nets.begin(), board.nets.end(), name);
        if (it == board.nets.end()) throw std::runtime_error("Unknown net " + name);
        const int net = static_cast<int>(it - board.nets.begin());
        auto pad = [&](const std::string& ref) {
            std::optional<std::size_t> index;
            for (std::size_t i = 0; i < board.pads.size(); ++i) {
                if (g.nodes[g.pad(i)].net != net || board.footprints[board.pads[i].footprint].reference != ref) continue;
                if (index) throw std::runtime_error("Multiple pads on " + ref + " for " + name);
                index = i;
            }
            if (!index) throw std::runtime_error("Missing pad on " + ref + " for " + name);
            return *index;
        };
        std::optional<hd::NetLength> result;
        std::vector<std::uint32_t> nodes;
        if (request >> from >> to) {
            nodes = hd::length_path(g, pad(from), pad(to));
            if (nodes.empty()) throw std::runtime_error("No path for " + line);
            // The later IC13 to IC5 rule takes all shared items.
            std::string next;
            if (request >> next) {
                const auto other = hd::length_path(g, pad(to), pad(next));
                if (other.empty()) throw std::runtime_error("No later path for " + line);
                std::erase_if(nodes, [&](auto id) { return std::find(other.begin(), other.end(), id) != other.end(); });
            }
            result = hd::measure_length(board, c, rules, nodes);
        } else {
            result = hd::net_length(board, c, rules, net);
        }
        if (!result) throw std::runtime_error("Cannot measure " + line);
        std::cout << result->total();
        // Give KiCad exactly the same selection on a copy of the demo.
        for (auto id : nodes) {
            const auto& node = g.nodes[id];
            if (node.kind == hd::CopperKind::Track) std::cout << ' ' << board.tracks[node.index].uuid;
            if (node.kind == hd::CopperKind::Via) std::cout << ' ' << board.vias[node.index].uuid;
            if (node.kind == hd::CopperKind::Pad)
                std::cout << " @" << board.footprints[board.pads[node.index].footprint].reference;
        }
        std::cout << '\n';
    }
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
