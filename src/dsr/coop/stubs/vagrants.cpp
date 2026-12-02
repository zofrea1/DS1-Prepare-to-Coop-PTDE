// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): vagrants.h's functions, doing nothing, until src/dsr/coop/vagrants.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/vagrants.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../vagrants.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] vagrants: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::vagrants {

void install(const Settings& s) { stub_note(); }
void tick() {}
int held() { return {}; }
int targets() { return {}; }
void add_test(int map_index, int wanders, bool humanity, uint32_t item) {}
void check_test(int map_index) {}
size_t shown_spots(Spot* out, size_t max) { return {}; }
void set_host_spots(const Spot* spots, size_t n) {}
}  // namespace coop::vagrants
