// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): text.h's functions, doing nothing, until src/dsr/coop/text.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/text.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../text.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] text: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::text {

bool install() { stub_note(); return true; }
void set_item_text(const wchar_t* (*fn)(uint32_t id, Fmg kind)) {}
void set_dialog_text(const wchar_t* (*fn)(uint32_t id)) {}
void show(const std::wstring& line, int times) {}
std::wstring widen(const std::string& utf8) { return {}; }
void set_seamless_active(bool active) {}
void tick() {}
void debug_state(char* out, size_t size) {}
}  // namespace coop::text
