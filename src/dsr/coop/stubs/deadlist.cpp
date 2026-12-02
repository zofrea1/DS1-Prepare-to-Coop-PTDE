// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): deadlist.h's functions, doing nothing, until src/dsr/coop/deadlist.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/deadlist.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../deadlist.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] deadlist: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::deadlist {

std::vector<uint8_t> build() { return {}; }
void note_list(uint64_t from, bool from_host, const uint8_t* data, size_t size) {}
void note_rest() {}
bool arm(bool own_world) { return {}; }
bool keep_for_load(bool own_world, const char* why) { return {}; }
void tick() {}
bool keeps_world() { return {}; }
std::vector<uint8_t> build_hurt() { return {}; }
void note_hurt(uint64_t from, bool from_host, const uint8_t* data, size_t size) {}
}  // namespace coop::deadlist
