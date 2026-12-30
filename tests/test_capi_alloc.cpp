// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// TSan supplies its own strong definitions of operator new and delete.
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define HD_TEST_TSAN
#endif
#endif

#if defined(HD_TEST_TSAN) || defined(__SANITIZE_THREAD__)
#include <cstdio>

int main() {
    std::puts("SKIP: TSan owns operator new and delete");
}
#else
#include "hd/capi.h"

#include <cstdlib>
#include <cstring>
#include <new>

namespace {
thread_local bool fail_allocations = false;

struct AllocationFailure : std::bad_alloc {
    // Force the copy of what() to allocate too, even with small string optimisation.
    const char* what() const noexcept override {
        return "injected allocation failure with a diagnostic too long for inline storage";
    }
};
}  // namespace

void* operator new(std::size_t size) {
    if (fail_allocations) throw AllocationFailure{};
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc{};
}

void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)

int main() {
    constexpr char board[] = "(kicad_pcb (version 20241229) (layers (0 F.Cu signal) (2 B.Cu signal)))";
    hd_session* s = nullptr;
    char* error = nullptr;
    fail_allocations = true;
    CHECK(hd_session_open(board, sizeof(board) - 1, nullptr, 0, nullptr, 0, nullptr, &s, &error) == HD_ERR_INTERNAL);
    CHECK(!s && error && *error);
    hd_free(error);
    fail_allocations = false;
    CHECK(hd_session_open(board, sizeof(board) - 1, nullptr, 0, nullptr, 0, nullptr, &s, nullptr) == HD_OK);

    fail_allocations = true;
    CHECK(hd_session_edit(s, nullptr, 0) == HD_ERR_INVALID);
    CHECK(std::strcmp(hd_session_last_error(s), "board_text must not be NULL") == 0);
    CHECK(hd_session_check(s, nullptr, nullptr) == HD_ERR_INVALID);
    CHECK(std::strcmp(hd_session_last_error(s), "out_json must not be NULL") == 0);
    hd_options opt;
    hd_options_init(&opt);
    opt.source_name = "a long source name that needs an allocation.kicad_pcb";
    CHECK(hd_session_set_options(s, &opt) == HD_ERR_INTERNAL);
    CHECK(std::strcmp(hd_session_last_error(s), "out of memory") == 0);
    CHECK(hd_session_set_rules(s, board, sizeof(board) - 1, nullptr, 0) == HD_ERR_INTERNAL);
    char* report = nullptr;
    size_t length = 42;
    CHECK(hd_session_check(s, &report, &length) == HD_ERR_INTERNAL);
    CHECK(!report && length == 0 && *hd_session_last_error(s));
    CHECK(hd_session_edit(s, "(", 1) == HD_ERR_INTERNAL);
    CHECK(hd_session_check(s, &report, &length) == HD_ERR_INVALID);
    CHECK(std::strcmp(hd_session_last_error(s), "session has no valid board loaded") == 0);

    fail_allocations = false;
    CHECK(hd_session_edit(s, board, sizeof(board) - 1) == HD_OK);
    CHECK(!*hd_session_last_error(s));
    hd_session_close(s);
}
#endif
