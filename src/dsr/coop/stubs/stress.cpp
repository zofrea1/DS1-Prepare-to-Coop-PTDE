// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): stress.h's functions, doing nothing, until src/dsr/coop/stress.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/stress.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../stress.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] stress: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::stress {

bool remote(const char* line, char* reply, size_t size) { return {}; }
void tick() {}
}  // namespace coop::stress
