// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <array>
#include <string_view>
#include "hd/board.hpp"

namespace hd {

// Justification is -1 (left or top), 0 (centre) or 1 (right or bottom).
struct TextLayout {
    int horizontal = 0, vertical = 0;
    double angle = 0, spacing = 1;
    Vec end;
    double border = -1;
    std::array<double, 4> margins{};  // left, top, right, bottom
};

// Outer boundary of an axis-aligned knockout label on silkscreen.
std::vector<TextStroke> knockout_frame(const Text& text, double error);

// Input is the reader's validated UTF-8. Return a reason if the complete
// effective shape cannot be built. Never retain part of an unchecked shape.
std::string_view stroke_text(Text& text, std::string_view value, const TextLayout& layout, bool expanded = false);

}  // namespace hd
