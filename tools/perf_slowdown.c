/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 Lee Farrand
 *
 * A slowdown put in on purpose, for `tools/bench_history.py self-test`. It is not part of
 * hyperdrc and no build target makes it. Loaded into a process with LD_PRELOAD, it executes
 * HD_SLOWDOWN_INSTRUCTIONS more instructions before main(). The loop is assembly, because a
 * compiler can use two or three instructions for each turn: here it is always two. */
#include <stdlib.h>

__attribute__((constructor)) static void slowdown(void) {
    const char* s = getenv("HD_SLOWDOWN_INSTRUCTIONS");
    unsigned long long n = s ? strtoull(s, NULL, 10) / 2 : 0;
    if (!n) return;
#if defined(__x86_64__)
    __asm__ volatile("1: decq %0\n\tjnz 1b" : "+r"(n) : : "cc");
#elif defined(__aarch64__)
    __asm__ volatile("1: subs %0, %0, #1\n\tb.ne 1b" : "+r"(n) : : "cc");
#else
#error "perf_slowdown.c: no loop for this processor"
#endif
}
