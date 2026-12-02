// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): motion.h's functions, doing nothing, until src/dsr/coop/motion.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/motion.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../motion.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] motion: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::motion {

bool install() { stub_note(); return true; }
void set_bonfire_animations(bool on) {}
Gait local_gait() { return {}; }
std::vector<Anim> take_local_anims() { return {}; }
int local_loop_anim() { return {}; }
uint8_t local_walk_stick() { return {}; }
void set_remote_gait(uintptr_t chr, Gait gait, int walk_stick) {}
void clear_remote_gaits() {}
bool play_remote_anim(uintptr_t chr, const Anim& a) { return {}; }
int remote_loop_anim(uintptr_t chr) { return {}; }
int remote_open_anim(uintptr_t chr) { return {}; }
int held_event_anim(uintptr_t chr) { return {}; }
bool synced_anim(int anim) { return {}; }
void send_knell_arrival(int anim) {}
void send_knell_hold(bool on) {}
bool hold_anims(uintptr_t chr, bool on) { return {}; }
bool anims_held(uintptr_t chr) { return {}; }
void forget_held() {}
bool knell_arrival_anim(int anim) { return {}; }
double knell_anim_seconds(int anim) { return {}; }
}  // namespace coop::motion
