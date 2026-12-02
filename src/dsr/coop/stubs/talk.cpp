// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): talk.h's functions, doing nothing, until src/dsr/coop/talk.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/talk.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../talk.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] talk: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::talk {

bool install() { stub_note(); return true; }
void set_listener(void (*fn)(int talk, int line, int row, int a2, int a3, Kind kind)) {}
void remote(int talk, int line, int row, int a2, int a3, Kind kind) {}
void tick() {}
void test_hear(int talk, int line) {}
void set_guard_test(bool on) {}
int test_state(char* out, int size) { return {}; }
}  // namespace coop::talk
