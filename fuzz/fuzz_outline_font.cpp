// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for outline-font unescaping, markup parsing, LinebreakText,
// placement, rotation/mirroring, and thin_glyph (Plan item 11).
// Works in both HD_OUTLINE_FONTS=OFF (fuzzing unescaping and cached-glyph DRC)
// and HD_OUTLINE_FONTS=ON (fuzzing full FreeType/HarfBuzz/Fontconfig rendering
// against a minimal embedded TrueType font).
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/outline_font.hpp"
#include "hd/polyset.hpp"

namespace {

using namespace hd;

#ifdef HD_HAS_OUTLINE_FONTS

void put_u16(std::vector<std::uint8_t>& b, std::uint16_t v) {
    b.push_back(static_cast<std::uint8_t>(v >> 8));
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
}
void put_i16(std::vector<std::uint8_t>& b, std::int16_t v) { put_u16(b, static_cast<std::uint16_t>(v)); }
void put_u32(std::vector<std::uint8_t>& b, std::uint32_t v) {
    b.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
    b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

std::vector<std::uint8_t> build_fuzz_ttf() {
    // Minimal valid TrueType font with .notdef, ' ', 'I', 'W', 'O'.
    struct Pt { std::int16_t x, y; bool on; };
    struct G { std::uint16_t cp, adv; std::vector<std::vector<Pt>> cs; };
    std::vector<G> gs = {
        {0, 600, {{{50, 0, true}, {50, 700, true}, {550, 700, true}, {550, 0, true}}}},
        {' ', 400, {}},
        {'I', 400, {{{100, 0, true}, {100, 700, true}, {140, 700, true}, {140, 0, true}}}},
        {'O', 700, {{{50, 0, true}, {50, 700, true}, {650, 700, true}, {650, 0, true}},
                    {{250, 200, true}, {450, 200, true}, {450, 500, true}, {250, 500, true}}}},
        {'W', 600, {{{50, 0, true}, {50, 700, true}, {450, 700, true}, {450, 0, true}}}},
    };
    const std::uint16_t ng = static_cast<std::uint16_t>(gs.size());
    std::vector<std::uint8_t> glyf, loca;
    for (const auto& g : gs) {
        put_u32(loca, static_cast<std::uint32_t>(glyf.size()));
        if (!g.cs.empty()) {
            std::vector<std::uint8_t> e;
            std::vector<Pt> all;
            std::vector<std::uint16_t> ends;
            std::int16_t xmin = 32767, ymin = 32767, xmax = -32768, ymax = -32768;
            for (const auto& c : g.cs) {
                for (const auto& p : c) {
                    xmin = std::min(xmin, p.x); ymin = std::min(ymin, p.y);
                    xmax = std::max(xmax, p.x); ymax = std::max(ymax, p.y);
                    all.push_back(p);
                }
                ends.push_back(static_cast<std::uint16_t>(all.size() - 1));
            }
            put_i16(e, static_cast<std::int16_t>(g.cs.size()));
            put_i16(e, xmin); put_i16(e, ymin); put_i16(e, xmax); put_i16(e, ymax);
            for (auto en : ends) put_u16(e, en);
            put_u16(e, 0);
            for (const auto& p : all) e.push_back(p.on ? 1 : 0);
            std::int16_t prev = 0;
            for (const auto& p : all) { put_i16(e, static_cast<std::int16_t>(p.x - prev)); prev = p.x; }
            prev = 0;
            for (const auto& p : all) { put_i16(e, static_cast<std::int16_t>(p.y - prev)); prev = p.y; }
            while (e.size() % 4 != 0) e.push_back(0);
            glyf.insert(glyf.end(), e.begin(), e.end());
        }
    }
    put_u32(loca, static_cast<std::uint32_t>(glyf.size()));

    std::vector<std::uint8_t> head;
    put_u32(head, 0x00010000); put_u32(head, 0x00010000); put_u32(head, 0); put_u32(head, 0x5F0F3CF5);
    put_u16(head, 0x000B); put_u16(head, 1000);
    for (int i = 0; i < 4; ++i) put_u32(head, 0);
    put_i16(head, 0); put_i16(head, -200); put_i16(head, 1000); put_i16(head, 900);
    put_u16(head, 0); put_u16(head, 8); put_i16(head, 2); put_i16(head, 1); put_i16(head, 0);

    std::vector<std::uint8_t> hhea;
    put_u32(hhea, 0x00010000); put_i16(hhea, 800); put_i16(hhea, -200); put_i16(hhea, 0);
    put_u16(hhea, 1000); put_i16(hhea, 0); put_i16(hhea, 0); put_i16(hhea, 1000); put_i16(hhea, 1);
    for (int i = 0; i < 7; ++i) put_i16(hhea, 0);
    put_u16(hhea, ng);

    std::vector<std::uint8_t> maxp;
    put_u32(maxp, 0x00010000); put_u16(maxp, ng); put_u16(maxp, 32); put_u16(maxp, 4);
    for (int i = 0; i < 11; ++i) put_u16(maxp, 0);

    std::vector<std::uint8_t> hmtx;
    for (const auto& g : gs) { put_u16(hmtx, g.adv); put_i16(hmtx, 0); }

    std::vector<std::uint8_t> os2(96, 0);
    auto set_u16 = [&](std::size_t off, std::uint16_t v) {
        os2[off] = static_cast<std::uint8_t>(v >> 8);
        os2[off + 1] = static_cast<std::uint8_t>(v & 0xFF);
    };
    set_u16(0, 4); set_u16(2, 600); set_u16(4, 400); set_u16(6, 5);
    set_u16(62, 64); set_u16(64, 0x20); set_u16(66, 0x7E); set_u16(68, 800);
    set_u16(70, static_cast<std::uint16_t>(static_cast<std::int16_t>(-200)));
    set_u16(74, 800); set_u16(76, 200);

    std::vector<std::uint8_t> post(32, 0);
    post[1] = 3;

    std::vector<std::uint8_t> cmap;
    put_u16(cmap, 0); put_u16(cmap, 1); put_u16(cmap, 3); put_u16(cmap, 1); put_u32(cmap, 12);
    const std::uint16_t sc = ng;
    put_u16(cmap, 4); put_u16(cmap, static_cast<std::uint16_t>(16 + sc * 8)); put_u16(cmap, 0);
    put_u16(cmap, static_cast<std::uint16_t>(sc * 2)); put_u16(cmap, 8); put_u16(cmap, 2); put_u16(cmap, static_cast<std::uint16_t>(sc * 2 - 8));
    for (std::size_t i = 1; i < gs.size(); ++i) put_u16(cmap, gs[i].cp);
    put_u16(cmap, 0xFFFF); put_u16(cmap, 0);
    for (std::size_t i = 1; i < gs.size(); ++i) put_u16(cmap, gs[i].cp);
    put_u16(cmap, 0xFFFF);
    for (std::size_t i = 1; i < gs.size(); ++i) put_i16(cmap, static_cast<std::int16_t>(static_cast<int>(i) - static_cast<int>(gs[i].cp)));
    put_i16(cmap, 1);
    for (std::size_t i = 0; i < sc; ++i) put_u16(cmap, 0);

    const std::vector<std::pair<std::uint16_t, std::string>> names = {
        {1, "FuzzMono"}, {2, "Regular"}, {4, "FuzzMono Regular"}, {6, "FuzzMono-Regular"}};
    std::vector<std::uint8_t> name_tbl, str_data;
    put_u16(name_tbl, 0); put_u16(name_tbl, static_cast<std::uint16_t>(names.size()));
    put_u16(name_tbl, static_cast<std::uint16_t>(6 + names.size() * 12));
    for (const auto& [id, txt] : names) {
        const std::uint16_t off = static_cast<std::uint16_t>(str_data.size());
        for (char c : txt) { str_data.push_back(0); str_data.push_back(static_cast<std::uint8_t>(c)); }
        put_u16(name_tbl, 3); put_u16(name_tbl, 1); put_u16(name_tbl, 0x0409);
        put_u16(name_tbl, id); put_u16(name_tbl, static_cast<std::uint16_t>(str_data.size() - off)); put_u16(name_tbl, off);
    }
    name_tbl.insert(name_tbl.end(), str_data.begin(), str_data.end());

    struct T { const char* tag; std::vector<std::uint8_t> d; };
    std::vector<T> ts = {{"OS/2", os2}, {"cmap", cmap}, {"glyf", glyf}, {"head", head}, {"hhea", hhea},
                         {"hmtx", hmtx}, {"loca", loca}, {"maxp", maxp}, {"name", name_tbl}, {"post", post}};
    std::vector<std::uint8_t> out;
    put_u32(out, 0x00010000); put_u16(out, 10); put_u16(out, 128); put_u16(out, 3); put_u16(out, 32);
    std::uint32_t off = 12 + 10 * 16;
    for (const auto& t : ts) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(t.tag[i]));
        put_u32(out, 0); put_u32(out, off); put_u32(out, static_cast<std::uint32_t>(t.d.size()));
        off += static_cast<std::uint32_t>((t.d.size() + 3) & ~std::size_t{3});
    }
    for (const auto& t : ts) {
        out.insert(out.end(), t.d.begin(), t.d.end());
        while (out.size() % 4 != 0) out.push_back(0);
    }
    return out;
}

const OutlineFontRenderer& fuzz_renderer() {
    static const auto path = []() {
        const auto p = std::filesystem::temp_directory_path() / "hyperdrc_fuzz_mono.ttf";
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        const auto bytes = build_fuzz_ttf();
        f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return p.string();
    }();
    static const OutlineFontRenderer renderer = [&]() {
        FontOptions opts;
        opts.font_files = {path};
        return OutlineFontRenderer(opts);
    }();
    return renderer;
}

#endif  // HD_HAS_OUTLINE_FONTS

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size < 8) return 0;
    const std::string text_value(reinterpret_cast<const char*>(data + 8), std::min<std::size_t>(size - 8, 256));
    const std::string unescaped = kicad_unescape_string(text_value);
    if (unescaped != kicad_unescape_string(text_value)) std::abort();

#ifdef HD_HAS_OUTLINE_FONTS
    static constexpr double kScales[] = {1e3, 1e6, 1e7, 1e8, 2.5e8, 2.1e9};
    static constexpr double kAngles[] = {0, 35, 90, 180, 270, -120, 1e12, 1e300};
    static constexpr double kSpacings[] = {0.5, 1.0, 2.0, 10.0, 500.0, 1e6};
    static constexpr std::string_view kAlignH[] = {"Left", "Center", "Right"};
    static constexpr std::string_view kAlignV[] = {"Top", "Center", "Bottom"};

    Text t;
    t.kind = (data[0] & 1) ? Text::Box : Text::Plain;
    t.outline = true;
    t.font = (data[0] & 2) ? "FuzzMono" : "Fuzz";
    t.bold = (data[0] & 4) != 0;
    t.italic = (data[0] & 8) != 0;
    t.mirrored = (data[0] & 16) != 0;
    t.footprint = (data[0] & 32) ? 0 : -1;
    t.keep_upright = (data[0] & 64) != 0;
    t.value = text_value;
    t.width = kScales[data[1] % 6];
    t.height = kScales[(data[1] >> 3) % 6];
    t.at = {kScales[data[2] % 6] * ((data[2] & 64) ? -1.0 : 1.0),
            kScales[(data[2] >> 3) % 6] * ((data[2] & 128) ? -1.0 : 1.0)};
    t.angle = kAngles[data[3] % 8];
    t.box_angle = kAngles[(data[3] >> 4) % 8];
    t.line_spacing = kSpacings[data[4] % 6];
    t.horizontal = kAlignH[data[5] % 3];
    t.vertical = kAlignV[(data[5] >> 2) % 3];
    if (t.kind == Text::Box) {
        t.has_box_geom = true;
        t.box_start = t.at;
        t.box_end = {t.at.x + kScales[data[6] % 6], t.at.y + kScales[(data[6] >> 3) % 6]};
        t.margin_left = t.margin_right = t.margin_top = t.margin_bottom = kScales[data[7] % 4];
    }

    try {
        bool used_cache = false;
        const auto glyphs = fuzz_renderer().render_text(t, &used_cache);
        if (glyphs) {
            for (const auto& g : *glyphs) {
                (void)polyset::thin_glyph(g, 80000);
            }
        }
    } catch (const std::runtime_error&) {
        // Overflow / out-of-range coordinates fail closed.
    }
#endif
    return 0;
}
