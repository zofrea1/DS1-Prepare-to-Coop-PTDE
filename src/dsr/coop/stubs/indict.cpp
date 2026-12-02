// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): indict.h's functions, doing nothing, until src/dsr/coop/indict.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/indict.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../indict.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] indict: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::indict {

bool install() { stub_note(); return true; }
void set_invaders(const std::vector<Invader>& invaders) {}
News take_news(std::vector<Invader>* who) { return {}; }
void indicted_by(const std::string& who) {}
void test_request() {}
}  // namespace coop::indict
