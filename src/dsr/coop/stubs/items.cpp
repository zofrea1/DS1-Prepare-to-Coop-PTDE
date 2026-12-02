// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): items.h's functions, doing nothing, until src/dsr/coop/items.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/items.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../items.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] items: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::items {

bool install() { stub_note(); return true; }
int count(int32_t goods_id) { return {}; }
std::vector<int32_t> key_items() { return {}; }
std::vector<int32_t> own_key_items() { return {}; }
bool keys_are_visit() { return {}; }
bool travel_key(int32_t goods_id) { return {}; }
std::string key_layout() { return {}; }
bool keep_key_for_home(int32_t goods_id) { return {}; }
bool give(int32_t goods_id, int n) { return {}; }
bool show_obtained(uint32_t category, int32_t id, int n) { return {}; }
void announce(uint32_t category, int32_t id, int n) {}
int estus_charges() { return {}; }
bool set_estus_charges(int charges) { return {}; }
void remove_all(int32_t goods_id) {}
int take(int32_t goods_id, int n) { return {}; }
bool set_magic_multi(int32_t magic_id, bool on) { return {}; }
void grant_missing() {}
void tick() {}
void set_can_use(int (*fn)(int32_t goods_id)) {}
void set_use_handler(bool (*fn)(int32_t goods_id)) {}
bool test_use(int32_t goods_id) { return {}; }
void set_dialog_text(const wchar_t* (*fn)()) {}
}  // namespace coop::items
