// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): logupload.h's functions, doing nothing, until src/dsr/coop/logupload.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/logupload.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../logupload.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] logupload: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::logupload {

void install(const wchar_t* dll_path, bool on, const char* to, const char* name) { stub_note(); }
}  // namespace coop::logupload
