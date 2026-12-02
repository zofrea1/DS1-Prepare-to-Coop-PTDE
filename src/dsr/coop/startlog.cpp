// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "startlog.h"

#include "log.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace coop::startlog {

namespace {

SRWLOCK g_lock = SRWLOCK_INIT;
std::vector<std::pair<bool, std::string>>* g_kept = nullptr;  // (error, line); never freed
volatile bool g_open = false;

void write(bool error, const char* fmt, va_list ap) {
    char text[1024];
    std::vsnprintf(text, sizeof(text), fmt, ap);
    if (g_open) {
        if (error) {
            LOG_ERROR("%s", text);
        } else {
            LOG_INFO("%s", text);
        }
        return;
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[1100];
    std::snprintf(line, sizeof(line), "%s (at %02u:%02u:%02u.%03u, before the log opened)", text, st.wHour, st.wMinute,
                  st.wSecond, st.wMilliseconds);
    AcquireSRWLockExclusive(&g_lock);
    if (!g_open) {
        if (!g_kept) g_kept = new std::vector<std::pair<bool, std::string>>();
        g_kept->emplace_back(error, line);
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (error) {
        LOG_ERROR("%s", text);
    } else {
        LOG_INFO("%s", text);
    }
}

}  // namespace

void info(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    write(false, fmt, ap);
    va_end(ap);
}

void error(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    write(true, fmt, ap);
    va_end(ap);
}

void flush() {
    AcquireSRWLockExclusive(&g_lock);
    if (g_kept) {
        for (const auto& [is_error, line] : *g_kept) {
            if (is_error) {
                LOG_ERROR("%s", line.c_str());
            } else {
                LOG_INFO("%s", line.c_str());
            }
        }
        g_kept->clear();
    }
    g_open = true;
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace coop::startlog
