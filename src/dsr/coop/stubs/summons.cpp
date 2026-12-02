// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): summons.h's functions, doing nothing, until src/dsr/coop/summons.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/summons.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../summons.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] summons: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::summons {

std::vector<Phantom> ours() { return {}; }
int count() { return {}; }
void note_host_list(const std::vector<Phantom>& list) {}
std::vector<Phantom> mine() { return {}; }
void set_guest_summons(const std::vector<Phantom>& list) {}
std::vector<Phantom> guest_summons_pending() { return {}; }
void dismiss_all(const char* why) {}
bool white_summoned() { return {}; }
bool npc_summoned(int32_t entity) { return {}; }
void tick(bool visitor) {}
bool settle_party(uintptr_t party) { return {}; }
void solo_party(uintptr_t party) {}
bool install() { stub_note(); return true; }
}  // namespace coop::summons
