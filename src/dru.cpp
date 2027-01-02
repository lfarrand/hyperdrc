// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/dru.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <unordered_map>

#include "rule_program.hpp"

#include "hd/board.hpp"
#include "hd/project.hpp"
#include "hd/sexpr.hpp"

namespace hd {

const char* constraint_name(Constraint c) {
    switch (c) {
        case Constraint::Clearance: return "clearance";
        case Constraint::HoleClearance: return "hole_clearance";
        case Constraint::EdgeClearance: return "edge_clearance";
        case Constraint::HoleToHole: return "hole_to_hole";
        case Constraint::ConnectionWidth: return "connection_width";
        case Constraint::TrackWidth: return "track_width";
        case Constraint::ViaDiameter: return "via_diameter";
        case Constraint::HoleSize: return "hole_size";
        case Constraint::AnnularWidth: return "annular_width";
        case Constraint::Disallow: return "disallow";
        case Constraint::PhysicalClearance: return "physical_clearance";
        case Constraint::PhysicalHoleClearance: return "physical_hole_clearance";
        case Constraint::Creepage: return "creepage";
        case Constraint::Length: return "length";
        case Constraint::Skew: return "skew";
        case Constraint::TrackAngle: return "track_angle";
        case Constraint::TrackSegmentLength: return "track_segment_length";
        case Constraint::Assertion: return "assertion";
        case Constraint::ZoneConnection: return "zone_connection";
        case Constraint::ThermalGap: return "thermal_relief_gap";
        case Constraint::MinSpokes: return "min_resolved_spokes";
        case Constraint::ViaCount: return "via_count";
        case Constraint::DiffPairUncoupled: return "diff_pair_uncoupled";
        case Constraint::DiffPairGap: return "diff_pair_gap";
        case Constraint::ViaDangling: return "via_dangling";
        case Constraint::TextHeight: return "text_height";
        case Constraint::TextThickness: return "text_thickness";
        case Constraint::CourtyardClearance: return "courtyard_clearance";
        case Constraint::SilkClearance: return "silk_clearance";
        case Constraint::SolderMaskExpansion: return "solder_mask_expansion";
        case Constraint::BridgedMask: return "bridged_mask";
        case Constraint::SolderMaskSliver: return "solder_mask_sliver";
        case Constraint::Other: break;
    }
    return "other";
}

bool constraint_checked(Constraint c) {
    return c != Constraint::Other;
}

namespace {

char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

bool ascii(std::string_view s) {
    return std::all_of(s.begin(), s.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; });
}

// The case of letters outside ASCII that values of parts can have: Latin-1, Greek and Cyrillic,
// and the ohm sign. KiCad compares with towlower and matches patterns with towupper, which differ:
// the micro sign has the capital of the Greek mu, but is not the lower case of it.
unsigned change_case(unsigned c, bool upper) {
    if (c < 0x80) return static_cast<unsigned char>(upper ? std::toupper(static_cast<int>(c)) : std::tolower(static_cast<int>(c)));
    auto in = [&](unsigned from, unsigned to) { return c >= from && c <= to; };
    if (upper) {
        if (c == 0xB5) return 0x39C;
        if (c == 0xFF) return 0x178;
        if (c == 0x3C2) return 0x3A3;
        if ((in(0xE0, 0xFE) && c != 0xF7) || in(0x3B1, 0x3C9) || in(0x430, 0x44F)) return c - 0x20;
        if (in(0x450, 0x45F)) return c - 0x50;
    } else {
        if (c == 0x178) return 0xFF;
        if (c == 0x2126) return 0x3C9;
        if ((in(0xC0, 0xDE) && c != 0xD7) || (in(0x391, 0x3A9) && c != 0x3A2) || in(0x410, 0x42F)) return c + 0x20;
        if (in(0x400, 0x40F)) return c + 0x50;
    }
    return c;
}

// UTF-8 text in one case. Characters of three bytes other than the ohm sign, and of four, have no
// case here and are copied, as is text that is not UTF-8.
std::string in_case(std::string_view s, bool upper) {
    std::string out;
    out.reserve(s.size());
    auto cont = [&](std::size_t i) { return i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0u) == 0x80u; };
    for (std::size_t i = 0; i < s.size(); ++i) {
        const unsigned b = static_cast<unsigned char>(s[i]);
        unsigned c = b;
        if (b >= 0xC2 && b <= 0xDF && cont(i + 1)) {
            c = (b & 0x1Fu) << 6 | (static_cast<unsigned char>(s[++i]) & 0x3Fu);
        } else if (s.substr(i, 3) == "\xE2\x84\xA6") {  // the ohm sign
            if (upper) {
                out += s.substr(i, 3);
                i += 2;
                continue;
            }
            c = 0x2126;
            i += 2;
        } else if (b >= 0x80) {
            out += s[i];
            continue;
        }
        c = change_case(c, upper);
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else {
            out += static_cast<char>(0xC0u | c >> 6);
            out += static_cast<char>(0x80u | (c & 0x3Fu));
        }
    }
    return out;
}

// Equal in any case, as wxString::IsSameAs(..., false).
bool iequals(std::string_view a, std::string_view b) {
    if (a == b) return true;
    if (!ascii(a) || !ascii(b)) return in_case(a, false) == in_case(b, false);
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}

// wxString::Matches (wxWidgets 3.2, src/common/string.cpp), step for step.
bool wx_matches(std::string_view mask, std::string_view text) {
    constexpr std::size_t kNone = std::string_view::npos;
    std::size_t m = 0, t = 0, star_mask = kNone, star_text = 0;
    for (;;) {
        while (m < mask.size()) {
            if (mask[m] == '*') {
                star_mask = m;
                star_text = t;
                m = mask.find_first_not_of("*?", m);
                if (m == kNone) return true;
                const std::size_t end = std::min(mask.find_first_of("*?", m), mask.size());
                const std::string_view literal = mask.substr(m, end - m);
                const std::size_t at = text.find(literal, t);
                if (at == kNone) return false;
                t = at + literal.size();
                m = end;
            } else if (t == text.size()) {
                return false;
            } else if (mask[m] == '?') {  // one character: all the bytes of it in UTF-8
                ++t;
                while (t < text.size() && (static_cast<unsigned char>(text[t]) & 0xC0u) == 0x80u) ++t;
                ++m;
            } else {
                if (mask[m] != text[t]) return false;
                ++m;
                ++t;
            }
        }
        if (t == text.size()) return true;
        if (star_mask == kNone) return false;
        t = star_text + 1;  // text is left: let the last '*' take one more
        m = star_mask;
        star_mask = kNone;
    }
}

}  // namespace

bool kicad_matches(std::string_view p, std::string_view t, bool case_sensitive) {
    if (case_sensitive) return wx_matches(p, t);
    std::string upper_p, upper_t;
    if (!ascii(p) || !ascii(t)) {
        p = upper_p = in_case(p, true);
        t = upper_t = in_case(t, true);
    }
    auto eq = [](char x, char y) { return lower(x) == lower(y); };
    // Past the character at i: all of its bytes in UTF-8, as '?' is one character to KiCad.
    auto next = [&](std::size_t i) {
        do ++i;
        while (i < t.size() && (static_cast<unsigned char>(t[i]) & 0xC0u) == 0x80u);
        return i;
    };
    std::size_t pi = 0, ti = 0, star = std::string_view::npos, mark = 0;
    while (ti < t.size()) {
        if (pi < p.size() && p[pi] == '?') {
            ++pi;
            ti = next(ti);
        } else if (pi < p.size() && p[pi] != '*' && eq(p[pi], t[ti])) {
            ++pi;
            ++ti;
        } else if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            mark = ti;
        } else if (star != std::string_view::npos) {
            pi = star + 1;
            ti = mark = next(mark);
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*') ++pi;
    return pi == p.size();
}

int match_dp_suffix(std::string_view net, std::string& complement, std::string& base) {
    int rv = 0;
    std::size_t count = 0;
    std::string comp;
    for (auto it = net.rbegin(); it != net.rend() && rv == 0; ++it, ++count) {
        char ch = *it;
        if ((ch >= '0' && ch <= '9') || ch == '_') continue;
        if (ch == '+') {
            comp = "-";
            rv = 1;
        } else if (ch == '-') {
            comp = "+";
            rv = -1;
        } else if (ch == 'N') {
            comp = "P";
            rv = -1;
        } else if (ch == 'P') {
            comp = "N";
            rv = 1;
        } else {
            break;
        }
    }
    if (rv != 0 && count >= 1) {
        base = std::string(net.substr(0, net.size() - count));
        complement = base + comp + std::string(net.substr(net.size() - (count - 1)));
    }
    return rv;
}

// ---------------------------------------------------------------------------------------------
// Expressions

std::string_view item_type_name(const RuleItem& it) {
    if (!it.type_name.empty()) return it.type_name;
    switch (it.type) {
        case RuleItemType::Track:
        case RuleItemType::Arc: return "Track";
        case RuleItemType::Via: return "Via";
        case RuleItemType::Pad: return "Pad";
        case RuleItemType::Zone: return "Zone";
        case RuleItemType::Footprint: return "Footprint";
        case RuleItemType::Graphic: return "Graphic";
        case RuleItemType::Text: return "Text";
        case RuleItemType::TextBox: return "Text Box";
        case RuleItemType::Dimension: return "Dimension";
        case RuleItemType::Leader: return "Leader";
        case RuleItemType::TableCell: return "Table Cell";
        case RuleItemType::Table: return "Table";
        case RuleItemType::Barcode: return "Barcode";
        case RuleItemType::Other: break;
    }
    return {};
}

namespace {

enum class Op : std::uint8_t {
    Number, String, Null,
    Prop,       // A./B. property
    LayerL,     // L.Layer
    Call,       // A./B./AB. function
    Unsupported, JumpFalse, JumpTrue,
    Add, Sub, Mul, Div, Less, Greater, LessEq, GreaterEq, Eq, NotEq, And, Or, Not,
};

enum class Prop : std::uint8_t {
    NetName, NetClass, Type, Layer, ViaType, Width, Diameter, Hole, PadType, PadShape, PadNumber, Reference, Net,
    FabProperty, ComponentClass, ComponentClassName, Height, Thickness, AutoThickness, Bold, Italic, Mirrored, Knockout,
    AutomaticallyUpdateNet, BackCovering, BackPlugging, BackTenting, Capping, CenterX, CenterY, Clearance,
    ClearanceOverride, CopperLayers, CornerRadius, CornerRadiusRatio, CornerRadiusSize, DoNotPopulate, Enable, EndX,
    EndY, ExcludeFromBillOfMaterials, ExcludeFromPositionFiles, ExemptFromCourtyardRequirement, Fill, FillMode,
    Filling, Font, FootprintType, FrontCovering, FrontPlugging, FrontTenting, HatchGap, HatchMinimumHoleRatio,
    HatchWidth, HoleShape, HoleSizeX, HoleSizeY, HorizontalJustification, KeepOutFootprints, KeepOutPads,
    KeepOutTracks, KeepOutVias, KeepOutZoneFills, KeepUpright, Keywords, LayerBottom, LayerTop, LibraryDescription,
    LibraryLink, LineStyle, LineWidth, Locked, MinimumWidth, Name, NotInSchematic, NumberBox, Orientation,
    PadConnections, PadToDieDelay, PadToDieLength, PinName, PinType, PositionX, PositionY, Radius, RemoveIslands, Shape, SizeX, SizeY,
    SmoothingAmount, SmoothingEffort, Soldermask, SoldermaskMarginOverride, SolderpasteMarginOverride,
    SolderpasteMarginRatioOverride, SourceName, SourceType, StartX, StartY, Text, ThermalReliefGap,
    ThermalReliefSpokeAngle, ThermalReliefSpokeWidth, ThermalSpokeTemplate, VerticalJustification, Visible,
    ZoneConnectionStyle, NetClassName, EnableTeardrops, BestLengthRatio, MaxLength, BestWidthRatio, MaxWidth,
    CurvedTeardrops, PreferZoneConnections, AllowTeardropsToSpanTwoTracks, MaxWidthRatio,
};

enum class Fn : std::uint8_t {
    InDiffPair, IsCoupledDiffPair, HasNetclass, HasExactNetclass, IsPlated, IsMicroVia, IsBlindVia, IsBuriedVia,
    IsBlindBuriedVia, ExistsOnLayer, MemberOfFootprint, MemberOfGroup, MemberOfSheet,
    MemberOfSheetOrChildren, GetField, HasComponentClass, Area, FromToPath,
};

enum class Domain : std::uint8_t { Unscaled, Distance, Degrees, Time };

struct Operand {
    Op op = Op::Number;
    double number = 0;
    Domain domain = Domain::Unscaled;
    std::string str;
    FromTo path;
    bool wildcard = false;  // string literal holding * or ?
    int item = 0;           // 0 = A, 1 = B, 2 = AB
    Prop prop = Prop::NetName;
    Fn fn = Fn::InDiffPair;
    AreaFn area = AreaFn::IntersectsArea;
    int area_target = -1;   // area functions: the item 'A' (0) or 'B' (1) names, -1 for a name
};

struct Expr : Operand {
    std::vector<std::shared_ptr<Expr>> kids;
};

// The instructions of a subexpression occupy [begin, pc]. A branch skips
// the right operand and the logical operator when the left value decides it.
constexpr unsigned kA = 1, kB = 2, kLayer = 4;
struct Instruction : Operand {
    std::size_t begin = 0, target = 0;
    unsigned inputs = 0;
    bool nets_only = true;
};

struct Slot {
    std::size_t end = 0;
    int side = 0;
    enum Key { Item, Net, Layer, Area } key = Item;
    bool has_from_to = false;
    std::vector<double> values;
    std::vector<std::uint64_t> masks;

    std::optional<double> lookup(const RuleItem* it, int layer) const {
        if (key == Area) {
            if (!it || static_cast<std::size_t>(it->area_class) >= masks.size() || layer < -1 || layer >= 63) return {};
            return static_cast<double>((masks[it->area_class] >> (layer < 0 ? 63 : layer)) & 1u);
        }
        std::size_t i = static_cast<std::size_t>(layer) + 1;
        if (key != Layer) {
            if (!it || (key == Net && !it->connected)) return {};
            // A cached expression cannot tell us if a branch reached fromTo().
            if (key == Item && has_from_to && it->path_changes) return {};
            i = static_cast<std::size_t>(key == Net ? it->net : it->cache_index);
        }
        if (i >= values.size()) return {};
        return values[i];
    }
};

struct BoundRule {
    std::vector<Slot> slots;
    // Only conditions that need both nets allocate a pair table.
    struct Pairs {
        std::mutex mutex;
        // Rows 0..n-1 have lengths 1..n. Only the lower triangle is
        // necessary because matches() tries both orders of the pair.
        std::size_t nets = 0;
        std::vector<std::uint8_t> triangle;  // 0 unknown, 1 false, 2 true
        std::unordered_map<std::uint64_t, bool> results;
    };
    std::unique_ptr<Pairs> pairs;
};
}  // namespace

struct Program {
    std::vector<Instruction> code;
    std::size_t stack = 1;
};

struct RuleBindings {
    std::vector<BoundRule> rules;
    std::vector<int> classes;
    std::vector<std::uint64_t> layer_matches;
};

namespace {

// --- lexer (LIBEVAL::COMPILER::lexDefault) ---

enum class Tok : std::uint8_t {
    End, Number, Unit, String, Ident, Eq, NotEq, LessEq, GreaterEq, And, Or, Plus, Minus, Mul, Div, Less, Greater,
    Not, LParen, RParen, Dot, Comma, Semi, Bad,
};

struct Token {
    Tok t = Tok::End;
    std::string text;
    double scale = 1;  // a unit's factor to nm (0 for degrees, kept as written)
};

class Lexer {
public:
    Lexer(std::string_view s, bool file) : s_(s), file_(file) {}

    Token next() {
        while (i_ < s_.size() && (file_ ? s_[i_] == ' ' : std::isspace(static_cast<unsigned char>(s_[i_])))) ++i_;
        Token tk;
        if (i_ >= s_.size()) return tk;
        char c = s_[i_];
        if (std::isdigit(static_cast<unsigned char>(c))) {
            bool sep = false;
            std::string num;
            while (i_ < s_.size()) {
                char d = s_[i_];
                bool is_sep = d == '.' || d == ',';
                if (std::isdigit(static_cast<unsigned char>(d))) {
                    num += d;
                } else if (is_sep && !sep) {
                    num += '.';
                    sep = true;
                } else {
                    break;
                }
                ++i_;
            }
            tk.t = Tok::Number;
            tk.text = num;
            return tk;
        }
        static const struct {
            const char* name;
            double scale;
        } kUnits[] = {{"mil", 25400}, {"mm", 1e6}, {"in", 25.4e6}, {"deg", 0}, {"fs", 1e3}, {"ps", 1e6}};
        for (const auto& u : kUnits) {
            std::size_t n = std::char_traits<char>::length(u.name);
            if (s_.substr(i_, n) == u.name && (i_ + n >= s_.size() || !std::isalnum(static_cast<unsigned char>(s_[i_ + n])))) {
                i_ += n;
                tk.t = Tok::Unit;
                tk.text = u.name;
                tk.scale = u.scale;
                return tk;
            }
        }
        if (c == '\'') {
            // TOKENIZER::GetString also ends a string at the end of the expression.
            tk.t = Tok::String;
            ++i_;
            while (i_ < s_.size() && s_[i_] != '\'') {
                if (s_[i_] == '\\' && i_ + 1 < s_.size() && s_[i_ + 1] == '\'') ++i_;
                tk.text += s_[i_++];
            }
            if (i_ < s_.size()) ++i_;
            else if (!file_) {
                tk.t = Tok::Bad;
                tk.text = "unterminated string";
            }
            return tk;
        }
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            std::size_t st = i_;
            while (i_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[i_])) || s_[i_] == '_')) ++i_;
            tk.t = Tok::Ident;
            tk.text = std::string(s_.substr(st, i_ - st));
            return tk;
        }
        static const struct {
            const char* text;
            Tok t;
        } kTwo[] = {{"==", Tok::Eq}, {"!=", Tok::NotEq}, {"<=", Tok::LessEq}, {">=", Tok::GreaterEq}, {"&&", Tok::And}, {"||", Tok::Or}};
        for (const auto& o : kTwo) {
            if (s_.substr(i_, 2) == o.text) {
                i_ += 2;
                tk.t = o.t;
                return tk;
            }
        }
        ++i_;
        switch (c) {
            case '+': tk.t = Tok::Plus; break;
            case '-': tk.t = Tok::Minus; break;
            case '*': tk.t = Tok::Mul; break;
            case '/': tk.t = Tok::Div; break;
            case '<': tk.t = Tok::Less; break;
            case '>': tk.t = Tok::Greater; break;
            case '!': tk.t = Tok::Not; break;
            case '(': tk.t = Tok::LParen; break;
            case ')': tk.t = Tok::RParen; break;
            case '.': tk.t = Tok::Dot; break;
            case ',': tk.t = Tok::Comma; break;
            case ';': tk.t = Tok::Semi; break;
            default:
                tk.t = Tok::Bad;
                tk.text = std::string("unrecognized character '") + c + "'";
        }
        return tk;
    }

private:
    std::string_view s_;
    bool file_;
    std::size_t i_ = 0;
};

// --- parser: KiCad's grammar.lemon precedences, lowest first ---
//   ,  &&  ||  (comparisons, non-associative)  !  (+ -)  (* /)  (. non-associative)
// Note || binds tighter than &&, as in KiCad.

struct SyntaxError {
    std::string what;
    bool parse = false;  // true: CST_PARSE (lexer/grammar); false: CST_CODEGEN
};

// A parse tree node before code generation.
struct Node {
    enum Kind { Num, Str, Ident, Call, Bin, Unary, Ref } kind = Num;
    Tok op = Tok::End;
    std::string text;
    double scale = 1;
    Domain domain = Domain::Unscaled;
    bool has_unit = false;
    std::vector<std::unique_ptr<Node>> kids;
};
using NodeP = std::unique_ptr<Node>;

int precedence(Tok t) {
    switch (t) {
        case Tok::Comma: return 1;
        case Tok::And: return 2;
        case Tok::Or: return 3;
        case Tok::Eq: case Tok::NotEq: case Tok::Less: case Tok::Greater: case Tok::LessEq: case Tok::GreaterEq: return 5;
        case Tok::Plus: case Tok::Minus: return 7;
        case Tok::Mul: case Tok::Div: return 8;
        case Tok::Dot: return 9;
        default: return -1;
    }
}

enum class Expression { Standalone, Condition, Limit, Count };

class Parser {
public:
    Parser(std::string_view s, Expression mode) : lex_(s, mode != Expression::Standalone), mode_(mode) { advance(); }

    bool saw_unit() const { return saw_unit_; }

    NodeP parse() {
        if (mode_ == Expression::Condition && cur_.t == Tok::End) {
            auto one = std::make_unique<Node>();
            one->text = "1";
            return one;
        }
        NodeP n = expr(1);
        if (mode_ == Expression::Standalone)
            while (cur_.t == Tok::Semi) advance();
        if (cur_.t != Tok::End) fail("unexpected input");
        // LIBEVAL tests for missing units only with one number in the expression (CST_CODEGEN).
        if ((mode_ == Expression::Condition || mode_ == Expression::Limit) && numbers_ == 1 && !bare_.empty())
            throw SyntaxError{"missing units for '" + bare_ + "'", false};
        return n;
    }

private:
    Lexer lex_;
    Expression mode_;
    bool saw_unit_ = false;
    Token cur_;
    int depth_ = 0;
    int numbers_ = 0;
    std::string bare_;

    void advance() {
        cur_ = lex_.next();
        if (cur_.t == Tok::Bad) fail(cur_.text);
    }
    [[noreturn]] static void fail(const std::string& w) { throw SyntaxError{w, true}; }

    NodeP expr(int min_prec) {
        if (++depth_ > 200) fail("expression too deep");
        NodeP left = prefix();
        for (;;) {
            int p = precedence(cur_.t);
            if (p < min_prec || p < 0) break;
            Tok op = cur_.t;
            advance();
            bool nonassoc = p == 5 || p == 9;
            NodeP right = expr(p + 1);
            auto n = std::make_unique<Node>();
            n->kind = op == Tok::Dot ? Node::Ref : Node::Bin;
            n->op = op;
            n->kids.push_back(std::move(left));
            n->kids.push_back(std::move(right));
            left = std::move(n);
            if (nonassoc && precedence(cur_.t) == p) fail("operators that can't be chained");
        }
        --depth_;
        return left;
    }

    NodeP prefix() {
        if (cur_.t == Tok::Not) {
            advance();
            auto n = std::make_unique<Node>();
            n->kind = Node::Unary;
            n->op = Tok::Not;
            n->kids.push_back(expr(7));  // binds tighter than comparisons
            return n;
        }
        if (cur_.t == Tok::Minus) {
            ++numbers_;  // LIBEVAL compiles unary minus as zero minus the operand.
            advance();
            auto n = std::make_unique<Node>();
            n->kind = Node::Unary;
            n->op = Tok::Minus;
            n->kids.push_back(expr(8));
            return n;
        }
        if (cur_.t == Tok::Plus) {
            advance();
            return expr(8);
        }
        return primary();
    }

    NodeP primary() {
        auto n = std::make_unique<Node>();
        switch (cur_.t) {
            case Tok::Number:
                ++numbers_;
                n->kind = Node::Num;
                n->text = cur_.text;
                advance();
                if (cur_.t == Tok::Unit) {
                    saw_unit_ = true;
                    n->domain = cur_.text == "deg" ? Domain::Degrees :
                                cur_.text == "fs" || cur_.text == "ps" ? Domain::Time : Domain::Distance;
                    n->has_unit = true;
                    n->scale = cur_.scale;
                    advance();
                } else {
                    bare_ = n->text;
                }
                return n;
            case Tok::String:
                n->kind = Node::Str;
                n->text = cur_.text;
                advance();
                return n;
            case Tok::Ident:
                n->kind = Node::Ident;
                n->text = cur_.text;
                advance();
                if (cur_.t == Tok::LParen) {
                    advance();
                    n->kind = Node::Call;
                    if (cur_.t != Tok::RParen) {
                        NodeP args = expr(1);
                        flatten_args(std::move(args), n->kids);
                        // LIBEVAL preflight pushes all arguments before it checks the call.
                        if (n->kids.size() > 100) fail("expression evaluation stack overflow");
                    }
                    if (cur_.t != Tok::RParen) fail("missing ')'");
                    validate_name(*n, mode_ != Expression::Standalone);
                    advance();
                }
                return n;
            case Tok::LParen: {
                advance();
                NodeP inner = expr(1);
                if (cur_.t != Tok::RParen) fail("missing ')'");
                advance();
                return inner;
            }
            default: fail("unexpected token");
        }
    }

    // Validate every nested call before an unsupported outer call can skip it.
    static void validate_name(const Node& field, bool file) {
        std::string name;
        for (char ch : field.text) name += lower(ch);
        // LIBEVAL passes the text of each argument node to the function during
        // preflight. The function pops its arguments. A property or an operator
        // has no text. existsOnLayer, getField and fromTo return before testing
        // for empty text when no item is bound.
        const bool group_name = name == "memberofgroup" || name == "memberof";
        const bool sheet_name = name == "memberofsheet" || name == "memberofsheetorchildren";
        const bool component_name = name == "hascomponentclass";
        const bool courtyard_name = name == "intersectscourtyard" || name == "intersectsfrontcourtyard" ||
                                    name == "intersectsbackcourtyard" || name == "insidecourtyard" ||
                                    name == "insidefrontcourtyard" || name == "insidebackcourtyard";
        const bool footprint_name = courtyard_name || name == "memberoffootprint";
        const bool area_name = name == "intersectsarea" || name == "enclosedbyarea" || name == "intersectskeepout" || name == "insidearea";
        const bool exists_layer = file && name == "existsonlayer";
        const bool from_to = name == "fromto";
        const bool needs_name = file && (name == "hasnetclass" || name == "hasexactnetclass" ||
            name == "indiffpair" || name == "memberoffootprint" || name == "intersectsarea" || name == "enclosedbyarea" ||
            name == "intersectskeepout" || name == "insidearea" || name == "intersectscourtyard" || name == "insidecourtyard" ||
            name == "intersectsfrontcourtyard" || name == "insidefrontcourtyard" || name == "intersectsbackcourtyard" ||
            name == "insidebackcourtyard");
        if (area_name || footprint_name || group_name || sheet_name || component_name || name == "getfield" || exists_layer || from_to || needs_name) {
            for (const auto& k : field.kids)
                if (k->kind == Node::Ident && !iequals(k->text, "null") && k->text != "A" && k->text != "B" &&
                    k->text != "AB" && k->text != "L")
                    throw SyntaxError{"unrecognized item '" + k->text + "'", false};
            if (from_to) {
                if (field.kids.size() < 2)
                    throw SyntaxError{"missing argument to " + field.text + "()", false};
                return;
            }
            const Node* arg = field.kids.empty() ? nullptr : field.kids.back().get();
            const bool allows_empty = name == "getfield" || exists_layer;
            if (!arg || (!allows_empty && arg->text.empty())) {
                const char* what = group_name ? "group" : sheet_name ? "sheet" : component_name ? "component class"
                                 : footprint_name ? "footprint" : area_name ? "area" : exists_layer ? "layer" : needs_name ? "item" : "field";
                throw SyntaxError{std::string("missing ") + what + " name argument to " + field.text + "()", false};
            }
        }
    }

    static void flatten_args(NodeP a, std::vector<NodeP>& out) {
        if (a->kind == Node::Bin && a->op == Tok::Comma) {
            flatten_args(std::move(a->kids[0]), out);
            flatten_args(std::move(a->kids[1]), out);
        } else {
            out.push_back(std::move(a));
        }
    }
};

// KiCad's canonical names of the non-copper layers (for (layer ...) and existsOnLayer()).
// In PCB_LAYER_ID order. Mask and copper layers alternate at the start of the stack.
const char* const kNonCopper[] = {"F.Mask", "B.Mask", "F.SilkS", "B.SilkS", "F.Adhes", "B.Adhes", "F.Paste", "B.Paste",
                                  "Dwgs.User", "Cmts.User", "Eco1.User", "Eco2.User", "Edge.Cuts", "Margin", "B.CrtYd",
                                  "F.CrtYd", "B.Fab", "F.Fab"};

// --- code generation ---

struct PropInfo {
    const char* name;  // KiCad's property name, '_' for ' '
    Prop prop;
};
const PropInfo kProps[] = {
    {"NetName", Prop::NetName}, {"NetClass", Prop::NetClass}, {"Type", Prop::Type}, {"Layer", Prop::Layer},
    {"Via_Type", Prop::ViaType}, {"Width", Prop::Width}, {"Diameter", Prop::Diameter}, {"Hole", Prop::Hole},
    {"Pad_Type", Prop::PadType}, {"Pad_Shape", Prop::PadShape}, {"Pad_Number", Prop::PadNumber}, {"Reference", Prop::Reference},
    {"ComponentClass", Prop::ComponentClass},
    {"Component_Class", Prop::ComponentClassName},
    {"Height", Prop::Height}, {"Thickness", Prop::Thickness}, {"Auto_Thickness", Prop::AutoThickness},
    {"Bold", Prop::Bold}, {"Italic", Prop::Italic}, {"Mirrored", Prop::Mirrored}, {"Knockout", Prop::Knockout},
    {"Net", Prop::Net}, {"Fabrication_Property", Prop::FabProperty},
    {"Automatically_Update_Net", Prop::AutomaticallyUpdateNet},
    {"Back_covering", Prop::BackCovering},
    {"Back_plugging", Prop::BackPlugging},
    {"Back_tenting", Prop::BackTenting},
    {"Capping", Prop::Capping},
    {"Center_X", Prop::CenterX},
    {"Center_Y", Prop::CenterY},
    {"Clearance", Prop::Clearance},
    {"Clearance_Override", Prop::ClearanceOverride},
    {"Copper_Layers", Prop::CopperLayers},
    {"Corner_Radius", Prop::CornerRadius},
    {"Corner_Radius_Ratio", Prop::CornerRadiusRatio},
    {"Corner_Radius_Size", Prop::CornerRadiusSize},
    {"Do_not_Populate", Prop::DoNotPopulate},
    {"Enable", Prop::Enable},
    {"End_X", Prop::EndX},
    {"End_Y", Prop::EndY},
    {"Exclude_From_Bill_of_Materials", Prop::ExcludeFromBillOfMaterials},
    {"Exclude_From_Position_Files", Prop::ExcludeFromPositionFiles},
    {"Exempt_From_Courtyard_Requirement", Prop::ExemptFromCourtyardRequirement},
    {"Fill", Prop::Fill},
    {"Fill_Mode", Prop::FillMode},
    {"Filling", Prop::Filling},
    {"Font", Prop::Font},
    {"Footprint_Type", Prop::FootprintType},
    {"Front_covering", Prop::FrontCovering},
    {"Front_plugging", Prop::FrontPlugging},
    {"Front_tenting", Prop::FrontTenting},
    {"Hatch_Gap", Prop::HatchGap},
    {"Hatch_Minimum_Hole_Ratio", Prop::HatchMinimumHoleRatio},
    {"Hatch_Width", Prop::HatchWidth},
    {"Hole_Shape", Prop::HoleShape},
    {"Hole_Size_X", Prop::HoleSizeX},
    {"Hole_Size_Y", Prop::HoleSizeY},
    {"Horizontal_Justification", Prop::HorizontalJustification},
    {"Keep_Out_Footprints", Prop::KeepOutFootprints},
    {"Keep_Out_Pads", Prop::KeepOutPads},
    {"Keep_Out_Tracks", Prop::KeepOutTracks},
    {"Keep_Out_Vias", Prop::KeepOutVias},
    {"Keep_Out_Zone_Fills", Prop::KeepOutZoneFills},
    {"Keep_Upright", Prop::KeepUpright},
    {"Keywords", Prop::Keywords},
    {"Layer_Bottom", Prop::LayerBottom},
    {"Layer_Top", Prop::LayerTop},
    {"Library_Description", Prop::LibraryDescription},
    {"Library_Link", Prop::LibraryLink},
    {"Line_Style", Prop::LineStyle},
    {"Line_Width", Prop::LineWidth},
    {"Locked", Prop::Locked},
    {"Minimum_Width", Prop::MinimumWidth},
    {"Name", Prop::Name},
    {"Not_in_Schematic", Prop::NotInSchematic},
    {"Number_Box", Prop::NumberBox},
    {"Orientation", Prop::Orientation},
    {"Pad_Connections", Prop::PadConnections},
    {"Pad_To_Die_Delay", Prop::PadToDieDelay},
    {"Pad_To_Die_Length", Prop::PadToDieLength},
    {"Pin_Name", Prop::PinName},
    {"Pin_Type", Prop::PinType},
    {"Position_X", Prop::PositionX},
    {"Position_Y", Prop::PositionY},
    {"Radius", Prop::Radius},
    {"Remove_Islands", Prop::RemoveIslands},
    {"Shape", Prop::Shape},
    {"Size_X", Prop::SizeX},
    {"Size_Y", Prop::SizeY},
    {"Smoothing_Amount", Prop::SmoothingAmount},
    {"Smoothing_Effort", Prop::SmoothingEffort},
    {"Soldermask", Prop::Soldermask},
    {"Soldermask_Margin_Override", Prop::SoldermaskMarginOverride},
    {"Solderpaste_Margin_Override", Prop::SolderpasteMarginOverride},
    {"Solderpaste_Margin_Ratio_Override", Prop::SolderpasteMarginRatioOverride},
    {"Source_Name", Prop::SourceName},
    {"Source_Type", Prop::SourceType},
    {"Start_X", Prop::StartX},
    {"Start_Y", Prop::StartY},
    {"Text", Prop::Text},
    {"Thermal_Relief_Gap", Prop::ThermalReliefGap},
    {"Thermal_Relief_Spoke_Angle", Prop::ThermalReliefSpokeAngle},
    {"Thermal_Relief_Spoke_Width", Prop::ThermalReliefSpokeWidth},
    {"Thermal_Spoke_Template", Prop::ThermalSpokeTemplate},
    {"Vertical_Justification", Prop::VerticalJustification},
    {"Visible", Prop::Visible},
    {"Zone_Connection_Style", Prop::ZoneConnectionStyle},
    {"Net_Class", Prop::NetClassName},
    {"Enable_Teardrops", Prop::EnableTeardrops},
    {"Best_Length_Ratio", Prop::BestLengthRatio},
    {"Max_Length", Prop::MaxLength},
    {"Best_Width_Ratio", Prop::BestWidthRatio},
    {"Max_Width", Prop::MaxWidth},
    {"Curved_Teardrops", Prop::CurvedTeardrops},
    {"Prefer_Zone_Connections", Prop::PreferZoneConnections},
    {"Allow_Teardrops_To_Span_Two_Tracks", Prop::AllowTeardropsToSpanTwoTracks},
    {"Max_Width_Ratio", Prop::MaxWidthRatio},
    {"Origin_X", Prop::StartX},
    {"Origin_Y", Prop::StartY},
};

bool same_property(std::string_view field, std::string_view name) {
    if (field.size() != name.size()) return false;
    for (std::size_t i = 0; i < field.size(); ++i) {
        char a = field[i] == ' ' ? '_' : field[i], b = name[i];
        if (lower(a) != lower(b)) return false;
    }
    return true;
}

struct FnInfo {
    const char* name;  // lower case
    Fn fn;
    AreaFn area;
    int args;
};
const FnInfo kFns[] = {
    {"fromto", Fn::FromToPath, AreaFn::IntersectsArea, 2},
    {"indiffpair", Fn::InDiffPair, AreaFn::IntersectsArea, 1},
    {"iscoupleddiffpair", Fn::IsCoupledDiffPair, AreaFn::IntersectsArea, 0},
    {"hasnetclass", Fn::HasNetclass, AreaFn::IntersectsArea, 1},
    {"hasexactnetclass", Fn::HasExactNetclass, AreaFn::IntersectsArea, 1},
    {"isplated", Fn::IsPlated, AreaFn::IntersectsArea, 0},
    {"ismicrovia", Fn::IsMicroVia, AreaFn::IntersectsArea, 0},
    {"isblindvia", Fn::IsBlindVia, AreaFn::IntersectsArea, 0},
    {"isburiedvia", Fn::IsBuriedVia, AreaFn::IntersectsArea, 0},
    {"isblindburiedvia", Fn::IsBlindBuriedVia, AreaFn::IntersectsArea, 0},
    {"existsonlayer", Fn::ExistsOnLayer, AreaFn::IntersectsArea, 1},
    {"memberoffootprint", Fn::MemberOfFootprint, AreaFn::IntersectsArea, 1},
    {"memberofgroup", Fn::MemberOfGroup, AreaFn::IntersectsArea, 1},
    {"memberof", Fn::MemberOfGroup, AreaFn::IntersectsArea, 1},  // KiCad's old name for it
    {"memberofsheet", Fn::MemberOfSheet, AreaFn::IntersectsArea, 1},
    {"memberofsheetorchildren", Fn::MemberOfSheetOrChildren, AreaFn::IntersectsArea, 1},
    {"getfield", Fn::GetField, AreaFn::IntersectsArea, 1},
    {"hascomponentclass", Fn::HasComponentClass, AreaFn::IntersectsArea, 1},
    {"intersectsarea", Fn::Area, AreaFn::IntersectsArea, 1},
    {"enclosedbyarea", Fn::Area, AreaFn::EnclosedByArea, 1},
    {"intersectskeepout", Fn::Area, AreaFn::IntersectsKeepout, 1},
    {"insidearea", Fn::Area, AreaFn::IntersectsKeepout, 1},
    {"intersectscourtyard", Fn::Area, AreaFn::IntersectsCourtyard, 1},
    {"insidecourtyard", Fn::Area, AreaFn::IntersectsCourtyard, 1},
    {"intersectsfrontcourtyard", Fn::Area, AreaFn::IntersectsFrontCourtyard, 1},
    {"insidefrontcourtyard", Fn::Area, AreaFn::IntersectsFrontCourtyard, 1},
    {"intersectsbackcourtyard", Fn::Area, AreaFn::IntersectsBackCourtyard, 1},
    {"insidebackcourtyard", Fn::Area, AreaFn::IntersectsBackCourtyard, 1},
};
// Functions KiCad has that HyperDRC doesn't evaluate yet.
const char* const kKnownFns[] = {"innetchain", "hasnetchain", "innetchainclass",
                                  "customproperty", "hascustomproperty", "isstackedvia"};

// Properties accepted by PCBEXPR_UCODE::CreateVarRef but absent from kProps.
// The property table in tools/kicad_properties.json also includes names the
// lexer cannot spell and types the expression compiler cannot convert.
const char* const kUnevaluated[] = {
    "Arrow_Direction", "Arrow_Length", "Associated_Layer", "Backdrill_Mode", "Barcode_Type", "Border", "Border_Style",
    "Border_Width", "Bottom_Backdrill_Size", "Bottom_Counterbore_Depth", "Bottom_Countersink_Angle", "Cell_Separators",
    "Column_Width", "ComponentClass", "Component_Class", "Crossbar_Height", "Error_Correction",
    "Extension_Line_Offset", "Extension_Line_Overshoot", "External_Border", "Header_Border", "Hyperlink",
    "Initial_Side", "Keep_Aligned_with_Dimension", "Leader_Length", "Line_Thickness", "Margin_Bottom", "Margin_Left",
    "Margin_Right", "Margin_Top", "Margin_X", "Margin_Y", "Max_Amplitude", "Min_Amplitude", "Min_Spacing",
    "Override_Custom_Rules", "Override_Text", "Parent", "Precision", "Prefix", "Rounded", "Row_Height",
    "Row_Separators", "Scale", "Separators_Style", "Separators_Width", "Show_Text", "Size", "Suffix",
    "Suppress_Trailing_Zeroes", "Target_Delay", "Target_Length", "Target_Skew", "Target_Skew_Delay", "Text_Frame",
    "Text_Position", "Text_Size", "Top_Backdrill_Size", "Top_Counterbore_Depth", "Top_Countersink_Angle",
    "Transform_Offset_X", "Transform_Offset_Y", "Tuning_Mode", "Units", "Units_Format", "Update_Order"};

// The class that a footprint selector '${Class:name}' names; nullopt for another selector.
std::optional<std::string_view> class_selector(std::string_view s) {
    constexpr std::string_view kStart = "${class:";
    if (s.size() <= kStart.size() || s.back() != '}' || !iequals(s.substr(0, kStart.size()), kStart)) return std::nullopt;
    return s.substr(kStart.size(), s.size() - kStart.size() - 1);
}

// Whether the text has a text variable: '${...}', but not a class selector (KiCad's
// checkUnresolvedTextVariable).
bool has_text_variable(std::string_view s) {
    for (std::size_t at = s.find("${"); at != std::string_view::npos; at = s.find("${", at + 2)) {
        const std::size_t end = s.find('}', at + 2);
        if (end == std::string_view::npos || !iequals(s.substr(at + 2, 6), "class:")) return true;
    }
    return false;
}

class CodeGen {
public:
    explicit CodeGen(Condition& c, Expression mode, bool text_only = false, bool drawings = false, bool assignment = false)
        : c_(c), mode_(mode), text_only_(text_only), drawings_(drawings), assignment_(assignment) {}

    std::shared_ptr<Expr> gen(const Node& n) {
        auto e = std::make_shared<Expr>();
        switch (n.kind) {
            case Node::Num: {
                double v = 0;
                parse_number(n.text, v);
                e->op = Op::Number;
                e->number = n.has_unit && n.scale > 0 ? v * n.scale : v;
                e->domain = n.domain;
                return e;
            }
            case Node::Str:
                e->op = Op::String;
                e->str = n.text;
                e->wildcard = n.text.find_first_of("*?") != std::string::npos;
                return e;
            case Node::Ident:
                if (iequals(n.text, "null")) {
                    e->op = Op::Null;
                    return e;
                }
                if (mode_ != Expression::Standalone && n.text != "A" && n.text != "B" && n.text != "AB" && n.text != "L")
                    throw SyntaxError{"unrecognized item '" + n.text + "'"};
                return unsupported("'" + n.text + "' on its own");
            case Node::Call:
                if (mode_ != Expression::Standalone) throw SyntaxError{"function without an item"};
                return unsupported(n.text + "() without an item");
            case Node::Unary:
                if (n.op == Tok::Not) {
                    e->op = Op::Not;
                    e->kids.push_back(gen(*n.kids[0]));
                } else {  // unary minus: 0 - x
                    e->op = Op::Sub;
                    auto zero = std::make_shared<Expr>();
                    e->kids.push_back(zero);
                    e->kids.push_back(gen(*n.kids[0]));
                }
                return e;
            case Node::Bin:
                switch (n.op) {
                    case Tok::Plus: e->op = Op::Add; break;
                    case Tok::Minus: e->op = Op::Sub; break;
                    case Tok::Mul: e->op = Op::Mul; break;
                    case Tok::Div: e->op = Op::Div; break;
                    case Tok::Less: e->op = Op::Less; break;
                    case Tok::Greater: e->op = Op::Greater; break;
                    case Tok::LessEq: e->op = Op::LessEq; break;
                    case Tok::GreaterEq: e->op = Op::GreaterEq; break;
                    case Tok::Eq: e->op = Op::Eq; break;
                    case Tok::NotEq: e->op = Op::NotEq; break;
                    case Tok::And: e->op = Op::And; break;
                    case Tok::Or: e->op = Op::Or; break;
                    default: throw SyntaxError{"argument list outside a function call"};
                }
                e->kids.push_back(gen(*n.kids[0]));
                e->kids.push_back(gen(*n.kids[1]));
                // KiCad reports a type mismatch.
                if (assignment_ && ((is_text(*e->kids[0]) && is_number(*e->kids[1])) || (is_number(*e->kids[0]) && is_text(*e->kids[1]))))
                    return unsupported("a text together with a number");
                return e;
            case Node::Ref: return ref(n);
        }
        return unsupported("expression");  // not reached
    }

private:
    Condition& c_;
    Expression mode_;
    bool text_only_, drawings_;
    bool assignment_;

    // The type of an expression in an assignment; neither for null and what isn't supported.
    static bool is_number(const Expr& e) {
        if (e.op == Op::Prop)
            return e.prop == Prop::Width || e.prop == Prop::Diameter || e.prop == Prop::Hole || e.prop == Prop::Orientation;
        if (e.op == Op::Call && e.fn == Fn::GetField) return false;
        return e.op != Op::String && e.op != Op::Null && e.op != Op::Unsupported;
    }
    static bool is_text(const Expr& e) {
        return e.op == Op::String || (e.op == Op::Prop && !is_number(e)) || (e.op == Op::Call && e.fn == Fn::GetField);
    }

    std::shared_ptr<Expr> unsupported(const std::string& what) {
        if (std::find(c_.unsupported.begin(), c_.unsupported.end(), what) == c_.unsupported.end()) c_.unsupported.push_back(what);
        auto e = std::make_shared<Expr>();
        e->op = Op::Unsupported;
        return e;
    }

    std::shared_ptr<Expr> ref(const Node& n) {
        const Node& base = *n.kids[0];
        const Node& field = *n.kids[1];
        if (base.kind != Node::Ident) throw SyntaxError{"expected A, B, AB or L before '.'"};
        const std::string& var = base.text;
        int item;
        if (var == "A") item = 0;
        else if (var == "B") item = 1;
        else if (var == "AB") item = 2;
        else if (var == "L") item = 3;
        else throw SyntaxError{"unrecognized item '" + var + "'"};
        if (item == 1 || item == 2) c_.uses_b = true;
        auto e = std::make_shared<Expr>();
        if (field.kind == Node::Ident) {
            if (item == 3 && iequals(field.text, "Layer")) {
                if (assignment_) return unsupported("L.Layer in a component class assignment");
                e->op = Op::LayerL;
                c_.uses_layer = true;
                c_.uses_test_layer = true;
                return e;
            }
            if (item == 3 && (iequals(field.text, "NetName") || iequals(field.text, "NetClass") ||
                              iequals(field.text, "ComponentClass") || iequals(field.text, "Type")))
                throw SyntaxError{"L has only a Layer"};
            // PCBEXPR_UCODE maps AB to A except for its special references.
            if (item == 2 && (iequals(field.text, "NetName") || iequals(field.text, "NetClass") ||
                              iequals(field.text, "ComponentClass") || iequals(field.text, "Type")))
                throw SyntaxError{"AB has no properties of this kind"};
            for (const auto& p : kProps) {
                if (same_property(field.text, p.name)) {
                    if (p.prop == Prop::ComponentClass || p.prop == Prop::ComponentClassName) {
                        // KiCad would ask for the classes while it computes them.
                        if (assignment_) return unsupported("ComponentClass in a component class assignment");
                        c_.uses_component_class = true;
                        c_.uses_footprint = true;
                    }
                    if (item == 3) return unsupported("property L." + field.text);
                    if (p.prop == Prop::Height || (p.prop > Prop::Knockout && p.prop != Prop::NetClassName))
                        c_.uses_source = true;
                    e->op = Op::Prop;
                    e->prop = p.prop;
                    e->item = item == 2 ? 0 : item;
                    if (p.prop == Prop::Reference || p.prop == Prop::PadNumber) c_.uses_footprint = true;
                    if (p.prop == Prop::Width || p.prop == Prop::Diameter || p.prop == Prop::Hole) c_.uses_sizes = true;
                    if (p.prop == Prop::Layer) c_.uses_layer = true;
                    if (p.prop != Prop::NetName && p.prop != Prop::NetClass && p.prop != Prop::NetClassName && p.prop != Prop::Net) c_.per_item = true;
                    return e;
                }
            }
            if (mode_ != Expression::Standalone && std::none_of(std::begin(kUnevaluated), std::end(kUnevaluated),
                    [&](const char* name) { return same_property(field.text, name); }))
                throw SyntaxError{"unrecognized property '" + field.text + "'"};
            return unsupported("property " + var + "." + field.text);
        }
        if (field.kind != Node::Call) throw SyntaxError{"expected a property or function after '.'"};
        // KiCad also compiles arguments the outer function does not consume.
        // Use the normal expression checks, including receiver and function
        // lookup, without adding the nested expression to the rule's inputs.
        for (const auto& arg : field.kids) {
            if (arg->kind == Node::Str || arg->kind == Node::Num) continue;
            Condition nested;
            CodeGen(nested, mode_, text_only_, drawings_, assignment_).gen(*arg);
        }
        std::string name;
        for (char ch : field.text) name += lower(ch);
        for (const auto& f : kFns) {
            if (name != f.name) continue;
            if (item == 3) return unsupported("L." + field.text + "()");
            const bool group = f.fn == Fn::MemberOfGroup, sheet = f.fn == Fn::MemberOfSheet || f.fn == Fn::MemberOfSheetOrChildren;
            if (static_cast<int>(field.kids.size()) != f.args) return unsupported(field.text + "() with " + std::to_string(field.kids.size()) + " arguments");
            e->op = Op::Call;
            e->fn = f.fn;
            e->area = f.area;
            e->item = item;
            for (const auto& k : field.kids)
                if (k->kind != Node::Str) return unsupported(field.text + "() with an argument that isn't a string");
            if (f.fn == Fn::FromToPath) {
                if (assignment_) return unsupported(field.text + "() in a component class assignment");
                // LIBEVAL pushes parameters on its compiler stack in source order.
                // They run in reverse order, so fromToFunc pops the first as "to".
                e->path = {field.kids[1]->text, field.kids[0]->text};
                c_.path_calls.push_back(e->path);
            } else if (f.args == 1) {
                e->str = field.kids[0]->text;
            }
            if (assignment_ && (f.fn == Fn::Area || f.fn == Fn::ExistsOnLayer || f.fn == Fn::HasComponentClass))
                return unsupported(field.text + "() in a component class assignment");
            if (f.fn == Fn::HasComponentClass) {
                c_.uses_component_class = true;
                c_.uses_footprint = true;
            }
            // memberOfFootprint() and the courtyard functions take a footprint selector.
            if ((f.fn == Fn::MemberOfFootprint || (f.fn == Fn::Area && f.area >= AreaFn::IntersectsCourtyard)) && e->str.size() > 1 &&
                e->str[0] == '$') {
                if (assignment_ || !class_selector(e->str)) return unsupported(field.text + "('" + e->str + "')");
                c_.uses_component_class = true;
            }
            if (f.fn == Fn::Area) c_.geometry = true;
            if (f.fn == Fn::ExistsOnLayer) c_.uses_layer = true;
            if (f.fn != Fn::InDiffPair && f.fn != Fn::IsCoupledDiffPair && f.fn != Fn::HasNetclass && f.fn != Fn::HasExactNetclass)
                c_.per_item = true;
            if (f.fn == Fn::ExistsOnLayer && !drawings_) {
                for (const char* nc : kNonCopper)
                    if (kicad_matches(e->str, nc)) return unsupported("existsOnLayer('" + e->str + "') (a non-copper layer)");
                if (kicad_matches(e->str, "Rescue")) return unsupported("existsOnLayer('" + e->str + "') (a non-copper layer)");
                for (int l = kTechnicalBase; !technical_name(l).empty(); ++l)
                    if (kicad_matches(e->str, technical_name(l))) return unsupported("existsOnLayer('" + e->str + "') (a non-copper layer)");
            }
            if (f.fn == Fn::GetField || f.fn == Fn::MemberOfFootprint || sheet) c_.uses_footprint = true;
            if (group) c_.uses_group = true;
            if (f.fn == Fn::Area) {
                // 'A' and 'B' (as written: KiCad compares the case) are the items of the pair,
                // whatever areas or footprints have those names.
                if (e->str == "A" || e->str == "B") {
                    e->area_target = e->str == "B" ? 1 : 0;
                    if (e->area_target == 1) c_.uses_b = true;
                    if (std::find(c_.area_item_calls.begin(), c_.area_item_calls.end(), f.area) == c_.area_item_calls.end())
                        c_.area_item_calls.push_back(f.area);
                    return e;
                }
                std::pair<AreaFn, std::string> call{f.area, e->str};
                if (std::find(c_.area_calls.begin(), c_.area_calls.end(), call) == c_.area_calls.end()) c_.area_calls.push_back(call);
            }
            return e;
        }
        for (const char* k : kKnownFns)
            if (name == k) return unsupported(field.text + "()");
        throw SyntaxError{"unrecognized function '" + field.text + "'"};
    }
};

// --- evaluation ---

// Unknown: HyperDRC does not know the value (indeterminate area/courtyard or holds()).
enum class VK : std::uint8_t { Undefined, Failed, Null, Num, Str, ComponentClass, ComponentClassName, NetClass, NetClassName, PinType, Net, Layer, Unknown };

struct Value {
    VK k = VK::Undefined;
    double num = 0;
    Domain domain = Domain::Unscaled;
    std::string_view str;            // Str: a literal of the condition, or a name the board keeps
    bool wildcard = false;
    const RuleItem* item = nullptr;  // NetClass / ComponentClass / Net
    int layer = -1;                  // Layer
};

struct Ctx {
    const RuleWorld& w;
    const RuleItem* items[2];
    int layer;
    Constraint constraint;
    const RuleBindings* bindings = nullptr;
    const BoundRule* rule = nullptr;
    bool matching = false;  // exclude speculative binding and partial evaluation
    bool three_valued = false;  // holds(): what isn't known makes the answer unknown, not false
};

Value unknown_value() {
    Value v;
    v.k = VK::Unknown;
    return v;
}

const char* via_type_name(int t) {
    static const char* const kNames[] = {"Through", "Blind", "Buried", "Micro"};
    return t >= 0 && t < 4 ? kNames[t] : "";
}

const char* pad_type_name(int t) {
    static const char* const kNames[] = {"Through-hole", "SMD", "Edge connector", "NPTH, mechanical"};
    return t >= 0 && t < 4 ? kNames[t] : "";
}

const char* pad_shape_name(int t) {
    static const char* const kNames[] = {"Circle", "Rectangle", "Oval", "Trapezoid", "Rounded rectangle", "Chamfered rectangle", "Custom"};
    return t >= 0 && t < 7 ? kNames[t] : "";
}

std::string joined_classes(const std::vector<std::string>& cls) {
    std::string s;
    for (std::size_t i = 0; i < cls.size(); ++i) s += (i ? "," : "") + cls[i];
    return s;
}

// The effective net class name: the class, or the classes joined with ',' (KiCad 9 composite
// classes), or Default.
std::string effective_class(const RuleWorld& w, int net) {
    const auto& cls = w.net_classes(net);
    return cls.empty() ? "Default" : joined_classes(cls);
}

// A NetClass or ComponentClass value: its classes, and the name of them all together (no
// component class: an empty name).
bool is_class(VK k) { return k == VK::NetClass || k == VK::ComponentClass; }

const std::vector<std::string>& classes_of(const Ctx& c, const Value& v) {
    return v.k == VK::NetClass ? c.w.net_classes(v.item->net) : c.w.footprint_classes(v.item->footprint);
}

std::string class_name_of(const Ctx& c, const Value& v) {
    return v.k == VK::NetClass ? effective_class(c.w, v.item->net) : joined_classes(classes_of(c, v));
}

// The value as a string, without copying where it can (`buf` holds a composite class name).
std::string_view as_string(const Ctx& c, const Value& v, std::string& buf) {
    switch (v.k) {
        case VK::PinType:
        case VK::Str: return v.str;
        case VK::NetClassName:
        case VK::NetClass: return buf = effective_class(c.w, v.item->net);
        case VK::ComponentClassName:
        case VK::ComponentClass: return buf = class_name_of(c, v);
        case VK::Net: return c.w.net_name(v.item->net);
        case VK::Layer: {
            auto names = c.w.layer_names(v.layer);
            return names.empty() ? std::string_view() : names[0];
        }
        default: return {};
    }
}

double as_double(const Value& v) { return v.k == VK::Num ? v.num : 0.0; }

bool is_stringish(VK k) {
    return k == VK::PinType || k == VK::NetClassName || k == VK::ComponentClassName || k == VK::Str ||
           is_class(k) || k == VK::Net || k == VK::Layer;
}

// LIBEVAL::VALUE::EqualTo
bool base_equal(const Ctx& c, const Value& a, const Value& b) {
    if (a.k == VK::Undefined || b.k == VK::Undefined) return false;
    if (a.k == VK::Null && b.k == VK::Null) return true;
    if (a.k == VK::Num && b.k == VK::Num) return a.num == b.num;
    if (is_stringish(a.k) && is_stringish(b.k)) {
        std::string ba, bb;
        std::string_view as = as_string(c, a, ba), bs = as_string(c, b, bb);
        if (b.wildcard) return kicad_matches(bs, as, false);
        return iequals(as, bs);
    }
    return false;
}

bool layer_matches(const Ctx& c, int layer, std::string_view pattern) {
    if (layer < 0) return false;
    for (std::string_view n : c.w.layer_names(layer))
        if (kicad_matches(pattern, n)) return true;
    return false;
}

bool equal(const Ctx& c, const Value& a, const Value& b) {
    if (a.k == VK::PinType) {
        std::string buf;
        const auto rhs = as_string(c, b, buf);
        auto matches = [&](std::string_view s) { return iequals(s, rhs) || kicad_matches(rhs, s); };
        return matches(a.str) || (a.str == "tri_state" && matches("Tri-state")) ||
               (a.str == "power_in" && matches("Power input")) || (a.str == "power_out" && matches("Power output")) ||
               (a.str == "no_connect" && matches("Unconnected"));
    }
    if (is_class(a.k)) {
        if (b.k == a.k) {
            if (a.k == VK::NetClass) {
                const auto x = static_cast<std::size_t>(a.item->net), y = static_cast<std::size_t>(b.item->net);
                if (c.bindings && x < c.bindings->classes.size() && y < c.bindings->classes.size())
                    return c.bindings->classes[x] == c.bindings->classes[y];
            }
            return class_name_of(c, a) == class_name_of(c, b);
        }
        if (is_stringish(b.k)) {
            std::string buf;
            std::string_view bs = as_string(c, b, buf);
            for (const auto& n : classes_of(c, a))
                if (b.wildcard ? kicad_matches(bs, n, false) : iequals(n, bs)) return true;
        }
        return base_equal(c, a, b);
    }
    if (a.k == VK::Net && b.k == VK::Net) return a.item->net == b.item->net;
    if (a.k == VK::Layer) {
        if (b.k == VK::Layer && c.bindings && static_cast<std::size_t>(a.layer) < c.bindings->layer_matches.size() &&
            static_cast<std::size_t>(b.layer) < c.bindings->layer_matches.size())
            return (c.bindings->layer_matches[b.layer] >> a.layer & 1u) != 0;
        std::string buf;
        return layer_matches(c, a.layer, as_string(c, b, buf));
    }
    return base_equal(c, a, b);
}

bool not_equal(const Ctx& c, const Value& a, const Value& b) {
    if (is_class(a.k) && b.k != a.k && is_stringish(b.k)) {
        std::string buf;
        std::string_view bs = as_string(c, b, buf);
        for (const auto& n : classes_of(c, a))
            if (b.wildcard ? kicad_matches(bs, n, false) : iequals(n, bs)) return false;
        return !base_equal(c, a, b);
    }
    if (a.k == VK::Undefined || b.k == VK::Undefined) return false;
    return !equal(c, a, b);
}

Value number(double v, Domain d = Domain::Unscaled) {
    Value r;
    r.k = VK::Num;
    r.num = v;
    r.domain = d;
    return r;
}

// A later division must keep a NaN dividend, even when the divisor is zero.
double quotient(double x, double y) {
    if (y != 0.0) return x / y;
    if (x == 0.0 || std::isnan(x)) return std::numeric_limits<double>::quiet_NaN();
    return std::copysign(std::numeric_limits<double>::infinity(), std::signbit(y) ? -x : x);
}

Domain combine_domain(Domain a, Domain b) {
    if (a == Domain::Unscaled && b != Domain::Unscaled) return b;
    if (a != Domain::Unscaled && b == Domain::Unscaled) return a;
    return b;
}

Value string_value(std::string_view s) {
    Value r;
    r.k = VK::Str;
    r.str = s;
    return r;
}

Value optional_number(std::optional<double> n) {
    if (n) return number(*n);
    Value v;
    v.k = VK::Null;
    return v;
}

// The UI conversion in PCBEXPR_VAR_REF needs a unit. A bare pad number is a string.
Value field_value(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos) return string_value(text);
    const auto s = text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    const auto end = s.find_first_not_of("0123456789.,+-");
    if (!end || end == s.npos) return string_value(text);
    const auto unit = s.substr(s.find_first_not_of(" \t\r\n", end));
    static constexpr std::pair<std::string_view, double> scales[] = {
        {"mm", 1e6}, {"um", 1e3}, {"\xC2\xB5m", 1e3}, {"\xCE\xBCm", 1e3}, {"cm", 1e7},
        {"mil", 25400}, {"mils", 25400}, {"thou", 25400}, {"in", 25.4e6}, {"\"", 25.4e6},
        {"oz", 1.37 * 25400}, {"ra", 180e6 / 3.141592653589793}, {"fs", 1e3}, {"ps", 1e6},
        {"ps/in", 1e6 / 25.4}, {"ps/cm", 1e5}, {"ps/mm", 1e6}};
    for (auto [name, scale] : scales) {
        if (!iequals(unit, name)) continue;
        std::string digits(s.substr(0, end));
        std::replace(digits.begin(), digits.end(), ',', '.');
        double d = 0;
        if (parse_number(digits, d)) return number(d * scale);
    }
    return string_value(text);
}

Value zone_connection(int mode) {
    static constexpr const char* names[] = {"Inherited", "None", "Thermal reliefs", "Solid", "Thermal reliefs for PTH"};
    return mode >= -1 && mode <= 3 ? string_value(names[mode + 1]) : Value{};
}

Value via_option(std::optional<bool> value, const char* yes, const char* no) {
    return string_value(!value ? "From board stackup" : *value ? yes : no);
}

Value via_property(const Via& via, Prop p) {
    switch (p) {
        case Prop::AutomaticallyUpdateNet: return number(!via.free);
        case Prop::LayerTop:
        case Prop::LayerBottom: {
            Value v;
            v.k = VK::Layer;
            v.layer = p == Prop::LayerTop ? via.layer_from : via.layer_to;
            return v;
        }
        case Prop::FrontTenting:
        case Prop::BackTenting: return via_option(via.tenting[p == Prop::BackTenting], "Tented", "Not tented");
        case Prop::FrontCovering:
        case Prop::BackCovering: return via_option(via.covering[p == Prop::BackCovering], "Covered", "Not covered");
        case Prop::FrontPlugging:
        case Prop::BackPlugging: return via_option(via.plugging[p == Prop::BackPlugging], "Plugged", "Not plugged");
        case Prop::Capping: return via_option(via.capping, "Capped", "Not capped");
        case Prop::Filling: return via_option(via.filling, "Filled", "Not filled");
        default: return {};
    }
}

Value pad_property(const Pad& pad, Prop p) {
    const Vec size = pad.copper.empty() ? Vec{} : pad.copper.front().size;
    switch (p) {
        case Prop::PinName: return field_value(pad.pin_name);
        case Prop::PinType: {
            Value v = string_value(pad.pin_type);
            v.k = VK::PinType;
            return v;
        }
        case Prop::Orientation: {
            const double angle = std::fmod(pad.angle, 360.0);
            return number(angle < 0 ? angle + 360 : angle);
        }
        case Prop::SizeX: return number(size.x);
        case Prop::SizeY: return number(size.y);
        case Prop::CornerRadiusRatio: return number(pad.corner_ratio);
        case Prop::CornerRadiusSize: return number(std::round(pad.corner_ratio * std::min(size.x, size.y)));
        case Prop::HoleShape: return string_value(pad.oblong ? "Oblong" : "Round");
        case Prop::HoleSizeX: return number(pad.drill.x);
        case Prop::HoleSizeY: return number(pad.drill.y);
        case Prop::CopperLayers: {
            static constexpr const char* names[] = {"All copper layers", "Connected layers only",
                "Front, back and connected layers", "Start and end layers only"};
            return string_value(names[static_cast<int>(pad.unused)]);
        }
        case Prop::PadToDieLength: return number(static_cast<double>(pad.die_length));
        case Prop::PadToDieDelay: return number(static_cast<double>(pad.die_delay));
        case Prop::ClearanceOverride: return optional_number(pad.clearance);
        case Prop::SoldermaskMarginOverride: return optional_number(pad.local_mask_margin);
        case Prop::SolderpasteMarginOverride: return optional_number(pad.paste_margin);
        case Prop::SolderpasteMarginRatioOverride: return optional_number(pad.paste_ratio);
        case Prop::ZoneConnectionStyle: return zone_connection(pad.zone_connect);
        case Prop::ThermalReliefSpokeWidth: return optional_number(pad.thermal_width);
        case Prop::ThermalReliefSpokeAngle: return number(pad.thermal_angle);
        case Prop::ThermalReliefGap: return optional_number(pad.thermal_gap);
        default: return {};
    }
}

Value footprint_property(const Footprint& fp, Prop p) {
    switch (p) {
        case Prop::Orientation: {
            const double angle = std::fmod(fp.angle, 360.0);
            return number(angle <= -180 ? angle + 360 : angle > 180 ? angle - 360 : angle);
        }
        case Prop::LibraryLink: return field_value(fp.lib_id);
        case Prop::LibraryDescription: return field_value(fp.description);
        case Prop::Keywords: return field_value(fp.keywords);
        case Prop::FootprintType: return string_value(fp.has_attribute("smd") ? "SMD" :
            fp.has_attribute("through_hole") ? "Through hole" : "Unspecified");
        case Prop::NotInSchematic: return number(fp.has_attribute("board_only"));
        case Prop::ExcludeFromPositionFiles: return number(fp.has_attribute("exclude_from_pos_files"));
        case Prop::ExcludeFromBillOfMaterials: return number(fp.has_attribute("exclude_from_bom"));
        case Prop::DoNotPopulate: return number(fp.has_attribute("dnp"));
        case Prop::ExemptFromCourtyardRequirement: return number(fp.has_attribute("allow_missing_courtyard"));
        case Prop::ClearanceOverride: return optional_number(fp.clearance);
        case Prop::SolderpasteMarginOverride: return optional_number(fp.paste_margin);
        case Prop::SolderpasteMarginRatioOverride: return optional_number(fp.paste_ratio);
        case Prop::ZoneConnectionStyle: return zone_connection(fp.zone_connect);
        default: return {};
    }
}

Value zone_property(const Zone& z, Prop p) {
    switch (p) {
        case Prop::Name: return field_value(z.name);
        // ZONE_SETTINGS initializes these three flags even on a copper pour.
        case Prop::KeepOutTracks: return number(!z.rule_area || z.no_tracks);
        case Prop::KeepOutVias: return number(!z.rule_area || z.no_vias);
        case Prop::KeepOutPads: return number(!z.rule_area || z.no_pads);
        case Prop::KeepOutZoneFills: return number(z.no_pours);
        case Prop::KeepOutFootprints: return number(z.no_footprints);
        case Prop::Enable: return number(z.placement);
        case Prop::SourceType: return string_value(z.source_type);
        case Prop::SourceName: return field_value(z.source_name);
        case Prop::FillMode: return string_value(z.hatch ? "Hatch pattern" : "Solid fill");
        case Prop::HatchWidth: return number(z.hatch_width);
        case Prop::HatchGap: return number(z.hatch_gap);
        case Prop::HatchMinimumHoleRatio: return number(z.hatch_min);
        case Prop::SmoothingEffort: return number(z.smoothing_effort);
        case Prop::SmoothingAmount: return number(z.smoothing_amount);
        case Prop::RemoveIslands: return string_value(z.remove_islands == 0 ? "Always" : z.remove_islands == 1 ? "Never" : "Below area limit");
        case Prop::Clearance: return number(z.rule_area ? 0 : z.clearance.value_or(500000));
        case Prop::MinimumWidth: return number(z.min_width);
        case Prop::PadConnections: return zone_connection(z.zone_connect);
        // PCBEXPR_VAR_REF asks for optional<int> on both pads and zones.
        // A zone stores int. KiCad fails this operand order at the read.
        case Prop::ThermalReliefGap:
        case Prop::ThermalReliefSpokeWidth: {
            Value failed;
            failed.k = VK::Failed;
            return failed;
        }
        default: return {};
    }
}

Value shape_property(const GraphicGeom& g, Prop p) {
    // EDA_SHAPE registers Center X/Y with the Start getters. A polygon keeps its
    // vertices in the polygon set, separate from the two endpoint fields.
    const bool endpoints = g.shape != GraphicShape::Poly && !g.pts.empty();
    Vec a = endpoints ? g.pts.front() : g.poly_start, b = endpoints ? g.pts.back() : g.poly_end;
    if (g.shape == GraphicShape::Arc && g.arc_reversed) std::swap(a, b);
    switch (p) {
        case Prop::StartX: case Prop::CenterX: return number(a.x);
        case Prop::StartY: case Prop::CenterY: return number(a.y);
        case Prop::EndX: return number(b.x);
        case Prop::EndY: return number(b.y);
        case Prop::Shape: {
            static constexpr const char* names[] = {"Segment", "Arc", "Circle", "Rectangle", "Polygon", "Bezier"};
            return string_value(names[static_cast<int>(g.shape)]);
        }
        case Prop::Radius: {
            const double r = g.shape == GraphicShape::Circle ? length(a - b) :
                g.shape == GraphicShape::Arc ? length(graphic_position(g) - a) : 0;
            return number(std::clamp(std::round(r), 1.0, 1073741824.0));
        }
        case Prop::Height: return number(g.shape == GraphicShape::Rect ? b.y - a.y : 0);
        case Prop::CornerRadius: return number(g.corner_radius);
        case Prop::LineWidth: return number(g.width);
        case Prop::LineStyle: return string_value(g.style);
        case Prop::Fill: return string_value(g.fill);
        case Prop::NumberBox: case Prop::ThermalSpokeTemplate: return number(0);  // pad editor proxies only
        case Prop::Soldermask: return number(g.soldermask);
        case Prop::SoldermaskMarginOverride: return optional_number(g.mask_margin);
        default: return {};
    }
}

// Resolve on the source item first. Only a missing property can use the parent
// footprint. An empty optional on a pad is null and stops the lookup.
Value source_property(const RuleItem& it, Prop p, Constraint constraint) {
    if (!it.board) return {};
    const Board& board = *it.board;
    const auto i = it.index;
    const auto* fp = board.footprint_at(it.footprint);
    auto locked = [&](bool own, int group) {
        for (std::size_t depth = 0; depth < board.groups.size(); ++depth) {
            const auto i = static_cast<std::size_t>(group);
            if (i >= board.groups.size()) break;
            if (board.groups[i].locked) return number(1);
            group = board.groups[i].parent;
        }
        return number(own);
    };
    auto position = [&](Vec at) { return number(p == Prop::PositionX ? at.x : at.y); };
    const bool pos = p == Prop::PositionX || p == Prop::PositionY;
    if ((it.type == RuleItemType::Pad && i >= board.pads.size()) ||
        (it.type == RuleItemType::Via && i >= board.vias.size())) return {};
    if (p >= Prop::EnableTeardrops && (it.connected || it.net_props)) {
        static constexpr Teardrops defaults;
        const auto& td = it.type == RuleItemType::Pad ? board.pads[i].teardrops :
                         it.type == RuleItemType::Via ? board.vias[i].teardrops : defaults;
        switch (p) {
            case Prop::EnableTeardrops: return number(td.enabled);
            case Prop::BestLengthRatio: return number(td.length_ratio);
            case Prop::MaxLength: return number(td.max_length);
            case Prop::BestWidthRatio: return number(td.width_ratio);
            case Prop::MaxWidth: return number(td.max_width);
            case Prop::CurvedTeardrops: return number(td.curved);
            case Prop::PreferZoneConnections: return number(td.prefer_zones);
            case Prop::AllowTeardropsToSpanTwoTracks: return number(td.two_tracks);
            case Prop::MaxWidthRatio: return number(td.filter_ratio);
            default: break;
        }
    }
    if (it.type == RuleItemType::Track || it.type == RuleItemType::Arc) {
        if (i >= board.tracks.size()) return {};
        const auto& track = board.tracks[i];
        switch (p) {
            case Prop::StartX: return number(track.a.x);
            case Prop::StartY: return number(track.a.y);
            case Prop::EndX: return number(track.b.x);
            case Prop::EndY: return number(track.b.y);
            case Prop::Locked: return locked(track.locked, track.group);
            case Prop::Soldermask: return number(track.mask);
            case Prop::SoldermaskMarginOverride: return optional_number(track.local_mask_margin);
            default: return {};
        }
    }
    if (it.type == RuleItemType::Via) {
        const auto& via = board.vias[i];
        if (pos) return position(via.at);
        if (p == Prop::Locked) return locked(via.locked, via.group);
        return via_property(via, p);
    }
    Value v;
    if (it.type == RuleItemType::Pad) {
        const auto& pad = board.pads[i];
        if (pos) return position(pad.at);
        v = pad_property(pad, p);
    } else if (it.type == RuleItemType::Zone) {
        if (i >= board.zones.size()) return {};
        const auto& z = board.zones[i];
        if (pos) return position(z.outline.empty() || z.outline.front().empty() ? Vec{} : z.outline.front().front());
        if (p == Prop::Locked) return locked(z.locked, z.group);
        v = zone_property(z, p);
    } else if (it.type == RuleItemType::Graphic) {
        if (it.edge && i >= board.edges.size()) return {};
        const EdgeSeg* edge = it.edge ? &board.edges[i] : nullptr;
        const auto source = edge ? static_cast<std::size_t>(edge->item) : i;
        if (edge && source >= board.edge_shapes.size()) return {};
        if (!edge && !it.drawing && i >= board.surface_begin() + board.surface.size()) return {};
        const Drawing* drawing = it.drawing;
        if (!edge && !drawing) drawing = &board.graphic_item(i);
        const auto& g = edge ? board.edge_shapes[source] : drawing->geom;
        if (p == Prop::Locked) return locked(g.locked, edge ? edge->group : drawing->group);
        // DRC_TEST_PROVIDER_EDGE_CLEARANCE removes only the Edge.Cuts stroke.
        // Each side of an unfilled rectangle or polygon is a separate segment.
        // Assertions use the original item in DRC_TEST_PROVIDER_MISC.
        const bool clone = edge && constraint != Constraint::Assertion;
        if (clone && p == Prop::LineWidth) return number(edge->margin_layer >= 0 ? g.width : 0);
        if (clone && g.fill != "Solid" && (g.shape == GraphicShape::Rect || g.shape == GraphicShape::Poly)) {
            Vec a = edge->a, b = edge->b;
            if (g.shape == GraphicShape::Rect && (a.x > b.x || a.y > b.y)) std::swap(a, b);
            if (pos) return position(a);
            switch (p) {
                case Prop::Shape: return string_value("Segment");
                case Prop::StartX: case Prop::CenterX: return number(a.x);
                case Prop::StartY: case Prop::CenterY: return number(a.y);
                case Prop::EndX: return number(b.x);
                case Prop::EndY: return number(b.y);
                case Prop::Height: return number(0);
                default: break;
            }
        }
        if (pos) return position(graphic_position(g));
        v = shape_property(g, p);
    } else if (it.text) {
        const auto& t = *it.text;
        if ((t.kind == Text::Dimension || t.kind == Text::Leader) && (p == Prop::Text || p == Prop::Orientation)) return {};
        if (pos) return position(t.at);
        switch (p) {
            case Prop::Locked: return locked(t.locked, t.group);
            case Prop::Orientation: return number(t.angle);
            case Prop::Visible: return number(!t.hidden);
            case Prop::Text: return field_value(t.value);
            case Prop::Name: return t.field.empty() ? Value{} : field_value(t.field);
            case Prop::Font: return string_value(t.font);
            case Prop::HorizontalJustification: return string_value(t.horizontal);
            case Prop::VerticalJustification: return string_value(t.vertical);
            case Prop::KeepUpright: return t.kind == Text::Box || t.kind == Text::Cell ? Value{} : number(t.keep_upright);
            default: break;
        }
    }
    if (v.k != VK::Undefined || !fp) return v;
    if (p == Prop::Locked) return locked(fp->locked, fp->group);  // PAD masks Locked
    if (pos) return position(fp->at);
    return footprint_property(*fp, p);
}

Value property(const Ctx& c, const Operand& e) {
    const RuleItem* it = c.items[e.item];
    Value v;
    if (!it) return v;
    // unread_items() has no source geometry or text. A missing value on
    // such an item cannot prove that the assertion condition is false.
    if (c.constraint == Constraint::Assertion && !it->board && !it->text &&
        e.prop >= Prop::Height && e.prop != Prop::NetClassName) return unknown_value();
    const bool net_unknown = it->connected && (it->unknown & unknown::kNet);
    switch (e.prop) {
        case Prop::NetName:
            if (!it->connected && !it->net_props) return v;
            if (net_unknown) return unknown_value();
            v.k = VK::Net;
            v.item = it;
            return v;
        case Prop::NetClassName:
        case Prop::NetClass:
            if (!it->connected && !it->net_props) return v;
            if (net_unknown) return unknown_value();
            v.k = e.prop == Prop::NetClassName ? VK::NetClassName : VK::NetClass;
            v.item = it;
            return v;
        case Prop::Type: return string_value(item_type_name(*it));
        case Prop::Layer:
            if (it->layer == kNoLayerProperty) return v;
            v.k = VK::Layer;
            v.layer = it->layer;
            return v;
        case Prop::ViaType: return it->type == RuleItemType::Via ? string_value(via_type_name(it->via_type)) : v;
        case Prop::Height: return it->text ? number(it->text->height) : source_property(*it, e.prop, c.constraint);
        case Prop::Thickness:
            if (!it->text) return v;
            return number(it->text->pen == 0 ? it->text->thickness : it->text->pen);
        case Prop::AutoThickness: return it->text ? number(it->text->pen == 0) : v;
        case Prop::Bold: return it->text ? number(it->text->bold) : v;
        case Prop::Italic: return it->text ? number(it->text->italic) : v;
        case Prop::Mirrored: return it->text ? number(it->text->mirrored) : v;
        case Prop::Knockout: return it->text ? number(it->text->knockout) : v;
        case Prop::Width:
            if (it->unknown & unknown::kWidth) return unknown_value();
            // A footprint rectangle can have a signed width of exactly -1 nm.
            return it->type == RuleItemType::Graphic || it->width != -1 ? number(it->width) : v;
        case Prop::Diameter: return it->diameter >= 0 ? number(it->diameter) : v;
        // GetDrillValue can return -1 nm when Default omits the field.
        case Prop::Hole: return it->type == RuleItemType::Via ? number(it->hole) : v;
        case Prop::PadType: return it->type == RuleItemType::Pad ? string_value(pad_type_name(it->pad_type)) : v;
        case Prop::PadShape: return it->type == RuleItemType::Pad ? string_value(pad_shape_name(it->pad_shape)) : v;
        case Prop::PadNumber: return it->type == RuleItemType::Pad ? field_value(it->pad_number) : v;
        case Prop::Reference:
            if (it->unknown & unknown::kFootprint) return unknown_value();
            return it->footprint >= 0 ? field_value(c.w.footprint_reference(it->footprint)) : v;
        case Prop::ComponentClassName:
        case Prop::ComponentClass:
            if (it->unknown & unknown::kFootprint) return unknown_value();
            if (it->footprint < 0) return v;
            v.item = it;
            v.k = VK::ComponentClass;
            if (e.prop == Prop::ComponentClassName) {
                // PCBEXPR_VAR_REF reads the full name as a field. Only ComponentClass
                // also matches individual classes. Keep no view of a temporary name.
                const auto& names = classes_of(c, v);
                if (names.size() == 1) return field_value(names.front());
                const auto name = joined_classes(names);
                if (Value field = field_value(name); field.k == VK::Num) return field;
                v.k = VK::ComponentClassName;
            }
            return v;
        case Prop::LibraryLink:
        case Prop::Orientation:
            if (it->unknown & unknown::kFootprint) return unknown_value();
            if (it->board || it->footprint < 0) return source_property(*it, e.prop, c.constraint);
            return e.prop == Prop::LibraryLink ? string_value(c.w.footprint_lib_id(it->footprint))
                                               : number(c.w.footprint_angle(it->footprint));
        case Prop::Net:  // the net's number: compare it with another item's (equal nets, equal numbers)
            if (net_unknown) return unknown_value();
            return it->connected || it->net_props ? number(it->net) : v;
        case Prop::FabProperty: {
            static const char* const kNames[] = {"None", "BGA pad", "Fiducial, global to board", "Fiducial, local to footprint",
                                                 "Test point pad", "Heatsink pad", "Castellated pad", "Mechanical pad", "Press-fit pad"};
            if (it->type != RuleItemType::Pad || it->fab_property < 0 || it->fab_property > 8) return v;
            return string_value(kNames[it->fab_property]);
        }
        default: return source_property(*it, e.prop, c.constraint);
    }
}

bool in_diff_pair(const Ctx& c, const RuleItem* it, const std::string& arg) {
    if (!it || !it->connected || it->net == 0) return false;
    std::string comp, base;
    if (match_dp_suffix(c.w.net_name(it->net), comp, base) == 0 || !c.w.net_exists(comp)) return false;
    if (kicad_matches(arg, base)) return true;
    // "D_P_1" has the base "D_": KiCad also tries it without the trailing '_'.
    return !base.empty() && base.back() == '_' && kicad_matches(arg, base.substr(0, base.size() - 1));
}

bool has_class(const RuleWorld& w, int fp, std::string_view name) {
    const auto& cls = w.footprint_classes(fp);
    return std::find(cls.begin(), cls.end(), name) != cls.end();
}

bool in_group(const Ctx& c, int group, const std::string& pattern) {
    for (; group >= 0; group = c.w.group_parent(group))
        if (kicad_matches(pattern, c.w.group_name(group))) return true;
    return false;
}

// The names of a sheet path (wxSplit): '\' before '/' or '\' makes it an ordinary character.
std::vector<std::string> split_sheet(std::string_view path) {
    std::vector<std::string> out;
    if (path.empty()) return out;
    out.emplace_back();
    for (std::size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '/') {
            out.emplace_back();
        } else {
            if (path[i] == '\\' && i + 1 < path.size() && (path[i + 1] == '/' || path[i + 1] == '\\')) ++i;
            out.back() += path[i];
        }
    }
    return out;
}

// memberOfSheet() and, with `children`, memberOfSheetOrChildren(). One '/' at the end of the path
// or of the pattern does not count, so '/' is the root sheet.
bool in_sheet(const Ctx& c, int fp, std::string_view pattern, bool children) {
    if (fp < 0) return false;
    std::string_view path = c.w.footprint_sheet(fp);
    if (!path.empty() && path.back() == '/') path.remove_suffix(1);
    if (!pattern.empty() && pattern.back() == '/') pattern.remove_suffix(1);
    if (!children) return kicad_matches(pattern, path) || (path.empty() && pattern == "/");
    const std::vector<std::string> have = split_sheet(path), want = split_sheet(pattern);
    if (want.size() > have.size()) return false;
    for (std::size_t i = 0; i < want.size(); ++i)
        if (!kicad_matches(want[i], have[i])) return false;
    return true;
}

Value call(const Ctx& c, const Operand& e) {
    const RuleItem* it = e.item == 2 ? c.items[0] : c.items[e.item];
    const bool net_unknown = it && it->connected && (it->unknown & unknown::kNet);
    if (net_unknown && (e.fn == Fn::InDiffPair || e.fn == Fn::IsCoupledDiffPair || e.fn == Fn::HasNetclass || e.fn == Fn::HasExactNetclass))
        return unknown_value();
    const bool parent_unknown = it && (it->unknown & unknown::kFootprint);
    switch (e.fn) {
        case Fn::FromToPath:
            if (c.matching && it && it->path_changes) {
                const auto& changes = *it->path_changes;
                if (std::find(changes.calls.begin(), changes.calls.end(), e.path) != changes.calls.end())
                    changes.evaluated.store(true, std::memory_order_relaxed);
            }
            return number(it && std::find(it->paths.begin(), it->paths.end(), e.path) != it->paths.end());
        case Fn::InDiffPair: return number(in_diff_pair(c, it, e.str));
        case Fn::IsCoupledDiffPair: {
            const RuleItem* a = c.items[0];
            const RuleItem* b = c.items[1];
            if (!a || !a->connected || a->net == 0) return number(0);
            std::string comp, base;
            if (match_dp_suffix(c.w.net_name(a->net), comp, base) == 0) return number(0);
            if (c.constraint == Constraint::Other && c.w.net_exists(comp)) return number(1);
            return number(b && b->connected && c.w.net_name(b->net) == comp);
        }
        case Fn::HasNetclass: {
            if (!it || !it->connected) return number(0);
            // Each class by its own name, with wildcards (NETCLASS::ContainsNetclassWithName).
            const auto& cls = c.w.net_classes(it->net);
            if (e.str.empty()) return number(0);
            if (cls.empty()) return number(kicad_matches(e.str, "Default"));
            return number(std::any_of(cls.begin(), cls.end(), [&](const std::string& n) { return kicad_matches(e.str, n); }));
        }
        case Fn::HasExactNetclass:
            return number(it && it->connected && effective_class(c.w, it->net) == e.str);
        case Fn::IsPlated: return number(it && (it->type == RuleItemType::Via || (it->type == RuleItemType::Pad && it->pad_type == 0)));
        case Fn::IsMicroVia: return number(it && it->type == RuleItemType::Via && it->via_type == 3);
        case Fn::IsBlindVia: return number(it && it->type == RuleItemType::Via && it->via_type == 1);
        case Fn::IsBuriedVia: return number(it && it->type == RuleItemType::Via && it->via_type == 2);
        case Fn::IsBlindBuriedVia: return number(it && it->type == RuleItemType::Via && (it->via_type == 1 || it->via_type == 2));
        case Fn::ExistsOnLayer: {
            if (!it || e.str.empty()) return number(0);
            if (it->text || c.constraint == Constraint::Disallow) {
                if (layer_matches(c, it->layer, e.str) || layer_matches(c, it->mask_layer, e.str)) return number(1);
            }
            for (std::uint64_t m = it->layers; m; m &= m - 1)
                if (layer_matches(c, std::countr_zero(m), e.str)) return number(1);
            for (std::uint32_t m = it->absent_inner; m; m &= m - 1)
                if (kicad_matches(e.str, "In" + std::to_string(std::countr_zero(m)) + ".Cu")) return number(1);
            return number(0);
        }
        // A footprint is not a member of itself (KiCad asks for the item's parent footprint only), but
        // it has its own component classes.
        case Fn::MemberOfFootprint:
            if (parent_unknown) return unknown_value();
            return number(it && it->type != RuleItemType::Footprint && footprint_selected(c.w, it->footprint, e.str));
        case Fn::MemberOfGroup: return parent_unknown ? unknown_value() : number(it && in_group(c, it->group, e.str));
        case Fn::MemberOfSheet: return parent_unknown ? unknown_value() : number(it && in_sheet(c, it->footprint, e.str, false));
        case Fn::MemberOfSheetOrChildren: return parent_unknown ? unknown_value() : number(it && in_sheet(c, it->footprint, e.str, true));
        // Only a footprint has fields. For all else, an item in a footprint too, KiCad gives an
        // empty string (not an undefined value, so != is true).
        case Fn::GetField:
            if (parent_unknown) return unknown_value();
            return string_value(it && it->type == RuleItemType::Footprint ? c.w.footprint_field(it->footprint, e.str) : std::string_view());
        case Fn::HasComponentClass:
            if (parent_unknown) return unknown_value();
            return number(it && it->footprint >= 0 && has_class(c.w, it->footprint, e.str));
        case Fn::Area: {
            if (!it) return number(0);
            std::optional<bool> r;
            if (e.area_target >= 0) {
                // Only a zone is an area, and only a footprint has a courtyard (a pad's parent
                // doesn't count): KiCad's dynamic_cast of the item.
                const RuleItem* target = c.items[e.area_target];
                const RuleItemType wanted = e.area >= AreaFn::IntersectsCourtyard ? RuleItemType::Footprint : RuleItemType::Zone;
                if (!target || target->type != wanted) return number(0);
                r = c.w.area_of(e.area, *target, *it, c.layer);
            } else {
                r = c.w.area_for(e.area, e.str, *it, c.layer, c.constraint);
            }
            if (c.three_valued) {
                const bool courtyard = e.area >= AreaFn::IntersectsCourtyard;
                if (courtyard && (it->unknown & unknown::kCourtyards) && !r.value_or(false)) r = std::nullopt;
                if (e.area == AreaFn::EnclosedByArea && (it->unknown & unknown::kEnclosed)) r = std::nullopt;
            }
            if (!r && it->unknown_area) *it->unknown_area = true;
            if (!r) return unknown_value();
            return number(*r);
        }
    }
    return number(0);
}

// A world with nothing in it, for constant expressions.
class EmptyWorld : public RuleWorld {
public:
    std::string_view net_name(int) const override { return {}; }
    const std::vector<std::string>& net_classes(int) const override { return none_; }
    bool net_exists(std::string_view) const override { return false; }
    int copper_layers() const override { return 0; }
    std::vector<std::string_view> layer_names(int) const override { return {}; }
    std::string_view footprint_reference(int) const override { return {}; }
    std::string_view footprint_lib_id(int) const override { return {}; }
    std::string_view footprint_sheet(int) const override { return {}; }
    std::string_view group_name(int) const override { return {}; }
    int group_parent(int) const override { return -1; }
    std::string_view footprint_field(int, std::string_view) const override { return {}; }
    const std::vector<std::string>& footprint_classes(int) const override { return none_; }
    double footprint_angle(int) const override { return 0; }
    std::optional<bool> area(AreaFn, std::string_view, const RuleItem&, int) const override { return std::nullopt; }
    std::optional<bool> area_of(AreaFn, const RuleItem&, const RuleItem&, int) const override { return std::nullopt; }

private:
    std::vector<std::string> none_;
};
enum class PartialTri : std::uint8_t { No, Yes, Maybe };

PartialTri tri_of(const Value& v) {
    if (v.k == VK::Unknown) return PartialTri::Maybe;
    return as_double(v) != 0.0 ? PartialTri::Yes : PartialTri::No;
}

// Evaluate limits once with their units. Keep this separate from the instruction interpreter
// so generated tests also check folding, jumps and partial evaluation.
Value eval(const Ctx& c, const Expr& e) {
    switch (e.op) {
        case Op::Number: return number(e.number, e.domain);
        case Op::String: {
            Value v = string_value(e.str);
            v.wildcard = e.wildcard;
            return v;
        }
        case Op::Null: {
            Value v;
            v.k = VK::Null;
            return v;
        }
        case Op::Prop: return property(c, e);
        case Op::LayerL: {
            Value v;  // with no particular layer: equal to none, so unequal to each
            v.k = VK::Layer;
            v.layer = c.layer;
            return v;
        }
        case Op::Call: return call(c, e);
        case Op::Unsupported: return Value{};
        case Op::Not: {
            const Value a = eval(c, *e.kids[0]);
            if (a.k == VK::Failed || a.k == VK::Unknown) return a;
            return number(as_double(a) == 0.0, a.domain);
        }
        // Conditions have no side effects: stop as soon as the answer is known.
        case Op::And:
        case Op::Or: {
            const bool decides = e.op == Op::Or;  // the operand that settles the answer alone
            const Value a = eval(c, *e.kids[0]);
            if (a.k == VK::Failed) return a;
            if (a.k != VK::Unknown && (as_double(a) != 0.0) == decides) return number(decides);
            const Value b = eval(c, *e.kids[1]);
            if (b.k == VK::Failed) return b;
            if (b.k != VK::Unknown && (as_double(b) != 0.0) == decides) return number(decides);
            return a.k == VK::Unknown || b.k == VK::Unknown ? unknown_value() : number(!decides);
        }
        default: break;
    }
    // A failed property read aborts this operand order, even inside arithmetic.
    const Value a = eval(c, *e.kids[0]);
    if (a.k == VK::Failed) return a;
    const Value b = eval(c, *e.kids[1]);
    if (b.k == VK::Failed) return b;
    if (a.k == VK::Unknown || b.k == VK::Unknown) {
        // Undefined equals nothing and differs from nothing, whatever the other side is.
        const bool undefined = a.k == VK::Undefined || b.k == VK::Undefined;
        return undefined && (e.op == Op::Eq || e.op == Op::NotEq) ? number(0) : unknown_value();
    }
    switch (e.op) {
        case Op::Add: return number(as_double(a) + as_double(b), combine_domain(a.domain, b.domain));
        case Op::Sub: return number(as_double(a) - as_double(b), combine_domain(a.domain, b.domain));
        case Op::Mul: return number(as_double(a) * as_double(b), combine_domain(a.domain, b.domain));
        case Op::Div: return number(quotient(as_double(a), as_double(b)), combine_domain(a.domain, b.domain));
        case Op::Less: return number(as_double(a) < as_double(b));
        case Op::Greater: return number(as_double(a) > as_double(b));
        case Op::LessEq: return number(as_double(a) <= as_double(b));
        case Op::GreaterEq: return number(as_double(a) >= as_double(b));
        case Op::Eq: return number(b.k == VK::Undefined ? false : equal(c, a, b));
        case Op::NotEq: return number(b.k == VK::Undefined ? false : not_equal(c, a, b));
        default: return Value{};
    }
}

#ifdef HD_RULE_REFERENCE
// Whether the value of e depends on the item on `side` (0: A, 1: B). AB is A, except that
// isCoupledDiffPair() looks at both.
bool looks_at(const Expr& e, int side) {
    if (e.op == Op::Prop) return e.item == side;
    if (e.op == Op::Call)
        return e.fn == Fn::IsCoupledDiffPair || (e.item == 2 ? 0 : e.item) == side ||
               (e.fn == Fn::Area && e.area_target == side);
    for (const auto& k : e.kids)
        if (looks_at(*k, side)) return true;
    return false;
}

// eval() as a truth value when the item on side `unknown` isn't known (Kleene's logic).
PartialTri truth(const Ctx& c, const Expr& e, int unknown) {
    if (!looks_at(e, unknown)) return tri_of(eval(c, e));
    switch (e.op) {
        case Op::Not: {
            const PartialTri t = truth(c, *e.kids[0], unknown);
            return t == PartialTri::Maybe ? t : t == PartialTri::Yes ? PartialTri::No : PartialTri::Yes;
        }
        case Op::And: {
            const PartialTri a = truth(c, *e.kids[0], unknown), b = truth(c, *e.kids[1], unknown);
            if (a == PartialTri::No || b == PartialTri::No) return PartialTri::No;
            return a == PartialTri::Yes && b == PartialTri::Yes ? PartialTri::Yes : PartialTri::Maybe;
        }
        case Op::Or: {
            const PartialTri a = truth(c, *e.kids[0], unknown), b = truth(c, *e.kids[1], unknown);
            if (a == PartialTri::Yes || b == PartialTri::Yes) return PartialTri::Yes;
            return a == PartialTri::No && b == PartialTri::No ? PartialTri::No : PartialTri::Maybe;
        }
        case Op::Call:
            // A net that no diff pair name matches is coupled with nothing.
            if (e.fn == Fn::IsCoupledDiffPair && unknown == 1) {
                const RuleItem* a = c.items[0];
                std::string comp, base;
                if (!a->connected || a->net == 0 || match_dp_suffix(c.w.net_name(a->net), comp, base) == 0) return PartialTri::No;
            }
            return PartialTri::Maybe;
        default: return PartialTri::Maybe;
    }
}
#endif

Value leaf(const Ctx& c, const Operand& e) {
    switch (e.op) {
        case Op::Number: return number(e.number);
        case Op::String: {
            Value v = string_value(e.str);
            v.wildcard = e.wildcard;
            return v;
        }
        case Op::Null: {
            Value v;
            v.k = VK::Null;
            return v;
        }
        case Op::Prop: return property(c, e);
        case Op::LayerL: {
            Value v;  // with no particular layer: equal to none, so unequal to each
            v.k = VK::Layer;
            v.layer = c.layer;
            return v;
        }
        case Op::Call: return call(c, e);
        case Op::Unsupported: return Value{};
        default: return {};
    }
}

Value binary(const Ctx& c, Op op, const Value& a, const Value& b) {
    if (a.k == VK::Unknown || b.k == VK::Unknown) {
        if (op == Op::And || op == Op::Or) {
            const bool decides = op == Op::Or;
            if (a.k != VK::Unknown && (as_double(a) != 0.0) == decides) return number(decides);
            if (b.k != VK::Unknown && (as_double(b) != 0.0) == decides) return number(decides);
            return unknown_value();
        }
        // Undefined equals nothing and differs from nothing, whatever the other side is.
        const bool undefined = a.k == VK::Undefined || b.k == VK::Undefined;
        return undefined && (op == Op::Eq || op == Op::NotEq) ? number(0) : unknown_value();
    }
    switch (op) {
        case Op::And: return number(as_double(a) != 0 && as_double(b) != 0);
        case Op::Or: return number(as_double(a) != 0 || as_double(b) != 0);
        case Op::Add: return number(as_double(a) + as_double(b));
        case Op::Sub: return number(as_double(a) - as_double(b));
        case Op::Mul: return number(as_double(a) * as_double(b));
        case Op::Div: return number(quotient(as_double(a), as_double(b)));
        case Op::Less: return number(as_double(a) < as_double(b));
        case Op::Greater: return number(as_double(a) > as_double(b));
        case Op::LessEq: return number(as_double(a) <= as_double(b));
        case Op::GreaterEq: return number(as_double(a) >= as_double(b));
        case Op::Eq: return number(b.k == VK::Undefined ? false : equal(c, a, b));
        case Op::NotEq: return number(b.k == VK::Undefined ? false : not_equal(c, a, b));
        default: return Value{};
    }
}

// Each operator with constant arguments leaves one number. Use the same
// arithmetic as the interpreter, including infinities and NaNs.
void emit(Program& p, const Expr& e, std::size_t depth, const Ctx& constants) {
    auto& code = p.code;
    Instruction ins;
    static_cast<Operand&>(ins) = e;
    ins.begin = code.size();
    p.stack = std::max(p.stack, depth);
    if (e.op == Op::LayerL) ins.inputs = kLayer;
    if (e.op == Op::Prop) ins.nets_only = e.prop == Prop::Net || e.prop == Prop::NetClass || e.prop == Prop::NetName;
    if (e.op == Op::Call)
        ins.nets_only = e.fn == Fn::HasNetclass || e.fn == Fn::HasExactNetclass || e.fn == Fn::InDiffPair ||
                        e.fn == Fn::IsCoupledDiffPair;
    if (e.op == Op::Prop || e.op == Op::Call) {
        ins.inputs = e.item == 1 ? kB : kA;
        if (e.op == Op::Call && e.fn == Fn::IsCoupledDiffPair) ins.inputs = kA | kB;
        if (e.op == Op::Call && e.fn == Fn::Area) {
            ins.inputs |= kLayer;
            if (e.area_target >= 0) ins.inputs |= e.area_target == 1 ? kB : kA;
        }
    }
    if (!e.kids.empty()) {
        emit(p, *e.kids[0], depth, constants);
        ins.inputs = code.back().inputs;
        ins.nets_only = code.back().nets_only;
        const std::size_t left = code.size() - 1;
        if (e.kids.size() == 2) {
            const bool branch = e.op == Op::And || e.op == Op::Or;
            if (branch) code.emplace_back().op = e.op == Op::And ? Op::JumpFalse : Op::JumpTrue;
            emit(p, *e.kids[1], depth + 1, constants);
            if (branch) code[left + 1].target = code.size() + 1;
            ins.inputs |= code.back().inputs;
            ins.nets_only = ins.nets_only && code.back().nets_only;
        }
        if (!ins.inputs) {
            const Value a = leaf(constants, code[left]);
            ins.number = e.op == Op::Not ? as_double(a) == 0 : binary(constants, e.op, a, leaf(constants, code.back())).num;
            ins.op = Op::Number;
            code.resize(ins.begin);
        }
    }
    code.push_back(std::move(ins));
}

// Execute one complete subexpression. The common case fits on the stack.
// A long chain of left-associative operations needs only two values.
Value execute(const Ctx& c, const Program& p, std::size_t last) {
    Value local[8];
    std::vector<Value> extra;
    Value* stack = local;
    if (p.stack > std::size(local)) {
        extra.resize(p.stack);
        stack = extra.data();
    }
    std::size_t n = 0;
    for (std::size_t pc = p.code[last].begin; pc <= last;) {
        if (c.rule && !c.rule->slots.empty()) {
            const Slot& slot = c.rule->slots[pc];
            if (slot.end && slot.end <= last + 1) {
                if (auto v = slot.lookup(c.items[slot.side], c.layer)) {
                    if (pc == p.code[last].begin && slot.end == last + 1) return number(*v);
                    stack[n++] = number(*v);
                    pc = slot.end;
                    continue;
                }
            }
        }
        const Instruction& ins = p.code[pc++];
        switch (ins.op) {
            case Op::JumpFalse:
            case Op::JumpTrue: {
                if (stack[n - 1].k != VK::Unknown) {
                    const bool yes = as_double(stack[n - 1]) != 0;
                    if (yes == (ins.op == Op::JumpTrue)) {
                        stack[n - 1] = number(yes);
                        pc = ins.target;
                    }
                }
                break;
            }
            case Op::Not:
                if (stack[n - 1].k != VK::Unknown) stack[n - 1] = number(as_double(stack[n - 1]) == 0);
                break;
            case Op::Number: case Op::String: case Op::Null: case Op::Prop:
            case Op::LayerL: case Op::Call: case Op::Unsupported:
                stack[n++] = leaf(c, ins);
                if (stack[n - 1].k == VK::Failed) return stack[n - 1];
                break;
            default:
                --n;
                stack[n - 1] = binary(c, ins.op, stack[n - 1], stack[n]);
        }
    }
    return stack[0];
}

// For margins the other item is unknown. Each instruction records which
// items its complete expression reads. Only logical operators can decide
// an answer with an unknown operand.
PartialTri partial(const Ctx& c, const Program& p, std::size_t last, unsigned unknown) {
    const Instruction& ins = p.code[last];
    if (!(ins.inputs & unknown)) return tri_of(execute(c, p, last));
    if (ins.op == Op::Not) {
        const PartialTri t = partial(c, p, last - 1, unknown);
        return t == PartialTri::Maybe ? t : t == PartialTri::Yes ? PartialTri::No : PartialTri::Yes;
    }
    if (ins.op == Op::And || ins.op == Op::Or) {
        const PartialTri decisive = ins.op == Op::And ? PartialTri::No : PartialTri::Yes;
        // The branch instruction is between the two operands.
        const PartialTri a = partial(c, p, p.code[last - 1].begin - 2, unknown);
        if (a == decisive) return decisive;
        const PartialTri b = partial(c, p, last - 1, unknown);
        return b == decisive || a == b ? b : PartialTri::Maybe;
    }
    if (ins.op == Op::Call && ins.fn == Fn::IsCoupledDiffPair && unknown == kB) {
        const RuleItem& a = *c.items[0];
        std::string comp, base;
        if (!a.connected || !a.net || !match_dp_suffix(c.w.net_name(a.net), comp, base)) return PartialTri::No;
    }
    return PartialTri::Maybe;
}

}  // namespace

#ifdef HD_RULE_REFERENCE
bool reference_condition(std::string_view text, const RuleWorld& w, const RuleItem& a, const RuleItem* b,
                         int layer, Constraint constraint, int known_side) {
    Condition cond;
    const auto tree = CodeGen(cond, Expression::Standalone).gen(*Parser(text, Expression::Standalone).parse());
    Ctx c{w, {&a, b}, layer, constraint};
    if (known_side >= 0) {
        c.items[known_side] = &a;
        c.items[1 - known_side] = nullptr;
        return truth(c, *tree, 1 - known_side) != PartialTri::No;
    }
    if (as_double(eval(c, *tree)) != 0) return true;
    return b && as_double(eval({w, {b, &a}, layer, constraint}, *tree)) != 0;
}
#endif

bool footprint_selected(const RuleWorld& w, int fp, std::string_view selector) {
    if (fp < 0 || selector.empty()) return false;
    if (const auto name = class_selector(selector)) return has_class(w, fp, *name);
    if (kicad_matches(selector, w.footprint_reference(fp))) return true;
    return selector.find(':') != std::string_view::npos && kicad_matches(selector, w.footprint_lib_id(fp));
}

std::vector<std::string> component_classes_of(const std::vector<std::string>& own, const ClassAssignments* assignments,
                                              const RuleWorld& w, const RuleItem& item) {
    std::vector<std::string> out = own;
    if (assignments && assignments->unknown.empty())
        for (const auto& a : assignments->list)
            if (!a.condition || evaluate(*a.condition, w, item, nullptr, -1)) out.push_back(a.component_class);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// `rule_condition`: check the units of the numbers, as KiCad does for the condition of a rule.
static Condition compile_expression(std::string_view text, bool rule_condition, bool text_only = false,
                                    bool drawings = false, bool* parse_error = nullptr, bool assignment = false) {
    Condition c;
    c.text = std::string(text);
    if (parse_error) *parse_error = false;
    try {
        const Expression mode = rule_condition ? Expression::Condition : Expression::Standalone;
        NodeP tree = Parser(text, mode).parse();
        CodeGen g(c, mode, text_only, drawings, assignment);
        auto program = std::make_shared<Program>();
        EmptyWorld empty;
        emit(*program, *g.gen(*tree), 1, {empty, {nullptr, nullptr}, -1, Constraint::Other});
        c.root = std::move(program);
    } catch (const SyntaxError& e) {
        c.error = e.what;
        if (parse_error) *parse_error = e.parse;
        c.root.reset();
    }
    return c;
}

std::string_view technical_name(int layer) {
    static const auto names = [] {
        std::vector<std::string> all(std::begin(kNonCopper), std::end(kNonCopper));
        for (int i = 1; i <= 45; ++i) all.push_back("User." + std::to_string(i));
        return all;
    }();
    if (layer < kTechnicalBase || static_cast<std::size_t>(layer - kTechnicalBase) >= names.size()) return {};
    return names[static_cast<std::size_t>(layer - kTechnicalBase)];
}

int technical_layer(std::string_view name) {
    for (int i = kTechnicalBase; !technical_name(i).empty(); ++i)
        if (technical_name(i) == name) return i;
    return -1;
}

Condition compile_condition(std::string_view text, ConditionFor use) {
    return compile_expression(text, use == ConditionFor::Assignment, false, false, nullptr, use == ConditionFor::Assignment);
}

namespace {
// Each area class has one answer per layer. Class IDs are dense in the
// checker. Other callers can omit them and use the ordinary area call.
void bind_area(Slot& slot, const RuleWorld& w, const Instruction& ins, const std::vector<RuleItem>& items) {
    slot.key = Slot::Area;
    std::vector<bool> done;
    for (const auto& it : items) {
        const auto id = static_cast<std::size_t>(it.area_class);
        if (id >= items.size()) continue;
        if (done.size() <= id) {
            done.resize(id + 1);
            slot.masks.resize(id + 1);
        }
        if (done[id]) continue;
        done[id] = true;
        for (int l = -1; l < 63; ++l) {
            const auto r = w.area(ins.area, ins.str, it, l);
            if (!r) {
                slot.end = 0;
                return;
            }
            if (*r) slot.masks[id] |= std::uint64_t{1} << (l < 0 ? 63 : l);
        }
    }
}

void bind_values(Slot& slot, const RuleWorld& w, const Program& p, std::size_t i,
                 const std::vector<RuleItem>& items, std::size_t count) {
    const auto& ins = p.code[i];
    slot.end = i + 1;
    slot.side = (ins.inputs & kB) != 0;
    for (std::size_t pc = ins.begin; pc <= i; ++pc) {
        if (p.code[pc].op == Op::Call && p.code[pc].fn == Fn::FromToPath) {
            slot.has_from_to = true;
            break;
        }
    }
    if (ins.op == Op::Call && ins.fn == Fn::Area) return bind_area(slot, w, ins, items);
    slot.values.reserve(count);
    if (ins.inputs == kLayer) slot.key = Slot::Layer;
    else if (ins.nets_only) slot.key = Slot::Net;
    // A group ID or a sheet path identifies the answer to a membership
    // call. Items in one group or sheet share the pattern match.
    std::map<std::string_view, double> sheets;
    std::map<int, double> groups;
    for (std::size_t j = 0; j < count; ++j) {
        RuleItem net;
        net.connected = true;
        net.net = static_cast<int>(j);
        const RuleItem& it = slot.key == Slot::Item ? items[j] : net;
        int layer = slot.key == Slot::Layer ? static_cast<int>(j) - 1 : -1;
        auto value = [&] {
            const auto v = execute({w, {&it, &it}, layer, Constraint::Other}, p, i);
            // Do not cache a failed read as zero. The caller may negate it
            // or take another branch instead of stopping the expression.
            if (v.k == VK::Failed || v.k == VK::Unknown) slot.end = 0;
            return v.num;
        };
        if (ins.op == Op::Call && (ins.fn == Fn::MemberOfSheet || ins.fn == Fn::MemberOfSheetOrChildren) && it.footprint >= 0) {
            auto [pos, added] = sheets.try_emplace(w.footprint_sheet(it.footprint));
            if (added) pos->second = value();
            slot.values.push_back(pos->second);
        } else if (ins.op == Op::Call && ins.fn == Fn::MemberOfGroup) {
            auto [pos, added] = groups.try_emplace(it.group);
            if (added) pos->second = value();
            slot.values.push_back(pos->second);
        } else {
            slot.values.push_back(value());
        }
    }
}
}  // namespace

// Save the largest numeric expressions that depend on just one item.
// Their values can be used in comparisons and arithmetic as well as in
// branches. A property can be undefined, so never save it as a number.
std::shared_ptr<RuleBindings> bind_rules(const RuleWorld& w, const std::vector<const DruRule*>& rules,
                                         const DruRule* first, const std::vector<RuleItem>& items, std::size_t nets) {
    auto data = std::make_shared<RuleBindings>();
    data->rules.resize(static_cast<std::size_t>(rules.back() - first) + 1);
    // Limit the auxiliary tables on large or generated rule files. A miss
    // always executes the same program with the original operands.
    std::size_t budget = 4 * 1024 * 1024;  // doubles
    for (const DruRule* r : rules) {
        if (!r->condition || !r->condition->root) continue;
        const Condition& cond = *r->condition;
        // Silk uses the complete surface layer set and its own per-face area queries.
        // The copper area masks above cannot answer those queries.
        if (cond.geometry && std::any_of(r->constraints.begin(), r->constraints.end(),
                                        [](const auto& k) { return k.type == Constraint::SilkClearance; }))
            continue;
        const Program& p = *cond.root;
        BoundRule& bound = data->rules[r - first];
        if (!cond.per_item && p.code.back().inputs == (kA | kB)) {
            bound.pairs = std::make_unique<BoundRule::Pairs>();
            // Do not allocate a quadratic table for a large set of nets.
            if (nets <= 512) {
                const std::size_t cells = nets * (nets + 1) / 2;
                const std::size_t cost = (cells + sizeof(double) - 1) / sizeof(double);
                if (cost <= budget) {
                    bound.pairs->nets = nets;
                    bound.pairs->triangle.resize(cells);
                    budget -= cost;
                }
            }
        }
        for (std::size_t i = p.code.size(); i > 0;) {
            const auto& ins = p.code[--i];
            if (ins.op == Op::Prop || ins.op == Op::LayerL || (ins.op == Op::Call && ins.fn == Fn::GetField)) continue;
            const bool area = ins.op == Op::Call && ins.fn == Fn::Area && ins.area_target < 0;
            if (!area && ins.inputs != kA && ins.inputs != kB && ins.inputs != kLayer) continue;
            const std::size_t count = ins.inputs == kLayer ? static_cast<std::size_t>(std::clamp(w.copper_layers(), 0, 64)) + 1
                                                          : ins.nets_only ? nets : items.size();
            if (count == 0 || count > budget) continue;
            if (bound.slots.empty()) bound.slots.resize(p.code.size());
            bind_values(bound.slots[ins.begin], w, p, i, items, count);
            budget -= count;
            i = ins.begin;
        }
        // Cross-item comparisons use class IDs and layer masks. A layer
        // can have an alias that matches another layer's canonical name.
        for (const Instruction& ins : p.code) {
            if (ins.op == Op::Prop && ins.prop == Prop::NetClass && data->classes.empty()) {
                std::map<std::string, int> ids;
                for (std::size_t i = 0; i < nets; ++i)
                    data->classes.push_back(ids.emplace(effective_class(w, static_cast<int>(i)), static_cast<int>(i)).first->second);
            }
            if ((ins.op == Op::LayerL || (ins.op == Op::Prop && ins.prop == Prop::Layer)) && data->layer_matches.empty()) {
                const int count = std::min(w.copper_layers(), 64);
                Ctx ctx{w, {nullptr, nullptr}, -1, Constraint::Other};
                for (int b = 0; b < count; ++b) {
                    const auto names = w.layer_names(b);
                    std::uint64_t mask = 0;
                    for (int a = 0; a < count; ++a)
                        if (layer_matches(ctx, a, names.empty() ? std::string_view{} : names.front()))
                            mask |= std::uint64_t{1} << a;
                    data->layer_matches.push_back(mask);
                }
            }
        }
    }
    return data;
}

bool matches(const RuleBindings* bindings, std::size_t index, const Condition& cond, const RuleWorld& w,
             const RuleItem& a, const RuleItem* b, int layer, Constraint constraint) {
    if (!cond.root) return false;
    const Program& p = *cond.root;
    const BoundRule* rule = bindings ? &bindings->rules[index] : nullptr;
    auto test = [&] {
        Ctx c{w, {&a, b}, layer, constraint, bindings, rule, true};
        if (as_double(execute(c, p, p.code.size() - 1)) != 0) return true;
        if (!b) return false;
        std::swap(c.items[0], c.items[1]);
        return as_double(execute(c, p, p.code.size() - 1)) != 0;
    };
    // Net zero and an unconnected item have different property values.
    // Other has a separate meaning for isCoupledDiffPair().
    if (!rule || !rule->pairs || !b || !a.connected || !b->connected || constraint == Constraint::Other) return test();
    auto& pairs = *rule->pairs;
    const auto [x, y] = std::minmax(a.net, b->net);
    std::lock_guard lock(pairs.mutex);
    if (x >= 0 && static_cast<std::size_t>(y) < pairs.nets) {
        auto& answer = pairs.triangle[static_cast<std::size_t>(y * (y + 1) / 2 + x)];
        if (!answer) answer = test() ? 2 : 1;
        return answer == 2;
    }
    const auto key = (static_cast<std::uint64_t>(x) << 32) | static_cast<std::uint32_t>(y);
    auto found = pairs.results.find(key);
    if (found != pairs.results.end()) return found->second;
    return pairs.results.emplace(key, test()).first->second;
}

bool evaluate(const Condition& cond, const RuleWorld& w, const RuleItem& a, const RuleItem* b, int layer, Constraint constraint) {
    return matches(nullptr, 0, cond, w, a, b, layer, constraint);
}

bool possible(const RuleBindings* bindings, std::size_t index, const Condition& cond, const RuleWorld& w,
              const RuleItem& x, int side, int layer, Constraint constraint) {
    if (!cond.root) return false;
    // The broad phase must retain pairs a different path could select.
    // Only the full condition can decide whether it reads the changed call.
    if (x.path_changes) {
        const auto& changes = x.path_changes->calls;
        for (const auto& call : cond.path_calls)
            if (std::find(changes.begin(), changes.end(), call) != changes.end()) return true;
    }
    Ctx c{w, {side == 0 ? &x : nullptr, side == 0 ? nullptr : &x}, layer, constraint, bindings,
          bindings ? &bindings->rules[index] : nullptr};
    return partial(c, *cond.root, cond.root->code.size() - 1, side == 0 ? kB : kA) != PartialTri::No;
}

bool may_hold(const Condition& cond, const RuleWorld& w, const RuleItem& x, int side, int layer, Constraint constraint) {
    return possible(nullptr, 0, cond, w, x, side, layer, constraint);
}

Tri holds(const Condition& cond, const RuleWorld& w, const RuleItem& a, int layer, Constraint constraint) {
    if (!cond.root || cond.root->code.empty()) return cond.error.empty() ? Tri::True : Tri::Unknown;
    Ctx c{w, {&a, nullptr}, layer, constraint};
    c.matching = true;
    c.three_valued = true;
    const Value v = execute(c, *cond.root, cond.root->code.size() - 1);
    if (v.k == VK::Unknown) return Tri::Unknown;
    return as_double(v) != 0.0 ? Tri::True : Tri::False;
}

static std::optional<double> evaluate_limit(std::string_view text, Constraint type) {
    Condition c = compile_condition(text);
    if (!c.root || !c.unsupported.empty()) return std::nullopt;
    EmptyWorld w;
    RuleItem none;
    Ctx ctx{w, {&none, nullptr}, -1, Constraint::Other};
    Value v = execute(ctx, *c.root, c.root->code.size() - 1);
    if (v.k != VK::Num) return std::nullopt;
    if (type == Constraint::ViaCount) {
        // KiCad 10.0.9 KiROUND calls llround before clamping to int. On Linux
        // x86-64 an invalid conversion gives LLONG_MIN. Keep that result on
        // every platform without invoking an out-of-range conversion.
        if (!std::isfinite(v.num) || v.num >= 0x1p63) return std::numeric_limits<int>::min();
        return std::clamp(v.num, double(std::numeric_limits<int>::min()), double(std::numeric_limits<int>::max()));
    }
    if (!std::isfinite(v.num)) return std::nullopt;
    return v.num;
}

std::optional<double> evaluate_number(std::string_view text) {
    return evaluate_limit(text, Constraint::Other);
}

// ---------------------------------------------------------------------------------------------
// Rule files

bool tuning_pair(const RuleWorld& world, const RuleItem& a, const RuleItem* b, Constraint c) {
    if (c != Constraint::Clearance) return in_diff_pair({world, {&a, b}, a.layer, c}, &a, "*");
    std::string other, base;
    return b && b->connected && a.net && match_dp_suffix(world.net_name(a.net), other, base) &&
           world.net_name(b->net) == other;
}

bool Condition::is_named_intersection() const {
    if (!root || root->code.size() != 1 || area_calls.size() != 1) return false;
    const auto& op = root->code.front();
    return op.op == Op::Call && op.fn == Fn::Area && op.area_target < 0 &&
           (op.area == AreaFn::IntersectsArea || op.area == AreaFn::IntersectsKeepout);
}

bool DruRule::physical_area_query() const { return condition && condition->geometry && physical(); }

bool DruRule::physical() const {
    return std::any_of(constraints.begin(), constraints.end(), [](const auto& k) {
        return k.type == Constraint::PhysicalClearance || k.type == Constraint::PhysicalHoleClearance;
    });
}

bool DruRule::checked() const {
    return std::any_of(constraints.begin(), constraints.end(), [](const RuleConstraint& c) { return constraint_checked(c.type); });
}

bool DruRule::only_assertions() const {
    return !constraints.empty() &&
           std::all_of(constraints.begin(), constraints.end(), [](const RuleConstraint& c) { return c.type == Constraint::Assertion; });
}

namespace {

// '#' starts a comment when it is the first non-blank character on its line (KiCad's DSN
// lexer). Comments become spaces, so line numbers stay right.
std::string strip_comments(std::string_view t, RuleFile& file) {
    std::string out(t);
    int line = 1;
    bool line_start = true, in_str = false;
    for (std::size_t i = 0; i < out.size(); ++i) {
        char ch = out[i];
        if (in_str) {
            if (ch == '\\' && i + 1 < out.size() && out[i + 1] != '\n') ++i;
            else if (ch == '"') in_str = false;
            if (ch == '\n') {
                file.errors.push_back("line " + std::to_string(line) + ": unterminated quoted string");
                return {};
            }
            continue;
        }
        if (ch == '\n') {
            ++line;
            line_start = true;
        } else if (ch == '#' && line_start) {
            while (i < out.size() && out[i] != '\n') out[i++] = ' ';
            --i;
        } else if (ch == '"') {
            in_str = true;
            line_start = false;
        } else if (ch != ' ' && ch != '\t' && ch != '\r') {
            line_start = false;
        }
    }
    if (in_str) {
        file.errors.push_back("line " + std::to_string(line) + ": unterminated quoted string");
        return {};
    }
    return out;
}

Constraint constraint_of(const std::string& name) {
    static const std::map<std::string, Constraint> kTypes = {
        {"clearance", Constraint::Clearance},
        {"hole_clearance", Constraint::HoleClearance},
        {"edge_clearance", Constraint::EdgeClearance},
        {"hole_to_hole", Constraint::HoleToHole},
        {"connection_width", Constraint::ConnectionWidth},
        {"track_width", Constraint::TrackWidth},
        {"via_diameter", Constraint::ViaDiameter},
        {"hole_size", Constraint::HoleSize},
        {"hole", Constraint::HoleSize},  // KiCad 6 name
        {"annular_width", Constraint::AnnularWidth},
        {"disallow", Constraint::Disallow},
        {"physical_clearance", Constraint::PhysicalClearance},
        {"mechanical_clearance", Constraint::PhysicalClearance},
        {"physical_hole_clearance", Constraint::PhysicalHoleClearance},
        {"mechanical_hole_clearance", Constraint::PhysicalHoleClearance},
        {"creepage", Constraint::Creepage},
        {"track_angle", Constraint::TrackAngle},
        {"track_segment_length", Constraint::TrackSegmentLength},
        {"assertion", Constraint::Assertion},
        {"length", Constraint::Length},
        {"skew", Constraint::Skew},
        {"via_count", Constraint::ViaCount},
        {"via_dangling", Constraint::ViaDangling},
        {"zone_connection", Constraint::ZoneConnection},
        {"thermal_relief_gap", Constraint::ThermalGap},
        {"min_resolved_spokes", Constraint::MinSpokes},
        {"diff_pair_gap", Constraint::DiffPairGap},
        {"diff_pair_uncoupled", Constraint::DiffPairUncoupled},
        {"text_height", Constraint::TextHeight},
        {"text_thickness", Constraint::TextThickness},
        {"courtyard_clearance", Constraint::CourtyardClearance},
        {"silk_clearance", Constraint::SilkClearance},
        {"solder_mask_expansion", Constraint::SolderMaskExpansion},
        {"bridged_mask", Constraint::BridgedMask},
        {"solder_mask_sliver", Constraint::SolderMaskSliver},
    };
    auto it = kTypes.find(name);
    return it == kTypes.end() ? Constraint::Other : it->second;
}

// Every constraint type KiCad 10 knows (others are errors).
bool known_constraint(const std::string& n) {
    static const char* const kAll[] = {
        "assertion", "clearance", "creepage", "hole_clearance", "edge_clearance", "hole_size", "hole", "hole_to_hole",
        "courtyard_clearance", "silk_clearance", "text_height", "text_thickness", "track_width", "track_angle",
        "track_segment_length", "connection_width", "annular_width", "via_diameter", "via_dangling", "zone_connection",
        "thermal_relief_gap", "thermal_spoke_width", "min_resolved_spokes",
        "solder_mask_expansion", "solder_mask_sliver", "solder_paste_abs_margin", "solder_paste_rel_margin", "disallow",
        "length", "skew", "via_count", "diff_pair_gap",
        "diff_pair_uncoupled", "physical_clearance", "physical_hole_clearance", "mechanical_clearance",
        "mechanical_hole_clearance", "bridged_mask"};
    return std::find_if(std::begin(kAll), std::end(kAll), [&](const char* k) { return n == k; }) != std::end(kAll);
}

std::uint32_t disallow_flag(const std::string& w) {
    if (w == "track") return disallow::kTracks;
    if (w == "via") return disallow::kAnyVia;
    if (w == "through_via") return disallow::kThroughVias;
    if (w == "blind_via") return disallow::kBlindVias;
    if (w == "buried_via") return disallow::kBuriedVias;
    if (w == "micro_via") return disallow::kMicroVias;
    if (w == "pad") return disallow::kPads;
    if (w == "zone") return disallow::kZones;
    if (w == "text") return disallow::kTexts;
    if (w == "graphic") return disallow::kGraphics;
    if (w == "hole") return disallow::kHoles;
    if (w == "footprint") return disallow::kFootprints;
    return 0;
}

// Matches KiCad 10.0.9 DSNLEXER::isNumber: optional sign, digits with optional decimal point,
// and optional exponent with at least one digit.
bool is_dsn_number(std::string_view s) {
    std::size_t i = 0, n = s.size();
    if (i < n && (s[i] == '+' || s[i] == '-')) ++i;
    bool digits = false;
    while (i < n && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; digits = true; }
    if (i < n && s[i] == '.') { ++i; while (i < n && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; digits = true; } }
    if (!digits) return false;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < n && (s[i] == '+' || s[i] == '-')) ++i;
        digits = false; while (i < n && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; digits = true; }
    }
    return digits && i == n;
}

// DSNLEXER::isNumber checks the entire unquoted token before the
// rule reader takes the integer prefix for min_resolved_spokes.
bool dsn_number(const SNode& token) { return !token.is_list && !token.quoted && is_dsn_number(token.atom); }

// A named item type that the board reader cannot represent must not silently
// turn a physical clearance rule into one that never matches.
bool unread_type(const Program& program) {
    const auto& code = program.code;
    for (std::size_t pc = 2; pc < code.size(); ++pc) {
        if (code[pc].op != Op::Eq || code[pc].begin != pc - 2) continue;
        for (std::size_t i : {std::size_t{0}, std::size_t{1}}) {
            const auto& prop = code[pc - 2 + i];
            const auto& name = code[pc - 1 - i];
            if (prop.op != Op::Prop || prop.prop != Prop::Type || name.op != Op::String) continue;
            for (const char* t : {"Text", "Text Box", "Field", "Dimension", "Table", "Table Cell", "Barcode"})
                if (iequals(name.str, t)) return true;
        }
    }
    return false;
}


// KiCad 10.0.9 casts strtol to int. Read the same 64-bit prefix as on
// Linux even where long has only 32 bits. A fraction or exponent ends it.
int dsn_integer(const SNode& token) {
    return static_cast<int>(std::strtoll(token.atom.c_str(), nullptr, 10));
}

bool symbol(const SNode& token) {
    return !token.is_list && !dsn_number(token) && (token.quoted || token.atom.find('|') == std::string::npos);
}

std::string_view keyword(const SNode& list) {
    return list.items.empty() || list.items.front().quoted ? std::string_view{} : std::string_view(list.head());
}

// DRC_RULES_PARSER::parseExpression retains parentheses inside a limit.
std::string expression_text(const SNode& n, std::size_t from) {
    std::string s;
    for (std::size_t i = from; i < n.items.size(); ++i) {
        const auto& part = n.items[i];
        if (i != from) s += ' ';
        s += part.is_list ? "(" + expression_text(part, 0) + ")" : part.atom;
    }
    return s;
}

class RuleReader {
public:
    RuleReader(RuleFile& f, const std::vector<std::vector<std::string>>& layers, const ClassAssignments* assignments,
               const std::vector<std::string>& disabled, const std::vector<std::pair<std::string, std::string>>& other)
        : f_(f), layers_(layers), disabled_(disabled), other_(other), assignments_(assignments) {}

    void read(const SNode& root) {
        bool have_version = false;
        for (std::size_t i = 1; i < root.items.size(); ++i) {
            const SNode& n = root.items[i];
            if (!n.is_list) {
                error(n.line, "unexpected '" + n.atom + "'");
                continue;
            }
            const auto h = keyword(n);
            if (h == "version") {
                have_version = true;
                if (n.size() != 2 || !dsn_number(n.items[1])) error(n.line, "missing version number or extra argument");
                else f_.version = dsn_integer(n.items[1]);
            } else if (h == "rule") {
                if (!have_version) {
                    error(n.line, "missing version statement");
                    have_version = true;
                }
                read_rule(n);
            } else {
                error(n.line, "unrecognized item '" + n.head() + "' (expected rule or version)");
            }
        }
    }

private:
    RuleFile& f_;
    const std::vector<std::vector<std::string>>& layers_;
    const std::vector<std::string>& disabled_;
    const std::vector<std::pair<std::string, std::string>>& other_;
    const ClassAssignments* assignments_;

    void error(int line, const std::string& what) { f_.errors.push_back("line " + std::to_string(line) + ": " + what); }

    void read_rule(const SNode& n) {
        DruRule r;
        r.line = n.line;
        if (n.size() < 2 || !symbol(n.items[1])) {
            error(n.line, "missing rule name");
            return;
        }
        r.name = n.items[1].atom;
        if (has_text_variable(r.name)) error(n.line, "unresolved text variable");
        // Only text rules can use existsOnLayer for non-copper layers.
        // A condition can come before its constraints.
        const auto constraints = n.find_all("constraint");
        bool text_only = !constraints.empty(), drawings = text_only;
        for (const SNode* k : constraints) {
            if (k->size() > 1 && (k->items[1].atom == "text_height" || k->items[1].atom == "text_thickness")) continue;
            if (k->size() < 3 || k->items[1].atom != "disallow") {
                drawings = text_only = false;
                break;
            }
            for (std::size_t j = 2; j < k->size(); ++j) {
                const auto& name = k->items[j].atom;
                if (name != "text") text_only = false;
                if (name != "text" && name != "graphic") drawings = false;
            }
        }
        int cond_line = 0;
        bool cond_reported = false;
        for (std::size_t i = 2; i < n.items.size(); ++i) {
            const SNode& c = n.items[i];
            if (!c.is_list) {
                error(c.line, "rule '" + r.name + "': unexpected '" + c.atom + "'");
                continue;
            }
            const auto h = keyword(c);
            if (h == "constraint") {
                read_constraint(r, c);
            } else if (h == "condition") {
                if (c.size() != 2 || !symbol(c.items[1])) {
                    error(c.line, "rule '" + r.name + "': missing condition expression");
                    continue;
                }
                if (has_text_variable(c.items[1].atom)) error(c.line, "unresolved text variable");
                bool parse_err = false;
                Condition cond = compile_expression(c.items[1].atom, true, text_only, drawings, &parse_err);
                // KiCad rejects parse errors immediately in parseDRC_RULE, and rejects
                // codegen errors only on the final condition in compileRules().
                cond_reported = !cond.error.empty() && parse_err;
                if (cond_reported) error(c.line, "rule '" + r.name + "': could not parse expression '" + cond.text + "': " + cond.error);
                cond_line = c.line;
                r.condition = std::move(cond);
            } else if (h == "layer") {
                if (!r.layers.any) error(c.line, "rule '" + r.name + "': 'layer' keyword already present");
                read_layer(r, c);
            } else if (h == "severity") {
                std::string s = c.size() == 2 && !c.items[1].quoted ? c.items[1].atom : "";
                if (s != "ignore" && s != "warning" && s != "error" && s != "exclusion")
                    error(c.line, "rule '" + r.name + "': expected ignore, warning, error or exclusion");
                else r.severity = s;
            } else {
                error(c.line, "rule '" + r.name + "': unrecognized item '" + c.head() + "'");
            }
        }
        if (r.condition && !r.condition->error.empty() && !cond_reported)
            error(cond_line, "rule '" + r.name + "': could not parse expression '" + r.condition->text + "': " + r.condition->error);
        // Size checks still lack text geometry. Disallow tests each drawing separately.
        for (const auto& k : r.constraints) {
            if ((k.type == Constraint::TextHeight || k.type == Constraint::TextThickness) && r.condition && r.condition->geometry &&
                (r.layers.any || r.layers.non_copper)) {
                r.not_applied.push_back("area conditions need text geometry on copper layers");
                break;
            }
            if ((k.type == Constraint::SolderMaskExpansion || k.type == Constraint::BridgedMask ||
                 k.type == Constraint::SolderMaskSliver) && r.condition && r.condition->geometry) {
                r.not_applied.push_back("area conditions are not evaluated for solder mask constraints");
                break;
            }
        }
        if (r.physical() && r.condition && r.condition->root && unread_type(*r.condition->root))
            r.not_applied.push_back("physical clearance selects an item type that HyperDRC does not read");
        auto evaluated = [&](const Condition& c, const std::string& what) {
            if (has_text_variable(c.text)) r.not_applied.push_back(what + " uses unresolved text variables");
            for (const auto& u : c.unsupported) r.not_applied.push_back(what + " uses " + u + ", which HyperDRC doesn't evaluate yet");
            if (c.uses_component_class && assignments_ && !assignments_->unknown.empty())
                r.not_applied.push_back(what + " uses component classes, and " + assignments_->unknown);
        };
        if (r.condition) evaluated(*r.condition, "condition");
        for (const auto& k : r.constraints) {
            if (!k.test) continue;
            evaluated(*k.test, "assertion");
            // KiCad takes the file, and then every item fails: say so instead.
            if (!k.test->error.empty()) r.not_applied.push_back("assertion '" + k.test->text + "' can't be parsed: " + k.test->error);
        }
        f_.rules.push_back(std::move(r));
    }

    // The bits of the disabled layers whose name passes: they follow those of the enabled ones.
    template <class F>
    std::uint64_t disabled_layers(F passes) const {
        std::uint64_t m = 0;
        for (std::size_t i = 0; i < disabled_.size() && layers_.size() + i < 64; ++i)
            if (passes(disabled_[i])) m |= std::uint64_t{1} << (layers_.size() + i);
        return m;
    }

    void read_layer(DruRule& r, const SNode& c) {
        r.layers = RuleLayers{};
        r.layers.any = false;
        if (c.size() != 2 || c.items[1].is_list || (!c.items[1].quoted && c.items[1].atom.find('|') != std::string::npos)) {
            error(c.line, "rule '" + r.name + "': missing layer name or type");
            return;
        }
        const std::string& name = c.items[1].atom;
        r.layers.source = name;
        const int n = static_cast<int>(layers_.size());
        if (!c.items[1].quoted && name == "outer") {
            if (n > 0) r.layers.copper |= 1u;
            if (n > 1 && n <= 64) r.layers.copper |= std::uint64_t{1} << (n - 1);
            return;
        }
        if (!c.items[1].quoted && name == "inner") {
            for (int l = 1; l + 1 < n && l < 64; ++l) r.layers.copper |= std::uint64_t{1} << l;
            r.layers.disabled = disabled_layers([](const std::string&) { return true; });
            return;
        }
        auto matches_all_standard = [&] {
            if (!kicad_matches(name, "F.Cu") || !kicad_matches(name, "B.Cu")) return false;
            for (int k = 1; k <= 30; ++k)
                if (!kicad_matches(name, "In" + std::to_string(k) + ".Cu")) return false;
            for (const char* nc : kNonCopper)
                if (!kicad_matches(name, nc)) return false;
            if (!kicad_matches(name, "Rescue")) return false;
            for (int k = 1; k <= 45; ++k)
                if (!kicad_matches(name, "User." + std::to_string(k))) return false;
            return true;
        };
        if (matches_all_standard()) {
            r.layers.any = true;
            return;
        }
        bool any = false;
        for (int l = 0; l < n && l < 64; ++l)
            for (const auto& ln : layers_[static_cast<std::size_t>(l)])
                if (kicad_matches(name, ln)) {
                    r.layers.copper |= std::uint64_t{1} << l;
                    any = true;
                }
        r.layers.disabled = disabled_layers([&](const std::string& ln) { return kicad_matches(name, ln); });
        if (kicad_matches(name, "Rescue")) any = r.layers.non_copper = true;
        for (int layer = kTechnicalBase; !technical_name(layer).empty(); ++layer)
            if (kicad_matches(name, technical_name(layer))) any = r.layers.non_copper = true;
        for (const auto& [layer, alias] : other_)
            if (kicad_matches(name, layer) || (!alias.empty() && kicad_matches(name, alias))) any = r.layers.non_copper = true;
        // Copper layers this board doesn't have still name a layer: the rule applies nowhere.
        if (!any && kicad_matches(name, "F.Cu")) any = true;
        if (!any && kicad_matches(name, "B.Cu")) any = true;
        for (int k = 1; !any && k <= 30; ++k)
            if (kicad_matches(name, "In" + std::to_string(k) + ".Cu")) any = true;
        if (!any) error(c.line, "rule '" + r.name + "': unrecognized layer '" + name + "'");
    }

    void read_constraint(DruRule& r, const SNode& c) {
        if (c.size() < 2 || c.items[1].is_list) {
            error(c.line, "rule '" + r.name + "': missing constraint type");
            return;
        }
        RuleConstraint k;
        k.name = c.items[1].atom;
        if (c.items[1].quoted || !known_constraint(k.name)) {
            error(c.line, "rule '" + r.name + "': unrecognized constraint '" + k.name + "'");
            return;
        }
        k.type = constraint_of(k.name);
        for (const auto& e : r.constraints)
            if (e.name == k.name || (e.type == k.type && k.type != Constraint::Other))
                error(c.line, "rule '" + r.name + "': rule already has a '" + k.name + "' constraint");
        if (k.type == Constraint::Disallow) {
            for (std::size_t i = 2; i < c.items.size(); ++i) {
                const SNode& w = c.items[i];
                std::uint32_t f = w.is_list ? 0 : disallow_flag(w.atom);
                if (!f) error(w.line, "rule '" + r.name + "': unrecognized disallow item");
                k.disallow |= f;
            }
            r.constraints.push_back(std::move(k));
            return;
        }
        if (k.type == Constraint::Assertion) {
            if (c.size() != 3 || !symbol(c.items[2])) {
                error(c.line, "rule '" + r.name + "': expected one assertion expression");
                return;
            }
            const std::string& text = c.items[2].atom;
            const bool blank = std::all_of(text.begin(), text.end(), [](char ch) { return std::isspace(static_cast<unsigned char>(ch)); });
            if (blank) k.test.emplace().text = text;
            else k.test = compile_condition(text);
            r.constraints.push_back(std::move(k));
            return;
        }
        if (k.type == Constraint::MinSpokes || k.type == Constraint::ZoneConnection) {
            const std::string arg = c.size() == 3 ? c.items[2].atom : "";
            if (k.type == Constraint::MinSpokes) {
                if (c.size() == 3 && dsn_number(c.items[2])) k.min = dsn_integer(c.items[2]);
            } else if (arg == "none") k.min = 0;
            else if (arg == "thermal_reliefs") k.min = 1;
            else if (arg == "solid") k.min = 2;
            if (!k.min) error(c.line, "rule '" + r.name + "': invalid " + k.name + " value");
            r.constraints.push_back(std::move(k));
            return;
        }
        const bool unitless = k.type == Constraint::TrackAngle || k.name == "via_count" ||
                              k.name == "via_dangling" || k.name == "bridged_mask";
        std::optional<Domain> previous;
        for (std::size_t i = 2; i < c.items.size(); ++i) {
            const SNode& v = c.items[i];
            const auto h = keyword(v);
            if (k.type == Constraint::Skew && h == "within_diff_pairs" && v.size() == 1) {
                k.within_diff_pairs = true;
                continue;
            }
            if (h != "min" && h != "max" && h != "opt") {
                error(v.line, "rule '" + r.name + "': expected min, max or opt");
                continue;
            }
            const auto text = expression_text(v, 1);
            if (has_text_variable(text)) {
                error(v.line, "rule '" + r.name + "': unresolved text variable");
                continue;
            }
            try {
                const Expression mode = unitless ? Expression::Count : Expression::Limit;
                Parser parser(text, mode);
                const auto tree = parser.parse();
                if (unitless && parser.saw_unit())
                    throw SyntaxError{std::string(k.type == Constraint::TrackAngle ? "an angle" :
                                                  k.type == Constraint::BridgedMask ? "bridged_mask" : "a count") + " takes no units: '" + text + "'", false};
                Condition condition;
                auto root = CodeGen(condition, mode).gen(*tree);
                EmptyWorld world;
                const Value value = eval({world, {nullptr, nullptr}, 0, Constraint::Other}, *root);
                // PCBEXPR_EVALUATOR starts at zero with EDA_UNITS::MM, updates both only
                // for a numeric result, and rounds the final number.
                Domain domain = value.k == VK::Num ? value.domain : Domain::Distance;
                if (domain == Domain::Time && k.name != "length" && k.name != "skew")
                    throw SyntaxError{"time units are not allowed", false};
                if (domain == Domain::Degrees) domain = Domain::Unscaled;
                if (previous && *previous != domain) throw SyntaxError{"mixed units for constraint values", false};
                previous = domain;
                double result = std::round(as_double(value));
                // KiROUND calls llround before it clamps to int. On Linux x86-64
                // an invalid conversion returns LLONG_MIN. Do not depend on the
                // host result for NaN, infinity or a number outside that range.
                if (!std::isfinite(result) || result >= 0x1p63 || result < -0x1p63)
                    result = double(std::numeric_limits<long long>::min());
                if ((k.type == Constraint::Length || k.type == Constraint::Skew) && value.domain == Domain::Degrees)
                    r.not_applied.push_back(k.name + " limit outside the supported range");
                (h == "min" ? k.min : h == "max" ? k.max : k.opt) =
                    std::clamp(result, double(std::numeric_limits<int>::min()), double(std::numeric_limits<int>::max()));
            } catch (const SyntaxError& e) {
                const std::string what = e.what.starts_with("missing units") || e.what.find("takes no units") != std::string::npos
                    ? e.what : "bad " + std::string(h) + " value '" + text + "': " + e.what;
                error(v.line, "rule '" + r.name + "': " + what);
            }
        }
        if (previous == Domain::Time) r.not_applied.push_back(k.name + " in time units needs propagation delay");
        r.constraints.push_back(std::move(k));
    }
};

}  // namespace

RuleFile parse_rule_file(std::string_view text, const std::vector<std::vector<std::string>>& copper_layer_names,
                         const ClassAssignments* assignments, const std::vector<std::string>& disabled_layer_names,
                         const std::vector<std::pair<std::string, std::string>>& other_layers) {
    RuleFile f;
    std::string body = "(kicad_dru " + strip_comments(text, f) + "\n)";
    if (!f.errors.empty()) return f;
    SNode root;
    try {
        root = parse_sexpr(body);
    } catch (const ParseError& e) {
        f.errors.push_back(e.what());
        return f;
    }
    RuleReader(f, copper_layer_names, assignments, disabled_layer_names, other_layers).read(root);
    return f;
}

// A dimension registers its own Text and Orientation. These are the override
// string and the angle after dimension layout. Neither is the saved gr_text.
static bool needs_dimension_settings(const Program& p) {
    for (const Instruction& ins : p.code)
        if (ins.op == Op::Prop && (ins.prop == Prop::Text || ins.prop == Prop::Orientation)) return true;
    return false;
}

RuleFile parse_board_rules(std::string_view text, const Board& b, const ClassAssignments* assignments) {
    std::vector<std::vector<std::string>> names;
    for (std::size_t l = 0; l < b.copper_layers.size(); ++l) {
        names.push_back({b.copper_layers[l]});
        if (l < b.copper_user_names.size() && !b.copper_user_names[l].empty()) names.back().push_back(b.copper_user_names[l]);
    }
    RuleFile file = parse_rule_file(text, names, assignments, b.disabled_layers, b.tech_layers);
    if (std::none_of(b.texts.begin(), b.texts.end(), [](const Text& t) {
            return t.kind == Text::Dimension || t.kind == Text::Leader;
        })) return file;
    for (auto& r : file.rules) {
        if (!r.condition || !r.condition->root || !needs_dimension_settings(*r.condition->root)) continue;
        for (const auto& k : r.constraints) {
            if (k.type != Constraint::TextHeight && k.type != Constraint::TextThickness) continue;
            r.not_applied.push_back("Text or Orientation needs dimension settings on this board");
            break;
        }
    }
    return file;
}

}  // namespace hd
