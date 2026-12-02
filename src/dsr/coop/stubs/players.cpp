// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): players.h's functions, doing nothing, until src/dsr/coop/players.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/players.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../players.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] players: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::players {

bool install_early(int max_players) { stub_note(); return true; }
int max_players() { return {}; }
bool bars_fed() { return {}; }
uintptr_t bar_chr(int slot) { return {}; }
uintptr_t bar_record(int slot) { return {}; }
int bar_slot(uintptr_t rec) { return {}; }
int gauges() { return {}; }
void want_bars(int extra) {}
void show_all_bars(bool on) {}
void tick() {}
void log_status() {}
}  // namespace coop::players
