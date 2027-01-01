// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/rules.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <locale>
#include <set>
#include <tuple>
#include <utility>

#include "hd/dru.hpp"
#include "netclass_bus.hpp"

namespace hd {

namespace {
constexpr std::size_t kMaxRegexLength = 256;
}  // namespace

double to_nm(double mm) { return std::round(mm * 1e6); }

bool wildcard_match(std::string_view p, std::string_view t) {
    // Iterative matcher with single-star backtracking: linear in practice, no recursion.
    // A wildcard consumes complete characters. Both readers validate UTF-8.
    auto next = [&](std::size_t i) {
        ++i;
        while (i < t.size() && (static_cast<unsigned char>(t[i]) & 0xc0u) == 0x80u) ++i;
        return i;
    };
    std::size_t pi = 0, ti = 0, star = std::string_view::npos, mark = 0;
    while (ti < t.size()) {
        if (pi < p.size() && p[pi] == '?') {
            ++pi;
            ti = next(ti);
        } else if (pi < p.size() && p[pi] != '*' && p[pi] == t[ti]) {
            ++pi;
            ++ti;
        } else if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            // A literal after a star must occur in the remaining text.
            // An ASCII byte cannot occur inside a UTF-8 character.
            if (pi < p.size() && p[pi] != '*' && p[pi] != '?' && static_cast<unsigned char>(p[pi]) < 0x80) {
                ti = t.find(p[pi], ti);
                if (ti == t.npos) return false;
            }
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

void Rules::set_class_clearance(const std::string& name, double c) {
    auto it = classes.find(name);
    if (it == classes.end()) {
        constexpr int kMax = std::numeric_limits<int>::max();
        int next = 0;
        for (const auto& [n, cls] : classes)
            next = std::max(next, cls.priority < kMax ? cls.priority + 1 : kMax);
        NetClass nc;
        nc.priority = next;
        it = classes.emplace(name, nc).first;
    }
    it->second.clearance = c;
    it->second.parameters |= 1u;  // kNetClassParameters[0]
}

namespace {
bool ascii(std::string_view text) {
    return std::all_of(text.begin(), text.end(), [](unsigned char ch) { return ch < 0x80; });
}

bool literal(std::string_view pattern) {
    return pattern.find_first_of(".*+?^{}$()|[]/\\") == pattern.npos;
}

bool too_long(std::string_view text) {
    if (text.size() <= kMaxRegexLength) return false;
    if (text.size() > 4 * kMaxRegexLength) return true;
    std::size_t count = 0;
    for (const char ch : text)
        if ((static_cast<unsigned char>(ch) & 0xc0u) != 0x80u && ++count > kMaxRegexLength) return true;
    return false;
}

bool wide_pattern(std::string_view pattern) {
    if (!ascii(pattern)) return true;
    for (std::size_t i = 0; i + 1 < pattern.size(); ++i) {
        if (pattern[i] != '\\') continue;
        const char kind = pattern[++i];
        if (kind == 'x' || kind == 'u' || (kind >= '0' && kind <= '7')) return true;
    }
    return false;
}

bool is_hex(char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

// Whether pattern[close] ('}') closes an unescaped {m}, {m,} or {m,n} quantifier.
bool brace_quantifier_end(std::string_view pattern, std::size_t close) {
    if (close < 2) return false;
    std::size_t i = close;
    bool comma = false;
    bool after_comma = false;
    bool before_comma = false;
    while (i > 0) {
        const char c = pattern[--i];
        if (c >= '0' && c <= '9') {
            if (comma) before_comma = true;
            else after_comma = true;
            continue;
        }
        if (c == ',' && !comma) {
            comma = true;
            continue;
        }
        if (c == '{') {
            std::size_t bs = 0;
            for (std::size_t j = i; j > 0 && pattern[j - 1] == '\\'; --j) ++bs;
            if (bs % 2 != 0) return false;
            return comma ? before_comma : after_comma;
        }
        return false;
    }
    return false;
}

// EDA_PATTERN_MATCH_REGEX_ANCHORED adds the anchors without grouping.
// StartsWith then requires offset zero. Thus A|B can match AXX.
// Escape literal '}' outside [...] so libc++ and MSVC match libstdc++ and PCRE2.
std::string anchored(const std::string& pattern) {
    std::string re;
    re.reserve(pattern.size() + 4);
    if (!pattern.starts_with('^')) re += '^';
    bool in_class = false;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        const char ch = pattern[i];
        if (ch == '\\' && i + 1 < pattern.size()) {
            re += ch;
            re += pattern[++i];
            continue;
        }
        if (in_class) {
            if (ch == ']') in_class = false;
            re += ch;
            continue;
        }
        if (ch == '[') in_class = true;
        else if (ch == '}' && !brace_quantifier_end(pattern, i)) re += '\\';
        re += ch;
    }
    if (!pattern.ends_with('$')) re += '$';
    return re;
}

// KiCad compiles netclass patterns with wxRE_ADVANCED (PCRE2 in wxWidgets 3.2,
// Spencer ARE in older builds), whereas HyperDRC evaluates with ECMAScript.
// Flag constructs where wxRE_ADVANCED syntax or semantics differ so a valid
// board never silently misses a netclass match.
bool unsupported_regex_syntax(std::string_view pattern) {
    if (pattern.starts_with("***:") || pattern.starts_with("***=")) return true;
    bool in_class = false;
    bool class_start = false;
    bool class_caret = false;
    unsigned captures = 0;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        const char ch = pattern[i];
        if (ch == '\\') {
            class_start = false;
            class_caret = false;
            if (i + 1 >= pattern.size()) continue;
            const char next = pattern[++i];
            if (next == '8' || next == '9') {
                if (in_class || captures < static_cast<unsigned>(next - '0')) return true;
                continue;
            }
            if (next == 'x') {
                if (i + 2 >= pattern.size() || !is_hex(pattern[i + 1]) || !is_hex(pattern[i + 2])) return true;
                i += 2;
                continue;
            }
            if (next == 'u') {
                if (i + 4 >= pattern.size() || !is_hex(pattern[i + 1]) || !is_hex(pattern[i + 2]) ||
                    !is_hex(pattern[i + 3]) || !is_hex(pattern[i + 4]))
                    return true;
                i += 4;
                continue;
            }
            if ((next >= 'A' && next <= 'Z') || (next >= 'a' && next <= 'z')) {
                if (in_class && next == 'B') return true;
                switch (next) {
                    case 'b': case 'B': case 'd': case 'D': case 'f': case 'n':
                    case 'r': case 's': case 'S': case 't': case 'w': case 'W':
                        break;
                    default:
                        return true;
                }
            }
            continue;
        }
        if (in_class) {
            if (class_caret && ch == '^') {
                class_caret = false;
                continue;
            }
            if (class_start && ch == ']') {
                if (pattern.find(']', i + 1) != pattern.npos) return true;
                in_class = false;
                class_start = false;
                class_caret = false;
                continue;
            }
            class_start = false;
            class_caret = false;
            if (ch == ']') {
                in_class = false;
                continue;
            }
            if (ch == '[' && i + 1 < pattern.size()) {
                const char next = pattern[i + 1];
                if (next == ':' || next == '.' || next == '=') return true;
            }
            continue;
        }
        if (ch == '[') {
            in_class = true;
            class_start = true;
            class_caret = true;
            continue;
        }
        if (ch == '(') {
            if (i + 1 < pattern.size()) {
                const char next = pattern[i + 1];
                if (next == '*') return true;
                if (next == '?') {
                    if (i + 2 >= pattern.size()) return true;
                    const char kind = pattern[i + 2];
                    if (kind != ':' && kind != '=' && kind != '!') return true;
                    continue;
                }
            }
            ++captures;
            continue;
        }
        if (ch == '{' && i + 2 < pattern.size() && pattern[i + 1] == ',') {
            std::size_t j = i + 2;
            while (j < pattern.size() && pattern[j] >= '0' && pattern[j] <= '9') ++j;
            if (j > i + 2 && j < pattern.size() && pattern[j] == '}') return true;
        }
        if ((ch == '+' || ch == '*' || ch == '?') && i + 1 < pattern.size() && pattern[i + 1] == '+') return true;
        if (ch == '}' && i + 1 < pattern.size() && pattern[i + 1] == '+' && brace_quantifier_end(pattern, i)) return true;
    }
    return false;
}

NetClassPattern compile_pattern(const std::string& pattern, const std::string& netclass) {
    NetClassPattern p{pattern, netclass, nullptr, false, 0};
    if (unsupported_regex_syntax(pattern)) {
        p.unsupported_syntax = true;
        return p;
    }
    // Both matchers start at the first character. An alternative can
    // bypass the entire prefix. A quantifier can omit its last character.
    if (ascii(pattern) && pattern.find('|') == pattern.npos) {
        const auto i = pattern.find_first_of(".^$()[]{}*+?\\");
        p.prefix = i == pattern.npos ? pattern.size() : i;
        if (i != pattern.npos && i && (pattern[i] == '*' || pattern[i] == '?' || pattern[i] == '{')) --p.prefix;
    }
    // std::regex recurses per character; keep hostile project files from exhausting the stack.
    if (literal(pattern) || too_long(pattern) || wide_pattern(pattern)) return p;
    try {
        p.re = std::make_shared<const std::regex>(anchored(pattern), std::regex::ECMAScript);
    } catch (const std::regex_error&) {
        // Not a valid regex: the wildcard form still applies.
    }
    return p;
}

// In the KiCad 10.0.9 matcher a numeric escape is octal inside a
// character class or after a leading zero. Else a single digit and a
// reference to a preceding capture keep their backreference meaning.
bool octal_escape(std::string_view digits, bool in_class, unsigned captures) {
    if (digits.front() < '0' || digits.front() > '7') return false;
    if (in_class || digits.front() == '0') return true;
    unsigned ref = 0;
    const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), ref);
    return r.ec != std::errc{} || (ref >= 10 && ref > captures);
}

// Both readers validate UTF-8. Decode numeric escapes before assigning
// wide characters. Keep ASCII metacharacters escaped for the regex engine.
std::u32string characters(std::string_view text, bool pattern) {
    std::u32string out;
    bool in_class = false;
    unsigned captures = 0;
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i++]);
        if (pattern && lead == '\\' && i < text.size()) {
            const char kind = text[i];
            if (octal_escape(text.substr(i), in_class, captures)) {
                unsigned value = 0;
                const auto r = std::from_chars(text.data() + i, text.data() + std::min(i + 3, text.size()), value, 8);
                i = static_cast<std::size_t>(r.ptr - text.data());
                if (value < 0x80) {
                    constexpr char32_t hex[] = U"0123456789abcdef";
                    out += U"\\x";
                    out += hex[value / 16];
                    out += hex[value % 16];
                } else {
                    out += static_cast<char32_t>(value);
                }
                continue;
            }
            if (kind == 'x' || kind == 'u') {
                const auto end = i + (kind == 'x' ? 3u : 5u);
                if (end <= text.size()) {
                    unsigned value = 0;
                    const auto r = std::from_chars(text.data() + i + 1, text.data() + end, value, 16);
                    if (r.ec == std::errc{} && r.ptr == text.data() + end && value >= 0x80) {
                        out += static_cast<char32_t>(value);
                        i = end;
                        continue;
                    }
                }
            }
            if (static_cast<unsigned char>(kind) < 0x80) {
                out += U'\\';
                out += static_cast<char32_t>(kind);
                ++i;
                continue;
            }
        }
        if (pattern) {
            if (lead == '[') in_class = true;
            if (lead == ']') in_class = false;
            if (!in_class && lead == '(' && (i == text.size() || text[i] != '?')) ++captures;
        }
        char32_t cp = lead;
        if (lead >= 0x80) {
            cp &= lead < 0xe0 ? 0x1fu : lead < 0xf0 ? 0x0fu : 0x07u;
            while (i < text.size() && (static_cast<unsigned char>(text[i]) & 0xc0u) == 0x80u)
                cp = (cp << 6) | (static_cast<unsigned char>(text[i++]) & 0x3fu);
        }
        out += cp;
    }
    return out;
}

// A regex atom consumes one character. Even a four-byte character must
// occupy one element on Windows, where wchar_t has only 16 bits. Keep
// ASCII as is and map non-ASCII code points in order into the Unicode
// Private Use Area (U+E000..U+F8FF) so MSVC std::wregex does not treat
// encoded non-ASCII characters as letters in \w (Windows classifies
// U+0100..U+02FF as C1_ALPHA even under the classic locale).
bool unicode_match(const std::string& pattern, const std::string& net) {
    const auto expression = characters(anchored(pattern), true);
    const auto name = characters(net, false);
    std::u32string alphabet = expression + name;
    std::sort(alphabet.begin(), alphabet.end());
    alphabet.erase(std::unique(alphabet.begin(), alphabet.end()), alphabet.end());
    auto encode = [&](std::u32string_view text) {
        std::wstring out;
        for (const auto ch : text) {
            if (ch < 0x80) out += static_cast<wchar_t>(ch);
            else {
                const auto pos = std::lower_bound(alphabet.begin(), alphabet.end(), ch);
                out += static_cast<wchar_t>(0xE000 + (pos - alphabet.begin()));
            }
        }
        return out;
    };
    try {
        std::wregex re;
        re.imbue(std::locale::classic());
        re.assign(encode(expression), std::regex::ECMAScript);
        return std::regex_search(encode(name), re, std::regex_constants::match_continuous);
    } catch (const std::regex_error&) {
        return false;
    }
}

// Evaluate only forms that need no backtracking. An empty optional means
// that the report must stay incomplete. For a pattern of P bytes and a
// name of N bytes, the work is O(P + N) and storage is constant.
std::optional<bool> long_match(std::string_view pattern, std::string_view net) {
    if (pattern.find_first_of("\r\n\0", 0, 3) != pattern.npos || net.find_first_of("\r\n\0", 0, 3) != net.npos)
        return {};
    if (pattern.starts_with('^')) pattern.remove_prefix(1);
    if (pattern.ends_with('$')) pattern.remove_suffix(1);

    // KiCad adds the anchors outside the alternatives. Only the last
    // alternative must reach the end. Each must start at offset zero.
    if (pattern.find('|') != pattern.npos) {
        bool hit = false;
        for (;;) {
            const auto bar = pattern.find('|');
            const auto branch = pattern.substr(0, bar);
            if (branch.empty() || !literal(branch)) return {};
            if (bar == pattern.npos) return hit || net == branch;
            if (net.starts_with(branch)) hit = true;
            pattern.remove_prefix(bar + 1);
        }
    }
    if (literal(pattern)) return net == pattern;

    // A bus member can have a final digit after the repetition. Reserve
    // exactly one byte for it, even when the repeated text ends in a digit.
    std::string_view digits;
    if (pattern.ends_with(']')) {
        const auto open = pattern.rfind('[');
        if (open == pattern.npos) return {};
        digits = pattern.substr(open + 1, pattern.size() - open - 2);
        if (digits.empty() || digits.find_first_not_of("0123456789") != digits.npos) return {};
        pattern = pattern.substr(0, open);
    }
    if (!pattern.ends_with('+') || pattern.size() == 1) return {};
    pattern.remove_suffix(1);
    std::string_view atom;
    if (pattern.ends_with(')')) {
        const auto open = pattern.rfind('(');
        if (open == pattern.npos) return {};
        atom = pattern.substr(open + 1, pattern.size() - open - 2);
        pattern = pattern.substr(0, open);
    } else {
        // Both readers validate UTF-8. Find the last complete character.
        auto start = pattern.size() - 1;
        while (start && (static_cast<unsigned char>(pattern[start]) & 0xc0u) == 0x80u) --start;
        atom = pattern.substr(start);
        pattern = pattern.substr(0, start);
    }
    if (atom.empty() || !literal(atom) || !literal(pattern)) return {};
    if (!digits.empty()) {
        if (net.empty() || digits.find(net.back()) == digits.npos) return false;
        net.remove_suffix(1);
    }
    if (!net.starts_with(pattern)) return false;
    net.remove_prefix(pattern.size());
    if (net.empty() || net.size() % atom.size()) return false;
    while (!net.empty()) {
        if (!net.starts_with(atom)) return false;
        net.remove_prefix(atom.size());
    }
    return true;
}

bool matches(const NetClassPattern& p, const std::string& net) {
    if (p.prefix && !net.starts_with(std::string_view(p.pattern).substr(0, p.prefix))) return false;
    if (wildcard_match(p.pattern, net)) return true;
    if (p.unsupported_syntax) return false;
    if (too_long(net) || too_long(p.pattern)) return long_match(p.pattern, net).value_or(false);
    if (p.re && ascii(net)) return std::regex_search(net, *p.re, std::regex_constants::match_continuous);
    if (!p.re && (literal(p.pattern) || !wide_pattern(p.pattern))) return false;
    return unicode_match(p.pattern, net);
}

std::vector<std::string> direct_classes(const Rules& rules, const std::string& net) {
    std::vector<std::string> out;
    auto add = [&](const std::string& c) {
        if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
    };
    if (net.empty()) return out;
    if (auto it = rules.assignments.find(net); it != rules.assignments.end())
        for (const auto& name : it->second) add(name);
    for (const auto& p : rules.patterns)
        if (matches(p, net)) add(p.netclass);
    return out;
}

}  // namespace

void Rules::add_pattern(const std::string& pattern, const std::string& netclass) {
    std::vector<std::string> members;
    auto add = [&](const std::string& member) {
        NetClassPattern compiled = compile_pattern(member, netclass);
        if (compiled.unsupported_syntax) has_unsupported_regex = true;
        else if (too_long(member) && !literal(member)) has_long_regex = true;
        patterns.push_back(std::move(compiled));
    };
    const auto kind = netclass_bus::expand(pattern, members);
    if (kind == netclass_bus::Kind::Plain) {
        add(pattern);
    } else if (kind == netclass_bus::Kind::Unsupported || members.size() > netclass_bus::kMaxMembers - expanded_patterns) {
        bus_patterns_unchecked = true;
    } else {
        expanded_patterns += members.size();
        for (const auto& member : members) add(member);
    }
}

// A literal needs no regex. A successful wildcard already assigns the
// class, even if the guarded regex would be too large to evaluate.
bool Rules::regex_unchecked(const std::string& net) const {
    if (patterns.empty() || net.empty()) return false;
    const bool long_net = too_long(net);
    if (!long_net && !has_long_regex) return false;
    for (const auto& p : patterns)
        if (!p.unsupported_syntax && (long_net || too_long(p.pattern)) && !literal(p.pattern) &&
            !wildcard_match(p.pattern, net) && !long_match(p.pattern, net).has_value())
            return true;
    return false;
}

bool Rules::regex_syntax_unchecked(const std::string& net) const {
    if (!has_unsupported_regex || net.empty()) return false;
    for (const auto& p : patterns)
        if (p.unsupported_syntax && !wildcard_match(p.pattern, net)) return true;
    return false;
}

bool Rules::bus_unchecked(const std::string& net) const {
    return netclass_bus::check(*this, net).any();
}

std::vector<std::string> Rules::classes_of(const std::string& net) const {
    auto result = direct_classes(*this, net);
    // GetEffectiveNetClass tries members only if the bus itself has no
    // assignments. They must share a class, not just a drill diameter.
    if (!result.empty() || net.find_first_of("[{") == net.npos || (patterns.empty() && assignments.empty()))
        return result;
    std::vector<std::string> members;
    if (netclass_bus::expand(net, members) != netclass_bus::Kind::Bus) return {};
    for (const auto& member : members) {
        auto member_classes = direct_classes(*this, member);
        if (member_classes.empty()) return {};
        std::sort(member_classes.begin(), member_classes.end());
        if (result.empty()) result = std::move(member_classes);
        else if (member_classes != result) return {};
    }
    return result;
}

std::optional<double> Rules::via_drill_for(const std::string& net, bool micro) const {
    auto value = [micro](const ViaDrills& d) { return micro ? d.micro : d.via; };
    if (!net.empty() && (bus_unchecked(net) || regex_unchecked(net) || regex_syntax_unchecked(net))) return {};
    // makeEffectiveNetclass resolves each property separately, then adds missing defaults.
    const std::pair<const std::string, ViaDrills>* best = nullptr;
    for (const auto& name : classes_of(net)) {
        auto it = via_drills.find(name);
        if (it == via_drills.end() || !value(it->second)) continue;
        if (!best || it->second.priority < best->second.priority ||
            (it->second.priority == best->second.priority && name < best->first))
            best = &*it;
    }
    auto def = via_drills.find("Default");
    if (!best && def == via_drills.end()) return micro ? 100000 : 300000;
    const auto drill = value(best ? best->second : def->second);
    if (!drill) return -1;
    if (*drill < 0) return {};
    return drill;
}

ClassValues Rules::class_values_for(const std::string& net) const {
    // The class that comes first in classes_by_priority of those that set a value: by priority,
    // then name (NET_SETTINGS::makeEffectiveNetclass).
    auto first = classes.end(), first_gap = classes.end();
    const auto before = [&](auto x, auto y) {
        return y == classes.end() || std::tie(x->second.priority, x->first) < std::tie(y->second.priority, y->first);
    };
    for (const auto& name : classes_of(net)) {
        auto it = classes.find(name);
        if (it == classes.end()) continue;
        if (it->second.clearance && before(it, first)) first = it;
        if (it->second.diff_pair_gap && before(it, first_gap)) first_gap = it;
    }
    ClassValues v;
    v.clearance = first != classes.end() ? *first->second.clearance : clearance;
    const std::optional<double> gap = first_gap != classes.end() ? first_gap->second.diff_pair_gap : default_diff_pair_gap;
    if (gap && *gap < v.clearance) v.diff_pair_gap = gap;
    return v;
}

ClassValues Rules::values_for(const std::string& net) const {
    ClassValues v = class_values_for(net);
    v.clearance = std::max(v.clearance, min_clearance);
    if (v.diff_pair_gap) v.diff_pair_gap = std::max(*v.diff_pair_gap, min_clearance);
    return v;
}

std::vector<std::string> Rules::classes_by_priority(const std::string& net) const {
    constexpr int kLast = std::numeric_limits<int>::max();
    std::vector<std::string> cls = classes_of(net);
    auto prio = [&](const std::string& n) {
        if (n == "Default") return default_priority;
        auto it = classes.find(n);
        return it == classes.end() ? kLast - 1 : it->second.priority;  // not defined: just before Default
    };
    std::stable_sort(cls.begin(), cls.end(), [&](const std::string& x, const std::string& y) {
        return std::make_pair(prio(x), x) < std::make_pair(prio(y), y);
    });
    if (cls.empty() || std::find(cls.begin(), cls.end(), "Default") != cls.end()) return cls;
    unsigned missing = kTuningProfileBit - 1;
    if (default_tuning_profile) missing |= kTuningProfileBit;
    for (const std::string& n : cls)
        if (auto it = classes.find(n); it != classes.end()) missing &= ~it->second.parameters;
    if (missing) cls.emplace_back("Default");
    return cls;
}

double Rules::min_microvia_diameter_in(const std::vector<std::string>& names) const {
    if (names.empty()) return default_microvia_diameter.value_or(min_microvia_diameter);
    for (const auto& name : names)
        if (auto it = classes.find(name); it != classes.end() && it->second.microvia_diameter) return *it->second.microvia_diameter;
    // KiCad completes the net's class from Default (NET_SETTINGS::addMissingDefaults). A value
    // that Default doesn't have is copied as -1 there, which no via is smaller than.
    return default_microvia_diameter.value_or(0.0);
}

std::pair<int, std::string> Rules::effective_netclass_order(const std::vector<std::string>& ordered_classes) const {
    if (ordered_classes.empty() || (ordered_classes.size() == 1 && ordered_classes[0] == "Default"))
        return {0, "Default"};
    constexpr unsigned kNumeric = kTuningProfileBit - 1;
    const unsigned needed = (default_tuning_profile || tuning_by_class.count("Default")) ? (kNumeric | kTuningProfileBit) : kNumeric;
    unsigned have = 0;
    bool has_default = false;
    for (const auto& name : ordered_classes) {
        if (name == "Default") {
            have |= needed;
            has_default = true;
            continue;
        }
        auto it = classes.find(name);
        if (it != classes.end()) {
            have |= it->second.parameters;
            if (it->second.clearance) have |= 1u << 0;
            if (it->second.diff_pair_gap) have |= 1u << 7;
        }
        if (tuning_by_class.count(name)) have |= kTuningProfileBit;
    }
    const bool added_default = (have & needed) != needed;
    if (ordered_classes.size() == 1 && !added_default) return {1, ordered_classes[0]};
    std::string joined;
    for (std::size_t i = 0; i < ordered_classes.size(); ++i) {
        if (i) joined += ',';
        joined += ordered_classes[i];
    }
    if (added_default && !has_default) joined += ",Default";
    return {2, std::move(joined)};
}

bool Rules::has_diff_pair_gap_rule(const std::string& net) const {
    // KiCad creates a named netclass diff-pair rule iff effectiveNetclass->HasDiffPairGap().
    // Any non-Default constituent sets m_diffPairGap via NET_SETTINGS::addMissingDefaults;
    // Default alone has it unless the project's Default class omitted diff_pair_gap.
    for (const auto& name : classes_of(net))
        if (name != "Default" && classes.count(name)) return true;
    return default_has_diff_pair_gap;
}
bool diff_pair_partner(std::string_view net, std::string& partner) {
    std::size_t i = net.size();
    while (i > 0 && ((net[i - 1] >= '0' && net[i - 1] <= '9') || net[i - 1] == '_')) --i;
    if (i == 0) return false;
    char c = net[i - 1], other;
    switch (c) {
        case '+': other = '-'; break;
        case '-': other = '+'; break;
        case 'P': other = 'N'; break;
        case 'N': other = 'P'; break;
        default: return false;
    }
    partner = std::string(net.substr(0, i - 1)) + other + std::string(net.substr(i));
    return true;
}

const TuningProfile* Rules::profile_for(const std::vector<std::string>& ordered_classes, bool delay) const {
    auto chosen = tuning_by_class.end();
    for (const auto& name : ordered_classes) {
        chosen = tuning_by_class.find(name);
        if (chosen != tuning_by_class.end()) break;
    }
    if (chosen == tuning_by_class.end()) chosen = tuning_by_class.find("Default");
    if (chosen == tuning_by_class.end()) return nullptr;
    const TuningProfile* found = nullptr;
    for (const auto& p : profiles) {
        if (p.name != chosen->second) continue;
        found = &p;
        if (!delay) break;
    }
    return found;
}

const std::string& Rules::severity(const std::string& type) const {
    static const std::string kError = "error", kWarning = "warning", kIgnore = "ignore";
    // PCB_MARKER fixes these two severities. They have no project setting.
    if (type == "generic_warning") return kWarning;
    if (type == "generic_error") return kError;
    auto it = severities.find(type);
    if (it != severities.end()) return it->second;
    // KiCad's defaults (BOARD_DESIGN_SETTINGS) for a type the project doesn't list.
    static const std::set<std::string, std::less<>> kWarnings = {
        "track_dangling", "via_dangling", "isolated_copper", "missing_tuning_profile",
        "connection_width", "copper_sliver",
        "silk_overlap", "silk_edge_clearance", "silk_over_copper",
        "hole_to_hole", "holes_co_located", "padstack", "text_height", "text_thickness",
        "mirrored_text_on_front_layer", "nonmirrored_text_on_back_layer",
        "duplicate_footprints", "missing_footprint", "extra_footprint", "net_conflict",
        "footprint_symbol_mismatch", "footprint_symbol_field_mismatch"};
    if (kWarnings.count(type)) return kWarning;
    if (type == "tuning_profile_track_geometries" || type == "missing_courtyard" || type == "track_not_centered_on_via") return kIgnore;
    if (type == "footprint_filters_mismatch" || type == "footprint_type_mismatch") return kIgnore;
    return kError;
}

double Rules::max_distance() const {
    double m = std::max({clearance, min_clearance, hole_to_hole, hole_clearance, edge_clearance});
    for (const auto& [k, v] : classes)
        if (v.clearance) m = std::max(m, *v.clearance);
    if (custom && custom->errors.empty())
        for (const auto& r : custom->rules)
            if (r.applied())
                for (const auto& c : r.constraints)
                    if (c.min && (c.type == Constraint::Clearance || c.type == Constraint::HoleClearance ||
                                  c.type == Constraint::EdgeClearance || c.type == Constraint::HoleToHole))
                        m = std::max(m, *c.min);
    return m;
}

bool Rules::hole_to_hole_tested() const {
    if (hole_to_hole > 0) return true;
    if (custom && custom->errors.empty())
        for (const auto& r : custom->rules)
            for (const auto& c : r.constraints)
                if (c.type == Constraint::HoleToHole && c.min && *c.min > 0) return true;
    return false;
}

Rules Rules::kicad_defaults() {
    // KiCad 10.0.9 BOARD_DESIGN_SETTINGS constructor defaults (include/board_design_settings.h,
    // pcbnew/board_design_settings.cpp).
    Rules r;
    r.min_track_width = 200000;        // DEFAULT_TRACKMINWIDTH (0.2 mm)
    r.min_via_diameter = 500000;       // DEFAULT_VIASMINSIZE (0.5 mm)
    r.min_drill = 300000;              // DEFAULT_MINTHROUGHDRILL (0.3 mm)
    r.min_annular = 100000;            // (DEFAULT_VIASMINSIZE - DEFAULT_MINTHROUGHDRILL) / 2 (0.1 mm)
    r.min_microvia_diameter = 200000;  // DEFAULT_MICROVIASMINSIZE (0.2 mm)
    r.min_microvia_drill = 100000;     // DEFAULT_MICROVIASMINDRILL (0.1 mm)
    return r;
}

}  // namespace hd
