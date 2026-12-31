// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/cli.hpp"
#include "hd/drc.hpp"
#include "hd/outline_font.hpp"
#include "hd/polyset.hpp"
#include "hd/report.hpp"

using namespace hd;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

namespace {

Board make_text_board(const std::string& body) {
    return read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user "F.Silkscreen") (7 B.SilkS user)
                (1 F.Mask user) (3 B.Mask user) (35 F.Fab user) (33 B.Fab user))
        (gr_rect (start -20 -20) (end 100 100) (fill no) (layer Edge.Cuts)))" +
                      body + ")");
}

#ifdef HD_HAS_OUTLINE_FONTS

// ---- Minimal deterministic TrueType (.ttf) generator for self-contained tests ----
// Builds a valid OpenType/TrueType file in memory with exact glyph contours
// (straight lines, holes, multi-outline glyphs, quadratic Bezier curves, and
// arbitrary family/style names) so tests need no platform system fonts.

void put_u16(std::vector<std::uint8_t>& b, std::uint16_t v) {
    b.push_back(static_cast<std::uint8_t>(v >> 8));
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

void put_i16(std::vector<std::uint8_t>& b, std::int16_t v) {
    put_u16(b, static_cast<std::uint16_t>(v));
}

void put_u32(std::vector<std::uint8_t>& b, std::uint32_t v) {
    b.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
    b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

struct TtfPt {
    std::int16_t x, y;
    bool on_curve = true;
};

struct TtfGlyph {
    std::uint16_t codepoint = 0;
    std::uint16_t advance = 600;
    std::vector<std::vector<TtfPt>> contours;
};

std::vector<std::uint8_t> encode_glyf_entry(const std::vector<std::vector<TtfPt>>& contours) {
    if (contours.empty()) return {};
    std::vector<std::uint8_t> g;
    std::int16_t xmin = 32767, ymin = 32767, xmax = -32768, ymax = -32768;
    std::vector<TtfPt> all;
    std::vector<std::uint16_t> ends;
    for (const auto& c : contours) {
        for (const auto& p : c) {
            xmin = std::min(xmin, p.x);
            ymin = std::min(ymin, p.y);
            xmax = std::max(xmax, p.x);
            ymax = std::max(ymax, p.y);
            all.push_back(p);
        }
        ends.push_back(static_cast<std::uint16_t>(all.size() - 1));
    }
    put_i16(g, static_cast<std::int16_t>(contours.size()));
    put_i16(g, xmin);
    put_i16(g, ymin);
    put_i16(g, xmax);
    put_i16(g, ymax);
    for (auto e : ends) put_u16(g, e);
    put_u16(g, 0);  // instructionLength = 0
    for (const auto& p : all) g.push_back(p.on_curve ? 1 : 0);
    std::int16_t prev = 0;
    for (const auto& p : all) {
        put_i16(g, static_cast<std::int16_t>(p.x - prev));
        prev = p.x;
    }
    prev = 0;
    for (const auto& p : all) {
        put_i16(g, static_cast<std::int16_t>(p.y - prev));
        prev = p.y;
    }
    while (g.size() % 4 != 0) g.push_back(0);
    return g;
}

std::vector<std::uint8_t> build_ttf(const std::string& family, const std::string& style,
                                    bool bold_flag, bool italic_flag, std::uint16_t weight_class,
                                    const std::vector<TtfGlyph>& extra_glyphs,
                                    const std::string& typographic_family = {}) {
    // Build glyph list: index 0 is .notdef, followed by extra_glyphs sorted by codepoint.
    std::vector<TtfGlyph> glyphs;
    glyphs.push_back({0, 600, {{{50, 0}, {50, 700}, {550, 700}, {550, 0}},
                               {{150, 100}, {450, 100}, {450, 600}, {150, 600}}}});
    for (const auto& g : extra_glyphs) glyphs.push_back(g);
    std::sort(glyphs.begin() + 1, glyphs.end(),
              [](const TtfGlyph& a, const TtfGlyph& b) { return a.codepoint < b.codepoint; });

    const std::uint16_t num_glyphs = static_cast<std::uint16_t>(glyphs.size());

    // 1. glyf and loca (format 1 = 32-bit offsets)
    std::vector<std::uint8_t> glyf, loca;
    for (const auto& g : glyphs) {
        put_u32(loca, static_cast<std::uint32_t>(glyf.size()));
        auto entry = encode_glyf_entry(g.contours);
        glyf.insert(glyf.end(), entry.begin(), entry.end());
    }
    put_u32(loca, static_cast<std::uint32_t>(glyf.size()));

    // 2. head
    std::vector<std::uint8_t> head;
    put_u32(head, 0x00010000);  // version
    put_u32(head, 0x00010000);  // fontRevision
    put_u32(head, 0);           // checkSumAdjustment
    put_u32(head, 0x5F0F3CF5);  // magicNumber
    put_u16(head, 0x000B);      // flags
    put_u16(head, 1000);        // unitsPerEm
    put_u32(head, 0);
    put_u32(head, 0);  // created
    put_u32(head, 0);
    put_u32(head, 0);  // modified
    put_i16(head, 0);
    put_i16(head, -200);
    put_i16(head, 1000);
    put_i16(head, 900);
    std::uint16_t mac_style = (bold_flag ? 1 : 0) | (italic_flag ? 2 : 0);
    put_u16(head, mac_style);
    put_u16(head, 8);  // lowestRecPPEM
    put_i16(head, 2);  // fontDirectionHint
    put_i16(head, 1);  // indexToLocFormat = long (32-bit)
    put_i16(head, 0);  // glyphDataFormat

    // 3. hhea
    std::vector<std::uint8_t> hhea;
    put_u32(hhea, 0x00010000);
    put_i16(hhea, 800);   // ascent
    put_i16(hhea, -200);  // descent
    put_i16(hhea, 0);     // lineGap
    put_u16(hhea, 1000);  // advanceWidthMax
    put_i16(hhea, 0);
    put_i16(hhea, 0);
    put_i16(hhea, 1000);
    put_i16(hhea, 1);
    put_i16(hhea, 0);
    put_i16(hhea, 0);
    for (int i = 0; i < 4; ++i) put_i16(hhea, 0);
    put_i16(hhea, 0);
    put_u16(hhea, num_glyphs);

    // 4. maxp (version 1.0 for TrueType)
    std::vector<std::uint8_t> maxp;
    put_u32(maxp, 0x00010000);
    put_u16(maxp, num_glyphs);
    put_u16(maxp, 64);  // maxPoints
    put_u16(maxp, 8);   // maxContours
    for (int i = 0; i < 11; ++i) put_u16(maxp, 0);

    // 5. hmtx
    std::vector<std::uint8_t> hmtx;
    for (const auto& g : glyphs) {
        put_u16(hmtx, g.advance);
        put_i16(hmtx, 0);
    }

    // 6. OS/2 (version 4)
    std::vector<std::uint8_t> os2(96, 0);
    auto set_u16 = [&](std::size_t off, std::uint16_t v) {
        os2[off] = static_cast<std::uint8_t>(v >> 8);
        os2[off + 1] = static_cast<std::uint8_t>(v & 0xFF);
    };
    set_u16(0, 4);               // version
    set_u16(2, 600);             // xAvgCharWidth
    set_u16(4, weight_class);    // usWeightClass
    set_u16(6, 5);               // usWidthClass
    std::uint16_t fs_sel = (italic_flag ? 1 : 0) | (bold_flag ? 32 : 0) | ((!bold_flag && !italic_flag) ? 64 : 0);
    set_u16(62, fs_sel);
    set_u16(64, 0x0020);  // firstCharIndex
    set_u16(66, 0x007E);  // lastCharIndex
    set_u16(68, 800);     // sTypoAscender
    set_u16(70, static_cast<std::uint16_t>(static_cast<std::int16_t>(-200)));
    set_u16(74, 800);     // usWinAscent
    set_u16(76, 200);     // usWinDescent
    set_u16(86, 500);     // sxHeight
    set_u16(88, 700);     // sCapHeight

    // 7. post (version 3.0 - no glyph names)
    std::vector<std::uint8_t> post(32, 0);
    post[0] = 0x00;
    post[1] = 0x03;

    // 8. cmap (format 4 Unicode BMP)
    std::vector<std::uint8_t> cmap;
    put_u16(cmap, 0);  // version
    put_u16(cmap, 1);  // numTables
    put_u16(cmap, 3);  // platformID = Windows
    put_u16(cmap, 1);  // encodingID = Unicode BMP
    put_u32(cmap, 12);  // offset
    const std::uint16_t seg_count = static_cast<std::uint16_t>(glyphs.size());  // each extra glyph + 0xFFFF sentinel
    const std::uint16_t seg_x2 = static_cast<std::uint16_t>(seg_count * 2);
    std::uint16_t search_range = 2;
    std::uint16_t entry_selector = 0;
    while (search_range * 2 <= seg_x2) {
        search_range *= 2;
        ++entry_selector;
    }
    const std::uint16_t range_shift = static_cast<std::uint16_t>(seg_x2 - search_range);
    const std::uint16_t sub_len = static_cast<std::uint16_t>(16 + seg_count * 8);
    put_u16(cmap, 4);
    put_u16(cmap, sub_len);
    put_u16(cmap, 0);
    put_u16(cmap, seg_x2);
    put_u16(cmap, search_range);
    put_u16(cmap, entry_selector);
    put_u16(cmap, range_shift);
    for (std::size_t i = 1; i < glyphs.size(); ++i) put_u16(cmap, glyphs[i].codepoint);
    put_u16(cmap, 0xFFFF);
    put_u16(cmap, 0);  // reservedPad
    for (std::size_t i = 1; i < glyphs.size(); ++i) put_u16(cmap, glyphs[i].codepoint);
    put_u16(cmap, 0xFFFF);
    for (std::size_t i = 1; i < glyphs.size(); ++i)
        put_i16(cmap, static_cast<std::int16_t>(static_cast<int>(i) - static_cast<int>(glyphs[i].codepoint)));
    put_i16(cmap, 1);
    for (std::size_t i = 0; i < seg_count; ++i) put_u16(cmap, 0);

    // 9. name (Windows Unicode UTF-16BE, including optional typographic family)
    const std::string full = family + " " + style;
    std::string ps = family + "-" + style;
    ps.erase(std::remove(ps.begin(), ps.end(), ' '), ps.end());
    struct NameEntry {
        std::uint16_t id;
        std::string text;
    };
    std::vector<NameEntry> names = {{1, family}, {2, style}, {4, full}, {6, ps}};
    if (!typographic_family.empty()) names.push_back({16, typographic_family});
    std::vector<std::uint8_t> name_tbl, str_data;
    put_u16(name_tbl, 0);
    put_u16(name_tbl, static_cast<std::uint16_t>(names.size()));
    put_u16(name_tbl, static_cast<std::uint16_t>(6 + names.size() * 12));
    for (const auto& ne : names) {
        const std::uint16_t off = static_cast<std::uint16_t>(str_data.size());
        for (char c : ne.text) {
            str_data.push_back(0);
            str_data.push_back(static_cast<std::uint8_t>(c));
        }
        const std::uint16_t len = static_cast<std::uint16_t>(str_data.size() - off);
        put_u16(name_tbl, 3);       // Windows
        put_u16(name_tbl, 1);       // Unicode BMP
        put_u16(name_tbl, 0x0409);  // en-US
        put_u16(name_tbl, ne.id);
        put_u16(name_tbl, len);
        put_u16(name_tbl, off);
    }
    name_tbl.insert(name_tbl.end(), str_data.begin(), str_data.end());

    // Assemble SFNT tables sorted by tag.
    struct Table {
        const char* tag;
        std::vector<std::uint8_t> data;
    };
    std::vector<Table> tables = {
        {"OS/2", os2}, {"cmap", cmap}, {"glyf", glyf}, {"head", head}, {"hhea", hhea},
        {"hmtx", hmtx}, {"loca", loca}, {"maxp", maxp}, {"name", name_tbl}, {"post", post},
    };
    const std::uint16_t nt = static_cast<std::uint16_t>(tables.size());
    std::vector<std::uint8_t> out;
    put_u32(out, 0x00010000);
    put_u16(out, nt);
    put_u16(out, 128);
    put_u16(out, 3);
    put_u16(out, static_cast<std::uint16_t>(nt * 16 - 128));

    std::uint32_t offset = static_cast<std::uint32_t>(12 + nt * 16);
    for (const auto& t : tables) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(t.tag[i]));
        std::uint32_t csum = 0;
        for (std::size_t i = 0; i < t.data.size(); i += 4) {
            std::uint32_t w = 0;
            for (std::size_t j = 0; j < 4 && i + j < t.data.size(); ++j)
                w |= static_cast<std::uint32_t>(t.data[i + j]) << (24 - j * 8);
            csum += w;
        }
        put_u32(out, csum);
        put_u32(out, offset);
        put_u32(out, static_cast<std::uint32_t>(t.data.size()));
        offset += static_cast<std::uint32_t>((t.data.size() + 3) & ~std::size_t{3});
    }
    for (const auto& t : tables) {
        out.insert(out.end(), t.data.begin(), t.data.end());
        while (out.size() % 4 != 0) out.push_back(0);
    }
    return out;
}

// Standard test glyph set:
// ' ' (space: empty), 'I' (thin 40-unit vertical bar), 'H' (thick 400-unit block),
// 'O' (outer CW + inner CCW hole), 'i' (two separate outlines: stem + dot),
// 'C' (quadratic Bezier curved stroke), 'W' (reversed CCW outline with no container).
std::vector<TtfGlyph> test_glyphs(std::int16_t thin_w = 40) {
    return {
        {' ', 400, {}},
        // CW outer contours (TrueType filled): (x0,y0)->(x0,y1)->(x1,y1)->(x1,y0)
        {'I', 400, {{{100, 0}, {100, 700}, {static_cast<std::int16_t>(100 + thin_w), 700},
                     {static_cast<std::int16_t>(100 + thin_w), 0}}}},
        {'H', 600, {{{50, 0}, {50, 700}, {450, 700}, {450, 0}}}},
        {'O', 700, {{{50, 0}, {50, 700}, {650, 700}, {650, 0}},
                    {{250, 200}, {450, 200}, {450, 500}, {250, 500}}}},  // CCW hole
        {'i', 400, {{{100, 0}, {100, 450}, {300, 450}, {300, 0}},
                    {{160, 540}, {160, 620}, {240, 620}, {240, 540}}}},  // two outlines
        {'C', 700, {{{500, 50}, {50, 50, false}, {50, 350, true},
                     {50, 650, false}, {500, 650, true},
                     {500, 500, true}, {220, 500, false}, {220, 350, true},
                     {220, 200, false}, {500, 200, true}}}},
        // Reversed winding contour (CCW): classified as hole with no containing outline -> becomes outline.
        {'W', 600, {{{100, 0}, {400, 0}, {400, 700}, {100, 700}}}},
    };
}

fs::path write_font_bytes(const std::string& name, const std::vector<std::uint8_t>& bytes) {
    fs::path p = fs::path(HD_TEST_TMP) / name;
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return p;
}

// ---- Minimal CFF OpenType (.otf) generator with cubic Bezier curves ----
// Tests FT_ORIENTATION_POSTSCRIPT, cubic_to, parabolic_approx, inflections, and recursive_segmentation.
void cff_int(std::vector<std::uint8_t>& b, int v) {
    if (v >= -107 && v <= 107) {
        b.push_back(static_cast<std::uint8_t>(v + 139));
    } else if (v >= 108 && v <= 1131) {
        v -= 108;
        b.push_back(static_cast<std::uint8_t>((v >> 8) + 247));
        b.push_back(static_cast<std::uint8_t>(v & 0xFF));
    } else if (v >= -1131 && v <= -108) {
        v = -v - 108;
        b.push_back(static_cast<std::uint8_t>((v >> 8) + 251));
        b.push_back(static_cast<std::uint8_t>(v & 0xFF));
    } else {
        b.push_back(28);
        b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
        b.push_back(static_cast<std::uint8_t>(v & 0xFF));
    }
}

void cff_dict_int(std::vector<std::uint8_t>& b, int v) {
    b.push_back(29);
    b.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
    b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

std::vector<std::uint8_t> cff_index(const std::vector<std::vector<std::uint8_t>>& items) {
    std::vector<std::uint8_t> out;
    put_u16(out, static_cast<std::uint16_t>(items.size()));
    if (items.empty()) return out;
    out.push_back(2);  // offSize = 2
    std::uint16_t off = 1;
    put_u16(out, off);
    for (const auto& it : items) {
        off = static_cast<std::uint16_t>(off + it.size());
        put_u16(out, off);
    }
    for (const auto& it : items) out.insert(out.end(), it.begin(), it.end());
    return out;
}

std::vector<std::uint8_t> build_cubic_otf(const std::string& family) {
    // Glyph 0: .notdef (empty), Glyph 1: 'S' (S-curve cubic Bezier with inflections + thick stroke, CCW outer),
    // Glyph 2: 'I' (thin cubic-sided stroke).
    std::vector<std::uint8_t> cs0 = {14};  // endchar

    // 'S': CCW filled outline in PostScript orientation with cubic Beziers having 1 and 2 inflections.
    std::vector<std::uint8_t> cs1;
    cff_int(cs1, 100);
    cff_int(cs1, 50);
    cs1.push_back(21);  // rmoveto (100, 50)
    // Cubic with 1 inflection (S-shape) from (100,50) to (500,350)
    cff_int(cs1, 200);
    cff_int(cs1, -80);
    cff_int(cs1, 0);
    cff_int(cs1, 300);
    cff_int(cs1, 200);
    cff_int(cs1, 80);
    cs1.push_back(8);  // rrcurveto -> (500, 350)
    // Cubic with 2 inflections / tight loop to (500, 650)
    cff_int(cs1, 120);
    cff_int(cs1, 100);
    cff_int(cs1, -240);
    cff_int(cs1, 100);
    cff_int(cs1, 120);
    cff_int(cs1, 100);
    cs1.push_back(8);  // rrcurveto -> (500, 650)
    // Line left to (100, 650)
    cff_int(cs1, -400);
    cff_int(cs1, 0);
    cs1.push_back(5);  // rlineto -> (100, 650)
    // Cubic down with 0 inflections back to (100, 50)
    cff_int(cs1, -60);
    cff_int(cs1, -200);
    cff_int(cs1, 0);
    cff_int(cs1, -200);
    cff_int(cs1, 60);
    cff_int(cs1, -200);
    cs1.push_back(8);  // rrcurveto -> (100, 50)
    cs1.push_back(14);  // endchar

    // 'I': thin 30-unit bar (CCW in PostScript)
    std::vector<std::uint8_t> cs2;
    cff_int(cs2, 100);
    cff_int(cs2, 0);
    cs2.push_back(21);
    cff_int(cs2, 30);
    cff_int(cs2, 0);
    cs2.push_back(5);
    cff_int(cs2, 0);
    cff_int(cs2, 700);
    cs2.push_back(5);
    cff_int(cs2, -30);
    cff_int(cs2, 0);
    cs2.push_back(5);
    cs2.push_back(14);

    const auto charstrings_idx = cff_index({cs0, cs1, cs2});
    const auto global_subr_idx = cff_index({});
    const auto str_idx = cff_index({});
    std::vector<std::uint8_t> name_bytes(family.begin(), family.end());
    const auto name_idx = cff_index({name_bytes});

    // Charset format 0: SID 52 ('S') for gid 1, SID 42 ('I') for gid 2.
    std::vector<std::uint8_t> charset = {0, 0, 52, 0, 42};
    // Private dict: defaultWidthX 600 (op 20), nominalWidthX 600 (op 21)
    std::vector<std::uint8_t> priv_dict;
    cff_dict_int(priv_dict, 600);
    priv_dict.push_back(20);
    cff_dict_int(priv_dict, 600);
    priv_dict.push_back(21);

    // Top DICT with fixed 5-byte integer offsets so its length never changes.
    auto make_top_dict = [&](int charset_off, int cs_off, int priv_off) {
        std::vector<std::uint8_t> d;
        cff_dict_int(d, charset_off);
        d.push_back(15);  // charset
        cff_dict_int(d, cs_off);
        d.push_back(17);  // CharStrings
        cff_dict_int(d, static_cast<int>(priv_dict.size()));
        cff_dict_int(d, priv_off);
        d.push_back(18);  // Private
        return d;
    };

    const auto dummy_top = cff_index({make_top_dict(0, 0, 0)});
    const int header_sz = 4;
    const int charset_off = header_sz + static_cast<int>(name_idx.size() + dummy_top.size() + str_idx.size() + global_subr_idx.size());
    const int cs_off = charset_off + static_cast<int>(charset.size());
    const int priv_off = cs_off + static_cast<int>(charstrings_idx.size());
    const auto top_idx = cff_index({make_top_dict(charset_off, cs_off, priv_off)});

    std::vector<std::uint8_t> cff = {1, 0, 4, 1};
    auto append = [&](const std::vector<std::uint8_t>& v) { cff.insert(cff.end(), v.begin(), v.end()); };
    append(name_idx);
    append(top_idx);
    append(str_idx);
    append(global_subr_idx);
    append(charset);
    append(charstrings_idx);
    append(priv_dict);

    // Build wrapper SFNT ('OTTO') with CFF, OS/2, cmap, head, hhea, hmtx, maxp (0.5), name, post.
    std::vector<std::uint8_t> head;
    put_u32(head, 0x00010000);
    put_u32(head, 0x00010000);
    put_u32(head, 0);
    put_u32(head, 0x5F0F3CF5);
    put_u16(head, 0x000B);
    put_u16(head, 1000);
    for (int i = 0; i < 4; ++i) put_u32(head, 0);
    put_i16(head, 0);
    put_i16(head, -200);
    put_i16(head, 1000);
    put_i16(head, 900);
    put_u16(head, 0);
    put_u16(head, 8);
    put_i16(head, 2);
    put_i16(head, 0);
    put_i16(head, 0);

    std::vector<std::uint8_t> hhea;
    put_u32(hhea, 0x00010000);
    put_i16(hhea, 800);
    put_i16(hhea, -200);
    put_i16(hhea, 0);
    put_u16(hhea, 1000);
    put_i16(hhea, 0);
    put_i16(hhea, 0);
    put_i16(hhea, 1000);
    put_i16(hhea, 1);
    for (int i = 0; i < 7; ++i) put_i16(hhea, 0);
    put_u16(hhea, 3);

    std::vector<std::uint8_t> maxp;
    put_u32(maxp, 0x00005000);  // version 0.5 for CFF
    put_u16(maxp, 3);

    std::vector<std::uint8_t> hmtx;
    for (int i = 0; i < 3; ++i) {
        put_u16(hmtx, 600);
        put_i16(hmtx, 0);
    }

    std::vector<std::uint8_t> os2(96, 0);
    auto set_u16 = [&](std::size_t off, std::uint16_t v) {
        os2[off] = static_cast<std::uint8_t>(v >> 8);
        os2[off + 1] = static_cast<std::uint8_t>(v & 0xFF);
    };
    set_u16(0, 4);
    set_u16(2, 600);
    set_u16(4, 400);
    set_u16(6, 5);
    set_u16(62, 64);
    set_u16(64, 'I');
    set_u16(66, 'S');
    set_u16(68, 800);
    set_u16(70, static_cast<std::uint16_t>(static_cast<std::int16_t>(-200)));
    set_u16(74, 800);
    set_u16(76, 200);

    std::vector<std::uint8_t> post(32, 0);
    post[1] = 3;

    // cmap: 'I' -> gid 2, 'S' -> gid 1
    std::vector<std::uint8_t> cmap;
    put_u16(cmap, 0);
    put_u16(cmap, 1);
    put_u16(cmap, 3);
    put_u16(cmap, 1);
    put_u32(cmap, 12);
    const std::uint16_t seg_count = 3;
    put_u16(cmap, 4);
    put_u16(cmap, static_cast<std::uint16_t>(16 + seg_count * 8));
    put_u16(cmap, 0);
    put_u16(cmap, 6);
    put_u16(cmap, 4);
    put_u16(cmap, 1);
    put_u16(cmap, 2);
    put_u16(cmap, 'I');
    put_u16(cmap, 'S');
    put_u16(cmap, 0xFFFF);
    put_u16(cmap, 0);
    put_u16(cmap, 'I');
    put_u16(cmap, 'S');
    put_u16(cmap, 0xFFFF);
    put_i16(cmap, static_cast<std::int16_t>(2 - 'I'));
    put_i16(cmap, static_cast<std::int16_t>(1 - 'S'));
    put_i16(cmap, 1);
    put_u16(cmap, 0);
    put_u16(cmap, 0);
    put_u16(cmap, 0);

    std::vector<std::pair<std::uint16_t, std::string>> names = {
        {1, family}, {2, "Regular"}, {4, family + " Regular"}, {6, family + "-Regular"}};
    std::vector<std::uint8_t> name_tbl, str_data;
    put_u16(name_tbl, 0);
    put_u16(name_tbl, static_cast<std::uint16_t>(names.size()));
    put_u16(name_tbl, static_cast<std::uint16_t>(6 + names.size() * 12));
    for (const auto& [id, text] : names) {
        const std::uint16_t off = static_cast<std::uint16_t>(str_data.size());
        for (char c : text) {
            str_data.push_back(0);
            str_data.push_back(static_cast<std::uint8_t>(c));
        }
        put_u16(name_tbl, 3);
        put_u16(name_tbl, 1);
        put_u16(name_tbl, 0x0409);
        put_u16(name_tbl, id);
        put_u16(name_tbl, static_cast<std::uint16_t>(str_data.size() - off));
        put_u16(name_tbl, off);
    }
    name_tbl.insert(name_tbl.end(), str_data.begin(), str_data.end());

    struct Table {
        const char* tag;
        std::vector<std::uint8_t> data;
    };
    std::vector<Table> tables = {
        {"CFF ", cff}, {"OS/2", os2}, {"cmap", cmap}, {"head", head}, {"hhea", hhea},
        {"hmtx", hmtx}, {"maxp", maxp}, {"name", name_tbl}, {"post", post},
    };
    const std::uint16_t nt = static_cast<std::uint16_t>(tables.size());
    std::vector<std::uint8_t> out;
    out.insert(out.end(), {'O', 'T', 'T', 'O'});
    put_u16(out, nt);
    put_u16(out, 128);
    put_u16(out, 3);
    put_u16(out, static_cast<std::uint16_t>(nt * 16 - 128));
    std::uint32_t offset = static_cast<std::uint32_t>(12 + nt * 16);
    for (const auto& t : tables) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(t.tag[i]));
        put_u32(out, 0);
        put_u32(out, offset);
        put_u32(out, static_cast<std::uint32_t>(t.data.size()));
        offset += static_cast<std::uint32_t>((t.data.size() + 3) & ~std::size_t{3});
    }
    for (const auto& t : tables) {
        out.insert(out.end(), t.data.begin(), t.data.end());
        while (out.size() % 4 != 0) out.push_back(0);
    }
    return out;
}

std::string strip_run_fields(std::string json) {
    json = std::regex_replace(json, std::regex(R"("seconds": [0-9.eE+-]+,)"), "\"seconds\": 0,");
    json = std::regex_replace(json, std::regex(R"("threads": [0-9]+,)"), "\"threads\": 0,");
    return json;
}

#endif  // HD_HAS_OUTLINE_FONTS

}  // namespace

TEST_CASE("kicad_unescape_string matches KiCad 10.0.9 escapes", "[text][outline_font]") {
    CHECK(kicad_unescape_string("") == "");
    CHECK(kicad_unescape_string("ab") == "ab");
    CHECK(kicad_unescape_string("{dblquote}{quote}{lt}{gt}{backslash}{slash}{bar}") == "\"'<>\\/|");
    CHECK(kicad_unescape_string("{comma}{colon}{space}{dollar}{tab}{return}{brace}") == ",: $\t\n{");
    CHECK(kicad_unescape_string("{unknown}") == "{unknown}");
    CHECK(kicad_unescape_string("a{unclosed") == "a{unclosed");
    CHECK(kicad_unescape_string("~{a{space}b}") == "~{a b}");
    CHECK(kicad_unescape_string("${VAR}") == "${VAR}");
    CHECK(kicad_unescape_string("^{2}") == "^{2}");
    CHECK(kicad_unescape_string("_{1}") == "_{1}");
    CHECK(kicad_unescape_string("{nested{space}x}") == "{nested x}");
}

TEST_CASE("Multi-outline thin_glyph checks combined outlines and holes", "[text][outline_font]") {
    auto rect = [](std::int32_t x0, std::int32_t y0, std::int32_t x1, std::int32_t y1) {
        return polyset::Region{{{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}, {}};
    };
    CHECK_FALSE(polyset::thin_glyph(PolySet{}, 80000));
    // Two wide rectangles ('i' stem and dot): both survive 60 um minimum.
    PolySet wide_i = {rect(0, 0, 200000, 600000), rect(0, 700000, 200000, 900000)};
    CHECK_FALSE(polyset::thin_glyph(wide_i, 60000));
    // Thin dot disappears at 60 um minimum -> outline count drops from 2 to 1 -> thin.
    PolySet thin_dot = {rect(0, 0, 200000, 600000), rect(0, 700000, 40000, 740000)};
    CHECK(polyset::thin_glyph(thin_dot, 60000));
}

TEST_CASE("Board reader stores text box geometry, margins, line spacing, and unverified cache", "[text][outline_font]") {
    const Board b = make_text_board(R"(
        (gr_text_box "A B" (start 1 2) (end 11 7) (margins 0.5 0.6 0.7 0.8) (layer F.SilkS) (uuid b1)
          (effects (font (face "TestMono") (size 1 1) (line_spacing 1.25)))
          (render_cache "A B" 0 (polygon (pts (xy 1 2) (xy 2 2) (xy 2 3) (xy 1 3)))))
        (gr_text_box "P" (pts (xy 0 0) (xy 5 0) (xy 5 5) (xy 0 5)) (angle 45) (stroke (width 0.2)) (layer F.SilkS) (uuid b2)
          (effects (font (face "TestMono") (size 1 1))))
        (footprint "L:F" (layer F.Cu) (at 10 20 30)
          (fp_text_box "FP" (start 0 0) (end 4 2) (angle 15) (layer F.SilkS) (uuid b3)
            (effects (font (face "TestMono") (size 1 1))))))");
    REQUIRE(b.texts.size() == 3);
    CHECK(b.texts[0].line_spacing == 1.25);
    CHECK(b.texts[0].has_box_geom);
    CHECK_FALSE(b.texts[0].box_is_poly);
    CHECK(b.texts[0].margin_left == 500000);
    CHECK(b.texts[0].margin_bottom == 800000);
    CHECK(b.texts[0].glyphs.empty());
    REQUIRE(b.texts[0].unverified_cache.has_value());
    CHECK(b.texts[0].unverified_cache->text == "A B");
    CHECK(b.texts[1].box_is_poly);
    CHECK(b.texts[1].box_pts.size() == 4);
    CHECK(b.texts[1].margin_left == 850000);  // round(0.2/2) + round(1*0.75) = 0.85 mm
    CHECK(b.texts[2].box_is_poly);
    CHECK(b.texts[2].box_angle == 45.0);
}

TEST_CASE("CLI rejects invalid outline font syntax and reports build capability", "[cli][outline_font]") {
    auto run_args = [](std::vector<std::string> args) {
        std::ostringstream o, e;
        int rc = run_cli(args, o, e);
        return std::tuple{rc, o.str(), e.str()};
    };
    for (const auto& bad : std::vector<std::vector<std::string>>{
             {"--input", "x", "--font"},
             {"--input", "x", "--font", "NoEquals"},
             {"--input", "x", "--font", "=path.ttf"},
             {"--input", "x", "--font", "Face="},
             {"--input", "x", "--font-file"},
             {"--input", "x", "--font-dir"},
         }) {
        auto [rc, out, err] = run_args(bad);
        CHECK(rc == kExitUsage);
    }
#ifndef HD_HAS_OUTLINE_FONTS
    CHECK_FALSE(has_outline_font_support());
    {
        OutlineFontRenderer empty_r(FontOptions{});
        CHECK_FALSE(empty_r.pool_contains_file("unused"));
        bool used_cache = true;
        CHECK_FALSE(empty_r.render_text(Text{}, &used_cache).has_value());
        CHECK_FALSE(used_cache);
    }
    {
        FontOptions opts;
        opts.use_fontconfig = true;
        CHECK_THROWS_AS(OutlineFontRenderer(opts), std::runtime_error);
    }
    for (const auto& opt : std::vector<std::vector<std::string>>{
             {"--input", "x", "--font", "Arial=a.ttf"},
             {"--input", "x", "--font-file", "a.ttf"},
             {"--input", "x", "--font-dir", "."},
             {"--input", "x", "--fontconfig"},
         }) {
        auto [rc, out, err] = run_args(opt);
        CHECK(rc == kExitUsage);
        CHECK_THAT(err, ContainsSubstring("HD_OUTLINE_FONTS=ON"));
    }
#else
    CHECK(has_outline_font_support());
#endif
}

#ifdef HD_HAS_OUTLINE_FONTS

TEST_CASE("Exact font files accept both English family names", "[text][outline_font]") {
    // As in Lato-Medium.ttf, names 1 and 16 have the same language.
    const auto font = write_font_bytes("aliases/TestSans-Medium.ttf",
        build_ttf("TestSans Medium", "Regular", false, false, 500, test_glyphs(40), "TestSans"));
    const Board b = make_text_board(R"(
        (gr_text "I" (at 10 10) (layer F.SilkS) (uuid a) (effects (font (face "TestSans") (size 1 1))))
        (gr_text "I" (at 10 20) (layer F.SilkS) (uuid b) (effects (font (face "TestSans Medium") (size 1 1))))
        (gr_text "I" (at 10 30) (layer F.SilkS) (uuid c) (effects (font (face "TestSan") (size 1 1)))))");
    DrcOptions opt;
    opt.fonts.font_files = {font.string()};
    const auto result = run_drc(b, Rules{}, opt);
    CHECK(result.text_thickness_unchecked == 1);
    CHECK(result.text_thickness_unchecked_uuids == std::vector<std::string>{"c"});
    REQUIRE(result.violations.size() == 2);
    for (const auto& v : result.violations) {
        CHECK(v.type == vt::kTextThickness);
        CHECK(b.texts.at(v.items.at(0).index).uuid != "c");
    }
}

TEST_CASE("CLI refuses to replace a font input with a report", "[cli][outline_font]") {
    const auto pcb = hd::test::write_tmp("protect_font.kicad_pcb", hd::test::Pcb{}.str());
    const auto bytes = build_ttf("Protected", "Regular", false, false, 400, test_glyphs(40));
    const auto font = write_font_bytes("protected/Protected.ttf", bytes);
    const auto first = write_font_bytes("protected/First.ttf", bytes);
    const auto report = font.parent_path() / "." / font.filename();
    const auto before = hd::test::read_file(font);
    REQUIRE(before.size() == bytes.size());
    for (const auto& flags : std::vector<std::vector<std::string>>{
             {"--font", "First=" + first.string(), "--font", "Protected=" + font.string()},
             {"--font-file", first.string(), "--font-file", font.string()},
             {"--font-dir", font.parent_path().string()}}) {
        CAPTURE(flags);
        std::vector<std::string> args = {"--input", pcb.string(), "--no-project", "--report", report.string()};
        args.insert(args.end(), flags.begin(), flags.end());
        std::ostringstream out, err;
        CHECK(run_cli(args, out, err) == kExitUsage);
        CHECK_THAT(err.str(), ContainsSubstring("--report must not name an input font"));
        CHECK(hd::test::read_file(font) == before);
    }
    const auto other = hd::test::write_tmp("protected/report.json", "old report");
    std::ostringstream out, err;
    CHECK(run_cli({"--input", pcb.string(), "--no-project", "--font-dir", font.parent_path().string(),
                   "--report", other.string()}, out, err) == kExitClean);
    CHECK_THAT(hd::test::read_file(other), ContainsSubstring("\"violations\":"));
    CHECK(run_cli({"--input", pcb.string(), "--no-project", "--font-dir", (font / "missing").string(),
                   "--report", other.string()}, out, err) == kExitError);
    CHECK_THAT(err.str(), ContainsSubstring("outline font directory not found"));
}

TEST_CASE("Exact font files render outline glyphs, styles, curves, and fail closed", "[text][outline_font]") {
    const fs::path reg_ttf = write_font_bytes("fonts/TestMono-Regular.ttf",
                                              build_ttf("TestMono", "Regular", false, false, 400, test_glyphs(40)));
    const fs::path bold_ttf = write_font_bytes("fonts/TestMono-Bold.ttf",
                                               build_ttf("TestMono", "Bold", true, false, 700, test_glyphs(250)));
    const fs::path ital_ttf = write_font_bytes("fonts/TestMono-Italic.ttf",
                                               build_ttf("TestMono", "Italic", false, true, 400, test_glyphs(40)));
    const fs::path bital_ttf = write_font_bytes("fonts/TestMono-BoldItalic.ttf",
                                                build_ttf("TestMono", "Bold Italic", true, true, 700, test_glyphs(250)));
    const fs::path other_ttf = write_font_bytes("fonts/TestOther-Regular.ttf",
                                                build_ttf("TestOther", "Regular", false, false, 400, test_glyphs(40)));
    const fs::path semi_ttf = write_font_bytes("fonts/TestSemi-SemiBold.ttf",
                                               build_ttf("TestSemi", "SemiBold Oblique", false, true, 600, test_glyphs(250)));
    const fs::path heavy_ttf = write_font_bytes("fonts/TestHeavy-Black.ttf",
                                                build_ttf("TestHeavy", "Heavy", true, false, 900, test_glyphs(250)));
    const fs::path cubic_otf = write_font_bytes("fonts/TestCubic-Regular.otf", build_cubic_otf("TestCubic"));

    // 1. Exact --font-file: thin 'I' fails, thick 'H', 'O', 'C', 'W' pass; empty/space pass;
    //    multi-outline 'i' passes; missing family fails closed without cross-family substitution.
    {
        const Board b = make_text_board(R"(
            (gr_text "I" (at 10 10 0) (layer F.SilkS) (uuid thin) (effects (font (face "TestMono") (size 1 1))))
            (gr_text "H O C W i" (at 10 15 45) (layer F.SilkS) (uuid thick) (effects (font (face "TestMono") (size 1 1))))
            (gr_text "   " (at 10 20 90) (layer F.SilkS) (uuid spaces) (effects (font (face "TestMono") (size 1 1))))
            (gr_text "" (at 10 25 180) (layer B.SilkS) (uuid empty) (effects (font (face "TestMono") (size 1 1)) (justify mirror)))
            (gr_text "H" (at 10 30 270) (layer F.SilkS) (uuid missing) (effects (font (face "NoSuchFont") (size 1 1)))))");
        DrcOptions opt;
        opt.fonts.font_files = {reg_ttf.string()};
        const DrcResult res = run_drc(b, Rules{}, opt);
        CHECK(res.text_thickness_unchecked == 1);  // NoSuchFont rejected (no silent substitution)
        REQUIRE(res.violations.size() == 1);
        CHECK(b.texts[res.violations[0].items[0].index].uuid == "thin");
        CHECK(res.violations[0].type == vt::kTextThickness);
    }

    // 2. Real styles (Regular, Bold, Italic, Bold Italic) vs synthetic styles (missing Bold/Italic/Bold+Italic).
    {
        const Board b = make_text_board(R"(
            (gr_text "I" (at 10 10) (layer F.SilkS) (uuid r) (effects (font (face "TestMono") (size 1 1))))
            (gr_text "I" (at 10 15) (layer F.SilkS) (uuid b) (effects (font (face "TestMono") (size 1 1) (bold yes))))
            (gr_text "I" (at 10 20) (layer F.SilkS) (uuid it) (effects (font (face "TestMono") (size 1 1) (italic yes))))
            (gr_text "I" (at 10 25) (layer F.SilkS) (uuid bi) (effects (font (face "TestMono") (size 1 1) (bold yes) (italic yes)))))");
        // With all four style files: Bold and BoldItalic use thick_w=250 -> pass! Regular & Italic fail.
        DrcOptions opt_full;
        opt_full.fonts.font_files = {reg_ttf.string(), bold_ttf.string(), ital_ttf.string(), bital_ttf.string()};
        const DrcResult res_full = run_drc(b, Rules{}, opt_full);
        CHECK(res_full.text_thickness_unchecked == 0);
        CHECK(res_full.violations.size() == 2);

        // With ONLY Regular file: Bold, Italic, Bold+Italic trigger synthetic bold / synthetic italic.
        DrcOptions opt_synth;
        opt_synth.fonts.font_files = {reg_ttf.string()};
        const DrcResult res_synth = run_drc(b, Rules{}, opt_synth);
        CHECK(res_synth.text_thickness_unchecked == 0);
        CHECK(res_synth.violations.size() >= 2);
    }

    // 3. Explicit --font FACE=FILE mapping (including substitute family & case-insensitive lookup),
    //    style keywords (SemiBold/Oblique/Heavy, "Bold" in face name), and --font-dir.
    {
        const Board b = make_text_board(R"(
            (gr_text "I" (at 10 10) (layer F.SilkS) (uuid sub_bold) (effects (font (face "MappedAlias") (size 1 1) (bold yes))))
            (gr_text "I" (at 10 15) (layer F.SilkS) (uuid semi) (effects (font (face "TestSemi") (size 1 1) (bold yes) (italic yes))))
            (gr_text "I" (at 10 20) (layer F.SilkS) (uuid heavy) (effects (font (face "TestHeavy") (size 1 1) (bold yes))))
            (gr_text "I" (at 10 25) (layer F.SilkS) (uuid name_bold) (effects (font (face "TestMono Bold") (size 1 1)))))");
        DrcOptions opt;
        opt.fonts.face_files = {{"mappedalias", other_ttf.string()}, {"testmono bold", bold_ttf.string()}};
        opt.fonts.font_dirs = {(fs::path(HD_TEST_TMP) / "fonts").string()};
        const DrcResult res = run_drc(b, Rules{}, opt);
        CHECK(res.text_thickness_unchecked == 0);
        // sub_bold maps to TestOther (thin_w=40, substitute so no fake bold) -> fails;
        // semi, heavy, name_bold use thick_w=250 -> pass!
        REQUIRE(res.violations.size() == 1);
        CHECK(b.texts[res.violations[0].items[0].index].uuid == "sub_bold");
    }

    // 4. Cubic Bezier OpenType CFF (.otf) font (PostScript orientation, 0/1/2 inflections).
    {
        const Board b = make_text_board(R"(
            (gr_text "S" (at 10 10 0) (layer F.SilkS) (uuid s_thick) (effects (font (face "TestCubic") (size 1.5 1.5))))
            (gr_text "I" (at 10 20 30) (layer F.SilkS) (uuid i_thin) (effects (font (face "TestCubic") (size 1 1)))))");
        DrcOptions opt;
        opt.fonts.font_files = {cubic_otf.string()};
        const DrcResult res = run_drc(b, Rules{}, opt);
        CHECK(res.text_thickness_unchecked == 0);
        REQUIRE(res.violations.size() == 1);
        CHECK(b.texts[res.violations[0].items[0].index].uuid == "i_thin");
    }

    // 5. All text kinds, markup, escapes, tabs, LinebreakText, render_cache keep vs regenerate,
    //    rotated boxes in all quadrants, footprint text/box, table cell, leader, dimension, variables.
    {
        const Board b = make_text_board(R"(
            (gr_text "H{space}H{tab}H{return}H^{H}_{H}~{H} http://x.y ^{unclosed ~{a{id}b}"
              (at 10 10 0) (layer F.SilkS) (uuid markup)
              (effects (font (face "TestMono") (size 1.5 1.5)) (justify left top)))
            (gr_text "H\nH" (at 10 20 0) (layer F.SilkS) (uuid right_bot)
              (effects (font (face "TestMono") (size 1.5 1.5)) (justify right bottom)))
            (gr_text_box "H  H  I" (start 10 30) (end 13 40) (margins 0.2 0.2 0.2 0.2) (layer F.SilkS) (uuid wrap_fail)
              (effects (font (face "TestMono") (size 1 1))))
            (gr_text_box "I I" (start 10 45) (end 25 55) (margins 0.2 0.2 0.2 0.2) (layer F.SilkS) (uuid cache_keep)
              (effects (font (face "TestMono") (size 1 1)))
              (render_cache "I I" 0 (polygon (pts (xy 11 46) (xy 13 46) (xy 13 48) (xy 11 48)))))
            (gr_text_box "I I" (start 10 60) (end 25 70) (margins 0.2 0.2 0.2 0.2) (layer F.SilkS) (uuid cache_stale)
              (effects (font (face "TestMono") (size 1 1)))
              (render_cache "I\nI" 0 (polygon (pts (xy 11 61) (xy 13 61) (xy 13 63) (xy 11 63)))))
            (gr_text_box "H ~{H H} ^{H} _{H}" (pts (xy 40 10) (xy 50 15) (xy 45 25) (xy 35 20)) (angle 30) (layer F.SilkS) (uuid q1)
              (effects (font (face "TestMono") (size 1 1)) (justify left top)))
            (gr_text_box "H" (pts (xy 40 30) (xy 50 35) (xy 45 45) (xy 35 40)) (angle 120) (layer F.SilkS) (uuid q2)
              (effects (font (face "TestMono") (size 1 1)) (justify right bottom)))
            (gr_text_box "H" (pts (xy 40 50) (xy 50 55) (xy 45 65) (xy 35 60)) (angle 210) (layer B.SilkS) (uuid q3)
              (effects (font (face "TestMono") (size 1 1)) (justify left center mirror)))
            (gr_text_box "H" (pts (xy 40 70) (xy 50 75) (xy 45 85) (xy 35 80)) (angle 300) (layer B.SilkS) (uuid q4)
              (effects (font (face "TestMono") (size 1 1)) (justify right top mirror)))
            (gr_text_box "H" (start 60 10) (end 70 20) (angle 90) (layer F.SilkS) (uuid c90)
              (effects (font (face "TestMono") (size 1 1)) (justify center top)))
            (gr_text_box "H" (start 60 25) (end 70 35) (angle 180) (layer F.SilkS) (uuid c180)
              (effects (font (face "TestMono") (size 1 1)) (justify center bottom)))
            (gr_text_box "H" (start 60 40) (end 70 50) (angle 270) (layer F.SilkS) (uuid c270)
              (effects (font (face "TestMono") (size 1 1)) (justify left bottom)))
            (footprint "L:F" (layer F.Cu) (at 80 20 90)
              (property "Reference" "H" (at 0 0 180) (layer F.SilkS) (uuid fp_ref)
                (effects (font (face "TestMono") (size 1 1))))
              (fp_text user "I" (at 0 3 -120) (layer F.SilkS) (uuid fp_t)
                (effects (font (face "TestMono") (size 1 1))))
              (fp_text_box "H" (start 0 5) (end 8 10) (layer F.SilkS) (uuid fp_box)
                (effects (font (face "TestMono") (size 1 1)))))
            (table (layer F.SilkS)
              (cells (table_cell "I" (start 80 40) (end 90 50) (layer F.SilkS) (uuid cell_thin)
                (effects (font (face "TestMono") (size 1 1))))))
            (dimension (type leader) (layer F.SilkS) (uuid ldr) (pts (xy 80 60) (xy 90 60))
              (gr_text "I" (at 92 60) (layer F.SilkS) (uuid ldr_t)
                (effects (font (face "TestMono") (size 1 1)))))
            (dimension (type aligned) (layer F.SilkS) (uuid dim) (pts (xy 80 70) (xy 90 70))
              (gr_text "10" (at 85 72) (layer F.SilkS) (uuid dim_t)
                (effects (font (face "TestMono") (size 1 1)))))
            (gr_text "${LAYER}" (at 80 80) (layer F.SilkS) (uuid var_t) (effects (font (face "TestMono") (size 1 1))))
            (gr_text "%V" (at 80 85) (layer F.SilkS) (uuid legacy_v) (effects (font (face "TestMono") (size 1 1))))
            (gr_text "<<<ESC_DOLLAR:X}" (at 80 90) (layer F.SilkS) (uuid esc_d) (effects (font (face "TestMono") (size 1 1)))))");
        DrcOptions opt;
        opt.fonts.font_files = {reg_ttf.string()};
        const DrcResult res = run_drc(b, Rules{}, opt);
        // A leader and a dimension both need formatted text. Neither can use the saved gr_text.
        // ldr_t, dim_t, var_t and legacy_v are unchecked.
        CHECK(res.text_thickness_unchecked == 4);
        std::vector<std::string> hit_uuids;
        for (const auto& v : res.violations)
            if (v.type == vt::kTextThickness) hit_uuids.push_back(b.texts[v.items[0].index].uuid);
        std::sort(hit_uuids.begin(), hit_uuids.end());
        // cache_keep kept its thick saved rectangle (passes!); cache_stale regenerated 'I' (fails!).
        CHECK(hit_uuids == std::vector<std::string>{"cache_stale", "cell_thin", "fp_t", "wrap_fail"});
    }

    // 6. Error handling: missing file, corrupt file, missing directory.
    {
        FontOptions bad;
        bad.font_files = {(fs::path(HD_TEST_TMP) / "fonts/does_not_exist.ttf").string()};
        CHECK_THROWS_AS(OutlineFontRenderer(bad), std::runtime_error);

        const fs::path corrupt = hd::test::write_tmp("fonts/corrupt.ttf", "not a valid truetype font");
        FontOptions bad_corrupt;
        bad_corrupt.font_files = {corrupt.string()};
        CHECK_THROWS_AS(OutlineFontRenderer(bad_corrupt), std::runtime_error);

        FontOptions bad_map;
        bad_map.face_files = {{"TestMono", corrupt.string()}};
        CHECK_THROWS_AS(OutlineFontRenderer(bad_map), std::runtime_error);

        FontOptions bad_dir;
        bad_dir.font_dirs = {(fs::path(HD_TEST_TMP) / "fonts/no_such_dir").string()};
        CHECK_THROWS_AS(OutlineFontRenderer(bad_dir), std::runtime_error);
    }

    // 7. CLI integration, error exit code 1, incomplete exit code 3, and 1 vs 8 thread determinism.
    {
        const fs::path pcb = hd::test::write_tmp(
            "outline_cli.kicad_pcb",
            R"((kicad_pcb (version 20241229)
              (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user))
              (gr_rect (start 0 0) (end 40 40) (fill no) (layer Edge.Cuts))
              (gr_text "I" (at 10 10) (layer F.SilkS) (uuid u1) (effects (font (face "TestMono") (size 1 1))))
              (gr_text "H" (at 10 20) (layer F.SilkS) (uuid u2) (effects (font (face "TestMono") (size 1 1))))))");
        std::ostringstream o1, e1, o8, e8;
        const int rc1 = run_cli({"--input", pcb.string(), "--no-project", "--font-file", reg_ttf.string(),
                                 "--threads", "1", "--report", "-"},
                                o1, e1);
        const int rc8 = run_cli({"--input", pcb.string(), "--no-project", "--font-file", reg_ttf.string(),
                                 "--threads", "8", "--report", "-"},
                                o8, e8);
        CHECK(rc1 == kExitViolations);
        CHECK(rc8 == kExitViolations);
        CHECK(strip_run_fields(o1.str()) == strip_run_fields(o8.str()));
        CHECK_THAT(o1.str(), ContainsSubstring("\"complete\": true"));
        CHECK_THAT(o1.str(), ContainsSubstring("\"text_thickness_unchecked\": 0"));

        // Corrupt font via CLI -> exit 1 (kExitError).
        const fs::path corrupt = hd::test::write_tmp("fonts/corrupt_cli.ttf", "broken");
        std::ostringstream oe, ee;
        CHECK(run_cli({"--input", pcb.string(), "--no-project", "--font", "TestMono=" + corrupt.string()}, oe, ee) ==
              kExitError);
        CHECK_THAT(ee.str(), ContainsSubstring("cannot load outline font file"));

        // Unmatched font in --font-file -> fail closed (exit 3 when no other violations).
        const fs::path pcb_miss = hd::test::write_tmp(
            "outline_miss.kicad_pcb",
            R"((kicad_pcb (version 20241229)
              (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user))
              (gr_rect (start 0 0) (end 40 40) (fill no) (layer Edge.Cuts))
              (gr_text "H" (at 10 10) (layer F.SilkS) (uuid u1) (effects (font (face "UnknownFace") (size 1 1))))))");
        std::ostringstream om, em;
        CHECK(run_cli({"--input", pcb_miss.string(), "--no-project", "--font-file", reg_ttf.string(), "--report", "-"},
                      om, em) == kExitIncomplete);
        CHECK_THAT(om.str(), ContainsSubstring("\"complete\": false"));
        CHECK_THAT(om.str(), ContainsSubstring("\"text_thickness_unchecked\": 1"));
        CHECK_THAT(om.str(), ContainsSubstring("\"text_thickness_unchecked_uuids\": [\"u1\"]"));

        // --fontconfig runs cleanly via CLI and API.
        std::ostringstream ofc, efc;
        const int rcfc = run_cli({"--input", pcb_miss.string(), "--no-project", "--fontconfig", "--report", "-"},
                                 ofc, efc);
        CHECK((rcfc == kExitClean || rcfc == kExitViolations || rcfc == kExitIncomplete));
    }

    // 8. Regression tests for Codex review findings:
    //    (a) O(1) rotation normalization on huge angles (1e300, -1e300)
    //    (b) O(n) markup parser on deeply nested unclosed '^{' (26 and 100 levels)
    //    (c) Checked 32-bit placement arithmetic on huge sizes/line_spacing/offsets (over, wide, far)
    //    (d) Exact family matching in isolated --font-file / --font-dir (reject prefix "TestMon" vs "TestMono")
    {
        // (a) Huge angle on fp_text with keep_upright must not stall.
        const Board b_rot = make_text_board(R"(
            (footprint "T" (layer F.Cu) (at 0 0)
              (fp_text user "I" (at 12 5 1e300) (layer F.SilkS) (uuid r1) (effects (font (face "TestMono") (size 1 1))))
              (fp_text user "H" (at 12 10 -1e300) (layer F.SilkS) (uuid r2) (effects (font (face "TestMono") (size 1 1))))))");
        DrcOptions opt;
        opt.fonts.font_files = {reg_ttf.string()};
        const DrcResult res_rot = run_drc(b_rot, Rules{}, opt);
        CHECK(res_rot.text_thickness_unchecked == 0);
        REQUIRE(res_rot.violations.size() == 1);
        CHECK(b_rot.texts[res_rot.violations[0].items[0].index].uuid == "r1");

        // (b) 26 and 100 unclosed '^{' must finish in linear time and match PEGTL semantics.
        std::string open26, open100;
        for (int i = 0; i < 26; ++i) open26 += "^{";
        open26 += "I";
        for (int i = 0; i < 100; ++i) open100 += "^{";
        open100 += "H^{I}H";
        const Board b_open = make_text_board(
            "(gr_text \"" + open26 + "\" (at 12 5 0) (layer F.SilkS) (uuid o26) (effects (font (face \"TestMono\") (size 1 1))))"
            "(gr_text \"" + open100 + "\" (at 12 10 0) (layer F.SilkS) (uuid o100) (effects (font (face \"TestMono\") (size 1 1))))");
        const DrcResult res_open = run_drc(b_open, Rules{}, opt);
        CHECK(res_open.text_thickness_unchecked == 0);
        CHECK(res_open.violations.size() == 2);

        // (c) Placement overflows (over, wide, far) must fail closed without UB.
        const Board b_over = make_text_board(R"(
            (gr_text "I" (at 12 5 0) (layer F.SilkS) (uuid over) (effects (font (face "TestMono") (size 250 250) (line_spacing 10))))
            (gr_text "WWWWWWWWWWWWWWWWWWWW" (at 12 5 0) (layer F.SilkS) (uuid wide) (effects (font (face "TestMono") (size 250 250))))
            (gr_text "WW" (at 2100 5 0) (layer F.SilkS) (uuid far) (effects (font (face "TestMono") (size 100 100)))))");
        const DrcResult res_over = run_drc(b_over, Rules{}, opt);
        CHECK(res_over.text_thickness_unchecked == 3);
        CHECK(res_over.violations.empty());

        // (d) Cross-family prefix ("TestMon" vs "TestMono") must be rejected in isolated --font-file and --font-dir.
        const Board b_pfx = make_text_board(R"(
            (gr_text "I" (at 12 5 0) (layer F.SilkS) (uuid pfx) (effects (font (face "TestMon") (size 1 1)))))");
        const DrcResult res_pfx = run_drc(b_pfx, Rules{}, opt);
        CHECK(res_pfx.text_thickness_unchecked == 1);
        CHECK(res_pfx.violations.empty());
        DrcOptions opt_dir;
        opt_dir.fonts.font_dirs = {(fs::path(HD_TEST_TMP) / "fonts").string()};
        const DrcResult res_pfx_dir = run_drc(b_pfx, Rules{}, opt_dir);
        CHECK(res_pfx_dir.text_thickness_unchecked == 1);
        CHECK(res_pfx_dir.violations.empty());

        // (e) A full turn differs from zero in a render_cache. The two middle
        // boxes in each column must regenerate, as must the rotated plain text.
        const Board angles = load_board(fs::path(HD_TEST_KICAD) / "glyph_angles.kicad_pcb");
        REQUIRE(angles.texts.size() == 9);
        Rules rules;
        rules.min_text_thickness = 300000;
        DrcOptions mapped;
        mapped.fonts.face_files = {{"Arial", reg_ttf.string()}};
        const auto result = run_drc(angles, rules, mapped);
        CHECK(result.text_thickness_unchecked == 0);
        std::vector<int> hits;
        for (const auto& v : result.violations) {
            REQUIRE(v.type == vt::kTextThickness);
            REQUIRE(v.items.size() == 1);
            hits.push_back(v.items.front().index);
        }
        std::sort(hits.begin(), hits.end());
        CHECK(hits == std::vector<int>{1, 2, 5, 6, 8});
    }

    // 9. Deterministic in-process fuzz over markup, unescaping, extreme geometry, and LinebreakText.
    {
        FontOptions opts;
        opts.font_files = {reg_ttf.string()};
        OutlineFontRenderer renderer(opts);
        std::mt19937 rng(20261227);
        const std::string chars = "^{}_~ \t\nIHOWiC{}abc123:/";
        static constexpr double kVals[] = {1e3, 1e6, 2.5e8, 2.1e9, -2.1e9};
        static constexpr double kAngs[] = {0, 37, 90, 180, 270, -120, 1e300, -1e300};
        static constexpr double kSp[] = {0.0, 1.0, 10.0, 500.0};
        for (int iter = 0; iter < 400; ++iter) {
            std::string s;
            const std::size_t len = rng() % 64;
            s.reserve(len);
            for (std::size_t j = 0; j < len; ++j) s.push_back(chars[rng() % chars.size()]);
            CHECK(kicad_unescape_string(s) == kicad_unescape_string(s));
            Text t;
            t.kind = (rng() & 1) ? Text::Box : Text::Plain;
            t.outline = true;
            t.font = "TestMono";
            t.bold = (rng() & 2) != 0;
            t.italic = (rng() & 4) != 0;
            t.mirrored = (rng() & 8) != 0;
            t.footprint = (rng() & 16) ? 0 : -1;
            t.keep_upright = (rng() & 32) != 0;
            t.value = s;
            t.width = kVals[rng() % 3];
            t.height = kVals[rng() % 3];
            t.at = {kVals[rng() % 5], kVals[rng() % 5]};
            t.angle = kAngs[rng() % 8];
            t.box_angle = kAngs[rng() % 8];
            t.line_spacing = kSp[rng() % 4];
            if (t.kind == Text::Box) {
                t.has_box_geom = true;
                t.box_start = t.at;
                t.box_end = {t.at.x + kVals[rng() % 3], t.at.y + kVals[rng() % 3]};
                t.margin_left = t.margin_right = t.margin_top = t.margin_bottom = kVals[rng() % 2];
            }
            try {
                bool c = false;
                (void)renderer.render_text(t, &c);
            } catch (const std::runtime_error&) {
            }
        }
    }
}

#endif  // HD_HAS_OUTLINE_FONTS
