// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): drops.h's functions, doing nothing, until src/dsr/coop/drops.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/drops.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../drops.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] drops: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::drops {

bool install() { stub_note(); return true; }
bool watched(int flag) { return {}; }
void flag_changed(int flag, bool on) {}
void flags_rewritten() {}
bool allow_award(int lot, int event, int slot) { return {}; }
void tick() {}
std::vector<std::wstring> award_lot(int lot) { return {}; }
}  // namespace coop::drops
