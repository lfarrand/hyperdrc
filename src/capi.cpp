// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/capi.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <new>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "check_runner.hpp"
#include "hd/cli.hpp"
#include "hd/json.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"
#include "hd/sexpr.hpp"
#include "incremental.hpp"

struct hd_session {
    std::optional<hd::BoardSession> reader;
    std::vector<std::string> parse_notes;
    hd::Edits pending_edits;
    bool has_pending_edits = false;
    bool rules_dirty = true;

    std::optional<std::string> project_text;
    std::optional<std::string> dru_text;

    std::string source_name;
    std::string project_name;
    std::string custom_rules_name;
    int threads = 0;
    bool no_project = false;
    bool no_custom_rules = false;
    bool all_track_errors = false;
    bool keep_nets = false;
    bool no_creepage = false;
    bool creepage_kicad = false;
    bool emit_timing = false;

    // Validation errors point to literals, even if allocation has failed.
    // Exception diagnostics need a copy that outlives the handler.
    const char* last_error = "";
    std::string error_detail;
};

namespace {

namespace fs = std::filesystem;

char* dup_cstr(std::string_view text) noexcept {
    char* buf = static_cast<char*>(std::malloc(text.size() + 1));
    if (!buf) return nullptr;
    if (!text.empty()) std::memcpy(buf, text.data(), text.size());
    buf[text.size()] = '\0';
    return buf;
}

void set_out_error(char** out_error, std::string_view message) noexcept {
    if (out_error) *out_error = dup_cstr(message);
}

std::string effective_project_name(const std::string& project_name, const std::string& source_name) {
    if (!project_name.empty()) return project_name;
    if (!source_name.empty()) return hd::project_for(source_name).string();
    return {};
}

std::string effective_custom_name(const std::string& custom_name, const std::string& source_name) {
    if (!custom_name.empty()) return custom_name;
    if (!source_name.empty()) return fs::path(source_name).replace_extension(".kicad_dru").filename().string();
    return "memory.kicad_dru";
}

struct ParsedOptions {
    std::string source_name;
    std::string project_name;
    std::string custom_rules_name;
    int threads = 0;
    bool no_project = false;
    bool no_custom_rules = false;
    bool all_track_errors = false;
    bool keep_nets = false;
    bool no_creepage = false;
    bool creepage_kicad = false;
    bool emit_timing = false;
};

hd_status decode_options(const hd_options* opt, ParsedOptions& out, const char*& err) {
    hd_options def;
    hd_options_init(&def);
    const hd_options& o = opt ? *opt : def;
    if (o.threads < 0 || o.threads > 1024) {
        err = "threads must be between 0 and 1024";
        return HD_ERR_INVALID;
    }
    out.source_name = o.source_name ? o.source_name : "";
    out.project_name = o.project_name ? o.project_name : "";
    out.custom_rules_name = o.custom_rules_name ? o.custom_rules_name : "";
    out.threads = o.threads;
    out.no_project = o.no_project != 0;
    out.no_custom_rules = o.no_custom_rules != 0;
    out.all_track_errors = o.all_track_errors != 0;
    out.keep_nets = o.keep_nets != 0;
    out.no_creepage = o.no_creepage != 0;
    out.creepage_kicad = o.creepage_kicad != 0;
    out.emit_timing = o.emit_timing != 0;
    return HD_OK;
}

void commit_options(hd_session& s, ParsedOptions&& o) noexcept {
    if (s.no_project != o.no_project || s.no_custom_rules != o.no_custom_rules ||
        s.all_track_errors != o.all_track_errors || s.keep_nets != o.keep_nets ||
        s.no_creepage != o.no_creepage || s.creepage_kicad != o.creepage_kicad) {
        s.rules_dirty = true;
    }
    s.source_name = std::move(o.source_name);
    s.project_name = std::move(o.project_name);
    s.custom_rules_name = std::move(o.custom_rules_name);
    s.threads = o.threads;
    s.no_project = o.no_project;
    s.no_custom_rules = o.no_custom_rules;
    s.all_track_errors = o.all_track_errors;
    s.keep_nets = o.keep_nets;
    s.no_creepage = o.no_creepage;
    s.creepage_kicad = o.creepage_kicad;
    s.emit_timing = o.emit_timing;
}

void validate_project_json(const std::optional<std::string>& project_text, const std::string& proj_name) {
    if (!project_text) return;
    try {
        (void)hd::parse_json(*project_text);
    } catch (const hd::JsonError& e) {
        throw hd::JsonError((proj_name.empty() ? std::string("project") : proj_name) + ": " + e.what());
    }
}

hd::IndexMap identity_map(std::size_t n) {
    hd::IndexMap m;
    m.next.resize(n);
    m.prev.resize(n);
    for (std::size_t i = 0; i < n; ++i) m.next[i] = m.prev[i] = static_cast<int>(i);
    return m;
}

void clear_board(hd_session& s) noexcept {
    // Constructing a fresh reader can allocate (e.g. std::map on MSVC).
    s.reader.reset();
    s.parse_notes.clear();
    s.has_pending_edits = false;
    s.rules_dirty = true;
}

hd_status translate_exception(hd_session* session, char** out_error) noexcept {
    hd_status code = HD_ERR_INTERNAL;
    const char* msg = "unknown internal error";
    try {
        throw;
    } catch (const hd::ParseError& e) {
        code = HD_ERR_PARSE;
        msg = e.what();
    } catch (const hd::JsonError& e) {
        code = HD_ERR_PARSE;
        msg = e.what();
    } catch (const std::exception& e) {
        msg = e.what();
    } catch (...) {
    }
    if (session) {
        try {
            session->error_detail = msg;
            session->last_error = session->error_detail.c_str();
        } catch (...) {
            session->last_error = "out of memory";
        }
    }
    set_out_error(out_error, msg);
    return code;
}

}  // namespace

extern "C" {

HD_API const char* hd_version(void) noexcept { return hd::kVersion; }

HD_API void hd_options_init(hd_options* opt) noexcept {
    if (!opt) return;
    std::memset(opt, 0, sizeof(*opt));
}

HD_API hd_status hd_session_open(const char* board_text, size_t board_len, const char* project_text, size_t project_len,
                                 const char* dru_text, size_t dru_len, const hd_options* opt, hd_session** out_session,
                                 char** out_error) noexcept {
    if (out_error) *out_error = nullptr;
    if (out_session) *out_session = nullptr;
    if (!out_session) {
        set_out_error(out_error, "out_session must not be NULL");
        return HD_ERR_INVALID;
    }
    if (!board_text) {
        set_out_error(out_error, "board_text must not be NULL");
        return HD_ERR_INVALID;
    }
    try {
        ParsedOptions parsed;
        const char* err = "";
        if (const hd_status st = decode_options(opt, parsed, err); st != HD_OK) {
            set_out_error(out_error, err);
            return st;
        }
        auto s = std::make_unique<hd_session>();
        commit_options(*s, std::move(parsed));
        if (project_text) s->project_text.emplace(project_text, project_len);
        if (dru_text) s->dru_text.emplace(dru_text, dru_len);
        if (!s->no_project) validate_project_json(s->project_text, effective_project_name(s->project_name, s->source_name));

        auto& reader = s->reader.emplace();
        s->pending_edits = reader.read(std::string_view(board_text, board_len), nullptr, static_cast<unsigned>(s->threads));
        s->pending_edits.local = false;
        s->parse_notes = reader.board.notes;
        s->has_pending_edits = true;
        s->rules_dirty = true;
        *out_session = s.release();
        return HD_OK;
    } catch (...) {
        return translate_exception(nullptr, out_error);
    }
}

HD_API hd_status hd_session_edit(hd_session* session, const char* board_text, size_t board_len) noexcept {
    if (!session) return HD_ERR_INVALID;
    session->last_error = "";
    if (!board_text) {
        session->last_error = "board_text must not be NULL";
        return HD_ERR_INVALID;
    }
    try {
        const bool had_unchecked = session->has_pending_edits;
        const bool had_board = session->reader.has_value();
        if (!had_board) session->reader.emplace();
        session->reader->board.notes = session->parse_notes;
        hd::Edits edits = session->reader->read(std::string_view(board_text, board_len), nullptr,
                                                static_cast<unsigned>(session->threads));
        // A second edit before check() invalidates the index map against DrcCache.
        if (had_unchecked || !had_board) edits.local = false;
        session->pending_edits = std::move(edits);
        session->parse_notes = session->reader->board.notes;
        session->has_pending_edits = true;
        return HD_OK;
    } catch (...) {
        clear_board(*session);
        return translate_exception(session, nullptr);
    }
}

HD_API hd_status hd_session_set_rules(hd_session* session, const char* project_text, size_t project_len,
                                      const char* dru_text, size_t dru_len) noexcept {
    if (!session) return HD_ERR_INVALID;
    session->last_error = "";
    try {
        std::optional<std::string> next_proj;
        std::optional<std::string> next_dru;
        if (project_text) next_proj.emplace(project_text, project_len);
        if (dru_text) next_dru.emplace(dru_text, dru_len);
        if (!session->no_project)
            validate_project_json(next_proj, effective_project_name(session->project_name, session->source_name));
        if (next_proj != session->project_text || next_dru != session->dru_text) {
            session->project_text = std::move(next_proj);
            session->dru_text = std::move(next_dru);
            session->rules_dirty = true;
        }
        return HD_OK;
    } catch (...) {
        return translate_exception(session, nullptr);
    }
}

HD_API hd_status hd_session_set_options(hd_session* session, const hd_options* opt) noexcept {
    if (!session) return HD_ERR_INVALID;
    session->last_error = "";
    try {
        ParsedOptions parsed;
        if (const hd_status st = decode_options(opt, parsed, session->last_error); st != HD_OK) return st;
        if (!parsed.no_project)
            validate_project_json(session->project_text, effective_project_name(parsed.project_name, parsed.source_name));
        commit_options(*session, std::move(parsed));
        return HD_OK;
    } catch (...) {
        return translate_exception(session, nullptr);
    }
}

HD_API hd_status hd_session_check(hd_session* session, char** out_json, size_t* out_len) noexcept {
    if (out_json) *out_json = nullptr;
    if (out_len) *out_len = 0;
    if (!session) return HD_ERR_INVALID;
    session->last_error = "";
    if (!out_json) {
        session->last_error = "out_json must not be NULL";
        return HD_ERR_INVALID;
    }
    if (!session->reader) {
        session->last_error = "session has no valid board loaded";
        return HD_ERR_INVALID;
    }
    auto& reader = *session->reader;
    try {
        const auto t_start = std::chrono::steady_clock::now();
        hd::ReportTiming timing;
        hd::Edits edits;
        if (session->has_pending_edits) {
            edits = std::move(session->pending_edits);
            session->pending_edits = {};
        } else if (!session->rules_dirty && reader.cache) {
            edits.tracks = identity_map(reader.board.tracks.size());
            edits.vias = identity_map(reader.board.vias.size());
            edits.pads = identity_map(reader.board.pads.size());
            edits.zones = identity_map(reader.board.zones.size());
            edits.fills.resize(reader.board.zones.size());
            for (std::size_t zi = 0; zi < reader.board.zones.size(); ++zi)
                edits.fills[zi] = identity_map(reader.board.zones[zi].fills.size());
            edits.zones_changed = false;
            edits.local = true;
        }
        if (session->rules_dirty) edits.local = false;

        reader.board.notes = session->parse_notes;
        hd::CheckInput in;
        in.project_text = session->no_project ? nullptr : &session->project_text;
        in.custom_text = session->no_custom_rules ? nullptr : &session->dru_text;
        in.project_name = effective_project_name(session->project_name, session->source_name);
        in.custom_rules_name = effective_custom_name(session->custom_rules_name, session->source_name);
        in.no_project = session->no_project;
        in.all_track_errors = session->all_track_errors;
        in.keep_nets = session->keep_nets;
        in.no_creepage = session->no_creepage;
        in.creepage_kicad = session->creepage_kicad;
        in.threads = session->threads;

        hd::CheckOutput res = hd::run_checked_board(reader.board, in, &reader, &edits, &timing.stages);
        session->has_pending_edits = false;
        session->rules_dirty = false;

        timing.total = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
        hd::ReportTiming* report_timing = session->emit_timing ? &timing : nullptr;
        std::ostringstream os;
        os.exceptions(std::ios::badbit | std::ios::failbit);
        hd::write_json(os, reader.board, res.rules, res.drc, session->source_name, report_timing,
                       session->emit_timing, !res.incomplete);
        const std::string json = os.str();
        char* buf = dup_cstr(json);
        if (!buf) {
            session->last_error = "out of memory";
            return HD_ERR_INTERNAL;
        }
        *out_json = buf;
        if (out_len) *out_len = json.size();
        if (res.exit_code == hd::kExitViolations) return HD_VIOLATIONS;
        if (res.exit_code == hd::kExitIncomplete) return HD_INCOMPLETE;
        return HD_OK;
    } catch (...) {
        reader.cache.reset();
        session->rules_dirty = true;
        return translate_exception(session, nullptr);
    }
}

HD_API const char* hd_session_last_error(const hd_session* session) noexcept {
    return session ? session->last_error : "";
}

HD_API void hd_session_close(hd_session* session) noexcept { delete session; }

HD_API void hd_free(void* ptr) noexcept { std::free(ptr); }

}  // extern "C"
