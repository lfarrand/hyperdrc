// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include "hd/board.hpp"
#include "hd/outline_font.hpp"

#include <cmath>
#include <optional>
#include <string_view>

namespace hd {

// PCB_TEXT::GetDrawRotation keeps footprint text upright unless unlocked.
inline double text_draw_angle(const Text& t) {
    double a = t.angle;
    if (t.footprint >= 0 && t.keep_upright) {
        a = std::fmod(a, 180.0);
        if (a > 90) a -= 180;
        if (a <= -90) a += 180;
    }
    return a;
}

// KiCad 10.0.9 STROKE_FONT::LoadFont, GetTextAsGlyphs and FONT::getLinePositions.
// Only disallow area conditions use these strokes. A missing shape means that
// we cannot decide the condition, even when the rule negates it.
inline std::optional<PadCopper> text_strokes(const Text& t) {
    if (t.kind != Text::Plain || t.outline || t.knockout) return std::nullopt;
    const std::string shown = kicad_unescape_string(t.value);
    for (auto prefix : {"${", "^{", "_{", "~{"})
        if (shown.find(prefix) != std::string::npos) return std::nullopt;
    static constexpr std::string_view glyphs[] = {
#include "newstroke_ascii.inc"
    };
    static_assert(std::size(glyphs) == 95);
    constexpr double scale = 1.0 / 21;
    auto advance = [&](std::string_view g) {
        return std::round(((g[1] - 'R') * scale - (g[0] - 'R') * scale) * t.width);
    };
    double width = 0;
    for (char c : shown) {
        if (c < ' ' || c > '~') return std::nullopt;
        width += advance(glyphs[c - ' ']);
    }
    const double adjust = std::trunc(t.pen / 1.52);
    const int align_h = t.horizontal == "Left" ? -1 : t.horizontal == "Right" ? 1 : 0;
    const int align_v = t.vertical == "Top" ? -1 : t.vertical == "Bottom" ? 1 : 0;
    double x = align_h < 0 ? adjust : align_h > 0 ? -width - adjust : -half_of(width);
    const double pitch = std::trunc(t.height * 1.17);
    const double y = std::trunc(t.height - t.pen * 0.052) - (align_v < 0 ? 0 : align_v > 0 ? pitch : half_of(pitch));
    const double draw_angle = text_draw_angle(t);
    const double sine = kicad_sin(draw_angle), cosine = kicad_cos(draw_angle);
    PadCopper out;
    for (char c : shown) {
        const auto g = glyphs[c - ' '];
        std::optional<Vec> last;
        for (std::size_t i = 2; i + 1 < g.size(); i += 2) {
            if (g[i] == ' ' && g[i + 1] == 'R') {
                last.reset();
                continue;
            }
            const double dy = (g[i + 1] - 'R' - 8) * scale * t.height;
            const double dx = ((g[i] - 'R') * scale - (g[0] - 'R') * scale) * t.width - (t.italic ? dy / 8 : 0);
            // STROKE_GLYPH transforms doubles. CALLBACK_GAL converts the
            // final points to VECTOR2I by truncation.
            const double u = t.mirrored ? -(x + dx) : x + dx;
            const double v = y + dy;
            const Vec p{std::trunc(t.at.x + (u * cosine + v * sine)), std::trunc(t.at.y + (v * cosine - u * sine))};
            if (last) {
                PadPart part;
                part.a = *last;
                part.b = p;
                part.radius = half_of(t.thickness);
                part.stroke = true;
                out.parts.push_back(part);
            }
            last = p;
        }
        x += advance(g);
    }
    return out;
}

}  // namespace hd
