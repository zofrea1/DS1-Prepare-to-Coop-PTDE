// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): covenant.h's functions, doing nothing, until src/dsr/coop/covenant.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/covenant.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../covenant.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] covenant: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::covenant {

int vow() { return {}; }
const wchar_t* vow_name(int vow) { return {}; }
Pay pay_for(Deed deed, int vow, bool forest) { return {}; }
int sunlight_medals(int vow, bool sunlight_here) { return {}; }
const wchar_t* item_name(int32_t goods, int n) { return {}; }
void add_rank_points(int n) {}
}  // namespace coop::covenant
