// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): deathtext.h's functions, doing nothing, until src/dsr/coop/deathtext.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/deathtext.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../deathtext.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] deathtext: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::deathtext {

bool install() { stub_note(); return true; }
void note_texture(IDirect3DTexture9* texture, const void* data, unsigned size) {}
void render() {}
void tick() {}
}  // namespace coop::deathtext
