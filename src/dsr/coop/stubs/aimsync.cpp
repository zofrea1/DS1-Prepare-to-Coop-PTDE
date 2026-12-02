// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): aimsync.h's functions, doing nothing, until src/dsr/coop/aimsync.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/aimsync.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../aimsync.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] aimsync: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::aimsync {

bool install() { stub_note(); return true; }
void tick(bool active, void (*send)(const Aim& aim)) {}
void on_aim(uint64_t from, const Aim& aim) {}
}  // namespace coop::aimsync
