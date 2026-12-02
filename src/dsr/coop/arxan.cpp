// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "arxan.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstddef>
#include <cstdio>

// dearxan's C interface (third_party/dearxan/include/dearxan.h). Its C++ wrapper (namespace dearxan) is not used: the
// plain callback is all this needs.
#include "dearxan.h"

namespace coop::arxan {

namespace {

void (*g_done)(const Status&) = nullptr;
volatile bool g_neutered = false;

void __cdecl callback(const dearxan::detail::DearxanResult* r, void*) {
    Status s;
    if (r) {
        // Fields past the size dearxan reports are not read (its ABI rule).
        const size_t size = r->result_size;
        auto has = [size](size_t end) { return end <= size; };
        if (has(offsetof(dearxan::detail::DearxanResult, status) + sizeof(int))) s.status = r->status;
        s.success = s.status == dearxan::detail::DearxanSuccess;
        if (!s.success && has(offsetof(dearxan::detail::DearxanResult, error_msg_size) + sizeof(size_t)) &&
            r->error_msg && r->error_msg_size) {
            s.error.assign(r->error_msg, r->error_msg_size);
        }
        if (has(offsetof(dearxan::detail::DearxanResult, is_arxan_detected) + 1)) s.detected = r->is_arxan_detected;
        if (has(offsetof(dearxan::detail::DearxanResult, is_executing_entrypoint) + 1)) {
            s.at_entry_point = r->is_executing_entrypoint;
        }
    }
    g_neutered = s.success && s.detected;
    if (g_done) g_done(s);
}

}  // namespace

void neuter(void (*done)(const Status& status)) {
    g_done = done;
    dearxan::detail::dearxan_neuter_arxan(&callback, nullptr);
}

bool neutered() { return g_neutered; }

std::string describe(const Status& s) {
    char line[512];
    const char* what = s.status == dearxan::detail::DearxanSuccess ? "success"
                       : s.status == dearxan::detail::DearxanError ? "error"
                       : s.status == dearxan::detail::DearxanPanic ? "panic"
                                                                    : "unknown status";
    std::snprintf(line, sizeof(line), "dearxan %s (status %d): Arxan %s, callback %s%s%s", what, s.status,
                  s.detected ? "detected" : "not detected",
                  s.at_entry_point ? "at the game's entry point" : "on a thread of its own",
                  s.error.empty() ? "" : ": ", s.error.c_str());
    return line;
}

}  // namespace coop::arxan
