// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/dru.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <mutex>
#include <unordered_map>

#include "rule_program.hpp"

#include "hd/sexpr.hpp"

namespace hd {

const char* constraint_name(Constraint c) {
    switch (c) {
        case Constraint::Clearance: return "clearance";
        case Constraint::HoleClearance: return "hole_clearance";
        case Constraint::EdgeClearance: return "edge_clearance";
        case Constraint::HoleToHole: return "hole_to_hole";
        case Constraint::TrackWidth: return "track_width";
        case Constraint::ViaDiameter: return "via_diameter";
        case Constraint::HoleSize: return "hole_size";
        case Constraint::AnnularWidth: return "annular_width";
        case Constraint::Disallow: return "disallow";
        case Constraint::PhysicalClearance: return "physical_clearance";
        case Constraint::PhysicalHoleClearance: return "physical_hole_clearance";
        case Constraint::Creepage: return "creepage";
        case Constraint::TrackAngle: return "track_angle";
        case Constraint::TrackSegmentLength: return "track_segment_length";
        case Constraint::Other: break;
    }
    return "other";
}

bool constraint_checked(Constraint c) {
    return c != Constraint::Other && c != Constraint::PhysicalClearance && c != Constraint::PhysicalHoleClearance;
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
    FabProperty, ComponentClass, LibraryLink, Orientation,
};

enum class Fn : std::uint8_t {
    InDiffPair, IsCoupledDiffPair, HasNetclass, HasExactNetclass, IsPlated, IsMicroVia, IsBlindVia, IsBuriedVia,
    IsBlindBuriedVia, ExistsOnLayer, MemberOfFootprint, MemberOfGroup, MemberOfSheet,
    MemberOfSheetOrChildren, GetField, HasComponentClass, Area,
};

struct Operand {
    Op op = Op::Number;
    double number = 0;
    std::string str;
    bool wildcard = false;  // string literal holding * or ?
    int item = 0;           // 0 = A, 1 = B, 2 = AB
    Prop prop = Prop::NetName;
    Fn fn = Fn::InDiffPair;
    AreaFn area = AreaFn::IntersectsArea;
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
    double scale = 1;  // a unit's factor to nm (0 for degrees and time: kept as written)
};

class Lexer {
public:
    explicit Lexer(std::string_view s) : s_(s) {}

    Token next() {
        while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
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
        } kUnits[] = {{"mil", 25400}, {"mm", 1e6}, {"in", 25.4e6}, {"deg", 0}, {"fs", 0}, {"ps", 0}};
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
            std::size_t end = s_.find('\'', i_ + 1);
            if (end == std::string_view::npos) {
                tk.t = Tok::Bad;
                tk.text = "unterminated string";
                i_ = s_.size();
                return tk;
            }
            tk.t = Tok::String;
            tk.text = std::string(s_.substr(i_ + 1, end - i_ - 1));
            i_ = end + 1;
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
    std::size_t i_ = 0;
};

// --- parser: KiCad's grammar.lemon precedences, lowest first ---
//   ,  &&  ||  (comparisons, non-associative)  !  (+ -)  (* /)  (. non-associative)
// Note || binds tighter than &&, as in KiCad.

struct SyntaxError {
    std::string what;
};

// A parse tree node before code generation.
struct Node {
    enum Kind { Num, Str, Ident, Call, Bin, Unary, Ref } kind = Num;
    Tok op = Tok::End;
    std::string text;
    double scale = 1;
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

class Parser {
public:
    explicit Parser(std::string_view s) : lex_(s) { advance(); }

    NodeP parse(bool rule_condition) {
        NodeP n = expr(1);
        while (cur_.t == Tok::Semi) advance();
        if (cur_.t != Tok::End) fail("unexpected input");
        // LIBEVAL checks for missing units only if the condition has one number.
        // Constraint expressions have separate unit checks.
        if (rule_condition && numbers_ == 1 && !bare_.empty()) fail("missing units for '" + bare_ + "'");
        return n;
    }

private:
    Lexer lex_;
    Token cur_;
    int depth_ = 0;
    int numbers_ = 0;
    std::string bare_;

    void advance() {
        cur_ = lex_.next();
        if (cur_.t == Tok::Bad) fail(cur_.text);
    }
    [[noreturn]] static void fail(const std::string& w) { throw SyntaxError{w}; }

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
                    }
                    if (cur_.t != Tok::RParen) fail("missing ')'");
                    validate_name(*n);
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
    static void validate_name(const Node& field) {
        std::string name;
        for (char ch : field.text) name += lower(ch);
        // LIBEVAL passes the text of each argument node to the function during
        // compilation. The function pops the last argument. A property or an
        // operator has no text. getField checks only that an argument exists.
        const bool group_name = name == "memberofgroup" || name == "memberof";
        const bool sheet_name = name == "memberofsheet" || name == "memberofsheetorchildren";
        const bool component_name = name == "hascomponentclass";
        if (group_name || sheet_name || component_name || name == "getfield") {
            for (const auto& k : field.kids)
                if (k->kind == Node::Ident && !iequals(k->text, "null") && k->text != "A" && k->text != "B" &&
                    k->text != "AB" && k->text != "L")
                    throw SyntaxError{"unrecognized item '" + k->text + "'"};
            const Node* arg = field.kids.empty() ? nullptr : field.kids.back().get();
            if (!arg || (name != "getfield" && arg->text.empty())) {
                const char* what = group_name ? "group" : sheet_name ? "sheet" : component_name ? "component class" : "field";
                throw SyntaxError{std::string("missing ") + what + " name argument to " + field.text + "()"};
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
const char* const kNonCopper[] = {"F.Adhes", "B.Adhes", "F.Paste", "B.Paste", "F.SilkS", "B.SilkS", "F.Mask", "B.Mask",
                                  "Dwgs.User", "Cmts.User", "Eco1.User", "Eco2.User", "Edge.Cuts", "Margin", "F.CrtYd",
                                  "B.CrtYd", "F.Fab", "B.Fab"};

// --- code generation ---

struct PropInfo {
    const char* name;  // KiCad's property name, '_' for ' '
    Prop prop;
    bool assignment_only = false;  // known only in a component class assignment
};
const PropInfo kProps[] = {
    {"NetName", Prop::NetName}, {"NetClass", Prop::NetClass}, {"Type", Prop::Type}, {"Layer", Prop::Layer},
    {"Via_Type", Prop::ViaType}, {"Width", Prop::Width}, {"Diameter", Prop::Diameter}, {"Hole", Prop::Hole},
    {"Pad_Type", Prop::PadType}, {"Pad_Shape", Prop::PadShape}, {"Pad_Number", Prop::PadNumber}, {"Reference", Prop::Reference},
    {"Net", Prop::Net}, {"Fabrication_Property", Prop::FabProperty}, {"ComponentClass", Prop::ComponentClass},
    {"Library_Link", Prop::LibraryLink, true}, {"Orientation", Prop::Orientation, true},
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
const char* const kKnownFns[] = {"fromto", "memberof",
                                  "innetchain", "hasnetchain", "innetchainclass",
                                  "customproperty", "hascustomproperty", "isstackedvia"};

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
    CodeGen(Condition& c, ConditionFor use) : c_(c), assignment_(use == ConditionFor::Assignment) {}

    std::shared_ptr<Expr> gen(const Node& n) {
        auto e = std::make_shared<Expr>();
        switch (n.kind) {
            case Node::Num: {
                double v = 0;
                parse_number(n.text, v);
                e->op = Op::Number;
                e->number = n.has_unit && n.scale > 0 ? std::round(v * n.scale) : v;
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
                return unsupported("'" + n.text + "' on its own");
            case Node::Call: return unsupported(n.text + "() without an item");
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
            if (item == 3) {
                if (!iequals(field.text, "Layer")) throw SyntaxError{"L has only a Layer"};
                if (assignment_) return unsupported("L.Layer in a component class assignment");
                e->op = Op::LayerL;
                c_.uses_layer = true;
                c_.uses_test_layer = true;
                return e;
            }
            if (item == 2) throw SyntaxError{"AB has no properties"};
            for (const auto& p : kProps) {
                if ((assignment_ || !p.assignment_only) && same_property(field.text, p.name)) {
                    if (p.prop == Prop::ComponentClass) {
                        // KiCad would ask for the classes while it computes them.
                        if (assignment_) return unsupported("ComponentClass in a component class assignment");
                        c_.uses_component_class = true;
                        c_.uses_footprint = true;
                    }
                    e->op = Op::Prop;
                    e->prop = p.prop;
                    e->item = item;
                    if (p.prop == Prop::Reference || p.prop == Prop::PadNumber) c_.uses_footprint = true;
                    if (p.prop == Prop::Width || p.prop == Prop::Diameter || p.prop == Prop::Hole) c_.uses_sizes = true;
                    if (p.prop == Prop::Layer) c_.uses_layer = true;
                    if (p.prop != Prop::NetName && p.prop != Prop::NetClass && p.prop != Prop::Net) c_.per_item = true;
                    return e;
                }
            }
            return unsupported("property " + var + "." + field.text);
        }
        if (field.kind != Node::Call) throw SyntaxError{"expected a property or function after '.'"};
        // KiCad also compiles arguments the outer function does not consume.
        // Use the normal expression checks, including receiver and function
        // lookup, without adding the nested expression to the rule's inputs.
        for (const auto& arg : field.kids) {
            if (arg->kind == Node::Str || arg->kind == Node::Num) continue;
            Condition nested;
            CodeGen(nested, assignment_ ? ConditionFor::Assignment : ConditionFor::Rule).gen(*arg);
        }
        if (item == 3) return unsupported("L." + field.text + "()");
        std::string name;
        for (char ch : field.text) name += lower(ch);
        for (const auto& f : kFns) {
            if (name != f.name) continue;
            const bool group = f.fn == Fn::MemberOfGroup, sheet = f.fn == Fn::MemberOfSheet || f.fn == Fn::MemberOfSheetOrChildren;
            if (static_cast<int>(field.kids.size()) != f.args) return unsupported(field.text + "() with " + std::to_string(field.kids.size()) + " arguments");
            e->op = Op::Call;
            e->fn = f.fn;
            e->area = f.area;
            e->item = item;
            for (const auto& k : field.kids) {
                if (k->kind != Node::Str) return unsupported(field.text + "() with an argument that isn't a string");
                e->str = k->text;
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
            if (f.fn == Fn::ExistsOnLayer)
                for (const char* nc : kNonCopper)
                    if (kicad_matches(e->str, nc)) return unsupported("existsOnLayer('" + e->str + "') (a non-copper layer)");
            if (f.fn == Fn::GetField || f.fn == Fn::MemberOfFootprint || sheet) c_.uses_footprint = true;
            if (group) c_.uses_group = true;
            if (f.fn == Fn::Area) {
                // 'A' and 'B' name the other item of the pair, not an area or footprint.
                if (e->str == "A" || e->str == "B") return unsupported(field.text + "('" + e->str + "')");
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

enum class VK : std::uint8_t { Undefined, Null, Num, Str, NetClass, ComponentClass, Net, Layer };

struct Value {
    VK k = VK::Undefined;
    double num = 0;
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
};

const char* type_name(RuleItemType t) {
    switch (t) {
        case RuleItemType::Track:
        case RuleItemType::Arc: return "Track";
        case RuleItemType::Via: return "Via";
        case RuleItemType::Pad: return "Pad";
        case RuleItemType::Zone: return "Zone";
        case RuleItemType::Footprint: return "Footprint";
        case RuleItemType::Graphic: return "Graphic";
        case RuleItemType::Other: break;
    }
    return "";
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
        case VK::Str: return v.str;
        case VK::NetClass:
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

bool is_stringish(VK k) { return k == VK::Str || is_class(k) || k == VK::Net || k == VK::Layer; }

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

Value number(double v) {
    Value r;
    r.k = VK::Num;
    r.num = v;
    return r;
}

Value string_value(std::string_view s) {
    Value r;
    r.k = VK::Str;
    r.str = s;
    return r;
}

Value property(const Ctx& c, const Operand& e) {
    const RuleItem* it = c.items[e.item];
    Value v;
    if (!it) return v;
    switch (e.prop) {
        case Prop::NetName:
            if (!it->connected) return v;
            v.k = VK::Net;
            v.item = it;
            return v;
        case Prop::NetClass:
            if (!it->connected) return v;
            v.k = VK::NetClass;
            v.item = it;
            return v;
        case Prop::Type: return string_value(type_name(it->type));
        case Prop::Layer:
            if (it->layer < 0) return v;  // vias and pads hide Layer
            v.k = VK::Layer;
            v.layer = it->layer;
            return v;
        case Prop::ViaType: return it->type == RuleItemType::Via ? string_value(via_type_name(it->via_type)) : v;
        case Prop::Width: return it->width >= 0 ? number(it->width) : v;
        case Prop::Diameter: return it->diameter >= 0 ? number(it->diameter) : v;
        case Prop::Hole: return it->hole >= 0 ? number(it->hole) : v;
        case Prop::PadType: return it->type == RuleItemType::Pad ? string_value(pad_type_name(it->pad_type)) : v;
        case Prop::PadShape: return it->type == RuleItemType::Pad ? string_value(pad_shape_name(it->pad_shape)) : v;
        case Prop::PadNumber: return it->type == RuleItemType::Pad ? string_value(it->pad_number) : v;
        case Prop::Reference:
            return it->footprint >= 0 ? string_value(c.w.footprint_reference(it->footprint)) : v;
        case Prop::ComponentClass:
            if (it->footprint < 0) return v;
            v.k = VK::ComponentClass;
            v.item = it;
            return v;
        case Prop::LibraryLink: return it->footprint >= 0 ? string_value(c.w.footprint_lib_id(it->footprint)) : v;
        case Prop::Orientation: return it->footprint >= 0 ? number(c.w.footprint_angle(it->footprint)) : v;
        case Prop::Net:  // the net's number: compare it with another item's (equal nets, equal numbers)
            return it->connected ? number(it->net) : v;
        case Prop::FabProperty: {
            static const char* const kNames[] = {"None", "BGA pad", "Fiducial, global to board", "Fiducial, local to footprint",
                                                 "Test point pad", "Heatsink pad", "Castellated pad", "Mechanical pad", "Press-fit pad"};
            if (it->type != RuleItemType::Pad || it->fab_property < 0 || it->fab_property > 8) return v;
            return string_value(kNames[it->fab_property]);
        }
    }
    return v;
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
    switch (e.fn) {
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
            const auto& cls = c.w.net_classes(it->net);
            if (cls.empty()) return number(e.str == "Default");
            if (effective_class(c.w, it->net) == e.str) return number(1);
            return number(std::find(cls.begin(), cls.end(), e.str) != cls.end());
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
            for (int l = 0; l < c.w.copper_layers() && l < 64; ++l)
                if ((it->layers >> l & 1u) && layer_matches(c, l, e.str)) return number(1);
            return number(0);
        }
        // A footprint is not a member of itself (KiCad asks for the item's parent footprint only), but
        // it has its own component classes.
        case Fn::MemberOfFootprint:
            return number(it && it->type != RuleItemType::Footprint && footprint_selected(c.w, it->footprint, e.str));
        case Fn::MemberOfGroup: return number(it && in_group(c, it->group, e.str));
        case Fn::MemberOfSheet: return number(it && in_sheet(c, it->footprint, e.str, false));
        case Fn::MemberOfSheetOrChildren: return number(it && in_sheet(c, it->footprint, e.str, true));
        // Only a footprint has fields. For all else, an item in a footprint too, KiCad gives an
        // empty string (not an undefined value, so != is true).
        case Fn::GetField:
            return string_value(it && it->type == RuleItemType::Footprint ? c.w.footprint_field(it->footprint, e.str) : std::string_view());
        case Fn::HasComponentClass: return number(it && it->footprint >= 0 && has_class(c.w, it->footprint, e.str));
        case Fn::Area: {
            if (!it) return number(0);
            std::optional<bool> r = c.w.area(e.area, e.str, *it, c.layer);
            return number(r.value_or(false));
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

private:
    std::vector<std::string> none_;
};
enum class Tri : std::uint8_t { No, Yes, Maybe };

#ifdef HD_RULE_REFERENCE
// The item 4 evaluator. Keep this separate from the instruction interpreter
// so generated tests also check folding, jumps and partial evaluation.
Value eval(const Ctx& c, const Expr& e) {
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
            Value v;
            if (c.layer < 0) return v;
            v.k = VK::Layer;
            v.layer = c.layer;
            return v;
        }
        case Op::Call: return call(c, e);
        case Op::Unsupported: return Value{};
        case Op::Not: return number(as_double(eval(c, *e.kids[0])) == 0.0);
        // Conditions have no side effects: stop as soon as the answer is known.
        case Op::And: return number(as_double(eval(c, *e.kids[0])) != 0.0 && as_double(eval(c, *e.kids[1])) != 0.0);
        case Op::Or: return number(as_double(eval(c, *e.kids[0])) != 0.0 || as_double(eval(c, *e.kids[1])) != 0.0);
        default: break;
    }
    Value a = eval(c, *e.kids[0]);
    Value b = eval(c, *e.kids[1]);
    switch (e.op) {
        case Op::Add: return number(as_double(a) + as_double(b));
        case Op::Sub: return number(as_double(a) - as_double(b));
        case Op::Mul: return number(as_double(a) * as_double(b));
        case Op::Div: return number(as_double(a) / as_double(b));
        case Op::Less: return number(as_double(a) < as_double(b));
        case Op::Greater: return number(as_double(a) > as_double(b));
        case Op::LessEq: return number(as_double(a) <= as_double(b));
        case Op::GreaterEq: return number(as_double(a) >= as_double(b));
        case Op::Eq: return number(b.k == VK::Undefined ? false : equal(c, a, b));
        case Op::NotEq: return number(b.k == VK::Undefined ? false : not_equal(c, a, b));
        default: return Value{};
    }
}

// Whether the value of e depends on the item on `side` (0: A, 1: B). AB is A, except that
// isCoupledDiffPair() looks at both.
bool looks_at(const Expr& e, int side) {
    if (e.op == Op::Prop) return e.item == side;
    if (e.op == Op::Call) return e.fn == Fn::IsCoupledDiffPair || (e.item == 2 ? 0 : e.item) == side;
    for (const auto& k : e.kids)
        if (looks_at(*k, side)) return true;
    return false;
}

// eval() as a truth value when the item on side `unknown` isn't known (Kleene's logic).
Tri truth(const Ctx& c, const Expr& e, int unknown) {
    if (!looks_at(e, unknown)) return as_double(eval(c, e)) != 0.0 ? Tri::Yes : Tri::No;
    switch (e.op) {
        case Op::Not: {
            const Tri t = truth(c, *e.kids[0], unknown);
            return t == Tri::Maybe ? t : t == Tri::Yes ? Tri::No : Tri::Yes;
        }
        case Op::And: {
            const Tri a = truth(c, *e.kids[0], unknown), b = truth(c, *e.kids[1], unknown);
            if (a == Tri::No || b == Tri::No) return Tri::No;
            return a == Tri::Yes && b == Tri::Yes ? Tri::Yes : Tri::Maybe;
        }
        case Op::Or: {
            const Tri a = truth(c, *e.kids[0], unknown), b = truth(c, *e.kids[1], unknown);
            if (a == Tri::Yes || b == Tri::Yes) return Tri::Yes;
            return a == Tri::No && b == Tri::No ? Tri::No : Tri::Maybe;
        }
        case Op::Call:
            // A net that no diff pair name matches is coupled with nothing.
            if (e.fn == Fn::IsCoupledDiffPair && unknown == 1) {
                const RuleItem* a = c.items[0];
                std::string comp, base;
                if (!a->connected || a->net == 0 || match_dp_suffix(c.w.net_name(a->net), comp, base) == 0) return Tri::No;
            }
            return Tri::Maybe;
        default: return Tri::Maybe;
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
            Value v;
            if (c.layer < 0) return v;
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
    switch (op) {
        case Op::And: return number(as_double(a) != 0 && as_double(b) != 0);
        case Op::Or: return number(as_double(a) != 0 || as_double(b) != 0);
        case Op::Add: return number(as_double(a) + as_double(b));
        case Op::Sub: return number(as_double(a) - as_double(b));
        case Op::Mul: return number(as_double(a) * as_double(b));
        case Op::Div: return number(as_double(a) / as_double(b));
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
        if (e.op == Op::Call && e.fn == Fn::Area) ins.inputs |= kLayer;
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
                const bool yes = as_double(stack[n - 1]) != 0;
                if (yes == (ins.op == Op::JumpTrue)) {
                    stack[n - 1] = number(yes);
                    pc = ins.target;
                }
                break;
            }
            case Op::Not: stack[n - 1] = number(as_double(stack[n - 1]) == 0); break;
            case Op::Number: case Op::String: case Op::Null: case Op::Prop:
            case Op::LayerL: case Op::Call: case Op::Unsupported:
                stack[n++] = leaf(c, ins);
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
Tri partial(const Ctx& c, const Program& p, std::size_t last, unsigned unknown) {
    const Instruction& ins = p.code[last];
    if (!(ins.inputs & unknown)) return as_double(execute(c, p, last)) != 0 ? Tri::Yes : Tri::No;
    if (ins.op == Op::Not) {
        const Tri t = partial(c, p, last - 1, unknown);
        return t == Tri::Maybe ? t : t == Tri::Yes ? Tri::No : Tri::Yes;
    }
    if (ins.op == Op::And || ins.op == Op::Or) {
        const Tri decisive = ins.op == Op::And ? Tri::No : Tri::Yes;
        // The branch instruction is between the two operands.
        const Tri a = partial(c, p, p.code[last - 1].begin - 2, unknown);
        if (a == decisive) return decisive;
        const Tri b = partial(c, p, last - 1, unknown);
        return b == decisive || a == b ? b : Tri::Maybe;
    }
    if (ins.op == Op::Call && ins.fn == Fn::IsCoupledDiffPair && unknown == kB) {
        const RuleItem& a = *c.items[0];
        std::string comp, base;
        if (!a.connected || !a.net || !match_dp_suffix(c.w.net_name(a.net), comp, base)) return Tri::No;
    }
    return Tri::Maybe;
}

}  // namespace

#ifdef HD_RULE_REFERENCE
bool reference_condition(std::string_view text, const RuleWorld& w, const RuleItem& a, const RuleItem* b,
                         int layer, Constraint constraint, int known_side) {
    Condition cond;
    const auto tree = CodeGen(cond, ConditionFor::Rule).gen(*Parser(text).parse(false));
    Ctx c{w, {&a, b}, layer, constraint};
    if (known_side >= 0) {
        c.items[known_side] = &a;
        c.items[1 - known_side] = nullptr;
        return truth(c, *tree, 1 - known_side) != Tri::No;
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
static Condition compile_expression(std::string_view text, bool rule_condition, ConditionFor use) {
    Condition c;
    c.text = std::string(text);
    try {
        Parser p(text);
        NodeP tree = p.parse(rule_condition);
        auto program = std::make_shared<Program>();
        EmptyWorld empty;
        emit(*program, *CodeGen(c, use).gen(*tree), 1, {empty, {nullptr, nullptr}, -1, Constraint::Other});
        c.root = std::move(program);
    } catch (const SyntaxError& e) {
        c.error = e.what;
    }
    return c;
}

Condition compile_condition(std::string_view text, ConditionFor use) {
    return compile_expression(text, use == ConditionFor::Assignment, use);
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
        for (int l = -1; l < 63; ++l)
            if (w.area(ins.area, ins.str, it, l).value_or(false))
                slot.masks[id] |= std::uint64_t{1} << (l < 0 ? 63 : l);
    }
}

void bind_values(Slot& slot, const RuleWorld& w, const Program& p, std::size_t i,
                 const std::vector<RuleItem>& items, std::size_t count) {
    const auto& ins = p.code[i];
    slot.end = i + 1;
    slot.side = (ins.inputs & kB) != 0;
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
        auto value = [&] { return execute({w, {&it, &it}, layer, Constraint::Other}, p, i).num; };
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
            const bool area = ins.op == Op::Call && ins.fn == Fn::Area;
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
        Ctx c{w, {&a, b}, layer, constraint, bindings, rule};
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
    Ctx c{w, {side == 0 ? &x : nullptr, side == 0 ? nullptr : &x}, layer, constraint, bindings,
          bindings ? &bindings->rules[index] : nullptr};
    return partial(c, *cond.root, cond.root->code.size() - 1, side == 0 ? kB : kA) != Tri::No;
}

bool may_hold(const Condition& cond, const RuleWorld& w, const RuleItem& x, int side, int layer, Constraint constraint) {
    return possible(nullptr, 0, cond, w, x, side, layer, constraint);
}

std::optional<double> evaluate_number(std::string_view text) {
    Condition c = compile_condition(text);
    if (!c.root || !c.unsupported.empty()) return std::nullopt;
    EmptyWorld w;
    RuleItem none;
    Ctx ctx{w, {&none, nullptr}, -1, Constraint::Other};
    Value v = execute(ctx, *c.root, c.root->code.size() - 1);
    if (v.k != VK::Num || !std::isfinite(v.num)) return std::nullopt;
    return v.num;
}

// ---------------------------------------------------------------------------------------------
// Rule files

bool DruRule::checked() const {
    return std::any_of(constraints.begin(), constraints.end(), [](const RuleConstraint& c) { return constraint_checked(c.type); });
}

namespace {

// '#' starts a comment when it is the first non-blank character on its line (KiCad's DSN
// lexer). Comments become spaces, so line numbers stay right.
std::string strip_comments(std::string_view t) {
    std::string out(t);
    bool line_start = true, in_str = false;
    for (std::size_t i = 0; i < out.size(); ++i) {
        char ch = out[i];
        if (in_str) {
            if (ch == '\\' && i + 1 < out.size()) ++i;
            else if (ch == '"') in_str = false;
            if (ch == '\n') line_start = true;
            continue;
        }
        if (ch == '\n') {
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
    return out;
}

Constraint constraint_of(const std::string& name) {
    static const std::map<std::string, Constraint> kTypes = {
        {"clearance", Constraint::Clearance},
        {"hole_clearance", Constraint::HoleClearance},
        {"edge_clearance", Constraint::EdgeClearance},
        {"hole_to_hole", Constraint::HoleToHole},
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
    };
    auto it = kTypes.find(name);
    return it == kTypes.end() ? Constraint::Other : it->second;
}

// Every constraint type KiCad 10 knows (others are errors).
bool known_constraint(const std::string& n) {
    static const char* const kAll[] = {
        "assertion", "clearance", "creepage", "hole_clearance", "edge_clearance", "hole_size", "hole", "hole_to_hole",
        "courtyard_clearance", "silk_clearance", "line_width", "text_height", "text_thickness", "track_width", "track_angle",
        "track_segment_length", "connection_width", "annular_width", "via_diameter", "via_dangling", "zone_connection",
        "thermal_relief_gap", "thermal_spoke_width", "microvia_stack_depth", "hole_aspect_ratio", "min_resolved_spokes",
        "solder_mask_expansion", "solder_mask_sliver", "solder_paste_abs_margin", "solder_paste_rel_margin", "disallow",
        "length", "net_chain_length", "stub_length", "return_path", "skew", "via_count", "diff_pair_gap",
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

class RuleReader {
public:
    RuleReader(RuleFile& f, const std::vector<std::vector<std::string>>& layers, const ClassAssignments* assignments)
        : f_(f), layers_(layers), assignments_(assignments) {}

    void read(const SNode& root) {
        bool have_version = false;
        for (std::size_t i = 1; i < root.items.size(); ++i) {
            const SNode& n = root.items[i];
            if (!n.is_list) {
                error(n.line, "unexpected '" + n.atom + "'");
                continue;
            }
            const std::string& h = n.head();
            if (h == "version") {
                have_version = true;
                double v = 0;
                if (n.size() < 2 || n.items[1].is_list || !parse_number(n.items[1].atom, v)) error(n.line, "missing version number");
                else f_.version = static_cast<int>(v);
            } else if (h == "rule") {
                if (!have_version) {
                    error(n.line, "missing version statement");
                    have_version = true;
                }
                read_rule(n);
            } else {
                error(n.line, "unrecognized item '" + h + "' (expected rule or version)");
            }
        }
    }

private:
    RuleFile& f_;
    const std::vector<std::vector<std::string>>& layers_;
    const ClassAssignments* assignments_;

    void error(int line, const std::string& what) { f_.errors.push_back("line " + std::to_string(line) + ": " + what); }

    static std::string joined(const SNode& n, std::size_t from) {
        std::string s;
        for (std::size_t i = from; i < n.items.size(); ++i) {
            if (n.items[i].is_list) return {};
            s += (s.empty() ? "" : " ") + n.items[i].atom;
        }
        return s;
    }

    void read_rule(const SNode& n) {
        DruRule r;
        r.line = n.line;
        if (n.size() < 2 || n.items[1].is_list) {
            error(n.line, "missing rule name");
            return;
        }
        r.name = n.items[1].atom;
        for (std::size_t i = 2; i < n.items.size(); ++i) {
            const SNode& c = n.items[i];
            if (!c.is_list) {
                error(c.line, "rule '" + r.name + "': unexpected '" + c.atom + "'");
                continue;
            }
            const std::string& h = c.head();
            if (h == "constraint") {
                read_constraint(r, c);
            } else if (h == "condition") {
                if (c.size() != 2 || c.items[1].is_list) {
                    error(c.line, "rule '" + r.name + "': missing condition expression");
                    continue;
                }
                Condition cond = compile_expression(c.items[1].atom, true, ConditionFor::Rule);
                if (!cond.error.empty()) error(c.line, "rule '" + r.name + "': could not parse expression '" + cond.text + "': " + cond.error);
                r.condition = std::move(cond);
            } else if (h == "layer") {
                if (!r.layers.any) error(c.line, "rule '" + r.name + "': 'layer' keyword already present");
                read_layer(r, c);
            } else if (h == "severity") {
                std::string s = c.size() > 1 && !c.items[1].is_list ? c.items[1].atom : "";
                if (s != "ignore" && s != "warning" && s != "error" && s != "exclusion")
                    error(c.line, "rule '" + r.name + "': expected ignore, warning, error or exclusion");
                else r.severity = s;
            } else {
                error(c.line, "rule '" + r.name + "': unrecognized item '" + h + "'");
            }
        }
        // Texts and graphics aren't read, so a rule disallowing them can't be enforced.
        for (const auto& k : r.constraints)
            if (k.type == Constraint::Disallow && (k.disallow & (disallow::kTexts | disallow::kGraphics))) {
                r.not_applied.push_back("disallow text or graphic: HyperDRC doesn't check texts and graphics");
                break;
            }
        if (r.condition && has_text_variable(r.condition->text))
            r.not_applied.push_back("condition uses text variables, which HyperDRC doesn't expand");
        if (r.condition) {
            for (const auto& u : r.condition->unsupported) r.not_applied.push_back("condition uses " + u + ", which HyperDRC doesn't evaluate yet");
            if (r.condition->uses_component_class && assignments_ && !assignments_->unknown.empty())
                r.not_applied.push_back("condition uses component classes, and " + assignments_->unknown);
        }
        f_.rules.push_back(std::move(r));
    }

    void read_layer(DruRule& r, const SNode& c) {
        r.layers = RuleLayers{};
        r.layers.any = false;
        if (c.size() < 2 || c.items[1].is_list) {
            error(c.line, "rule '" + r.name + "': missing layer name or type");
            return;
        }
        const std::string& name = c.items[1].atom;
        r.layers.source = name;
        const int n = static_cast<int>(layers_.size());
        if (!c.items[1].quoted && name == "outer") {
            if (n > 0) r.layers.copper |= 1u;
            if (n > 1) r.layers.copper |= std::uint64_t{1} << (n - 1);
            return;
        }
        if (!c.items[1].quoted && name == "inner") {
            for (int l = 1; l + 1 < n && l < 64; ++l) r.layers.copper |= std::uint64_t{1} << l;
            return;
        }
        bool any = false;
        for (int l = 0; l < n && l < 64; ++l)
            for (const auto& ln : layers_[static_cast<std::size_t>(l)])
                if (kicad_matches(name, ln)) {
                    r.layers.copper |= std::uint64_t{1} << l;
                    any = true;
                }
        for (const char* nc : kNonCopper)
            if (kicad_matches(name, nc)) any = r.layers.non_copper = true;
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
        if (!known_constraint(k.name)) {
            error(c.line, "rule '" + r.name + "': unrecognized constraint '" + k.name + "'");
            return;
        }
        k.type = constraint_of(k.name);
        for (const auto& e : r.constraints)
            if (e.name == k.name) error(c.line, "rule '" + r.name + "': rule already has a '" + k.name + "' constraint");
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
        if (k.type == Constraint::Other) {  // not checked: its arguments don't matter here
            r.constraints.push_back(std::move(k));
            return;
        }
        for (std::size_t i = 2; i < c.items.size(); ++i) {
            const SNode& v = c.items[i];
            const std::string& h = v.head();
            if (!v.is_list || (h != "min" && h != "max" && h != "opt")) {
                error(v.line, "rule '" + r.name + "': expected min, max or opt");
                continue;
            }
            std::string text = joined(v, 1);
            std::optional<double> val = text.empty() ? std::nullopt : evaluate_number(text);
            if (!val) {
                error(v.line, "rule '" + r.name + "': bad " + h + " value '" + text + "'");
                continue;
            }
            // Distances need units (mm, mil, in); KiCad rejects a bare number. An angle is a number
            // of degrees with no unit; KiCad rejects any, "deg" too, and rounds it to whole degrees.
            const bool units = std::any_of(text.begin(), text.end(), [](char ch) { return std::isalpha(static_cast<unsigned char>(ch)); });
            if (k.type == Constraint::TrackAngle) {
                if (units) {
                    error(v.line, "rule '" + r.name + "': an angle takes no units: '" + text + "'");
                    continue;
                }
            } else if (!units) {
                error(v.line, "rule '" + r.name + "': missing units for '" + text + "'");
                continue;
            }
            (h == "min" ? k.min : h == "max" ? k.max : k.opt) = std::round(*val);
        }
        r.constraints.push_back(std::move(k));
    }
};

}  // namespace

RuleFile parse_rule_file(std::string_view text, const std::vector<std::vector<std::string>>& copper_layer_names,
                         const ClassAssignments* assignments) {
    RuleFile f;
    std::string body = "(kicad_dru " + strip_comments(text) + "\n)";
    SNode root;
    try {
        root = parse_sexpr(body);
    } catch (const ParseError& e) {
        f.errors.push_back(e.what());
        return f;
    }
    RuleReader(f, copper_layer_names, assignments).read(root);
    return f;
}

}  // namespace hd
