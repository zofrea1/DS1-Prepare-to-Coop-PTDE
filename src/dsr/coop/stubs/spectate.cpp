// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): spectate.h's functions, doing nothing, until src/dsr/coop/spectate.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/spectate.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../spectate.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] spectate: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::spectate {

bool install() { stub_note(); return true; }
void set_streaming(bool on) {}
void set_teammates(const std::vector<Teammate>& teammates) {}
void set_targets(const std::vector<Teammate>& targets) {}
void tick() {}
void someone_rested() {}
void trip_release() {}
bool holding() { return {}; }
bool viewing() { return {}; }
bool view_pinned(uintptr_t chr) { return {}; }
bool installed() { stub_note(); return true; }
const std::vector<Teammate>& teammates() { static std::vector<Teammate> value{}; return value; }
const std::vector<Teammate>& targets() { static std::vector<Teammate> value{}; return value; }
void knell_view(uintptr_t chr) {}
void knell_point(const float* pos, int map, int floor_map, int floor_index) {}
int switch_step() { return {}; }
uint16_t pad_buttons() { return {}; }
}  // namespace coop::spectate
