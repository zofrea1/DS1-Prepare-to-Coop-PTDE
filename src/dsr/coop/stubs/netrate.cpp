// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): netrate.h's functions, doing nothing, until src/dsr/coop/netrate.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/netrate.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../netrate.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] netrate: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::netrate {

bool install() { stub_note(); return true; }
void set_smoothing(int ms) {}
void set_dynamic(bool on) {}
int smoothing_ms(uintptr_t manip) { return {}; }
bool copy_stats(uintptr_t manip, CopyStats* out) { return {}; }
double since_update(uintptr_t manip) { return {}; }
void tick(int rate) {}
}  // namespace coop::netrate
