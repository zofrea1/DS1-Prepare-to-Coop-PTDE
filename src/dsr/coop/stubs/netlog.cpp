// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): netlog.h's functions, doing nothing, until src/dsr/coop/netlog.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/netlog.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../netlog.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] netlog: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::netlog {

void install(bool on) { stub_note(); }
void tick() {}
void lobby_data(uint64_t lobby, const char* key, const char* value) {}
void search_distance(int value) {}
int link_count() { return {}; }
void trace_messages(int lines) {}
}  // namespace coop::netlog
