// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): itemshare.h's functions, doing nothing, until src/dsr/coop/itemshare.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/itemshare.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../itemshare.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] itemshare: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::itemshare {

bool install() { stub_note(); return true; }
void set_enabled(bool on) {}
void set_session(bool coop, bool host, uint64_t self) {}
void set_out(void (*drop)(const Drop& d), void (*claim)(uint64_t origin, uint32_t seq), void (*taken)(uint64_t origin, uint32_t seq, uint64_t taker)) {}
void remote_drop(const Drop& d) {}
void remote_claim(uint64_t from, uint64_t origin, uint32_t seq) {}
void remote_taken(uint64_t origin, uint32_t seq, uint64_t taker) {}
std::vector<Drop> live() { return {}; }
void tick() {}
}  // namespace coop::itemshare
