// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Optional outline font rendering with FreeType, HarfBuzz and Fontconfig
// (enabled with -DHD_OUTLINE_FONTS=ON). The default build has none of these
// dependencies and keeps unresolved outline fonts fail-closed.

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "hd/board.hpp"
#include "hd/polyset.hpp"

namespace hd {

struct FontOptions {
    // Explicit face-name to exact font file mappings (--font FACE=FILE).
    // Matched case-insensitively by face name. Multiple files may map to one
    // face (for example Regular and Bold). An explicitly mapped substitute
    // family is accepted, with synthetic bold/italic decided by KiCad's rule.
    std::vector<std::pair<std::string, std::string>> face_files;
    // Exact font files (--font-file FILE) and directories (--font-dir DIR)
    // loaded into an isolated Fontconfig configuration without system fonts.
    // Cross-family substitution is rejected (fail closed).
    std::vector<std::string> font_files;
    std::vector<std::string> font_dirs;
    // Opt into system Fontconfig matching and substitution (--fontconfig),
    // matching KiCad 10.0.9's platform font resolution.
    bool use_fontconfig = false;

    bool enabled() const {
        return !face_files.empty() || !font_files.empty() || !font_dirs.empty() || use_fontconfig;
    }
};

// True when HyperDRC was built with -DHD_OUTLINE_FONTS=ON.
bool has_outline_font_support();

// KiCad 10.0.9's UnescapeString (common/string_utils.cpp).
std::string kicad_unescape_string(std::string_view src);

// Holds isolated FreeType and Fontconfig state for one check run.
class OutlineFontRenderer {
public:
    explicit OutlineFontRenderer(const FontOptions& opts);
    ~OutlineFontRenderer();

    OutlineFontRenderer(const OutlineFontRenderer&) = delete;
    OutlineFontRenderer& operator=(const OutlineFontRenderer&) = delete;

    // Check a prospective output against files discovered through directories
    // or system Fontconfig. The CLI protects explicitly named paths separately.
    bool pool_contains_file(const std::string& path) const;

    // Render outline glyphs for `t` exactly as KiCad 10.0.9 does.
    // Each entry in the returned vector is one OUTLINE_GLYPH (a PolySet that
    // may contain multiple outlines and holes).
    // Returns std::nullopt if the text cannot be resolved unambiguously
    // (missing font, unsupported dimension/variable text, or non-scalable font).
    // If `out_use_saved_cache` is set to true, KiCad 10.0.9 uses the board's
    // saved render_cache (`t.unverified_cache`) instead of regenerating.
    std::optional<std::vector<PolySet>> render_text(const Text& t, bool* out_use_saved_cache = nullptr) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace hd
