// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Runs a few pieces of work on a thread each.

#include <cstddef>
#include <exception>
#include <thread>
#include <vector>

namespace hd {

// Calls work(0) to work(n - 1), the first on the calling thread and each other one on a thread
// of its own, and waits for all of them. Then throws again the exception of the lowest number
// that threw one, so the result doesn't depend on which thread was first.
template <class Work>
void run_parallel(unsigned n, const Work& work) {
    std::vector<std::exception_ptr> errors(n);
    auto one = [&](unsigned i) {
        try {
            work(i);
        } catch (...) {
            errors[i] = std::current_exception();
        }
    };
    {
        struct Pool {
            std::vector<std::thread> threads;
            ~Pool() {
                for (auto& t : threads) t.join();
            }
        } pool;
        pool.threads.reserve(n);
        for (unsigned i = 1; i < n; ++i) pool.threads.emplace_back(one, i);
        if (n > 0) one(0);
    }
    for (auto& e : errors)
        if (e) std::rethrow_exception(e);
}

}  // namespace hd
