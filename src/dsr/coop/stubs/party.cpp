// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): party.h's functions, doing nothing, until src/dsr/coop/party.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/party.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../party.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] party: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::party {

std::vector<Remote> remotes() { return {}; }
std::wstring local_name() { return {}; }
uintptr_t remote_record(int slot) { return {}; }
void tick(bool active, PeerState (*peer)(uintptr_t chr, const std::wstring& name, uint64_t steam_id)) {}
}  // namespace coop::party
