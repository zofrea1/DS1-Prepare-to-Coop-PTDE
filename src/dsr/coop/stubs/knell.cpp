// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): knell.h's functions, doing nothing, until src/dsr/coop/knell.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/knell.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../knell.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] knell: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::knell {

bool install() { stub_note(); return true; }
bool can_use() { return {}; }
void use() {}
void tick() {}
bool viewing() { return {}; }
void note_texture(IDirect3DTexture9* texture, const void* data, unsigned size) {}
void render() {}
const wchar_t* text(uint32_t id) { return {}; }
void set_soul_level_price(bool on) {}
void test_price(bool sign, bool blade) {}
void joined() {}
void left_session(const char* why) {}
bool swallow_use(int32_t goods) { return {}; }
}  // namespace coop::knell
