/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (C) 2026 Lee Farrand */
/* Pure C test program for include/hd/capi.h (Plan item 109).
 * Compiled strictly as C (C99 for static library, C11 for shared library).
 */
#if !defined(_WIN32)
#  define _POSIX_C_SOURCE 200809L
#endif

#include "hd/capi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <dirent.h>
#  include <pthread.h>
#  include <sys/types.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

static int g_failures = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                 \
            g_failures++;                                                                   \
            return 0;                                                                       \
        }                                                                                   \
    } while (0)

static char* read_file_all(const char* path, size_t* out_len) {
    FILE* f = fopen(path, "rb");
    char* buf = NULL;
    size_t cap = 0;
    size_t len = 0;
    if (out_len) *out_len = 0;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        long sz = ftell(f);
        if (sz >= 0) {
            cap = (size_t)sz;
            if (fseek(f, 0, SEEK_SET) != 0) {
                fclose(f);
                return NULL;
            }
            buf = (char*)malloc(cap + 1);
            if (!buf) {
                fclose(f);
                return NULL;
            }
            if (cap > 0) len = fread(buf, 1, cap, f);
            buf[len] = '\0';
            fclose(f);
            if (out_len) *out_len = len;
            return buf;
        }
    }
    fclose(f);
    return NULL;
}

static int write_file_all(const char* path, const char* data, size_t len) {
    FILE* f = fopen(path, "wb");
    if (!f) return 0;
    if (len > 0 && fwrite(data, 1, len, f) != len) {
        fclose(f);
        return 0;
    }
    return fclose(f) == 0;
}

/* Remove run-dependent lines ("seconds", "threads", "timing") and CRs so two
 * reports can be compared byte-for-byte across CLI, C API, and thread counts.
 */
static char* normalize_report(const char* json) {
    size_t len = strlen(json);
    char* out = (char*)malloc(len + 1);
    size_t wi = 0;
    const char* p = json;
    if (!out) return NULL;
    while (*p != '\0') {
        const char* line = p;
        const char* nl = strchr(p, '\n');
        size_t line_len = nl ? (size_t)(nl - p) : strlen(p);
        int skip = 0;
        if (line_len >= 13 && memcmp(line, "  \"seconds\": ", 13) == 0) skip = 1;
        else if (line_len >= 13 && memcmp(line, "  \"threads\": ", 13) == 0) skip = 1;
        else if (line_len >= 12 && memcmp(line, "  \"timing\": ", 12) == 0) skip = 1;
        if (!skip) {
            size_t i;
            for (i = 0; i < line_len; ++i) {
                if (line[i] != '\r') out[wi++] = line[i];
            }
            if (nl) out[wi++] = '\n';
        }
        p = nl ? nl + 1 : line + line_len;
    }
    out[wi] = '\0';
    return out;
}

/* Run the hyperdrc CLI with --input <board> --report - -q --threads 1 and capture stdout. */
static int run_cli_report(const char* cli_bin, const char* board_path, int* out_exit, char** out_stdout) {
    *out_exit = -1;
    *out_stdout = NULL;
#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa;
    HANDLE rd = NULL, wr = NULL;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char cmd[4096];
    char* buf = NULL;
    size_t cap = 4096, len = 0;
    DWORD got = 0, code = 1;
    int n;

    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return 0;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    n = _snprintf(cmd, sizeof(cmd), "\"%s\" --input \"%s\" --report - -q --threads 1", cli_bin, board_path);
    if (n < 0 || (size_t)n >= sizeof(cmd)) {
        CloseHandle(rd);
        CloseHandle(wr);
        return 0;
    }

    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    memset(&pi, 0, sizeof(pi));

    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(rd);
        CloseHandle(wr);
        return 0;
    }
    CloseHandle(wr);

    buf = (char*)malloc(cap);
    if (!buf) {
        CloseHandle(rd);
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        return 0;
    }
    while (ReadFile(rd, buf + len, (DWORD)(cap - len - 1), &got, NULL) && got > 0) {
        len += (size_t)got;
        if (cap - len < 1024) {
            char* next;
            cap *= 2;
            next = (char*)realloc(buf, cap);
            if (!next) {
                free(buf);
                CloseHandle(rd);
                WaitForSingleObject(pi.hProcess, INFINITE);
                CloseHandle(pi.hProcess);
                CloseHandle(pi.hThread);
                return 0;
            }
            buf = next;
        }
    }
    buf[len] = '\0';
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    *out_exit = (int)code;
    *out_stdout = buf;
    return 1;
#else
    int fds[2];
    pid_t pid;
    char* buf = NULL;
    size_t cap = 4096, len = 0;
    ssize_t n;
    int status = 0;

    if (pipe(fds) != 0) return 0;
    pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return 0;
    }
    if (pid == 0) {
        char* argv[9];
        close(fds[0]);
        if (dup2(fds[1], STDOUT_FILENO) < 0) _exit(127);
        close(fds[1]);
        argv[0] = (char*)cli_bin;
        argv[1] = (char*)"--input";
        argv[2] = (char*)board_path;
        argv[3] = (char*)"--report";
        argv[4] = (char*)"-";
        argv[5] = (char*)"-q";
        argv[6] = (char*)"--threads";
        argv[7] = (char*)"1";
        argv[8] = NULL;
        execv(cli_bin, argv);
        _exit(127);
    }
    close(fds[1]);
    buf = (char*)malloc(cap);
    if (!buf) {
        close(fds[0]);
        waitpid(pid, &status, 0);
        return 0;
    }
    while ((n = read(fds[0], buf + len, cap - len - 1)) > 0) {
        len += (size_t)n;
        if (cap - len < 1024) {
            char* next;
            cap *= 2;
            next = (char*)realloc(buf, cap);
            if (!next) {
                free(buf);
                close(fds[0]);
                waitpid(pid, &status, 0);
                return 0;
            }
            buf = next;
        }
    }
    buf[len] = '\0';
    close(fds[0]);
    if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status)) {
        free(buf);
        return 0;
    }
    *out_exit = WEXITSTATUS(status);
    *out_stdout = buf;
    return 1;
#endif
}

static const char* kCleanBoard =
    "(kicad_pcb (version 20241229)\n"
    "  (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal) (25 \"Edge.Cuts\" user))\n"
    "  (net 0 \"\") (net 1 \"A\") (net 2 \"B\")\n"
    "  (gr_rect (start 0 0) (end 20 20) (stroke (width 0.05)) (fill no) (layer \"Edge.Cuts\") (uuid \"00000000-0000-0000-0000-000000000001\"))\n"
    "  (segment (start 2 4) (end 8 4) (width 0.25) (layer \"F.Cu\") (net 1) (uuid \"00000000-0000-0000-0000-000000000002\"))\n"
    "  (segment (start 2 10) (end 8 10) (width 0.25) (layer \"F.Cu\") (net 2) (uuid \"00000000-0000-0000-0000-000000000003\"))\n"
    "  (footprint \"R\" (layer \"F.Cu\") (at 2 4) (uuid \"00000000-0000-0000-0000-000000000004\")\n"
    "    (pad \"1\" smd rect (at 0 0) (size 0.8 0.8) (layers \"F.Cu\") (net 1 \"A\") (uuid \"00000000-0000-0000-0000-000000000005\"))\n"
    "    (pad \"2\" smd rect (at 6 0) (size 0.8 0.8) (layers \"F.Cu\") (net 1 \"A\") (uuid \"00000000-0000-0000-0000-000000000006\")))\n"
    "  (footprint \"R2\" (layer \"F.Cu\") (at 2 10) (uuid \"00000000-0000-0000-0000-000000000007\")\n"
    "    (pad \"1\" smd rect (at 0 0) (size 0.8 0.8) (layers \"F.Cu\") (net 2 \"B\") (uuid \"00000000-0000-0000-0000-000000000008\"))\n"
    "    (pad \"2\" smd rect (at 6 0) (size 0.8 0.8) (layers \"F.Cu\") (net 2 \"B\") (uuid \"00000000-0000-0000-0000-000000000009\")))\n"
    ")\n";

static const char* kViolatingBoard =
    "(kicad_pcb (version 20241229)\n"
    "  (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal) (25 \"Edge.Cuts\" user))\n"
    "  (net 0 \"\") (net 1 \"A\") (net 2 \"B\")\n"
    "  (gr_rect (start 0 0) (end 20 20) (stroke (width 0.05)) (fill no) (layer \"Edge.Cuts\") (uuid \"00000000-0000-0000-0000-000000000001\"))\n"
    "  (segment (start 2 4) (end 8 4) (width 0.25) (layer \"F.Cu\") (net 1) (uuid \"00000000-0000-0000-0000-000000000002\"))\n"
    "  (segment (start 2 4.6) (end 8 4.6) (width 0.25) (layer \"F.Cu\") (net 2) (uuid \"00000000-0000-0000-0000-000000000003\"))\n"
    "  (footprint \"R\" (layer \"F.Cu\") (at 2 4) (uuid \"00000000-0000-0000-0000-000000000004\")\n"
    "    (pad \"1\" smd rect (at 0 0) (size 0.8 0.8) (layers \"F.Cu\") (net 1 \"A\") (uuid \"00000000-0000-0000-0000-000000000005\"))\n"
    "    (pad \"2\" smd rect (at 6 0) (size 0.8 0.8) (layers \"F.Cu\") (net 1 \"A\") (uuid \"00000000-0000-0000-0000-000000000006\")))\n"
    "  (footprint \"R2\" (layer \"F.Cu\") (at 2 10) (uuid \"00000000-0000-0000-0000-000000000007\")\n"
    "    (pad \"1\" smd rect (at 0 0) (size 0.8 0.8) (layers \"F.Cu\") (net 2 \"B\") (uuid \"00000000-0000-0000-0000-000000000008\"))\n"
    "    (pad \"2\" smd rect (at 6 0) (size 0.8 0.8) (layers \"F.Cu\") (net 2 \"B\") (uuid \"00000000-0000-0000-0000-000000000009\")))\n"
    ")\n";

static const char* kProject =
    "{\n"
    "  \"board\": {\"design_settings\": {\"rules\": {\"min_clearance\": 0.2, \"min_track_width\": 0.15}}},\n"
    "  \"net_settings\": {\"classes\": [{\"name\": \"Default\", \"clearance\": 0.2, \"track_width\": 0.2}]}\n"
    "}\n";

static const char* kStrictDru =
    "(version 1)\n"
    "(rule wide (constraint track_width (min 0.5mm)))\n";

static int test_basics_and_errors(void) {
    hd_options opt;
    hd_session* s = NULL;
    char* err = NULL;
    char* json = NULL;
    size_t len = 0;
    hd_status st;

    CHECK(hd_version() != NULL && strlen(hd_version()) > 0);
    hd_options_init(NULL);
    hd_options_init(&opt);
    CHECK(opt.threads == 0 && opt.source_name == NULL && opt.emit_timing == 0);
    hd_session_close(NULL);
    hd_free(NULL);
    CHECK(strcmp(hd_session_last_error(NULL), "") == 0);

    /* Invalid open arguments */
    st = hd_session_open(kCleanBoard, strlen(kCleanBoard), NULL, 0, NULL, 0, NULL, NULL, &err);
    CHECK(st == HD_ERR_INVALID && err != NULL && strlen(err) > 0);
    hd_free(err);

    st = hd_session_open(NULL, 0, NULL, 0, NULL, 0, NULL, &s, &err);
    CHECK(st == HD_ERR_INVALID && s == NULL && err != NULL);
    hd_free(err);

    hd_options_init(&opt);
    opt.threads = -1;
    st = hd_session_open(kCleanBoard, strlen(kCleanBoard), NULL, 0, NULL, 0, &opt, &s, &err);
    CHECK(st == HD_ERR_INVALID && s == NULL && err != NULL);
    hd_free(err);

    opt.threads = 2000;
    st = hd_session_open(kCleanBoard, strlen(kCleanBoard), NULL, 0, NULL, 0, &opt, &s, &err);
    CHECK(st == HD_ERR_INVALID && s == NULL && err != NULL);
    hd_free(err);

    /* Malformed board text */
    st = hd_session_open("(kicad_pcb (", 12, NULL, 0, NULL, 0, NULL, &s, &err);
    CHECK(st == HD_ERR_PARSE && s == NULL && err != NULL && strlen(err) > 0);
    hd_free(err);

    /* Malformed project JSON */
    st = hd_session_open(kCleanBoard, strlen(kCleanBoard), "{bad", 4, NULL, 0, NULL, &s, &err);
    CHECK(st == HD_ERR_PARSE && s == NULL && err != NULL && strlen(err) > 0);
    hd_free(err);

    /* Malformed project JSON ignored when no_project=1; enabling project later rejects safely */
    hd_options_init(&opt);
    opt.no_project = 1;
    st = hd_session_open(kCleanBoard, strlen(kCleanBoard), "{bad", 4, NULL, 0, &opt, &s, &err);
    CHECK(st == HD_OK && s != NULL && err == NULL);
    opt.no_project = 0;
    st = hd_session_set_options(s, &opt);
    CHECK(st == HD_ERR_PARSE && strlen(hd_session_last_error(s)) > 0);
    /* Previous valid options (no_project=1) remain active */
    st = hd_session_check(s, &json, &len);
    CHECK(st == HD_OK && json != NULL && len == strlen(json));
    hd_free(json);
    hd_session_close(s);

    /* Malformed .kicad_dru opens cleanly, checks as HD_INCOMPLETE with custom_rules.errors */
    st = hd_session_open(kCleanBoard, strlen(kCleanBoard), kProject, strlen(kProject), "(bad)", 5, NULL, &s, &err);
    CHECK(st == HD_OK && s != NULL && err == NULL);
    st = hd_session_check(s, &json, &len);
    CHECK(st == HD_INCOMPLETE && json != NULL);
    CHECK(strstr(json, "\"complete\": false") != NULL);
    CHECK(strstr(json, "\"errors\": [\"") != NULL);
    hd_free(json);

    /* NULL session & invalid calls on open session */
    CHECK(hd_session_edit(NULL, kCleanBoard, strlen(kCleanBoard)) == HD_ERR_INVALID);
    CHECK(hd_session_set_rules(NULL, NULL, 0, NULL, 0) == HD_ERR_INVALID);
    CHECK(hd_session_set_options(NULL, NULL) == HD_ERR_INVALID);
    CHECK(hd_session_check(NULL, &json, &len) == HD_ERR_INVALID && json == NULL && len == 0);
    CHECK(hd_session_check(s, NULL, NULL) == HD_ERR_INVALID && strlen(hd_session_last_error(s)) > 0);
    CHECK(hd_session_edit(s, NULL, 0) == HD_ERR_INVALID && strlen(hd_session_last_error(s)) > 0);

    /* Bad set_rules keeps previous rules intact */
    CHECK(hd_session_set_rules(s, "{not json", 9, NULL, 0) == HD_ERR_PARSE);
    CHECK(strlen(hd_session_last_error(s)) > 0);

    /* Bad set_options keeps previous options intact */
    hd_options_init(&opt);
    opt.threads = 9999;
    CHECK(hd_session_set_options(s, &opt) == HD_ERR_INVALID);
    CHECK(strlen(hd_session_last_error(s)) > 0);

    /* Bad edit clears board; check fails until a valid edit recovers the session */
    CHECK(hd_session_edit(s, "(kicad_pcb (", 12) == HD_ERR_PARSE);
    CHECK(strlen(hd_session_last_error(s)) > 0);
    CHECK(hd_session_check(s, &json, &len) == HD_ERR_INVALID && json == NULL);
    CHECK(hd_session_set_rules(s, kProject, strlen(kProject), NULL, 0) == HD_OK);
    CHECK(hd_session_set_options(s, NULL) == HD_OK);
    CHECK(hd_session_edit(s, kCleanBoard, strlen(kCleanBoard)) == HD_OK);
    CHECK(hd_session_check(s, &json, &len) == HD_OK && json != NULL);
    hd_free(json);

    hd_session_close(s);
    return 1;
}

static int test_edits_rules_options_and_determinism(void) {
    hd_options opt;
    hd_session* s = NULL;
    hd_session* fresh = NULL;
    char* err = NULL;
    char* j1 = NULL;
    char* j2 = NULL;
    char* n1 = NULL;
    char* n2 = NULL;
    hd_status st;

    hd_options_init(&opt);
    opt.source_name = "mem.kicad_pcb";
    opt.project_name = "mem.kicad_pro";
    opt.custom_rules_name = "mem.kicad_dru";
    opt.threads = 1;

    st = hd_session_open(kCleanBoard, strlen(kCleanBoard), kProject, strlen(kProject), NULL, 0, &opt, &s, &err);
    CHECK(st == HD_OK && s != NULL && err == NULL);

    /* Repeat check without edit must produce identical normalized JSON (no duplicate notes) */
    CHECK(hd_session_check(s, &j1, NULL) == HD_OK && j1 != NULL);
    CHECK(hd_session_check(s, &j2, NULL) == HD_OK && j2 != NULL);
    n1 = normalize_report(j1);
    n2 = normalize_report(j2);
    CHECK(n1 != NULL && n2 != NULL && strcmp(n1, n2) == 0);
    free(n1);
    free(n2);
    hd_free(j1);
    hd_free(j2);

    /* Apply edit introducing violations */
    CHECK(hd_session_edit(s, kViolatingBoard, strlen(kViolatingBoard)) == HD_OK);
    CHECK(hd_session_check(s, &j1, NULL) == HD_VIOLATIONS && j1 != NULL);

    /* Compare 1 thread vs 8 threads for byte-identical normalized JSON */
    opt.threads = 8;
    CHECK(hd_session_set_options(s, &opt) == HD_OK);
    CHECK(hd_session_check(s, &j2, NULL) == HD_VIOLATIONS && j2 != NULL);
    n1 = normalize_report(j1);
    n2 = normalize_report(j2);
    CHECK(n1 != NULL && n2 != NULL && strcmp(n1, n2) == 0);
    free(n1);
    free(n2);
    hd_free(j1);
    hd_free(j2);

    /* Two consecutive edits before check() must still match a fresh session */
    CHECK(hd_session_edit(s, kCleanBoard, strlen(kCleanBoard)) == HD_OK);
    CHECK(hd_session_edit(s, kViolatingBoard, strlen(kViolatingBoard)) == HD_OK);
    CHECK(hd_session_check(s, &j1, NULL) == HD_VIOLATIONS && j1 != NULL);

    CHECK(hd_session_open(kViolatingBoard, strlen(kViolatingBoard), kProject, strlen(kProject), NULL, 0, &opt, &fresh, &err) == HD_OK);
    CHECK(hd_session_check(fresh, &j2, NULL) == HD_VIOLATIONS && j2 != NULL);
    n1 = normalize_report(j1);
    n2 = normalize_report(j2);
    CHECK(n1 != NULL && n2 != NULL && strcmp(n1, n2) == 0);
    free(n1);
    free(n2);
    hd_free(j1);
    hd_free(j2);
    hd_session_close(fresh);

    /* Updating rules via set_rules triggers full re-check with new custom rule */
    CHECK(hd_session_edit(s, kCleanBoard, strlen(kCleanBoard)) == HD_OK);
    CHECK(hd_session_check(s, &j1, NULL) == HD_OK && j1 != NULL);
    hd_free(j1);

    CHECK(hd_session_set_rules(s, kProject, strlen(kProject), kStrictDru, strlen(kStrictDru)) == HD_OK);
    CHECK(hd_session_check(s, &j1, NULL) == HD_VIOLATIONS && j1 != NULL);
    CHECK(strstr(j1, "\"track_width\"") != NULL);
    hd_free(j1);

    /* The rule changed but the caller did not submit the board again. */
    {
        const char* ban = "(version 1) (rule edge (layer Edge.Cuts) (constraint disallow graphic))";
        CHECK(hd_session_set_rules(s, kProject, strlen(kProject), ban, strlen(ban)) == HD_OK);
        CHECK(hd_session_check(s, &j1, NULL) == HD_VIOLATIONS && j1 != NULL);
        CHECK(strstr(j1, "\"type\": \"items_not_allowed\"") != NULL);
        hd_free(j1);
        CHECK(hd_session_set_rules(s, kProject, strlen(kProject), kStrictDru, strlen(kStrictDru)) == HD_OK);
    }

    /* Timing option emits "timing" object; no_custom_rules disables strict rule */
    opt.emit_timing = 1;
    opt.no_custom_rules = 1;
    opt.all_track_errors = 1;
    opt.keep_nets = 1;
    opt.no_creepage = 1;
    opt.creepage_kicad = 1;
    CHECK(hd_session_set_options(s, &opt) == HD_OK);
    CHECK(hd_session_check(s, &j1, NULL) == HD_OK && j1 != NULL);
    CHECK(strstr(j1, "\"timing\": {") != NULL);
    hd_free(j1);

    /* Minimal board (plain-reader fallback) checked twice without editing must stay valid */
    CHECK(hd_session_edit(s, "(kicad_pcb)", 11) == HD_OK);
    CHECK(hd_session_check(s, &j1, NULL) == HD_VIOLATIONS && j1 != NULL);
    CHECK(hd_session_check(s, &j2, NULL) == HD_VIOLATIONS && j2 != NULL);
    n1 = normalize_report(j1);
    n2 = normalize_report(j2);
    CHECK(n1 != NULL && n2 != NULL && strcmp(n1, n2) == 0);
    free(n1);
    free(n2);
    hd_free(j1);
    hd_free(j2);

    hd_session_close(s);
    return 1;
}

typedef struct thread_work {
    const char* name;
    const char* board_a;
    const char* board_b;
    const char* project;
    const char* dru;
    int iterations;
    int ok;
} thread_work;

static void run_thread_worker(thread_work* w) {
    hd_options opt;
    hd_session* s = NULL;
    char* err = NULL;
    char* ref_a = NULL;
    char* ref_b = NULL;
    int i;

    w->ok = 0;
    hd_options_init(&opt);
    opt.source_name = w->name;
    opt.threads = 2;

    if (hd_session_open(w->board_a, strlen(w->board_a), w->project, w->project ? strlen(w->project) : 0,
                        w->dru, w->dru ? strlen(w->dru) : 0, &opt, &s, &err) != HD_OK) {
        hd_free(err);
        return;
    }

    for (i = 0; i < w->iterations; ++i) {
        const char* cur = (i % 2 == 0) ? w->board_a : w->board_b;
        char* json = NULL;
        char* norm = NULL;
        hd_status st;
        if (i > 0 && hd_session_edit(s, cur, strlen(cur)) != HD_OK) {
            hd_session_close(s);
            free(ref_a);
            free(ref_b);
            return;
        }
        st = hd_session_check(s, &json, NULL);
        if (st < 0 || !json) {
            hd_free(json);
            hd_session_close(s);
            free(ref_a);
            free(ref_b);
            return;
        }
        norm = normalize_report(json);
        hd_free(json);
        if (!norm) {
            hd_session_close(s);
            free(ref_a);
            free(ref_b);
            return;
        }
        if (i % 2 == 0) {
            if (!ref_a) ref_a = norm;
            else {
                int eq = strcmp(ref_a, norm) == 0;
                free(norm);
                if (!eq) {
                    hd_session_close(s);
                    free(ref_a);
                    free(ref_b);
                    return;
                }
            }
        } else {
            if (!ref_b) ref_b = norm;
            else {
                int eq = strcmp(ref_b, norm) == 0;
                free(norm);
                if (!eq) {
                    hd_session_close(s);
                    free(ref_a);
                    free(ref_b);
                    return;
                }
            }
        }
    }

    hd_session_close(s);
    free(ref_a);
    free(ref_b);
    w->ok = 1;
}

#if defined(_WIN32)
static DWORD WINAPI win_thread_entry(LPVOID arg) {
    run_thread_worker((thread_work*)arg);
    return 0;
}
#else
static void* posix_thread_entry(void* arg) {
    run_thread_worker((thread_work*)arg);
    return NULL;
}
#endif

static int test_concurrent_sessions(void) {
    thread_work w1;
    thread_work w2;

    w1.name = "thread_a.kicad_pcb";
    w1.board_a = kCleanBoard;
    w1.board_b = kViolatingBoard;
    w1.project = kProject;
    w1.dru = NULL;
    w1.iterations = 8;
    w1.ok = 0;

    w2.name = "thread_b.kicad_pcb";
    w2.board_a = kViolatingBoard;
    w2.board_b = kCleanBoard;
    w2.project = kProject;
    w2.dru = kStrictDru;
    w2.iterations = 8;
    w2.ok = 0;

#if defined(_WIN32)
    {
        HANDLE t1 = CreateThread(NULL, 0, win_thread_entry, &w1, 0, NULL);
        HANDLE t2 = CreateThread(NULL, 0, win_thread_entry, &w2, 0, NULL);
        CHECK(t1 != NULL && t2 != NULL);
        WaitForSingleObject(t1, INFINITE);
        WaitForSingleObject(t2, INFINITE);
        CloseHandle(t1);
        CloseHandle(t2);
    }
#else
    {
        pthread_t t1, t2;
        CHECK(pthread_create(&t1, NULL, posix_thread_entry, &w1) == 0);
        CHECK(pthread_create(&t2, NULL, posix_thread_entry, &w2) == 0);
        CHECK(pthread_join(t1, NULL) == 0);
        CHECK(pthread_join(t2, NULL) == 0);
    }
#endif

    CHECK(w1.ok == 1);
    CHECK(w2.ok == 1);
    return 1;
}

static int compare_one_fixture(const char* cli_bin, const char* pcb_path) {
    size_t path_len = strlen(pcb_path);
    char* pro_path = NULL;
    char* dru_path = NULL;
    char* pcb = NULL;
    char* pro = NULL;
    char* dru = NULL;
    size_t pcb_len = 0, pro_len = 0, dru_len = 0;
    hd_options opt;
    hd_session* s = NULL;
    char* err = NULL;
    char* capi_json = NULL;
    char* cli_json = NULL;
    char* norm_capi = NULL;
    char* norm_cli = NULL;
    int cli_exit = -1;
    hd_status st;
    int ok = 0;

    if (path_len < 10) return 0;
    pro_path = (char*)malloc(path_len + 1);
    dru_path = (char*)malloc(path_len + 1);
    if (!pro_path || !dru_path) goto cleanup;
    memcpy(pro_path, pcb_path, path_len - 10);
    memcpy(pro_path + path_len - 10, ".kicad_pro", 11);
    memcpy(dru_path, pcb_path, path_len - 10);
    memcpy(dru_path + path_len - 10, ".kicad_dru", 11);

    pcb = read_file_all(pcb_path, &pcb_len);
    pro = read_file_all(pro_path, &pro_len);
    dru = read_file_all(dru_path, &dru_len);
    if (!pcb) {
        fprintf(stderr, "FAIL: cannot read %s\n", pcb_path);
        goto cleanup;
    }

    if (!run_cli_report(cli_bin, pcb_path, &cli_exit, &cli_json)) {
        fprintf(stderr, "FAIL: cli failed to run on %s\n", pcb_path);
        goto cleanup;
    }

    hd_options_init(&opt);
    opt.source_name = pcb_path;
    opt.threads = 1;
    st = hd_session_open(pcb, pcb_len, pro, pro_len, dru, dru_len, &opt, &s, &err);
    if (st != HD_OK || !s) {
        fprintf(stderr, "FAIL: hd_session_open failed on %s: %s\n", pcb_path, err ? err : "");
        goto cleanup;
    }
    st = hd_session_check(s, &capi_json, NULL);
    if ((int)st != cli_exit || !capi_json) {
        fprintf(stderr, "FAIL: exit mismatch on %s: capi=%d cli=%d\n", pcb_path, (int)st, cli_exit);
        goto cleanup;
    }

    norm_capi = normalize_report(capi_json);
    norm_cli = normalize_report(cli_json);
    if (!norm_capi || !norm_cli || strcmp(norm_capi, norm_cli) != 0) {
        fprintf(stderr, "FAIL: report mismatch on %s\n", pcb_path);
        goto cleanup;
    }
    ok = 1;

cleanup:
    free(norm_capi);
    free(norm_cli);
    hd_free(capi_json);
    free(cli_json);
    hd_free(err);
    hd_session_close(s);
    free(pcb);
    free(pro);
    free(dru);
    free(pro_path);
    free(dru_path);
    if (!ok) g_failures++;
    return ok;
}

static int test_all_fixtures_and_edit_cli_parity(const char* cli_bin, const char* fixture_dir) {
    int count = 0;
#if defined(_WIN32)
    char pattern[2048];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int n = _snprintf(pattern, sizeof(pattern), "%s\\*.kicad_pcb", fixture_dir);
    CHECK(n > 0 && (size_t)n < sizeof(pattern));
    h = FindFirstFileA(pattern, &fd);
    CHECK(h != INVALID_HANDLE_VALUE);
    do {
        char full[2048];
        int fn = _snprintf(full, sizeof(full), "%s\\%s", fixture_dir, fd.cFileName);
        if (fn <= 0 || (size_t)fn >= sizeof(full) || !compare_one_fixture(cli_bin, full)) {
            FindClose(h);
            return 0;
        }
        count++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR* dir = opendir(fixture_dir);
    struct dirent* ent;
    CHECK(dir != NULL);
    while ((ent = readdir(dir)) != NULL) {
        size_t nlen = strlen(ent->d_name);
        if (nlen > 10 && strcmp(ent->d_name + nlen - 10, ".kicad_pcb") == 0) {
            char full[2048];
            int fn = snprintf(full, sizeof(full), "%s/%s", fixture_dir, ent->d_name);
            if (fn <= 0 || (size_t)fn >= sizeof(full) || !compare_one_fixture(cli_bin, full)) {
                closedir(dir);
                return 0;
            }
            count++;
        }
    }
    closedir(dir);
#endif
    CHECK(count >= 69);

    /* Repeat check without edit on a board with filled zones keeps identical results. */
    {
        static const char kZoneBoard[] =
            "(kicad_pcb (version 20241229)\n"
            "  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (44 \"Edge.Cuts\" user))\n"
            "  (net 0 \"\") (net 1 \"A\") (net 2 \"B\")\n"
            "  (gr_rect (start 0 0) (end 20 20) (stroke (width 0.05)) (fill no) (layer \"Edge.Cuts\") (uuid \"e0\"))\n"
            "  (zone (net 1) (net_name \"A\") (layer \"F.Cu\") (uuid \"z0\") (hatch edge 0.5)\n"
            "    (connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no)\n"
            "    (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))\n"
            "    (polygon (pts (xy 2 2) (xy 10 2) (xy 10 10) (xy 2 10)))\n"
            "    (filled_polygon (layer \"F.Cu\") (pts (xy 2 2) (xy 10 2) (xy 10 10) (xy 2 10))))\n"
            "  (segment (start 5 5) (end 8 5) (width 0.25) (layer \"F.Cu\") (net 2) (uuid \"t0\"))\n"
            ")\n";
        hd_options zopt;
        hd_session* zs = NULL;
        char* zerr = NULL;
        char* j1 = NULL;
        char* j2 = NULL;
        char* n1 = NULL;
        char* n2 = NULL;

        hd_options_init(&zopt);
        zopt.threads = 1;
        zopt.no_project = 1;
        zopt.no_custom_rules = 1;
        CHECK(hd_session_open(kZoneBoard, strlen(kZoneBoard), NULL, 0, NULL, 0, &zopt, &zs, &zerr) == HD_OK);
        CHECK(hd_session_check(zs, &j1, NULL) == HD_VIOLATIONS && j1 != NULL);
        CHECK(hd_session_check(zs, &j2, NULL) == HD_VIOLATIONS && j2 != NULL);
        n1 = normalize_report(j1);
        n2 = normalize_report(j2);
        CHECK(n1 != NULL && n2 != NULL && strcmp(n1, n2) == 0);
        free(n1);
        free(n2);
        hd_free(j1);
        hd_free(j2);
        hd_session_close(zs);
    }

    /* Edit sequence through one open C API session matches fresh CLI runs byte-for-byte. */
    {
        char tmp_pcb[1024];
        char tmp_pro[1024];
        const char* seq[3];
        hd_options opt;
        hd_session* s = NULL;
        char* err = NULL;
        int i;

        seq[0] = kCleanBoard;
        seq[1] = kViolatingBoard;
        seq[2] = kCleanBoard;
#if defined(_WIN32)
        {
            char tmp_dir[512];
            DWORD tid = GetCurrentThreadId();
            DWORD pid = GetCurrentProcessId();
            CHECK(GetTempPathA((DWORD)sizeof(tmp_dir), tmp_dir) > 0);
            _snprintf(tmp_pcb, sizeof(tmp_pcb), "%shd_capi_%lu_%lu.kicad_pcb", tmp_dir, (unsigned long)pid, (unsigned long)tid);
            _snprintf(tmp_pro, sizeof(tmp_pro), "%shd_capi_%lu_%lu.kicad_pro", tmp_dir, (unsigned long)pid, (unsigned long)tid);
        }
#else
        snprintf(tmp_pcb, sizeof(tmp_pcb), "/tmp/hd_capi_%ld.kicad_pcb", (long)getpid());
        snprintf(tmp_pro, sizeof(tmp_pro), "/tmp/hd_capi_%ld.kicad_pro", (long)getpid());
#endif
        CHECK(write_file_all(tmp_pro, kProject, strlen(kProject)));
        hd_options_init(&opt);
        opt.source_name = tmp_pcb;
        opt.threads = 1;
        CHECK(hd_session_open(seq[0], strlen(seq[0]), kProject, strlen(kProject), NULL, 0, &opt, &s, &err) == HD_OK);

        for (i = 0; i < 3; ++i) {
            char* capi_json = NULL;
            char* cli_json = NULL;
            char* nc = NULL;
            char* nl = NULL;
            int cli_exit = -1;
            hd_status st;

            if (i > 0) CHECK(hd_session_edit(s, seq[i], strlen(seq[i])) == HD_OK);
            CHECK(write_file_all(tmp_pcb, seq[i], strlen(seq[i])));
            CHECK(run_cli_report(cli_bin, tmp_pcb, &cli_exit, &cli_json));
            st = hd_session_check(s, &capi_json, NULL);
            CHECK((int)st == cli_exit && capi_json != NULL);
            nc = normalize_report(capi_json);
            nl = normalize_report(cli_json);
            CHECK(nc != NULL && nl != NULL && strcmp(nc, nl) == 0);
            free(nc);
            free(nl);
            hd_free(capi_json);
            free(cli_json);
        }
        hd_session_close(s);
        remove(tmp_pcb);
        remove(tmp_pro);
    }

    printf("test_capi: verified %d fixture boards + 3-step edit sequence against CLI\n", count);
    return 1;
}

static int test_exclusions_status_codes(void) {
    static const char kNoDanglingProj[] =
        "{\"board\":{\"design_settings\":{\"rule_severities\":{\"track_dangling\":\"ignore\",\"invalid_outline\":\"ignore\"}}},"
        "\"net_settings\":{\"classes\":[{\"name\":\"Default\",\"clearance\":0.2}]}}";
    static const char kExclBoard[] =
        "(kicad_pcb (version 20241229)\n"
        "  (layers (0 \"F.Cu\" signal))\n"
        "  (net 1 \"A\") (net 2 \"B\")\n"
        "  (segment (start 0 0) (end 10 0) (width 0.25) (layer \"F.Cu\") (net 1) (uuid \"a1\"))\n"
        "  (segment (start 0 0.4) (end 10 0.4) (width 0.25) (layer \"F.Cu\") (net 2) (uuid \"b1\"))\n"
        ")\n";
    static const char kExclIncompleteBoard[] =
        "(kicad_pcb (version 20241229)\n"
        "  (layers (0 \"F.Cu\" signal))\n"
        "  (net 1 \"A\") (net 2 \"B\")\n"
        "  (segment (start 0 0) (end 10 0) (width 0.25) (layer \"F.Cu\") (net 1) (uuid \"a1\"))\n"
        "  (segment (start 0 0.4) (end 10 0.4) (width 0.25) (layer \"F.Cu\") (net 2) (uuid \"b1\"))\n"
        "  (zone (net 1) (net_name \"A\") (layer \"F.Cu\") (uuid \"z1\")\n"
        "    (polygon (pts (xy 20 0) (xy 25 0) (xy 25 5) (xy 20 5))))\n"
        ")\n";
    static const char kMixedBoard[] =
        "(kicad_pcb (version 20241229)\n"
        "  (layers (0 \"F.Cu\" signal))\n"
        "  (net 1 \"A\") (net 2 \"B\") (net 3 \"C\") (net 4 \"D\")\n"
        "  (segment (start 0 0) (end 10 0) (width 0.25) (layer \"F.Cu\") (net 1) (uuid \"a1\"))\n"
        "  (segment (start 0 0.4) (end 10 0.4) (width 0.25) (layer \"F.Cu\") (net 2) (uuid \"b1\"))\n"
        "  (segment (start 0 5) (end 10 5) (width 0.25) (layer \"F.Cu\") (net 3) (uuid \"c1\"))\n"
        "  (segment (start 0 5.4) (end 10 5.4) (width 0.25) (layer \"F.Cu\") (net 4) (uuid \"d1\"))\n"
        ")\n";
    static const char kExclDru[] =
        "(version 1)\n"
        "(rule accept (severity exclusion) (condition \"A.NetName == 'A' || B.NetName == 'A'\") "
        "(constraint clearance (min 0.2mm)))\n";
    hd_options opt;
    hd_session* s = NULL;
    char* err = NULL;
    char* json = NULL;

    hd_options_init(&opt);
    opt.threads = 1;
    CHECK(hd_session_open(kExclBoard, strlen(kExclBoard), kNoDanglingProj, strlen(kNoDanglingProj),
                          kExclDru, strlen(kExclDru), &opt, &s, &err) == HD_OK && s != NULL);
    /* Excluded-only clean -> HD_OK with empty counts and exclusion finding in JSON */
    CHECK(hd_session_check(s, &json, NULL) == HD_OK && json != NULL);
    CHECK(strstr(json, "\"complete\": true") != NULL);
    CHECK(strstr(json, "\"counts\": {}") != NULL);
    CHECK(strstr(json, "\"excluded\": true") != NULL);
    hd_free(json);
    json = NULL;

    /* Excluded-only incomplete -> HD_INCOMPLETE with empty counts */
    CHECK(hd_session_edit(s, kExclIncompleteBoard, strlen(kExclIncompleteBoard)) == HD_OK);
    CHECK(hd_session_check(s, &json, NULL) == HD_INCOMPLETE && json != NULL);
    CHECK(strstr(json, "\"complete\": false") != NULL);
    CHECK(strstr(json, "\"counts\": {}") != NULL);
    CHECK(strstr(json, "\"excluded\": true") != NULL);
    hd_free(json);
    json = NULL;

    /* Mixed active + excluded -> HD_VIOLATIONS with active count only */
    CHECK(hd_session_edit(s, kMixedBoard, strlen(kMixedBoard)) == HD_OK);
    CHECK(hd_session_check(s, &json, NULL) == HD_VIOLATIONS && json != NULL);
    CHECK(strstr(json, "\"counts\": {\"clearance\": 1}") != NULL);
    CHECK(strstr(json, "\"excluded\": true") != NULL);
    hd_free(json);
    hd_session_close(s);
    return 1;
}

int main(void) {
    const char* cli_bin = getenv("HD_CLI_BIN");
    const char* fixture_dir = getenv("HD_FIXTURE_DIR");

    if (!test_basics_and_errors()) return 1;
    if (!test_edits_rules_options_and_determinism()) return 1;
    if (!test_exclusions_status_codes()) return 1;

    /* Run CLI subprocess comparisons before creating worker threads (POSIX fork safety). */
    if (cli_bin && cli_bin[0] != '\0' && fixture_dir && fixture_dir[0] != '\0') {
        if (!test_all_fixtures_and_edit_cli_parity(cli_bin, fixture_dir)) return 1;
    }

    if (!test_concurrent_sessions()) return 1;
    return g_failures == 0 ? 0 : 1;
}
