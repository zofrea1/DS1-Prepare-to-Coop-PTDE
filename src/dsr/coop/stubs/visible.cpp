// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): visible.h's functions, doing nothing, until src/dsr/coop/visible.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/visible.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../visible.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] visible: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::visible {

bool install() { stub_note(); return true; }
void tick() {}
int keep_players_asked() { return {}; }
void set_extra(const uintptr_t* chrs, int n) {}
void set_view(const uintptr_t* chrs, int n) {}
void set_hidden(const uintptr_t* chrs, int n) {}
}  // namespace coop::visible
