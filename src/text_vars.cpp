// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9, DRC_TEST_PROVIDER_MISC::testTextVars and ResolveTextVars.
#include "text_vars.hpp"
#include "hd/dru.hpp"
#include "hd/outline_font.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <string_view>
#include <unordered_set>

namespace hd {
namespace {
using View = std::string_view;
using Value = std::optional<std::string>;
using ItemId = std::array<unsigned char, 16>;
constexpr int max_depth = 6;  // ADVANCED_CFG::m_ResolveTextRecursionDepth
constexpr View kEscDollar = "<<<ESC_DOLLAR:";
constexpr View kEscAt = "<<<ESC_AT:";

struct ItemIdHash {
    std::size_t operator()(const ItemId& id) const {
        std::uint64_t h = 14695981039346656037u;
        for (unsigned char b : id) h = (h ^ b) * 1099511628211u;
        return static_cast<std::size_t>(h);
    }
};

bool same_name(View a, View b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y) {
        return std::tolower(x) == std::tolower(y);
    });
}

bool title_key(View key) {
    return key == "TITLE" || key == "COMPANY" || key == "REVISION" || key == "ISSUE_DATE" ||
           (key.size() == 8 && key.starts_with("COMMENT") && key.back() >= '1' && key.back() <= '9');
}

bool has_variable(View s) {
    const auto start = s.find("${");
    return start != View::npos && s.find('}', start + 2) != View::npos;
}

// Copy an escaped variable marker verbatim through its matching closing brace.
bool skip_escape(View s, std::size_t& i, std::string& out) {
    const View rest = s.substr(i);
    const View marker = rest.starts_with(kEscDollar) ? kEscDollar : rest.starts_with(kEscAt) ? kEscAt : View{};
    if (marker.empty()) return false;
    out += marker;
    i += marker.size();
    std::size_t braces = 1;
    while (i < s.size() && braces) {
        if (s[i] == '{') ++braces;
        else if (s[i] == '}') --braces;
        out += s[i++];
    }
    return true;
}

std::string replace_all(View text, View from, View to) {
    std::size_t begin = 0;
    auto pos = text.find(from);
    if (pos == View::npos) return std::string(text);
    std::string out;
    out.reserve(text.size());
    for (; pos != View::npos; pos = text.find(from, begin)) {
        out.append(text, begin, pos - begin);
        out += to;
        begin = pos + from.size();
    }
    out.append(text, begin);
    return out;
}

bool dynamic_project_variable(View key) {
    return key == "CURRENT_DATE" || key == "CURRENT_TIME_HH_MM_SS" ||
           key == "CURRENT_TIME_LOCALE" || key == "VCSHASH" || key == "VCSSHORTHASH";
}

// A board can expand one variable into many copies of another. Bound the
// total work per text item, including recursive field and cross references.
struct Incomplete {};
enum class Scope { Item, Target, Project, Sheet, Rule };

struct Resolver {
    const Board& board;
    const Rules& rules;
    const Text* item;
    std::size_t remaining = 1 << 20;
    std::optional<std::unordered_set<ItemId, ItemIdHash>> non_fp_uuids = std::nullopt;
    bool rule_text = false;
    bool measuring = false;

    void charge(std::size_t size) {
        if (size > remaining) throw Incomplete{};
        remaining -= size;
    }

    std::string layer_name(int layer) const {
        if (layer < 0) return "";
        const auto i = static_cast<std::size_t>(layer);
        if (i < board.copper_layers.size())
            return i < board.copper_user_names.size() && !board.copper_user_names[i].empty()
                       ? board.copper_user_names[i] : board.copper_layers[i];
        if (i - kTechLayer < board.tech_layers.size()) {
            const auto& [name, label] = board.tech_layers[i - kTechLayer];
            return label.empty() ? name : label;
        }
        return "";
    }

    std::string copper_layer_name(View canonical) const {
        const int idx = board.copper_index(canonical);
        return idx >= 0 ? layer_name(idx) : std::string(canonical);
    }

    bool has_non_footprint_uuid(const ItemId& id) {
        if (!non_fp_uuids) {
            auto& set = non_fp_uuids.emplace();
            auto add = [&](View uuid) {
                if (auto parsed = parse_item_id(uuid); parsed && *parsed != ItemId{}) set.insert(*parsed);
            };
            for (const auto& t : board.tracks) add(t.uuid);
            for (const auto& v : board.vias) add(v.uuid);
            for (const auto& e : board.edges) add(e.uuid);
            for (const auto& p : board.pads) add(p.uuid);
            for (const auto& z : board.zones) add(z.uuid);
            for (const auto& t : board.texts) add(t.uuid);
            for (const auto& t : board.extra_texts) add(t.uuid);
            for (const auto& g : board.graphics) add(g.uuid);
            for (const auto& g : board.physical_graphics) add(g.uuid);
            for (const auto& g : board.drawings) add(g.uuid);
            for (const auto& fp : board.footprints)
                for (const auto& side : fp.courtyard)
                    for (const auto& g : side) add(g.uuid);
            for (const auto& other : board.other_uuids) set.insert(other);
        }
        return non_fp_uuids->count(id) > 0;
    }

    Value project(const std::string& key) const {
        if (key == "PROJECTNAME") return rules.project_name;
        if (dynamic_project_variable(key)) return "";
        if (auto it = rules.text_variables.find(key); it != rules.text_variables.end()) return it->second;
        return {};
    }

    // KiCad loads rules before resolveJobOutputPath calls SynchronizeProperties.
    // By the time it checks displayed text, only project values remain.
    Value board_variable(const std::string& key) const {
        if (auto value = project(key)) return value;  // includes an empty string
        if (!rule_text) return {};
        if (auto it = board.cached_properties.find(key); it != board.cached_properties.end()) return it->second;
        return {};
    }

    Value footprint(const Footprint& fp, const std::string& key, int depth) {
        if (key == "FOOTPRINT_LIBRARY" || key == "FOOTPRINT_NAME") {
            const auto colon = fp.lib_id.find(':');
            if (key == "FOOTPRINT_NAME") return fp.lib_id.substr(colon + 1);
            return colon == std::string::npos ? "" : fp.lib_id.substr(0, colon);
        }
        if (key == "LAYER") return copper_layer_name(fp.back ? "B.Cu" : "F.Cu");
        if (key.starts_with("NET_NAME(") || key.starts_with("SHORT_NET_NAME(") ||
            key.starts_with("PIN_NAME(") || key.starts_with("NET_CLASS(")) {
            const auto start = key.find('(') + 1;
            const auto end = key.rfind(')');
            // wxString::BeforeLast(')') returns an empty string when ')' is absent.
            const auto number = end == std::string::npos || end < start ? std::string() : key.substr(start, end - start);
            for (int i = 0; i < fp.pad_count; ++i) {
                const auto& pad = board.pads.at(static_cast<std::size_t>(fp.first_pad + i));
                if (pad.number != number) continue;
                if (key.starts_with("PIN_NAME")) return pad.pin_name;
                const auto& net = board.nets.at(static_cast<std::size_t>(pad.net));
                if (key.starts_with("SHORT_NET_NAME")) return net.substr(net.rfind('/') + 1);
                if (key.starts_with("NET_CLASS")) {
                    std::string names;
                    for (const auto& name : rules.classes_of(net)) names += (names.empty() ? "" : ",") + name;
                    return names;
                }
                return net;
            }
        } else {
            const std::string name = key == "VALUE" ? "Value" : key == "REFERENCE" ? "Reference" : key;
            if (const auto* field = fp.find_field(name))
                return shown(field->text, &fp, depth + 2);
            if (name == "Reference" || name == "Value" || name == "Description" || name == "Datasheet") return "";
        }
        return {};
    }

    Value lookup(const std::string& key, const Footprint* fp, int depth, Scope scope) {
        // Nested UUID:field lookups can recurse without another expansion pass.
        if (depth > 2 * max_depth) throw Incomplete{};
        if (scope == Scope::Rule && same_name(View(key).substr(0, 6), "CLASS:")) return {};
        if (scope == Scope::Project) return project(key);
        if (scope == Scope::Item && item) {
            if (key == "LAYER") return layer_name(item->layer);
            if (item->kind == Text::Cell && (key == "ROW" || key == "COL" || key == "ADDR")) return "";
        }
        if (scope == Scope::Sheet) {
            if (key == "FILENAME" || key == "FILEPATH" || key == "VARIANT" || key == "VARIANT_DESC" ||
                key == "LAYER" || key == "KICAD_VERSION" || key == "#" || key == "##" ||
                key == "SHEETNAME" || key == "SHEETPATH" || key == "PAPER") return "";
            return project(key);
        }
        if (fp)
            if (auto value = footprint(*fp, key, depth)) return value;
        if (const auto colon = key.find(':'); colon != std::string::npos) {
            // BOARD::ResolveTextVar resolves a board item by UUID first. Only a
            // missing UUID falls back to a reference designator.
            const auto ref = key.substr(0, colon);
            const auto field = key.substr(colon + 1);
            bool found_item = false;
            if (auto id = parse_item_id(ref); id && *id != ItemId{}) {
                for (const auto& target : board.footprints)
                    if (auto fp_id = parse_item_id(target.uuid); fp_id && *fp_id == *id) {
                        found_item = true;
                        if (auto value = lookup(field, &target, depth + 2, Scope::Target)) return value;
                        break;
                    }
                if (!found_item && has_non_footprint_uuid(*id)) found_item = true;
            }
            if (!found_item) {
                for (const auto& target : board.footprints)
                    if (same_name(target.reference, ref)) {
                        auto value = lookup(field, &target, depth + 2, Scope::Target);
                        if (value) return value;
                        return "<Unresolved: " + target.reference + ":" + field + ">";
                    }
                return "<Unknown reference: " + ref + ">";
            }
        }
        if (key == "FILENAME") return board.file_path.filename().string();
        if (key == "FILEPATH") return board.file_path.string();
        if (key == "VARIANT" || key == "VARIANT_DESC") return "";
        if (title_key(key)) {
            for (const auto& [name, text] : board.title_block)
                if (name == key) {
                    auto value = expand(text, nullptr, 0, Scope::Project);
                    if (value != "${" + key + "}") return value;
                    return board_variable(key);
                }
            return "";
        }
        return board_variable(key);
    }

    std::string expand(View s, const Footprint* fp, int depth, Scope scope, int nesting = 0) {
        charge(s.size());
        std::string out;
        for (std::size_t i = 0; i < s.size();) {
            if (skip_escape(s, i, out)) continue;
            if (s[i] == '\\' && i + 2 < s.size() && (s[i + 1] == '$' || s[i + 1] == '@') && s[i + 2] == '{') {
                // Keep escaped text opaque on all passes. Restore the literal
                // only before KiCad's final environment substitution.
                out += s[i + 1] == '$' ? kEscDollar : kEscAt;
                i += 3;
                std::size_t braces = 1;
                while (i < s.size() && braces) {
                    if (s[i] == '{') ++braces;
                    else if (s[i] == '}') --braces;
                    out += s[i++];
                }
                continue;
            }
            if (!s.substr(i).starts_with("${") && !s.substr(i).starts_with("@{")) {
                out += s[i++];
                continue;
            }
            const char lead = s[i];
            i += 2;
            std::string key;
            std::size_t braces = 1;
            while (i < s.size() && braces) {
                if (skip_escape(s, i, key)) continue;
                if (s[i] == '{') {
                    ++braces;
                    key += s[i++];
                } else if (s[i] == '}') {
                    --braces;
                    if (braces) key += s[i];
                    ++i;
                } else {
                    key += s[i++];
                }
            }
            if (key.empty()) continue;
            if (nesting < max_depth && (key.find("${") != std::string::npos || key.find("@{") != std::string::npos))
                key = expand(key, fp, depth, scope, nesting + 1);
            if (lead == '@') {
                out += "@{" + key + "}";
                continue;
            }
            if (key.find("@{") != std::string::npos) throw Incomplete{};
            // Checking for unresolved variables only needs to know that a
            // value exists. Measuring the text needs its actual spelling.
            if ((nesting || rule_text || measuring) &&
                (((key == "FILENAME" || key == "FILEPATH") && board.file_path.empty()) ||
                 key == "VARIANT" || key == "VARIANT_DESC" ||
                 (key == "PROJECTNAME" && rules.project_name.empty()) || key.starts_with("CURRENT_") || key == "VCSHASH" ||
                 key == "VCSSHORTHASH" || key == "ROW" || key == "COL" || key == "ADDR"))
                throw Incomplete{};
            if ((item || scope == Scope::Rule) &&
                (key.starts_with("DRC_WARNING") || key.starts_with("DRC_ERROR") ||
                 key.starts_with("ERC_WARNING") || key.starts_with("ERC_ERROR"))) continue;
            if (auto value = lookup(key, fp, depth, scope)) {
                charge(value->size());
                out += *value;
            } else {
                out += "${" + key + "}";
            }
        }
        return out;
    }

    std::string shown(View raw, const Footprint* fp, int depth) {
        charge(raw.size());
        auto text = kicad_unescape_string(raw);
        while (++depth <= max_depth && text.find("${") != std::string::npos) {
            auto next = expand(text, fp, depth, Scope::Item);
            if (next == text) break;
            text = std::move(next);
        }
        // Restore escaped variables in one scan, even for a long run of escapes.
        text = replace_all(text, kEscDollar, "${");
        return replace_all(text, kEscAt, "@{");
    }
};

// COMMON_SETTINGS initializes these paths for the current version.
// Only the four suffixes below fall back across KiCad versions.
bool kicad_path(View key) {
    if (key == "KIPRJMOD" || key.find("KISYS3DMOD") != View::npos || key == "KICAD_SYMBOL_DIR" ||
        key == "KICAD10_TEMPLATE_DIR" || key == "KICAD_USER_TEMPLATE_DIR" || key == "KICAD10_DESIGN_BLOCK_DIR")
        return true;
    if (!key.starts_with("KICAD")) return false;
    const auto suffix = key.find_first_not_of("0123456789", 5);
    if (suffix == View::npos || suffix == 5) return false;
    const auto path = key.substr(suffix);
    return path == "_3DMODEL_DIR" || path == "_SYMBOL_DIR" || path == "_FOOTPRINT_DIR" || path == "_3RD_PARTY";
}

// Environment values do not belong in a finding. Check only whether a name
// resolves. KiCad sets KIPRJMOD and its versioned library paths on startup.
bool unresolved(View text) {
    const auto last = text.rfind('}');
    if (last == View::npos) return false;
    text = text.substr(0, last);
    for (std::size_t i = 0; (i = text.find("${", i)) != View::npos;) {
        i += 2;
        // ExpandEnvVarSubstitutions consumes the name even if punctuation
        // separates it from the closing brace. Keep scanning the remainder.
        const auto begin = i;
        while (i < text.size()) {
            const auto c = static_cast<unsigned char>(text[i]);
            if (c < 128 && !std::isalnum(c) && c != '_' && c != ':') break;
            ++i;
        }
        std::string key(text.substr(begin, i - begin));
        if (kicad_path(key)) continue;
        if (key.empty()) return true;
#ifdef _MSC_VER
        std::size_t length = 0;
        if (getenv_s(&length, nullptr, 0, key.c_str()) || !length) return true;
#else
        if (!std::getenv(key.c_str())) return true;
#endif
    }
    return false;
}

void check_one(const Board& board, const Rules& rules, const Text* item, int index, View raw, DrcResult& result) {
    const auto report = [&](const char* type, std::string message) {
        Violation v;
        v.type = type;
        v.message = std::move(message);
        if (item) {
            v.items = {{ItemKind::Text, index}};
            v.pos = item->at;
            v.layer = item->layer;
        }
        result.violations.push_back(std::move(v));
    };
    Resolver resolver{board, rules, item};
    try {
        std::string sheet;
        if (!item) {
            sheet = resolver.expand(resolver.expand(raw, nullptr, 0, Scope::Project), nullptr, 0, Scope::Sheet);
            raw = sheet;
        }
        bool matched = false;
        for (const bool warning : {true, false}) {
            const View prefix = warning ? "${DRC_WARNING" : "${DRC_ERROR";
            for (std::size_t i = 0; (i = raw.find(prefix, i)) != View::npos;) {
                const bool escaped = i && raw[i - 1] == '\\';
                i += prefix.size();
                if (escaped) continue;
                const auto end = raw.find('}', i);
                if (end == View::npos) break;
                while (i < end && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
                std::string message(raw.substr(i, end - i));
                if (!item) message += " (in drawing sheet)";
                if (message.empty()) message = warning ? "Warning" : "Error";
                report(warning ? vt::kGenericWarning : vt::kGenericError, std::move(message));
                matched = true;
                i = end + 1;
            }
        }
        if (matched) return;
        const auto* fp = item && item->footprint >= 0 ? &board.footprints.at(static_cast<std::size_t>(item->footprint)) : nullptr;
        if (item ? unresolved(resolver.shown(raw, fp, 0)) : has_variable(kicad_unescape_string(raw))) report(vt::kUnresolved, {});
    } catch (const Incomplete&) {
        ++result.text_variables_unchecked;
    }
}

// KIwxExpandEnvVars tries PROJECT::TextVarResolver before the environment.
// Values may themselves contain variables. Bound both recursion and output
// so a cycle or an expanding project variable cannot exhaust the reader.
Value sheet_path(std::string name, View project_dir, const Rules& rules) {
    constexpr std::size_t max_size = 1 << 20;
    for (int pass = 0; name.find('$') != name.npos; ++pass) {
        if (pass >= 32 || name.size() > max_size) return {};
        std::string out;
        for (std::size_t i = 0; i < name.size();) {
            if (name[i] != '$') {
                out += name[i++];
                continue;
            }
            const auto start = i++;
            if (i == name.size()) return {};
            const char close = name[i] == '{' ? '}' : name[i] == '(' ? ')' : 0;
            if (close) ++i;
            const auto begin = i;
            while (i < name.size() && (std::isalnum(static_cast<unsigned char>(name[i])) ||
                                        name[i] == '_' || name[i] == ':')) ++i;
            // In ${${KEY}}, the inner token expands first.
            if (close && i == begin && i < name.size() && name[i] == '$') {
                out.append(name, start, i - start);
                continue;
            }
            if (i == begin || (close && (i == name.size() || name[i] != close))) return {};
            const std::string key = name.substr(begin, i - begin);
            if (close) ++i;
            View value;
            if (key == "PROJECTNAME") value = rules.project_name;
            else if (dynamic_project_variable(key)) return {};
            else if (auto it = rules.text_variables.find(key); it != rules.text_variables.end()) value = it->second;
            else if (key == "KIPRJMOD") value = project_dir;
            else if (const char* env = std::getenv(key.c_str())) value = env;
            else if (kicad_path(key)) return {};  // KiCad's configured path is unknown.
            else value = View(name).substr(start, i - start);  // An undefined name stays literal.
            if (out.size() + value.size() > max_size) return {};
            out += value;
        }
        if (out == name) break;
        name = std::move(out);
        if (name.find_first_of("{(%") == name.npos || name.find_last_of("})%") == name.npos) break;
    }
    return name;
}
}  // namespace

bool custom_sheet_available(std::string name, const std::filesystem::path& project_dir, const Rules& rules) {
    // FILENAME_RESOLVER::ResolvePath tries the working directory first.
    // Only a leading bracketed variable stops the search after that attempt.
    const bool leading = name.starts_with("${") || name.starts_with("$(");
    std::replace(name.begin(), name.end(), '\\', '/');
    const std::string dir = project_dir.generic_string();
    const auto possible = [](const Value& candidate) {
        if (!candidate || candidate->starts_with(':') || candidate->find("://") != View::npos ||
            candidate->find('\0') != View::npos) return true;
#ifdef _WIN32
        // wxWidgets also expands %NAME% and uses wide environment values.
        if (candidate->find('%') != View::npos ||
            std::any_of(candidate->begin(), candidate->end(), [](unsigned char c) { return c >= 128; }))
            return true;
#endif
        std::error_code ec;
        return std::filesystem::exists(*candidate, ec) || ec;
    };
    const auto path = sheet_path(std::move(name), dir, rules);
    if (possible(path)) return true;
    if (leading) return false;

    // KiCad concatenates, even for a leading slash, and expands again.
    // The resolver also searches an explicitly configured model directory.
    if (possible(sheet_path(dir + "/" + *path, dir, rules))) return true;
    if (rules.text_variables.contains("KICAD10_3DMODEL_DIR") || std::getenv("KICAD10_3DMODEL_DIR"))
        return possible(sheet_path("${KICAD10_3DMODEL_DIR}/" + *path, dir, rules));
    return false;
}

// DRC_ENGINE::loadRules expands each source line once before tokenization.
// A project or board variable can supply even part of a constraint name.
std::optional<std::string> expand_rule_variables(std::string_view text, const Board& board, const Rules& rules) {
    Resolver resolver{board, rules, nullptr};
    resolver.rule_text = true;
    std::string result;
    try {
        while (!text.empty()) {
            const auto end = text.find('\n');
            const auto line = text.substr(0, end);
            result += resolver.expand(line, nullptr, 0, Scope::Rule);
            if (end == text.npos) break;
            result += '\n';
            text.remove_prefix(end + 1);
        }
    } catch (const Incomplete&) {
        return std::nullopt;
    }
    return result;
}

std::optional<std::string> measured_text(const Text& item, const Board& board, const Rules& rules, bool measuring) {
    const auto* fp = item.footprint < 0 ? nullptr : &board.footprints.at(static_cast<std::size_t>(item.footprint));
    try {
        Resolver resolver{board, rules, &item};
        resolver.measuring = measuring;
        return resolver.shown(item.value, fp, 0);
    } catch (const Incomplete&) {
        return std::nullopt;
    }
}

std::string displayed_text(const Text& item, const Board& board, const Rules& rules) {
    if (item.value.find('{') == std::string::npos) return item.value;
    return measured_text(item, board, rules, false).value_or(item.value);
}

void check_text_variables(const Board& board, const Rules& rules, DrcResult& result) {
    if (rules.severity(vt::kUnresolved) == "ignore") return;
    for (std::size_t i = 0; i < board.texts.size() + board.extra_texts.size(); ++i) {
        const auto& t = board.text_item(i);
        if (t.implicit || t.kind == Text::Table) continue;
        if (t.content.find("${") != std::string::npos || t.content.find("{dollar}") != std::string::npos)
            check_one(board, rules, &t, static_cast<int>(i), t.content, result);
    }
    if (rules.custom_drawing_sheet) {
        ++result.text_variables_unchecked;
        return;
    }
    // The default PCB drawing sheet prints only the first four comments.
    for (const auto& [key, value] : board.title_block)
        if (title_key(key) && (!key.starts_with("COMMENT") || key.back() <= '4') &&
            (value.find("${") != std::string::npos || value.find("{dollar}") != std::string::npos))
            check_one(board, rules, nullptr, -1, value, result);
}
}  // namespace hd
