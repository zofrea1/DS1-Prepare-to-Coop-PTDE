// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): partylist.h's functions, doing nothing, until src/dsr/coop/partylist.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/partylist.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../partylist.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] partylist: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::partylist {

bool install() { stub_note(); return true; }
bool widened() { return {}; }
int entries() { return {}; }
int field(int vanilla_offset) { return {}; }
void set_npc_test(bool on) {}
}  // namespace coop::partylist
