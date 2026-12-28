/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (C) 2026 Lee Farrand */
#ifndef HD_CAPI_H
#define HD_CAPI_H

#include <stddef.h>

#if defined(_WIN32) || defined(__CYGWIN__)
#  if defined(HD_CAPI_STATIC)
#    define HD_API
#  elif defined(HD_CAPI_EXPORTS)
#    define HD_API __declspec(dllexport)
#  else
#    define HD_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  if defined(HD_CAPI_EXPORTS)
#    define HD_API __attribute__((visibility("default")))
#  else
#    define HD_API
#  endif
#else
#  define HD_API
#endif

#ifdef __cplusplus
#  define HD_NOEXCEPT noexcept
extern "C" {
#else
#  define HD_NOEXCEPT
#endif

/* Status codes returned by the HyperDRC C API.
 * Non-negative values match the CLI exit codes (0, 2, 3); negative values
 * report errors and never let C++ exceptions cross the C ABI boundary.
 */
typedef enum hd_status {
    HD_OK = 0,            /* Success; for check, no violations and check is complete. */
    HD_VIOLATIONS = 2,    /* Check succeeded and found one or more violations. */
    HD_INCOMPLETE = 3,    /* Check found no violations, but the board is not proven clean. */
    HD_ERR_INVALID = -1,  /* NULL handle, NULL required pointer, or out-of-range option. */
    HD_ERR_PARSE = -2,    /* Malformed board text or project JSON text. */
    HD_ERR_INTERNAL = -3  /* Allocation failure or unexpected internal error. */
} hd_status;

/* Session options. Initialize with hd_options_init(&opt) before modifying fields. */
typedef struct hd_options {
    const char* source_name;        /* Optional board name for JSON "source" (default ""). */
    const char* project_name;       /* Optional .kicad_pro label for notes (NULL derives from source_name). */
    const char* custom_rules_name;  /* Optional .kicad_dru filename for custom_rules.file/notes (NULL derives from source_name). */
    int threads;                    /* 0 = all hardware threads, else 1..1024. */
    int no_project;                 /* Non-zero: ignore project text and omit the missing-project note. */
    int no_custom_rules;            /* Non-zero: ignore custom rule text. */
    int all_track_errors;           /* Non-zero: as CLI --all-track-errors. */
    int keep_nets;                  /* Non-zero: as CLI --keep-nets. */
    int no_creepage;                /* Non-zero: as CLI --no-creepage. */
    int creepage_kicad;             /* Non-zero: as CLI --creepage-kicad. */
    int emit_timing;                /* Non-zero: include "timing" object in the JSON report. */
} hd_options;

/* Opaque handle for an open board session.
 *
 * Thread safety: HyperDRC holds no global mutable state. Independent hd_session
 * handles may be opened, edited, checked, and closed concurrently on separate
 * threads. A single hd_session handle must not be used concurrently by two threads.
 */
typedef struct hd_session hd_session;

/* Return the HyperDRC version string (static lifetime, never NULL). */
HD_API const char* hd_version(void) HD_NOEXCEPT;

/* Fill *opt with default option values. NULL-safe (no-op if opt is NULL). */
HD_API void hd_options_init(hd_options* opt) HD_NOEXCEPT;

/* Open a board session from in-memory text.
 *
 * board_text / board_len: required .kicad_pcb text (need not be NUL-terminated).
 * project_text / project_len: optional .kicad_pro JSON text (pass NULL if absent).
 * dru_text / dru_len: optional .kicad_dru custom rules text (pass NULL if absent).
 * opt: optional settings (pass NULL for defaults).
 * out_session: required; receives the new handle on HD_OK, or NULL on error.
 * out_error: optional; if non-NULL, set to NULL on success or to a newly allocated
 *            NUL-terminated error message on error (free with hd_free).
 *            Remains NULL if the message cannot be allocated.
 *
 * Returns HD_OK on success, or a negative hd_status on error.
 */
HD_API hd_status hd_session_open(
    const char* board_text,
    size_t board_len,
    const char* project_text,
    size_t project_len,
    const char* dru_text,
    size_t dru_len,
    const hd_options* opt,
    hd_session** out_session,
    char** out_error) HD_NOEXCEPT;

/* Apply an edit by supplying updated .kicad_pcb text for an open session.
 * Unchanged parsed elements and DRC state are reused where possible.
 *
 * Returns HD_OK on success, or a negative hd_status on error (call
 * hd_session_last_error for details). If parsing fails, the session holds no
 * valid board until a later hd_session_edit succeeds.
 */
HD_API hd_status hd_session_edit(
    hd_session* session,
    const char* board_text,
    size_t board_len) HD_NOEXCEPT;

/* Replace the optional .kicad_pro and .kicad_dru texts on an open session.
 * Pass NULL to clear either text. If project JSON parsing fails, the previous
 * rules remain intact and HD_ERR_PARSE is returned.
 */
HD_API hd_status hd_session_set_rules(
    hd_session* session,
    const char* project_text,
    size_t project_len,
    const char* dru_text,
    size_t dru_len) HD_NOEXCEPT;

/* Update options on an open session (pass NULL to reset to defaults).
 * If validation fails, the previous options remain intact.
 */
HD_API hd_status hd_session_set_options(
    hd_session* session,
    const hd_options* opt) HD_NOEXCEPT;

/* Check the session's current board and produce the JSON report.
 *
 * out_json: required; set to a newly allocated NUL-terminated JSON string on
 *           HD_OK, HD_VIOLATIONS, or HD_INCOMPLETE (free with hd_free), or NULL
 *           on negative error return.
 * out_len: optional; receives the byte length of *out_json (excluding NUL).
 *
 * Returns HD_OK (0), HD_VIOLATIONS (2), HD_INCOMPLETE (3), or a negative error.
 */
HD_API hd_status hd_session_check(
    hd_session* session,
    char** out_json,
    size_t* out_len) HD_NOEXCEPT;

/* Return the last error message recorded on session, or "" if none or session is NULL.
 * Valid until the next call on the same session or hd_session_close(session).
 */
HD_API const char* hd_session_last_error(const hd_session* session) HD_NOEXCEPT;

/* Close a session and release all resources. NULL-safe. */
HD_API void hd_session_close(hd_session* session) HD_NOEXCEPT;

/* Free a heap buffer returned by hd_session_open (out_error) or hd_session_check
 * (out_json). Always use hd_free rather than free() so cross-DLL heaps stay safe.
 * NULL-safe.
 */
HD_API void hd_free(void* ptr) HD_NOEXCEPT;

#ifdef __cplusplus
}
#endif
#undef HD_NOEXCEPT

#endif /* HD_CAPI_H */
