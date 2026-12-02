// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): farenemies.h's functions, doing nothing, until src/dsr/coop/farenemies.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/farenemies.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../farenemies.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] farenemies: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::farenemies {

void set_enabled(bool on) {}
bool enabled() { return {}; }
void ask(uintptr_t world_chr_man) {}
bool shown_only(uintptr_t chr) { return {}; }
void tick() {}
}  // namespace coop::farenemies
