// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "text.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <string>

namespace hd {
namespace {

// KiCad 10.0.9 common/newstroke_font.cpp, from U+0020. See NOTICE.
// Read the Hershey pairs directly. No glyph cache or font installation.
constexpr const char* glyphs[] = {
#include "newstroke.inc"
};

static_assert(std::size(glyphs) == 65487);
constexpr double scale = 1.0 / 21.0;

const char* next_glyph(std::string_view& s) {
    unsigned c = static_cast<unsigned char>(s.front());
    s.remove_prefix(1);
    if (c >= 0xc0) {
        c &= c < 0xe0 ? 31u : c < 0xf0 ? 15u : 7u;
        while (!s.empty() && (s.front() & 0xc0) == 0x80) {
            c = (c << 6) | (s.front() & 63u);
            s.remove_prefix(1);
        }
    }
    if (c < ' ' || c - ' ' >= std::size(glyphs)) c = '?';
    return glyphs[c - ' '];
}

double advance(const char* glyph, double width) {
    return std::round(((glyph[1] - 'R') * scale - (glyph[0] - 'R') * scale) * width);
}

struct Renderer {
    Text& t;
    const TextLayout& style;
    Vec origin;
    double sine, cosine;
    std::vector<TextStroke> strokes;
    bool expanded;

    // STROKE_GLYPH::Transform uses doubles through rotation. CALLBACK_GAL
    // converts the final board coordinates to integers by truncation.
    Vec transform(Vec p) const {
        if (t.mirrored) p.x = origin.x - (p.x - origin.x);
        p = p - origin;
        return {std::trunc(origin.x + (p.y * sine + p.x * cosine)),
                std::trunc(origin.y + (p.y * cosine - p.x * sine))};
    }

    void draw(const char* g, Vec at, Vec size) {
        const double start = (g[0] - 'R') * scale;
        Vec previous;
        bool down = false;
        for (g += 2; *g; g += 2) {
            if (g[0] == ' ' && g[1] == 'R') {
                down = false;
                continue;
            }
            Vec p{((g[0] - 'R') * scale - start) * size.x, (g[1] - 'R' - 8) * scale * size.y};
            if (t.italic) p.x -= p.y / 8;
            p = transform(p + at);
            if (down) strokes.push_back({previous, p, half_of(t.thickness)});
            previous = p;
            down = true;
        }
    }

    // FONT::drawMarkup and STROKE_FONT::GetTextAsGlyphs. Measure the
    // advances first. Justification uses the cursor, not the ink bounds.
    bool line(std::string_view s, Vec pos, bool paint, double& width) {
        const double start = pos.x;
        double run = start;
        char mark = 0;
        bool mark_nonempty = false;
        Vec size{t.width, t.height};
        while (!s.empty()) {
            if (s.size() > 1 && s[1] == '{' && (s[0] == '~' || s[0] == '_' || s[0] == '^')) {
                if (mark) return false;
                mark = s[0];
                mark_nonempty = false;
                run = pos.x;
                if (mark != '~') size = size * 0.8;
                s.remove_prefix(2);
            } else if (mark && s.front() == '}') {
                if (paint && mark == '~' && mark_nonempty) {
                    const double y = pos.y - 1.23 * t.height;
                    strokes.push_back({transform({run + t.width * 0.1, y}), transform({pos.x - t.width * 0.1, y}), half_of(t.thickness)});
                }
                mark = 0;
                mark_nonempty = false;
                size = {t.width, t.height};
                s.remove_prefix(1);
            } else {
                if ((!expanded && s.front() == '{' && s.size() > 1) || s.front() == '\t') return false;
                const char* g = next_glyph(s);
                if (mark) mark_nonempty = true;
                Vec p = pos;
                if (mark == '_' || mark == '^') p.y = std::trunc(p.y + size.y * (mark == '_' ? 0.15 : -0.35));
                if (paint) draw(g, p, size);
                pos.x += advance(g, size.x);
                if (std::abs(pos.x) > 2147483647 || strokes.size() > 1000000) return false;
            }
        }
        width = pos.x - start;
        return !mark;
    }

    // EDA_SHAPE::GetCornersInSequence uses the polygon extrema for a
    // turned box, without inflating the corners by the stroke width.
    double turned_box(int h, Vec& anchor) {
        const auto& pts = t.box_pts;
        std::array<Vec, 4> corners{pts[0], pts[0], pts[0], pts[0]};
        for (std::size_t i = 0; i < pts.size(); ++i) {
            const Vec p = pts[i];
            if (p.x < corners[0].x) corners[0] = p;
            if (p.y < corners[1].y) corners[1] = p;
            if (p.x > corners[2].x) corners[2] = p;
            if (p.y > corners[3].y) corners[3] = p;
            if (style.border >= 0) strokes.push_back({p, pts[(i + 1) % 4], half_of(style.border)});
        }
        std::rotate(corners.begin(), corners.end() - static_cast<int>(style.angle / 90), corners.end());
        int count = 0;
        for (int i = 0; i < 4; ++i) {
            if (h && h != (i == 0 || i == 3 ? -1 : 1)) continue;
            if (style.vertical && style.vertical != (i < 2 ? -1 : 1)) continue;
            anchor = anchor + corners[i];
            ++count;
        }
        anchor = {std::trunc(anchor.x / count), std::trunc(anchor.y / count)};
        return std::round(length(corners[1] - corners[0]));
    }

    // PCB_TEXTBOX::GetDrawPos uses the stroke bounding box at cardinal
    // angles. A nonnegative stroke participates even if the border is hidden.
    double straight_box(int h, Vec& anchor) {
        Vec a = t.at, b = style.end;
        if (a.x > b.x) std::swap(a.x, b.x);
        if (a.y > b.y) std::swap(a.y, b.y);
        const double r = half_of(std::max(0.0, style.border));
        if (style.border >= 0) {
            const Vec c{b.x, a.y}, d{a.x, b.y};
            strokes = {{a, c, r}, {c, b, r}, {b, d, r}, {d, a, r}};
        }
        const double dx = (b.x - a.x) / 2, dy = (b.y - a.y) / 2;
        const double w = (sine == 0 ? dx : dy) + r, height = (sine == 0 ? dy : dx) + r;
        // KiCad divides the sum of the selected corners by their count.
        // Form the midpoint before rounding, including for odd side lengths.
        anchor.x = std::trunc((a.x + b.x) / 2 + h * w * cosine + style.vertical * height * sine);
        anchor.y = std::trunc((a.y + b.y) / 2 + style.vertical * height * cosine - h * w * sine);
        return 2 * w;
    }

    bool box(std::string_view value, std::string& wrapped) {
        const bool turned = std::fmod(style.angle, 90) != 0;
        if (turned && (t.box_pts.size() != 4 || !(style.angle >= 0 && style.angle < 360))) return false;
        const auto& m = style.margins;
        const int h = t.mirrored ? -style.horizontal : style.horizontal;
        Vec anchor;
        const double span = turned ? turned_box(h, anchor) : straight_box(h, anchor);
        Vec offset{h < 0 ? m[0] : h > 0 ? -m[2] : 0, style.vertical < 0 ? m[1] : style.vertical > 0 ? -m[3] : 0};
        origin = anchor + kicad_rotate(offset, style.angle);
        if (value.find(' ') == value.npos) return true;

        // FONT::LinebreakText tests a pending space and the next word
        // against the inner width. It never breaks an overlong word.
        const double limit = span - (sine == 0 ? m[0] + m[2] : m[1] + m[3]) - t.pen;
        const double space = advance(glyphs[0], t.width);
        double used = 0;
        std::size_t spaces = 0;
        bool bury = false;
        while (!value.empty()) {
            const auto end = value.find_first_of(" \n");
            const auto word = value.substr(0, end);
            // Each extra space is a word of its own in wxTOKEN_RET_DELIMS.
            // It can start another line before the next visible character.
            double width = space;
            if (!word.empty() && !line(word, {}, false, width)) return false;
            const double gap = static_cast<double>(spaces) * space;
            if (spaces && (!word.empty() || value.front() == ' ') && used + gap + width > limit) {
                wrapped += '\n';
                used = 0;
                spaces = 0;
                bury = true;
            }
            if (!word.empty()) {
                if (!bury) {
                    wrapped.append(spaces, ' ');
                    used += gap;
                }
                wrapped += word;
                used += width;
                spaces = 0;
                bury = false;
            }
            if (end == value.npos) break;
            if (value[end] == '\n') {
                wrapped += '\n';
                used = 0;
                spaces = 0;
                bury = false;
            } else {
                ++spaces;
            }
            value.remove_prefix(end + 1);
        }
        return true;
    }

    // FONT::getLinePositions uses the stored stroke for the offsets and
    // EDA_TEXT uses the effective pen width for each collision segment.
    bool render(std::string_view value) {
        std::string wrapped;
        if (t.kind == Text::Box) {
            if (!box(value, wrapped)) return false;
            if (value.find(' ') != value.npos) {
                // PCB_TEXTBOX::GetItemDescription uses GetShownText, including soft breaks.
                t.value = wrapped;
                value = wrapped;
            }
        }
        // wxStringSplit keeps internal blank lines and drops the final empty field.
        if (value.ends_with('\n')) value.remove_suffix(1);
        const double pitch = std::trunc(t.height * 1.68 * 0.9583 * style.spacing);
        const double height = std::trunc(t.height * 1.17) + pitch * static_cast<double>(std::count(value.begin(), value.end(), '\n'));
        if (!std::isfinite(height) || std::abs(height) > 2147483647) return false;
        double y = origin.y + std::trunc(t.height - t.pen * 0.052);
        if (style.vertical == 0) y -= half_of(height);
        if (style.vertical > 0) y -= height;
        const double inset = std::trunc(t.pen / 1.52);
        while (!value.empty()) {
            const auto end = value.find('\n');
            const auto row = value.substr(0, end);
            double width = 0;
            if (!line(row, {}, false, width)) return false;
            const double x = style.horizontal < 0 ? inset : style.horizontal > 0 ? -width - inset : -half_of(width);
            if (!line(row, {origin.x + x, y}, true, width)) return false;
            if (end == value.npos) break;
            value.remove_prefix(end + 1);
            y += pitch;
        }
        return true;
    }
};
}  // namespace

std::string_view stroke_text(Text& t, std::string_view value, const TextLayout& layout, bool expanded) {
    t.strokes.clear();
    if (t.outline) return "outline font text";
    if (t.knockout) return "knockout text";
    if ((!expanded && value.find("${") != value.npos) || value.find("@{") != value.npos || value.find("%R") != value.npos ||
        value.find("%V") != value.npos) return "text with variables";
    Renderer renderer{t, layout, t.at, kicad_sin(layout.angle), kicad_cos(layout.angle), {}, expanded};
    if (!renderer.render(value)) return t.kind == Text::Box ? "unsupported text box layout" : "unsupported text layout";
    t.strokes = std::move(renderer.strokes);
    return {};
}

}  // namespace hd
