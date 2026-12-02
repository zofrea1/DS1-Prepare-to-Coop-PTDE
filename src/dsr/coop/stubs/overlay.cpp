// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): overlay.h's functions, doing nothing, until src/dsr/coop/overlay.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/overlay.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../overlay.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] overlay: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::overlay {

void attach(IDXGISwapChain* swap_chain) {}
void present(IDXGISwapChain* swap_chain) {}
void set_lines(const std::vector<std::wstring>& lines) {}
void set_notice(const std::vector<std::wstring>& lines) {}
void set_prompt(const std::vector<std::wstring>& lines) {}
}  // namespace coop::overlay
