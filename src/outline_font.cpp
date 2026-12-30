// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9 outline-font pipeline: Fontconfig resolution, HarfBuzz shaping,
// FreeType outline loading at 1152 dpi, synthetic bold/italic, Bezier curve
// flattening, placement/mirroring/rotation, hole containment, markup parsing,
// and LinebreakText. Compiled only when -DHD_OUTLINE_FONTS=ON; otherwise a
// fail-closed stub with zero external dependencies.

#include "hd/outline_font.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#ifdef HD_HAS_OUTLINE_FONTS
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include <hb-ft.h>
#include <hb.h>
#endif

namespace hd {

namespace {

std::string unescape_impl(std::string_view src, int depth) {
    // Port of KiCad 10.0.9 UnescapeString (common/string_utils.cpp), with a
    // recursion cap so deeply nested braces in untrusted input cannot overflow the stack.
    if (src.size() <= 2 || depth >= 64) return std::string(src);
    std::string out;
    out.reserve(src.size());
    char prev = 0;
    char ch = 0;
    for (std::size_t i = 0; i < src.size(); ++i) {
        prev = ch;
        ch = src[i];
        if (ch == '{') {
            std::string token;
            int brace_depth = 1;
            bool terminated = false;
            for (i = i + 1; i < src.size(); ++i) {
                ch = src[i];
                if (ch == '{') ++brace_depth;
                else if (ch == '}') --brace_depth;
                if (brace_depth <= 0) {
                    terminated = true;
                    break;
                }
                token.push_back(ch);
            }
            if (!terminated) {
                out.push_back('{');
                out += unescape_impl(token, depth + 1);
            } else if (prev == '$' || prev == '~' || prev == '^' || prev == '_') {
                out.push_back('{');
                out += unescape_impl(token, depth + 1);
                out.push_back('}');
            } else if (token == "dblquote") out.push_back('"');
            else if (token == "quote") out.push_back('\'');
            else if (token == "lt") out.push_back('<');
            else if (token == "gt") out.push_back('>');
            else if (token == "backslash") out.push_back('\\');
            else if (token == "slash") out.push_back('/');
            else if (token == "bar") out.push_back('|');
            else if (token == "comma") out.push_back(',');
            else if (token == "colon") out.push_back(':');
            else if (token == "space") out.push_back(' ');
            else if (token == "dollar") out.push_back('$');
            else if (token == "tab") out.push_back('\t');
            else if (token == "return") out.push_back('\n');
            else if (token == "brace") out.push_back('{');
            else {
                out.push_back('{');
                out += unescape_impl(token, depth + 1);
                out.push_back('}');
            }
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

}  // namespace

std::string kicad_unescape_string(std::string_view src) { return unescape_impl(src, 0); }

#ifndef HD_HAS_OUTLINE_FONTS

bool has_outline_font_support() { return false; }

struct OutlineFontRenderer::Impl {};

OutlineFontRenderer::OutlineFontRenderer(const FontOptions& opts) {
    if (opts.enabled())
        throw std::runtime_error("outline font rendering requires a build with -DHD_OUTLINE_FONTS=ON");
}

OutlineFontRenderer::~OutlineFontRenderer() = default;

bool OutlineFontRenderer::pool_contains_file(const std::string&) const { return false; }

std::optional<std::vector<PolySet>> OutlineFontRenderer::render_text(const Text&, bool* out_use_saved_cache) const {
    if (out_use_saved_cache) *out_use_saved_cache = false;
    return std::nullopt;
}

#else  // HD_HAS_OUTLINE_FONTS

bool has_outline_font_support() { return true; }

namespace {

namespace fs = std::filesystem;

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

constexpr double kPi = std::numbers::pi;
constexpr int kFaceSizeBase = 16;
constexpr double kOutlineFontSizeCompensation = 1.4;
constexpr int kCharSizeScaler = 64;
constexpr int kGlyphDefaultDpi = 72;
constexpr int kGlyphResolution = 1152;
constexpr double kGlyphSizeScaler = static_cast<double>(kGlyphDefaultDpi) / static_cast<double>(kGlyphResolution);
constexpr double kSubscriptSuperscriptSize = 0.64;
constexpr double kSubscriptVerticalOffset = -0.25;
constexpr double kSuperscriptVerticalOffset = 0.45;
constexpr double kFontErrorSize = 2.0;  // ADVANCED_CFG::m_FontErrorSize default in KiCad 10.0.9
constexpr double kInterlinePitch = 1.68;  // KIFONT::METRICS::Default().m_InterlinePitch
constexpr double kTabWidth = 4.0 * 0.6;

constexpr int kStyleSubscript = 1 << 0;
constexpr int kStyleSuperscript = 1 << 1;
constexpr int kStyleItalic = 1 << 2;
constexpr int kStyleBold = 1 << 3;
constexpr int kStyleOverbar = 1 << 4;

int ki_round(double v) {
    const double r = v < 0 ? std::ceil(v - 0.5) : std::floor(v + 0.5);
    if (!std::isfinite(r) || r < INT32_MIN || r > INT32_MAX)
        throw std::overflow_error("outline font coordinate out of 32-bit range");
    return static_cast<int>(r);
}

int checked_trunc_i32(double v) {
    if (!std::isfinite(v)) throw std::overflow_error("outline font coordinate not finite");
    const double t = std::trunc(v);
    if (t < static_cast<double>(INT32_MIN) || t > static_cast<double>(INT32_MAX))
        throw std::overflow_error("outline font coordinate out of 32-bit range");
    return static_cast<int>(t);
}

int checked_i32(std::int64_t v) {
    if (v < INT32_MIN || v > INT32_MAX) throw std::overflow_error("outline font integer overflow");
    return static_cast<int>(v);
}

int checked_add_i32(int a, int b) { return checked_i32(static_cast<std::int64_t>(a) + b); }
int checked_sub_i32(int a, int b) { return checked_i32(static_cast<std::int64_t>(a) - b); }
int checked_mul_i32(int a, int b) { return checked_i32(static_cast<std::int64_t>(a) * b); }
int checked_neg_i32(int a) { return checked_i32(-static_cast<std::int64_t>(a)); }

int face_size() {
    // OUTLINE_FONT::faceSize(): int(16 * 64 * 1.4) == 1433 (truncated to int).
    return static_cast<int>(kFaceSizeBase * kCharSizeScaler * kOutlineFontSizeCompensation);
}

int subscript_size() {
    return ki_round(face_size() * kSubscriptSuperscriptSize);
}

double super_sub_baseline_offset(int style) {
    double offset = 0.0;
    if (style & kStyleSubscript) offset = kSubscriptVerticalOffset;
    else if (style & kStyleSuperscript) offset = kSuperscriptVerticalOffset;
    return -offset * kOutlineFontSizeCompensation;
}

double normalize_360(double deg) {
    double a = std::fmod(deg, 360.0);
    if (a < 0.0) a += 360.0;
    return a == 360.0 ? 0.0 : a;
}

bool is_cardinal(double deg) {
    const double a = normalize_360(deg);
    return a == 0.0 || a == 90.0 || a == 180.0 || a == 270.0;
}

bool is_horizontal(double deg) {
    const double a = normalize_360(deg);
    return a == 0.0 || a == 180.0;
}

// Port of KiCad RotatePoint(double*, double*, double, double, EDA_ANGLE).
void kicad_rotate_point(double& x, double& y, double cx, double cy, double deg) {
    const double ox = x - cx;
    const double oy = y - cy;
    const double a = normalize_360(deg);
    double rx = ox, ry = oy;
    if (a == 0.0) {
        rx = ox;
        ry = oy;
    } else if (a == 90.0) {
        rx = oy;
        ry = -ox;
    } else if (a == 180.0) {
        rx = -ox;
        ry = -oy;
    } else if (a == 270.0) {
        rx = -oy;
        ry = ox;
    } else {
        const double rad = a * (kPi / 180.0);
        const double s = std::sin(rad);
        const double c = std::cos(rad);
        rx = oy * s + ox * c;
        ry = oy * c - ox * s;
    }
    x = rx + cx;
    y = ry + cy;
}

void kicad_rotate_point_int(int& x, int& y, double deg) {
    const double a = normalize_360(deg);
    int rx = x, ry = y;
    if (a == 0.0) {
        rx = x;
        ry = y;
    } else if (a == 90.0) {
        rx = y;
        ry = checked_neg_i32(x);
    } else if (a == 180.0) {
        rx = checked_neg_i32(x);
        ry = checked_neg_i32(y);
    } else if (a == 270.0) {
        rx = checked_neg_i32(y);
        ry = x;
    } else {
        const double rad = a * (kPi / 180.0);
        const double s = std::sin(rad);
        const double c = std::cos(rad);
        rx = ki_round(y * s + x * c);
        ry = ki_round(y * c - x * s);
    }
    x = rx;
    y = ry;
}

// Port of KiCad libs/kimath/src/math/util.cpp int rescale(int, int, int),
// using 128-bit intermediate arithmetic where available to avoid overflow.
std::int64_t kicad_rescale64(std::int64_t num, std::int64_t val, std::int64_t den) {
#if defined(__SIZEOF_INT128__)
    __extension__ typedef __int128 i128;  // (__extension__: not ISO, and said so)
    const i128 n = static_cast<i128>(num) * static_cast<i128>(val);
    const i128 d = static_cast<i128>(den);
    if ((n < 0) ^ (d < 0)) return static_cast<std::int64_t>((n - d / 2) / d);
    return static_cast<std::int64_t>((n + d / 2) / d);
#else
    const long double n = static_cast<long double>(num) * static_cast<long double>(val);
    const long double d = static_cast<long double>(den);
    if ((n < 0) ^ (d < 0)) return static_cast<std::int64_t>((n - d / 2) / d);
    return static_cast<std::int64_t>((n + d / 2) / d);
#endif
}

// Port of KiCad SHAPE_LINE_CHAIN_BASE::PointInside (accuracy == 0).
bool kicad_point_inside(const polyset::Ring& ring, polyset::Point pt) {
    const std::size_t n = ring.size();
    if (n < 3) return false;
    bool inside = false;
    for (std::size_t i = 0; i < n;) {
        const polyset::Point p1 = ring[i++];
        const polyset::Point p2 = ring[i == n ? 0 : i];
        const std::int64_t dy = static_cast<std::int64_t>(p2.y) - p1.y;
        if (dy == 0) continue;
        const std::int64_t dx = static_cast<std::int64_t>(p2.x) - p1.x;
        const std::int64_t d = kicad_rescale64(dx, static_cast<std::int64_t>(pt.y) - p1.y, dy);
        if (((p1.y >= pt.y) != (p2.y >= pt.y)) && (static_cast<std::int64_t>(pt.x) - p1.x < d)) inside = !inside;
    }
    return inside;
}

// ---- KiCad BEZIER_POLY (libs/kimath/src/bezier_curves.cpp) ----

struct Pt2d {
    double x = 0, y = 0;
    Pt2d operator+(Pt2d o) const { return {x + o.x, y + o.y}; }
    Pt2d operator-(Pt2d o) const { return {x - o.x, y - o.y}; }
    Pt2d operator*(double s) const { return {x * s, y * s}; }
    bool operator==(Pt2d o) const { return x == o.x && y == o.y; }
    bool operator!=(Pt2d o) const { return !(*this == o); }
    double dot(Pt2d o) const { return x * o.x + y * o.y; }
    double cross(Pt2d o) const { return x * o.y - y * o.x; }
    double sq_norm() const { return x * x + y * y; }
    double norm() const { return std::hypot(x, y); }
};

double approx_int(double x) {
    constexpr double d = 0.6744897501960817;
    constexpr double d4 = d * d * d * d;
    return x / (1.0 - d + std::pow(d4 + x * x * 0.25, 0.25));
}

double approx_inv_int(double x) {
    constexpr double p = 0.39538816;
    return x * (1.0 - p + std::sqrt(p * p + 0.25 * x * x));
}

struct CubicBezier {
    Pt2d p[4];

    bool is_nan() const {
        for (const auto& q : p)
            if (std::isnan(q.x) || std::isnan(q.y)) return true;
        return false;
    }

    bool is_flat(double max_err) const {
        const Pt2d delta = p[3] - p[0];
        const double delta_sq = delta.sq_norm();
        if (delta_sq == 0.0) return true;
        const Pt2d d21 = p[1] - p[0];
        const Pt2d d31 = p[2] - p[0];
        const double c1 = delta.cross(d21);
        const double c2 = delta.cross(d31);
        const double inv = 1.0 / delta_sq;
        const double d1 = (c1 * c1) * inv;
        const double d2 = (c2 * c2) * inv;
        const double factor = (c1 * c2 > 0.0) ? (3.0 / 4.0) : (4.0 / 9.0);
        const double f2 = factor * factor;
        const double tol = max_err * max_err;
        return d1 * f2 <= tol && d2 * f2 <= tol;
    }

    double third_ctrl_deviation() const {
        const Pt2d delta = p[1] - p[0];
        const double len_sq = delta.sq_norm();
        if (len_sq < 1e-6) return 0.0;
        const double len = std::sqrt(len_sq);
        const double r = (p[1].y - p[0].y) / len;
        const double s = (p[0].x - p[1].x) / len;
        const double u = (p[1].x * p[0].y - p[0].x * p[1].y) / len;
        return std::abs(r * p[2].x + s * p[2].y + u);
    }

    void subdivide(double t, CubicBezier& left, CubicBezier& right) const {
        const Pt2d l1 = p[0] + (p[1] - p[0]) * t;
        const Pt2d tmp = p[1] + (p[2] - p[1]) * t;
        const Pt2d l2 = l1 + (tmp - l1) * t;
        const Pt2d r2 = p[2] + (p[3] - p[2]) * t;
        const Pt2d r1 = tmp + (r2 - tmp) * t;
        const Pt2d shared = l2 + (r1 - l2) * t;
        left.p[0] = p[0];
        left.p[1] = l1;
        left.p[2] = l2;
        left.p[3] = shared;
        right.p[0] = shared;
        right.p[1] = r1;
        right.p[2] = r2;
        right.p[3] = p[3];
    }

    int num_inflections() const {
        const Pt2d d21 = p[1] - p[0];
        const Pt2d d32 = p[2] - p[1];
        const Pt2d d43 = p[3] - p[2];
        const double c1 = d21.cross(d32) * d32.cross(d43);
        const double c2 = d21.cross(d32) * d21.cross(d43);
        if (c1 < 0.0) return 1;
        if (c2 > 0.0) return 0;
        const bool b1 = d21.dot(d32) > 0.0;
        const bool b2 = d32.dot(d43) > 0.0;
        if (b1 ^ b2) return 0;
        return -1;
    }

    int find_inflections(double& t1_out, double& t2_out) const {
        const Pt2d A{-p[0].x + 3 * p[1].x - 3 * p[2].x + p[3].x, -p[0].y + 3 * p[1].y - 3 * p[2].y + p[3].y};
        const Pt2d B{3 * p[0].x - 6 * p[1].x + 3 * p[2].x, 3 * p[0].y - 6 * p[1].y + 3 * p[2].y};
        const Pt2d C{-3 * p[0].x + 3 * p[1].x, -3 * p[0].y + 3 * p[1].y};
        const double a = 3 * A.cross(B);
        const double b = 3 * A.cross(C);
        const double c = B.cross(C);
        const double r2 = b * b - 4 * a * c;
        t1_out = 0.0;
        t2_out = 0.0;
        if (r2 >= 0.0 && a != 0.0) {
            const double r = std::sqrt(r2);
            double t1 = (-b + r) / (2 * a);
            double t2 = (-b - r) / (2 * a);
            if ((t1 > 0.0 && t1 < 1.0) && (t2 > 0.0 && t2 < 1.0)) {
                if (t1 > t2) std::swap(t1, t2);
                t1_out = t1;
                t2_out = t2;
                return (t2 - t1 > 0.00001) ? 2 : 1;
            }
            if (t1 > 0.0 && t1 < 1.0) {
                t1_out = t1;
                return 1;
            }
            if (t2 > 0.0 && t2 < 1.0) {
                t1_out = t2;
                return 1;
            }
        }
        return 0;
    }

    void recursive_segmentation(std::vector<Pt2d>& out, double threshold) const {
        std::vector<std::pair<CubicBezier, int>> stack;
        stack.push_back({*this, 0});
        CubicBezier left{}, right{};
        while (!stack.empty()) {
            auto [cur, depth] = stack.back();
            stack.pop_back();
            if (cur.p[3] == cur.p[0]) continue;
            if (cur.is_flat(threshold) || depth >= 32) {
                out.push_back(cur.p[3]);
            } else {
                cur.subdivide(0.5, left, right);
                stack.push_back({right, depth + 1});
                stack.push_back({left, depth + 1});
            }
        }
    }

    void parabolic_approx(std::vector<Pt2d>& out, double max_err) const {
        CubicBezier cur = *this;
        CubicBezier b1{}, b2{};
        for (int iter = 0; iter < 4096; ++iter) {
            if (cur.is_nan()) break;
            if (cur.is_flat(max_err)) {
                out.push_back(cur.p[3]);
                break;
            }
            const double d = cur.third_ctrl_deviation();
            const double t = d > 0.0 ? 2.0 * std::sqrt(max_err / (3.0 * d)) : 2.0;
            if (!(t > 0.0 && t <= 1.0)) {
                cur.recursive_segmentation(out, max_err);
                break;
            }
            cur.subdivide(t, b1, b2);
            if (b1.is_flat(max_err)) out.push_back(b1.p[3]);
            else b1.recursive_segmentation(out, max_err);
            cur = b2;
        }
    }

    void flatten(std::vector<Pt2d>& out, double max_err) const {
        out.push_back(p[0]);
        if (num_inflections() == 0) {
            parabolic_approx(out, max_err);
            return;
        }
        double t1 = 0, t2 = 0;
        int n = find_inflections(t1, t2);
        if (n == 2) {
            CubicBezier sub1{}, tmp1{}, sub2{}, sub3{};
            subdivide(t1, sub1, tmp1);
            sub1.parabolic_approx(out, max_err);
            n = tmp1.find_inflections(t1, t2);
            if (n == 1 || n == 2) {
                tmp1.subdivide(t1, sub2, sub3);
                sub2.recursive_segmentation(out, max_err);
                sub3.parabolic_approx(out, max_err);
            } else {
                out.push_back(tmp1.p[3]);
            }
        } else if (n == 1) {
            CubicBezier sub1{}, sub2{};
            subdivide(t1, sub1, sub2);
            sub1.parabolic_approx(out, max_err);
            sub2.parabolic_approx(out, max_err);
        } else {
            parabolic_approx(out, max_err);
        }
    }
};

void flatten_quad_bezier(Pt2d p0, Pt2d p1, Pt2d p2, std::vector<Pt2d>& out, double max_err) {
    const double ddx = 2 * p1.x - p0.x - p2.x;
    const double ddy = 2 * p1.y - p0.y - p2.y;
    const double u0 = (p1.x - p0.x) * ddx + (p1.y - p0.y) * ddy;
    const double u2 = (p2.x - p1.x) * ddx + (p2.y - p1.y) * ddy;
    const double cross = (p2.x - p0.x) * ddy - (p2.y - p0.y) * ddx;
    if (cross == 0.0 || (ddx == 0.0 && ddy == 0.0)) {
        out.push_back(p0);
        out.push_back(p2);
        return;
    }
    const double x0 = u0 / cross;
    const double x2 = u2 / cross;
    const double denom = std::hypot(ddx, ddy) * std::abs(x2 - x0);
    if (denom == 0.0 || !std::isfinite(denom)) {
        out.push_back(p0);
        out.push_back(p2);
        return;
    }
    const double scale = std::abs(cross) / denom;
    const double a0 = approx_int(x0);
    const double a2 = approx_int(x2);
    const double nf = std::ceil(0.5 * std::abs(a2 - a0) * std::sqrt(scale / max_err));
    const int n = std::isfinite(nf) ? std::clamp(static_cast<int>(nf), 0, 100000) : 0;
    const double v0 = approx_inv_int(a0);
    const double v2 = approx_inv_int(a2);
    out.push_back(p0);
    if (n > 0 && v2 != v0) {
        for (int i = 0; i < n; ++i) {
            const double u = approx_inv_int(a0 + (a2 - a0) * i / n);
            const double t = (u - v0) / (v2 - v0);
            const double omt = 1.0 - t;
            out.push_back({omt * omt * p0.x + 2.0 * omt * t * p1.x + t * t * p2.x,
                           omt * omt * p0.y + 2.0 * omt * t * p1.y + t * t * p2.y});
        }
    }
    out.push_back(p2);
}

// ---- KiCad OUTLINE_DECOMPOSER (common/font/outline_decomposer.cpp) ----

struct Contour {
    std::vector<Pt2d> points;
    int winding = 0;
    FT_Orientation orientation = FT_ORIENTATION_NONE;
};

int contour_winding(const std::vector<Pt2d>& pts) {
    if (pts.size() < 2) return 0;
    double sum = 0.0;
    const std::size_t n = pts.size();
    for (std::size_t i = 0; i + 1 < n; ++i) sum += (pts[i + 1].x - pts[i].x) * (pts[i + 1].y + pts[i].y);
    sum += (pts[0].x - pts[n - 1].x) * (pts[0].y + pts[n - 1].y);
    if (sum > 0.0) return 1;
    if (sum < 0.0) return -1;
    return 0;
}

bool contour_is_filled(const Contour& c) {
    if (c.orientation == FT_ORIENTATION_TRUETYPE) return c.winding == 1;
    if (c.orientation == FT_ORIENTATION_POSTSCRIPT) return c.winding == -1;
    return false;
}

struct Decomposer {
    FT_Outline& outline;
    std::vector<Contour>& contours;
    Pt2d last{};

    static Pt2d to_pt(const FT_Vector* v) {
        return {static_cast<double>(v->x) * kGlyphSizeScaler, static_cast<double>(v->y) * kGlyphSizeScaler};
    }

    void add_pt(Pt2d p) {
        if (contours.back().points.empty() || contours.back().points.back() != p) contours.back().points.push_back(p);
    }

    static int move_to(const FT_Vector* to, void* user) {
        auto* d = static_cast<Decomposer*>(user);
        d->last = to_pt(to);
        Contour c;
        c.orientation = FT_Outline_Get_Orientation(&d->outline);
        d->contours.push_back(std::move(c));
        d->add_pt(d->last);
        return 0;
    }

    static int line_to(const FT_Vector* to, void* user) {
        auto* d = static_cast<Decomposer*>(user);
        d->last = to_pt(to);
        d->add_pt(d->last);
        return 0;
    }

    static int conic_to(const FT_Vector* ctrl, const FT_Vector* to, void* user) {
        auto* d = static_cast<Decomposer*>(user);
        const Pt2d end = to_pt(to);
        std::vector<Pt2d> pts;
        flatten_quad_bezier(d->last, to_pt(ctrl), end, pts, kFontErrorSize);
        for (const auto& p : pts) d->add_pt(p);
        d->last = end;
        return 0;
    }

    static int cubic_to(const FT_Vector* c1, const FT_Vector* c2, const FT_Vector* to, void* user) {
        auto* d = static_cast<Decomposer*>(user);
        const Pt2d end = to_pt(to);
        const CubicBezier cb{{d->last, to_pt(c1), to_pt(c2), end}};
        std::vector<Pt2d> pts;
        cb.flatten(pts, kFontErrorSize);
        for (const auto& p : pts) d->add_pt(p);
        d->last = end;
        return 0;
    }

    bool run() {
        FT_Outline_Funcs funcs{};
        funcs.move_to = move_to;
        funcs.line_to = line_to;
        funcs.conic_to = conic_to;
        funcs.cubic_to = cubic_to;
        if (FT_Outline_Decompose(&outline, &funcs, this) != 0) return false;
        for (auto& c : contours) c.winding = contour_winding(c.points);
        return true;
    }
};

// ---- KiCad MARKUP_PARSER (include/markup_parser.h) ----

struct MarkupNode {
    enum Kind { Root, Text, Subscript, Superscript, Overbar, Url } kind = Root;
    std::string text;
    std::vector<MarkupNode> children;
};

bool is_ident_start(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
bool is_ident_cont(char c) { return is_ident_start(c) || (c >= '0' && c <= '9'); }

bool starts_markup(std::string_view s, std::size_t pos) {
    return pos + 1 < s.size() && (s[pos] == '^' || s[pos] == '_' || s[pos] == '~') && s[pos + 1] == '{';
}

bool match_url(std::string_view s, std::size_t& pos, std::string& out) {
    std::size_t p = pos;
    if (s.substr(p, 7) == "http://") p += 7;
    else if (s.substr(p, 8) == "https://") p += 8;
    else return false;
    const std::size_t body_start = p;
    while (p < s.size() && s[p] != ' ') ++p;
    if (p == body_start) return false;
    out.assign(s.substr(pos, p - pos));
    pos = p;
    return true;
}

// Iterative single-pass O(n) markup parser matching KiCad's MARKUP::grammar.
// Unclosed '^{', '_{', '~{' frames unwind into literal text at EOF with zero
// backtracking and a nesting cap of 64.
MarkupNode parse_markup(std::string_view s) {
    constexpr std::size_t kMaxNesting = 64;
    struct Frame {
        MarkupNode node;
        std::string prefix;
        std::string buf;
    };
    auto append_text = [](MarkupNode& dst, std::string text) {
        if (text.empty()) return;
        if (!dst.children.empty() && dst.children.back().kind == MarkupNode::Text) {
            dst.children.back().text += text;
        } else {
            dst.children.push_back({MarkupNode::Text, std::move(text), {}});
        }
    };
    auto flush = [&](Frame& f) {
        if (!f.buf.empty()) {
            append_text(f.node, std::move(f.buf));
            f.buf.clear();
        }
    };

    std::vector<Frame> stack;
    stack.push_back({MarkupNode{MarkupNode::Root, {}, {}}, {}, {}});

    std::size_t pos = 0;
    while (pos < s.size()) {
        if (stack.size() > 1 && s[pos] == '}') {
            ++pos;
            Frame closed = std::move(stack.back());
            stack.pop_back();
            flush(closed);
            flush(stack.back());
            stack.back().node.children.push_back(std::move(closed.node));
            continue;
        }
        if (starts_markup(s, pos) && stack.size() <= kMaxNesting) {
            const char ctrl = s[pos];
            Frame next;
            next.node.kind =
                ctrl == '^' ? MarkupNode::Superscript : ctrl == '_' ? MarkupNode::Subscript : MarkupNode::Overbar;
            next.prefix.assign(s.substr(pos, 2));
            pos += 2;
            stack.push_back(std::move(next));
            continue;
        }
        if (stack.size() > 1) {
            // escapeSequence inside braces: '{' identifier '}'
            if (s[pos] == '{' && pos + 2 < s.size() && is_ident_start(s[pos + 1])) {
                std::size_t q = pos + 2;
                while (q < s.size() && is_ident_cont(s[q])) ++q;
                if (q < s.size() && s[q] == '}') {
                    stack.back().buf.append(s.substr(pos, q - pos + 1));
                    pos = q + 1;
                    continue;
                }
            }
        } else {
            std::string url;
            if (match_url(s, pos, url)) {
                flush(stack.back());
                stack.back().node.children.push_back({MarkupNode::Url, std::move(url), {}});
                continue;
            }
        }
        stack.back().buf.push_back(s[pos++]);
    }

    // Unwind any unclosed markup frames from inner to outer into literal text
    // plus their already-closed children (exact equivalence to PEGTL failure).
    while (stack.size() > 1) {
        Frame unclosed = std::move(stack.back());
        stack.pop_back();
        flush(unclosed);
        Frame& parent = stack.back();
        parent.buf += unclosed.prefix;
        flush(parent);
        for (auto& child : unclosed.node.children) {
            if (child.kind == MarkupNode::Text) {
                append_text(parent.node, std::move(child.text));
            } else {
                parent.node.children.push_back(std::move(child));
            }
        }
    }
    flush(stack.front());
    return std::move(stack.front().node);
}

// ---- Loaded FreeType face & KiCad Fontconfig matching ----

struct LoadedFace {
    FT_Face face = nullptr;
    bool fake_bold = false;
    bool fake_italic = false;
    std::string file_path;
    int face_index = 0;
};

void select_charmap(FT_Face face) {
    if (FT_Select_Charmap(face, FT_ENCODING_UNICODE) == 0) {
        static constexpr FT_ULong probes[] = {'A', 'a', '0', ' '};
        for (FT_ULong cp : probes) {
            if (FT_Get_Char_Index(face, cp) != 0) return;
        }
    }
    if (FT_Select_Charmap(face, FT_ENCODING_MS_SYMBOL) == 0) return;
    FT_Select_Charmap(face, FT_ENCODING_UNICODE);
}

enum class MatchResult { Error, Ok, Substitute, MissingBold, MissingItal, MissingBoldItal };

std::string get_fc_string(FcPattern* pat, const char* obj, int idx) {
    FcChar8* str = nullptr;
    if (FcPatternGetString(pat, obj, idx, &str) == FcResultMatch && str)
        return std::string(reinterpret_cast<const char*>(str));
    return {};
}

// Port of KiCad 10.0.9 FONTCONFIG::FindFont (common/font/fontconfig.cpp).
// When `exact_family` is true (isolated --font-file / --font-dir without
// --fontconfig or explicit --font mapping), require exact family or full-name
// equality instead of KiCad's prefix match so e.g. "Andale" does not match
// "Andale Mono".
MatchResult find_font_in_config(FcConfig* cfg, std::string_view font_name, bool bold, bool italic,
                                bool exact_family, std::string& out_file, int& out_index) {
    const std::string lower_name = to_lower_ascii(font_name);
    if (lower_name.find("bold") != std::string::npos || lower_name.find("heavy") != std::string::npos ||
        lower_name.find("black") != std::string::npos || lower_name.find("thick") != std::string::npos ||
        lower_name.find("dark") != std::string::npos) {
        bold = true;
    }

    FcPattern* pat = FcPatternCreate();
    if (!pat) return MatchResult::Error;
    if (bold) FcPatternAddString(pat, FC_STYLE, reinterpret_cast<const FcChar8*>("Bold"));
    if (italic) FcPatternAddString(pat, FC_STYLE, reinterpret_cast<const FcChar8*>("Italic"));
    const std::string name_str(font_name);
    FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>(name_str.c_str()));

    FcConfigSubstitute(cfg, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);

    FcResult fc_res = FcResultNoMatch;
    FcPattern* font = FcFontMatch(cfg, pat, &fc_res);
    MatchResult retval = MatchResult::Error;
    std::string matched_name;

    if (font) {
        FcBool is_outline = FcTrue;
        FcPatternGetBool(font, FC_OUTLINE, 0, &is_outline);
        FcChar8* file = nullptr;
        if (is_outline && FcPatternGetString(font, FC_FILE, 0, &file) == FcResultMatch && file) {
            out_file = reinterpret_cast<const char*>(file);
            out_index = 0;
            retval = MatchResult::Substitute;

            FcChar8* family = nullptr;
            if (FcPatternGetString(font, FC_FAMILY, 0, &family) == FcResultMatch && family) {
                FcPatternGetInteger(font, FC_INDEX, 0, &out_index);
                matched_name = reinterpret_cast<const char*>(family);

                std::string style_str;
                FcChar8* style = nullptr;
                if (FcPatternGetString(font, FC_STYLE, 0, &style) == FcResultMatch && style) {
                    style_str = reinterpret_cast<const char*>(style);
                    if (!style_str.empty()) {
                        std::replace(style_str.begin(), style_str.end(), ' ', ':');
                        matched_name += ':' + style_str;
                    }
                }

                bool has_bold = false;
                bool has_ital = false;
                const std::string lower_style = to_lower_ascii(style_str);

                if (lower_style.find("thin") != std::string::npos || lower_style.find("light") != std::string::npos ||
                    lower_style.find("regular") != std::string::npos || lower_style.find("roman") != std::string::npos ||
                    lower_style.find("book") != std::string::npos) {
                    has_bold = false;
                } else if (lower_style.find("medium") != std::string::npos ||
                           lower_style.find("semibold") != std::string::npos ||
                           lower_style.find("demibold") != std::string::npos) {
                    has_bold = bold;
                } else if (lower_style.find("bold") != std::string::npos || lower_style.find("heavy") != std::string::npos ||
                           lower_style.find("black") != std::string::npos || lower_style.find("thick") != std::string::npos ||
                           lower_style.find("dark") != std::string::npos) {
                    has_bold = true;
                }

                if (lower_style.find("italic") != std::string::npos || lower_style.find("oblique") != std::string::npos ||
                    lower_style.find("slant") != std::string::npos) {
                    has_ital = true;
                }

                // The legacy and typographic family names can share a language.
                // Match every alias, even when FC_FAMILYLANG is absent.
                for (int i = 0; FcPatternGetString(font, FC_FAMILY, i, &family) == FcResultMatch; ++i) {
                    const std::string lower_val = to_lower_ascii(reinterpret_cast<const char*>(family));
                    const bool matches = exact_family ? (lower_val == lower_name) : lower_val.starts_with(lower_name);
                    if (matches) {
                        if ((bold && !has_bold) && (italic && !has_ital)) retval = MatchResult::MissingBoldItal;
                        else if (bold && !has_bold) retval = MatchResult::MissingBold;
                        else if (italic && !has_ital) retval = MatchResult::MissingItal;
                        else if ((bold != has_bold) || (italic != has_ital)) retval = MatchResult::Substitute;
                        else retval = MatchResult::Ok;
                        break;
                    }
                }
            }
        }
        FcPatternDestroy(font);
    }

    if (retval == MatchResult::Substitute) {
        std::replace(matched_name.begin(), matched_name.end(), ':', ' ');
        if (to_lower_ascii(matched_name) == lower_name) retval = MatchResult::Ok;
    }

    FcPatternDestroy(pat);
    return retval;
}

// ---- Text layout & glyph generation on a LoadedFace ----

struct Int2 {
    int x = 0, y = 0;
    Int2 operator+(Int2 o) const { return {checked_add_i32(x, o.x), checked_add_i32(y, o.y)}; }
    Int2 operator-(Int2 o) const { return {checked_sub_i32(x, o.x), checked_sub_i32(y, o.y)}; }
};

struct HarfBuzzRun {
    std::vector<hb_glyph_info_t> info;
    std::vector<hb_glyph_position_t> pos;
};

struct GlyphKey {
    FT_Face face = nullptr;
    hb_codepoint_t glyph_index = 0;
    int scaler = 0;
    bool fake_bold = false;
    bool fake_italic = false;
    bool operator==(const GlyphKey&) const = default;
    auto operator<=>(const GlyphKey&) const = default;
};

struct RunCache {
    std::map<std::tuple<FT_Face, int, std::string>, HarfBuzzRun> hb_cache;
    std::map<GlyphKey, std::vector<Contour>> contour_cache;
};

const HarfBuzzRun& shape_run(RunCache& cache, FT_Face face, const std::string& utf8, int scaler) {
    auto key = std::make_tuple(face, scaler, utf8);
    auto it = cache.hb_cache.find(key);
    if (it != cache.hb_cache.end()) return it->second;

    FT_Set_Char_Size(face, 0, scaler, kGlyphResolution, 0);
    hb_buffer_t* buf = hb_buffer_create();
    hb_buffer_add_utf8(buf, utf8.c_str(), static_cast<int>(utf8.size()), 0, static_cast<int>(utf8.size()));
    hb_buffer_guess_segment_properties(buf);

    hb_font_t* hb_font = hb_ft_font_create_referenced(face);
    hb_shape(hb_font, buf, nullptr, 0);

    unsigned int count = 0;
    const hb_glyph_info_t* infos = hb_buffer_get_glyph_infos(buf, &count);
    const hb_glyph_position_t* positions = hb_buffer_get_glyph_positions(buf, &count);

    HarfBuzzRun run;
    run.info.assign(infos, infos + count);
    run.pos.assign(positions, positions + count);

    hb_buffer_destroy(buf);
    hb_font_destroy(hb_font);

    auto [ins, ok] = cache.hb_cache.emplace(std::move(key), std::move(run));
    return ins->second;
}

const std::vector<Contour>& decompose_glyph(RunCache& cache, const LoadedFace& lf, hb_codepoint_t codepoint,
                                            int scaler, double hb_advance) {
    const GlyphKey key{lf.face, codepoint, scaler, lf.fake_bold, lf.fake_italic};
    auto it = cache.contour_cache.find(key);
    if (it != cache.contour_cache.end()) return it->second;

    FT_Set_Char_Size(lf.face, 0, scaler, kGlyphResolution, 0);
    if (lf.fake_italic) {
        FT_Matrix matrix{};
        const double angle = static_cast<double>(static_cast<float>(-kPi * 12.0f) / 180.0f);
        matrix.xx = static_cast<FT_Fixed>(std::cos(angle) * 0x10000L);
        matrix.xy = static_cast<FT_Fixed>(-std::sin(angle) * 0x10000L);
        matrix.yx = 0;
        matrix.yy = static_cast<FT_Fixed>(1 * 0x10000L);
        FT_Set_Transform(lf.face, &matrix, nullptr);
    } else {
        FT_Set_Transform(lf.face, nullptr, nullptr);
    }

    std::vector<Contour> contours;
    bool ok = (FT_Load_Glyph(lf.face, codepoint, FT_LOAD_NO_BITMAP) == 0);
    if (lf.fake_italic) FT_Set_Transform(lf.face, nullptr, nullptr);
    if (ok && lf.fake_bold) FT_Outline_Embolden(&lf.face->glyph->outline, 1 << 6);
    if (ok) {
        Decomposer dec{lf.face->glyph->outline, contours, {}};
        ok = dec.run();
    }
    if (!ok) {
        // KiCad 10.0.9 tofu fallback box (outline_font.cpp lines 491-521).
        contours.clear();
        const double x0 = scaler * 0.03, y0 = 0.0;
        const double w0 = hb_advance - scaler * 0.02, h0 = scaler * 0.72;
        Contour outline;
        outline.winding = 1;
        outline.orientation = FT_ORIENTATION_TRUETYPE;
        outline.points = {{x0, y0}, {w0, y0}, {w0, h0}, {x0, h0}};
        contours.push_back(std::move(outline));

        const double x1 = x0 + scaler * 0.06, y1 = y0 + scaler * 0.06;
        const double w1 = w0 - scaler * 0.06, h1 = h0 - scaler * 0.06;
        Contour hole;
        hole.winding = 1;
        hole.orientation = FT_ORIENTATION_NONE;
        hole.points = {{x1, y1}, {w1, y1}, {w1, h1}, {x1, h1}};
        contours.push_back(std::move(hole));
    }

    auto [ins, inserted] = cache.contour_cache.emplace(key, std::move(contours));
    return ins->second;
}

Int2 get_text_as_glyphs_run(RunCache& cache, const LoadedFace& lf, std::vector<PolySet>* out_glyphs,
                            const std::string& text, Int2 size, Int2 position, double angle_deg,
                            bool mirror, Int2 rot_origin, int text_style) {
    const bool supersub = (text_style & (kStyleSuperscript | kStyleSubscript)) != 0;
    const int scaler = supersub ? subscript_size() : face_size();
    const HarfBuzzRun& hb = shape_run(cache, lf.face, text, scaler);

    const double sx = (static_cast<double>(size.x) / face_size()) * kOutlineFontSizeCompensation;
    const double sy = (-static_cast<double>(size.y) / face_size()) * kOutlineFontSizeCompensation;

    double origin_x = static_cast<double>(position.x);
    double origin_y = static_cast<double>(position.y);
    if (supersub)
        origin_y += static_cast<double>(size.y) * kSubscriptSuperscriptSize * super_sub_baseline_offset(text_style);

    Int2 cursor{0, 0};
    const bool rotated = normalize_360(angle_deg) != 0.0;

    for (std::size_t i = 0; i < hb.info.size(); ++i) {
        const double hb_adv_x = hb.pos[i].x_advance * kGlyphSizeScaler;
        const double hb_adv_y = hb.pos[i].y_advance * kGlyphSizeScaler;
        if (out_glyphs) {
            const auto& contours = decompose_glyph(cache, lf, hb.info[i].codepoint, scaler, hb_adv_x);
            PolySet glyph;
            std::vector<polyset::Ring> holes;

            for (const Contour& c : contours) {
                polyset::Ring ring;
                ring.reserve(c.points.size());
                for (const Pt2d& v : c.points) {
                    double px = (v.x + cursor.x) * sx + origin_x;
                    double py = (v.y + cursor.y) * sy + origin_y;
                    if (mirror) px = static_cast<double>(rot_origin.x) - (px - static_cast<double>(rot_origin.x));
                    if (rotated)
                        kicad_rotate_point(px, py, static_cast<double>(rot_origin.x),
                                           static_cast<double>(rot_origin.y), angle_deg);
                    if (px < INT32_MIN || px > INT32_MAX || py < INT32_MIN || py > INT32_MAX)
                        throw std::overflow_error("outline glyph coordinate out of 32-bit range");
                    // SHAPE_LINE_CHAIN::Append(int, int) truncates double to int.
                    const polyset::Point q{static_cast<std::int32_t>(px), static_cast<std::int32_t>(py)};
                    if (ring.empty() || ring.back() != q) ring.push_back(q);
                }
                if (ring.size() > 1 && ring.back() == ring.front()) ring.pop_back();
                if (!contour_is_filled(c)) {
                    holes.push_back(std::move(ring));
                } else {
                    glyph.push_back({std::move(ring), {}});
                }
            }

            for (auto& hole : holes) {
                if (hole.empty()) continue;
                bool added = false;
                for (auto& region : glyph) {
                    if (kicad_point_inside(region.outline, hole.front())) {
                        region.holes.push_back(std::move(hole));
                        added = true;
                        break;
                    }
                }
                if (!added) glyph.push_back({std::move(hole), {}});
            }

            out_glyphs->push_back(std::move(glyph));
        }

        // KiCad 10.0.9 outline_font.cpp line 588: int += double truncates.
        cursor.x = checked_add_i32(cursor.x, checked_trunc_i32(hb_adv_x));
        cursor.y = checked_add_i32(cursor.y, checked_trunc_i32(hb_adv_y));
    }

    return {checked_add_i32(position.x, checked_trunc_i32(static_cast<double>(cursor.x) * sx)),
            checked_sub_i32(position.y, checked_trunc_i32(static_cast<double>(cursor.y) * sy))};
}

Int2 get_text_as_glyphs(RunCache& cache, const LoadedFace& lf, std::vector<PolySet>* out_glyphs,
                        std::string_view text, Int2 size, Int2 position, double angle_deg,
                        bool mirror, Int2 rot_origin, int text_style) {
    Int2 pos = position;
    std::string run;
    for (char c : text) {
        if (c == '\t') {
            if (!run.empty()) {
                pos = get_text_as_glyphs_run(cache, lf, out_glyphs, run, size, pos, angle_deg, mirror, rot_origin, text_style);
                run.clear();
            }
            const int tab_width = ki_round(static_cast<double>(size.x) * kTabWidth);
            if (tab_width > 0) {
                const std::int64_t diff = static_cast<std::int64_t>(pos.x) - rot_origin.x;
                const int intrusion = static_cast<int>(diff % tab_width);
                pos.x = checked_add_i32(pos.x, checked_sub_i32(tab_width, intrusion));
            }
        } else {
            run.push_back(c);
        }
    }
    if (!run.empty())
        pos = get_text_as_glyphs_run(cache, lf, out_glyphs, run, size, pos, angle_deg, mirror, rot_origin, text_style);
    return pos;
}

Int2 draw_markup_node(RunCache& cache, const LoadedFace& lf, std::vector<PolySet>* out_glyphs,
                      const MarkupNode& node, Int2 position, Int2 size, double angle_deg,
                      bool mirror, Int2 rot_origin, int text_style) {
    Int2 next_pos = position;
    int style = text_style;
    if (node.kind == MarkupNode::Subscript) style |= kStyleSubscript;
    else if (node.kind == MarkupNode::Superscript) style |= kStyleSuperscript;
    if (!node.text.empty()) {
        next_pos = get_text_as_glyphs(cache, lf, out_glyphs, node.text, size, next_pos, angle_deg,
                                      mirror, rot_origin, style);
    }
    for (const auto& child : node.children) {
        next_pos = draw_markup_node(cache, lf, out_glyphs, child, next_pos, size, angle_deg,
                                    mirror, rot_origin, style);
    }
    // Overbar / underline produce STROKE_GLYPHs in KiCad, which DRC_TEST_PROVIDER_TEXT_DIMS skips.
    return next_pos;
}

Int2 draw_markup(RunCache& cache, const LoadedFace& lf, std::vector<PolySet>* out_glyphs,
                 std::string_view line, Int2 position, Int2 size, double angle_deg,
                 bool mirror, Int2 rot_origin, int text_style) {
    const MarkupNode root = parse_markup(line);
    return draw_markup_node(cache, lf, out_glyphs, root, position, size, angle_deg, mirror, rot_origin, text_style);
}

// ---- KiCad FONT::LinebreakText (common/font/font.cpp) ----

void wordbreak_markup_node(RunCache& cache, const LoadedFace& lf,
                           std::vector<std::pair<std::string, int>>& words,
                           const MarkupNode& node, Int2 size, int text_style, bool inside_markup) {
    int style = text_style;
    if (node.kind != MarkupNode::Root) {
        char esc = 0;
        if (node.kind == MarkupNode::Subscript) {
            esc = '_';
            style = kStyleSubscript;
        } else if (node.kind == MarkupNode::Superscript) {
            esc = '^';
            style = kStyleSuperscript;
        }
        if (node.kind == MarkupNode::Overbar) {
            esc = '~';
            style |= kStyleOverbar;
        }
        if (esc) {
            std::string word;
            word.push_back(esc);
            word.push_back('{');
            int width = 0;
            if (!node.text.empty()) {
                const Int2 next = get_text_as_glyphs(cache, lf, nullptr, node.text, size, {0, 0}, 0, false, {0, 0}, style);
                word += node.text;
                width = checked_add_i32(width, next.x);
            }
            std::vector<std::pair<std::string, int>> child_words;
            for (const auto& child : node.children)
                wordbreak_markup_node(cache, lf, child_words, child, size, style, true);
            for (const auto& [cw, cw_w] : child_words) {
                word += cw;
                width = checked_add_i32(width, cw_w);
            }
            word.push_back('}');
            words.emplace_back(std::move(word), width);
            return;
        }
        if (inside_markup) {
            const int w = get_text_as_glyphs(cache, lf, nullptr, node.text, size, {0, 0}, 0, false, {0, 0}, style).x;
            words.emplace_back(node.text, w);
        } else {
            // wxStringTokenizer(textRun, " ", wxTOKEN_RET_DELIMS)
            const std::string& run = node.text;
            std::size_t i = 0;
            while (i < run.size()) {
                std::size_t sp = run.find(' ', i);
                std::string token = (sp == std::string::npos) ? run.substr(i) : run.substr(i, sp - i + 1);
                i = (sp == std::string::npos) ? run.size() : sp + 1;
                // wxString::Trim() trims trailing whitespace (' ', '\t', '\r', '\n', '\v', '\f').
                std::string chars = token;
                while (!chars.empty() && std::isspace(static_cast<unsigned char>(chars.back()))) chars.pop_back();
                const std::string& measured = chars.empty() ? token : chars;
                const int w = get_text_as_glyphs(cache, lf, nullptr, measured, size, {0, 0}, 0, false, {0, 0}, style).x;
                words.emplace_back(std::move(token), w);
            }
        }
    }
    for (const auto& child : node.children)
        wordbreak_markup_node(cache, lf, words, child, size, style, inside_markup);
}

std::vector<std::string> split_lines(std::string_view s) {
    // wxStringSplit(s, out, '\n')
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (true) {
        std::size_t nl = s.find('\n', start);
        if (nl == std::string_view::npos) {
            lines.emplace_back(s.substr(start));
            break;
        }
        lines.emplace_back(s.substr(start, nl - start));
        start = nl + 1;
    }
    return lines;
}

std::string linebreak_text(RunCache& cache, const LoadedFace& lf, std::string_view input,
                           int col_width, Int2 size, int thickness, bool bold, bool italic) {
    int style = 0;
    if (bold) style |= kStyleBold;
    if (italic) style |= kStyleItalic;

    const int space_width = get_text_as_glyphs(cache, lf, nullptr, " ", size, {0, 0}, 0, false, {0, 0}, style).x;
    const auto text_lines = split_lines(input);
    std::string out;

    for (std::size_t li = 0; li < text_lines.size(); ++li) {
        const MarkupNode root = parse_markup(text_lines[li]);
        std::vector<std::pair<std::string, int>> markup;
        wordbreak_markup_node(cache, lf, markup, root, size, style, false);

        std::vector<std::pair<std::string, int>> words;
        for (const auto& [run, run_w] : markup) {
            if (!words.empty() && !words.back().first.empty() && words.back().first.back() != ' ') {
                words.back().first += run;
                words.back().second = checked_add_i32(words.back().second, run_w);
            } else {
                words.emplace_back(run, run_w);
            }
        }

        bool bury_mode = false;
        int line_width = 0;
        std::string pending_spaces;

        for (const auto& [word, word_w] : words) {
            const int pending_n = checked_i32(static_cast<std::int64_t>(pending_spaces.size()));
            int pending_w = checked_mul_i32(pending_n, space_width);
            const bool overflow = static_cast<std::int64_t>(line_width) + pending_w + word_w >
                                  static_cast<std::int64_t>(col_width) - thickness;
            if (overflow && !pending_spaces.empty()) {
                out.push_back('\n');
                line_width = 0;
                pending_spaces.clear();
                pending_w = 0;
                bury_mode = true;
            }
            if (word == " ") {
                pending_spaces += word;
            } else {
                if (bury_mode) {
                    bury_mode = false;
                } else {
                    out += pending_spaces;
                    line_width = checked_add_i32(line_width, pending_w);
                }
                if (!word.empty() && word.back() == ' ') {
                    out.append(word.data(), word.size() - 1);
                    pending_spaces = " ";
                } else {
                    out += word;
                    pending_spaces.clear();
                }
                line_width = checked_add_i32(line_width, word_w);
            }
        }
        if (li + 1 != text_lines.size()) out.push_back('\n');
    }
    return out;
}

// ---- KiCad PCB_TEXTBOX corners and GetDrawPos ----

std::vector<Int2> box_corners_in_sequence(const Text& t, double draw_angle) {
    const double a = normalize_360(draw_angle);
    std::vector<Int2> pts;
    if (is_cardinal(a)) {
        int min_x = INT32_MAX, min_y = INT32_MAX, max_x = INT32_MIN, max_y = INT32_MIN;
        auto include = [&](Vec v) {
            const int x = ki_round(v.x), y = ki_round(v.y);
            min_x = std::min(min_x, x);
            min_y = std::min(min_y, y);
            max_x = std::max(max_x, x);
            max_y = std::max(max_y, y);
        };
        if (t.box_is_poly) {
            for (const Vec& p : t.box_pts) include(p);
        } else {
            include(t.box_start);
            include(t.box_end);
        }
        if (a == 0.0) {
            pts = {{min_x, min_y}, {max_x, min_y}, {max_x, max_y}, {min_x, max_y}};
        } else if (a == 90.0) {
            pts = {{min_x, max_y}, {min_x, min_y}, {max_x, min_y}, {max_x, max_y}};
        } else if (a == 180.0) {
            pts = {{max_x, max_y}, {min_x, max_y}, {min_x, min_y}, {max_x, min_y}};
        } else {
            pts = {{max_x, min_y}, {max_x, max_y}, {min_x, max_y}, {min_x, min_y}};
        }
        return pts;
    }

    std::vector<Int2> corners;
    if (t.box_is_poly) {
        for (const Vec& p : t.box_pts) corners.push_back({ki_round(p.x), ki_round(p.y)});
    } else {
        const int x0 = ki_round(t.box_start.x), y0 = ki_round(t.box_start.y);
        const int x1 = ki_round(t.box_end.x), y1 = ki_round(t.box_end.y);
        corners = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
    }
    if (corners.empty()) corners.push_back({0, 0});
    while (corners.size() < 4)
        corners.push_back({checked_add_i32(corners.back().x, 10), checked_add_i32(corners.back().y, 10)});

    Int2 min_x = corners[0], max_x = corners[0], min_y = corners[0], max_y = corners[0];
    for (const Int2& c : corners) {
        if (c.x < min_x.x) min_x = c;
        if (c.x > max_x.x) max_x = c;
        if (c.y < min_y.y) min_y = c;
        if (c.y > max_y.y) max_y = c;
    }
    if (a < 90.0) pts = {min_x, min_y, max_x, max_y};
    else if (a < 180.0) pts = {max_y, min_x, min_y, max_x};
    else if (a < 270.0) pts = {max_x, max_y, min_x, min_y};
    else pts = {min_y, max_x, max_y, min_x};
    return pts;
}

Int2 box_draw_pos(const Text& t, const std::vector<Int2>& corners, double draw_angle) {
    auto avg2 = [](Int2 a, Int2 b) -> Int2 {
        return {static_cast<int>((static_cast<std::int64_t>(a.x) + b.x) / 2),
                static_cast<int>((static_cast<std::int64_t>(a.y) + b.y) / 2)};
    };
    const Int2 mid_top = avg2(corners[0], corners[1]);
    const Int2 mid_bottom = avg2(corners[3], corners[2]);
    const Int2 mid_left = avg2(corners[0], corners[3]);
    const Int2 mid_right = avg2(corners[1], corners[2]);
    const Int2 center{
        static_cast<int>((static_cast<std::int64_t>(corners[0].x) + corners[1].x + corners[2].x + corners[3].x) / 4),
        static_cast<int>((static_cast<std::int64_t>(corners[0].y) + corners[1].y + corners[2].y + corners[3].y) / 4)};

    std::string_view h = t.horizontal;
    if (t.mirrored) {
        if (h == "Left") h = "Right";
        else if (h == "Right") h = "Left";
    }
    const std::string_view v = t.vertical;

    Int2 anchor = center;
    if (h == "Left" && v == "Top") anchor = corners[0];
    else if (h == "Center" && v == "Top") anchor = mid_top;
    else if (h == "Right" && v == "Top") anchor = corners[1];
    else if (h == "Left" && v == "Center") anchor = mid_left;
    else if (h == "Center" && v == "Center") anchor = center;
    else if (h == "Right" && v == "Center") anchor = mid_right;
    else if (h == "Left" && v == "Bottom") anchor = corners[3];
    else if (h == "Center" && v == "Bottom") anchor = mid_bottom;
    else if (h == "Right" && v == "Bottom") anchor = corners[2];

    Int2 offset{0, 0};
    if (h == "Left") offset.x = ki_round(t.margin_left);
    else if (h == "Right") offset.x = checked_neg_i32(ki_round(t.margin_right));
    if (v == "Top") offset.y = ki_round(t.margin_top);
    else if (v == "Bottom") offset.y = checked_neg_i32(ki_round(t.margin_bottom));

    kicad_rotate_point_int(offset.x, offset.y, draw_angle);
    return anchor + offset;
}

double text_draw_rotation(const Text& t) {
    if (t.kind == Text::Box || t.kind == Text::Cell) return normalize_360(t.box_angle);
    double rot = normalize_360(t.angle);
    if (t.footprint >= 0 && t.keep_upright) {
        // Map [0, 360) into (-90, 90] in O(1), matching KiCad's keep-upright adjustment.
        if (rot > 270.0) rot -= 360.0;
        else if (rot > 90.0) rot -= 180.0;
        return rot;
    }
    return rot;
}

void get_lines_as_glyphs(RunCache& cache, const LoadedFace& lf, std::vector<PolySet>& out_glyphs,
                         std::string_view text, Int2 position, Int2 size, double draw_angle,
                         bool mirrored, bool italic, double line_spacing,
                         std::string_view h_align, std::string_view v_align) {
    const auto lines = split_lines(text);
    const int interline = checked_trunc_i32(static_cast<double>(size.y) * kInterlinePitch * line_spacing);
    const int style = italic ? kStyleItalic : 0;

    std::vector<Int2> extents;
    extents.reserve(lines.size());
    int total_height = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const int line_idx = checked_i32(static_cast<std::int64_t>(i));
        const Int2 line_pos{position.x, checked_add_i32(position.y, checked_mul_i32(line_idx, interline))};
        const Int2 end = draw_markup(cache, lf, nullptr, lines[i], line_pos, size, 0.0, false, {0, 0}, style);
        extents.push_back(end - line_pos);
        if (i == 0) total_height = checked_add_i32(total_height, checked_trunc_i32(static_cast<double>(size.y) * 1.17));
        else total_height = checked_add_i32(total_height, interline);
    }

    Int2 base_offset{0, size.y};
    if (v_align == "Center") base_offset.y = checked_sub_i32(base_offset.y, total_height / 2);
    else if (v_align == "Bottom") base_offset.y = checked_sub_i32(base_offset.y, total_height);

    for (std::size_t i = 0; i < lines.size(); ++i) {
        const int line_idx = checked_i32(static_cast<std::int64_t>(i));
        Int2 line_offset = base_offset;
        line_offset.y = checked_add_i32(line_offset.y, checked_mul_i32(line_idx, interline));
        if (h_align == "Center") line_offset.x = checked_neg_i32(extents[i].x) / 2;
        else if (h_align == "Right") line_offset.x = checked_neg_i32(checked_add_i32(extents[i].x, base_offset.x));
        const Int2 line_pos = position + line_offset;
        (void)draw_markup(cache, lf, &out_glyphs, lines[i], line_pos, size, draw_angle, mirrored, position, style);
    }
}

void replace_all(std::string& s, std::string_view from, std::string_view to) {
    std::size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

}  // namespace

struct OutlineFontRenderer::Impl {
    FT_Library ft_lib = nullptr;
    FcConfig* pool_config = nullptr;
    bool allow_substitution = false;
    std::map<std::string, FcConfig*> face_configs;  // lowercase requested face -> isolated FcConfig
    mutable std::mutex mutex;
    mutable std::map<std::tuple<std::string, bool, bool>, std::optional<LoadedFace>> face_cache;
    mutable RunCache run_cache;

    void validate_font_file(const std::string& path) const {
        std::error_code ec;
        if (!fs::is_regular_file(path, ec))
            throw std::runtime_error("outline font file not found: " + path);
        FT_Face probe = nullptr;
        if (FT_New_Face(ft_lib, path.c_str(), 0, &probe) != 0 || !probe)
            throw std::runtime_error("cannot load outline font file: " + path);
        const bool scalable = FT_IS_SCALABLE(probe);
        FT_Done_Face(probe);
        if (!scalable)
            throw std::runtime_error("font file is not a scalable outline font: " + path);
    }

    explicit Impl(const FontOptions& opts) : allow_substitution(opts.use_fontconfig) {
        if (!opts.enabled()) return;
        if (FT_Init_FreeType(&ft_lib) != 0 || !ft_lib)
            throw std::runtime_error("cannot initialize FreeType");

        try {
            for (const auto& [face, path] : opts.face_files) {
                validate_font_file(path);
                const std::string key = to_lower_ascii(face);
                FcConfig*& cfg = face_configs[key];
                if (!cfg) {
                    cfg = FcConfigCreate();
                    if (!cfg) throw std::runtime_error("cannot create Fontconfig configuration");
                }
                if (!FcConfigAppFontAddFile(cfg, reinterpret_cast<const FcChar8*>(path.c_str())))
                    throw std::runtime_error("Fontconfig rejected font file: " + path);
            }

            if (opts.use_fontconfig || !opts.font_files.empty() || !opts.font_dirs.empty()) {
                pool_config = opts.use_fontconfig ? FcInitLoadConfigAndFonts() : FcConfigCreate();
                if (!pool_config) throw std::runtime_error("cannot initialize Fontconfig configuration");
                for (const auto& path : opts.font_files) {
                    validate_font_file(path);
                    if (!FcConfigAppFontAddFile(pool_config, reinterpret_cast<const FcChar8*>(path.c_str())))
                        throw std::runtime_error("Fontconfig rejected font file: " + path);
                }
                for (const auto& dir : opts.font_dirs) {
                    std::error_code ec;
                    if (!fs::is_directory(dir, ec))
                        throw std::runtime_error("outline font directory not found: " + dir);
                    if (!FcConfigAppFontAddDir(pool_config, reinterpret_cast<const FcChar8*>(dir.c_str())))
                        throw std::runtime_error("Fontconfig rejected font directory: " + dir);
                }
            }
        } catch (...) {
            cleanup();
            throw;
        }
    }

    void cleanup() {
        for (auto& [k, v] : face_cache) {
            if (v && v->face) FT_Done_Face(v->face);
        }
        face_cache.clear();
        for (auto& [k, cfg] : face_configs) {
            if (cfg) FcConfigDestroy(cfg);
        }
        face_configs.clear();
        if (pool_config) {
            FcConfigDestroy(pool_config);
            pool_config = nullptr;
        }
        if (ft_lib) {
            FT_Done_FreeType(ft_lib);
            ft_lib = nullptr;
        }
    }

    ~Impl() { cleanup(); }

    const LoadedFace* resolve_face(const std::string& font_name, bool bold, bool italic) const {
        const auto key = std::make_tuple(font_name, bold, italic);
        auto it = face_cache.find(key);
        if (it != face_cache.end()) return it->second ? &*it->second : nullptr;

        std::string file;
        int face_index = 0;
        MatchResult res = MatchResult::Error;
        bool explicit_mapping = false;

        const std::string lower_key = to_lower_ascii(font_name);
        if (auto fit = face_configs.find(lower_key); fit != face_configs.end()) {
            explicit_mapping = true;
            res = find_font_in_config(fit->second, font_name, bold, italic, false, file, face_index);
        } else if (pool_config) {
            res = find_font_in_config(pool_config, font_name, bold, italic, !allow_substitution, file, face_index);
        }

        if (res == MatchResult::Error || (!explicit_mapping && !allow_substitution && res == MatchResult::Substitute)) {
            face_cache.emplace(key, std::nullopt);
            return nullptr;
        }

        FT_Face ft_face = nullptr;
        if (FT_New_Face(ft_lib, file.c_str(), face_index, &ft_face) != 0 || !ft_face) {
            face_cache.emplace(key, std::nullopt);
            return nullptr;
        }
        if (!FT_IS_SCALABLE(ft_face)) {
            FT_Done_Face(ft_face);
            face_cache.emplace(key, std::nullopt);
            return nullptr;
        }
        select_charmap(ft_face);
        FT_Set_Char_Size(ft_face, 0, face_size(), kGlyphResolution, 0);

        LoadedFace lf;
        lf.face = ft_face;
        lf.fake_bold = (res == MatchResult::MissingBold || res == MatchResult::MissingBoldItal);
        lf.fake_italic = (res == MatchResult::MissingItal || res == MatchResult::MissingBoldItal);
        lf.file_path = std::move(file);
        lf.face_index = face_index;

        auto [ins, ok] = face_cache.emplace(key, std::move(lf));
        return &*ins->second;
    }
};

OutlineFontRenderer::OutlineFontRenderer(const FontOptions& opts)
    : impl_(std::make_unique<Impl>(opts)) {}

OutlineFontRenderer::~OutlineFontRenderer() = default;

bool OutlineFontRenderer::pool_contains_file(const std::string& path) const {
    if (!impl_->pool_config) return false;
    for (auto set : {FcSetApplication, FcSetSystem}) {
        const auto* fonts = FcConfigGetFonts(impl_->pool_config, set);
        if (!fonts) continue;
        for (int i = 0; i < fonts->nfont; ++i) {
            const auto file = get_fc_string(fonts->fonts[i], FC_FILE, 0);
            std::error_code ec;
            if (!file.empty() && fs::equivalent(path, file, ec)) return true;
        }
    }
    return false;
}

std::optional<std::vector<PolySet>> OutlineFontRenderer::render_text(const Text& t, bool* out_use_saved_cache) const {
    if (out_use_saved_cache) *out_use_saved_cache = false;
    if (!impl_ || !impl_->ft_lib || !t.outline) return std::nullopt;
    // Dimensions format their displayed string from measurement geometry, not literal value.
    if (t.kind == Text::Dimension || t.kind == Text::Leader) return std::nullopt;

    std::string raw = t.value;
    // parsePCB_TEXT converts legacy %V / %R into text variables.
    if (t.kind == Text::Plain && t.field.empty()) {
        if (raw.find("%V") != std::string::npos || raw.find("%R") != std::string::npos) return std::nullopt;
    }

    std::string shown = kicad_unescape_string(raw);
    if (shown.find("${") != std::string::npos || shown.find("@{") != std::string::npos) return std::nullopt;

    std::lock_guard<std::mutex> lock(impl_->mutex);
    const LoadedFace* lf = impl_->resolve_face(t.font, t.bold, t.italic);
    if (!lf) return std::nullopt;

    if (!std::isfinite(t.line_spacing) || t.line_spacing < 0.0 || t.line_spacing > 1000.0 ||
        !std::isfinite(t.angle) || !std::isfinite(t.box_angle))
        return std::nullopt;
    const Int2 size{ki_round(t.width), ki_round(t.height)};
    const double draw_angle = text_draw_rotation(t);
    Int2 draw_pos{ki_round(t.at.x), ki_round(t.at.y)};

    if (t.kind == Text::Box || t.kind == Text::Cell) {
        if (!t.has_box_geom) return std::nullopt;
        const auto corners = box_corners_in_sequence(t, draw_angle);
        const double dx = static_cast<double>(corners[1].x) - static_cast<double>(corners[0].x);
        const double dy = static_cast<double>(corners[1].y) - static_cast<double>(corners[0].y);
        int col_width = checked_trunc_i32(std::hypot(dx, dy));
        if (is_horizontal(t.box_angle))
            col_width = checked_sub_i32(col_width, checked_add_i32(ki_round(t.margin_left), ki_round(t.margin_right)));
        else
            col_width = checked_sub_i32(col_width, checked_add_i32(ki_round(t.margin_top), ki_round(t.margin_bottom)));

        shown = linebreak_text(impl_->run_cache, *lf, shown, col_width, size,
                               ki_round(t.pen), t.bold, t.italic);
        draw_pos = box_draw_pos(t, corners, draw_angle);
    }

    replace_all(shown, "<<<ESC_DOLLAR:", "${");
    replace_all(shown, "<<<ESC_AT:", "@{");

    // For board text boxes, KiCad 10.0.9 keeps the saved render_cache only when
    // text and angle match the exact unnormalized values (EDA_ANGLE::operator!=
    // compares AsDegrees() directly without normalization).
    if (t.unverified_cache && t.unverified_cache->text == shown &&
        t.unverified_cache->angle == t.angle) {
        if (out_use_saved_cache) *out_use_saved_cache = true;
        return std::nullopt;
    }

    std::vector<PolySet> glyphs;
    get_lines_as_glyphs(impl_->run_cache, *lf, glyphs, shown, draw_pos, size, draw_angle,
                        t.mirrored, t.italic, t.line_spacing, t.horizontal, t.vertical);
    return glyphs;
}

#endif  // HD_HAS_OUTLINE_FONTS

}  // namespace hd
