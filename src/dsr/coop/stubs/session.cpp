// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): session.h's functions, doing nothing, until src/dsr/coop/session.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/session.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../session.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] session: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::session {

void configure(const Config& cfg) {}
bool gravelord_curse() { return {}; }
void protect() {}
bool protecting() { return {}; }
void invade_dragon() {}
double invader_present_for() { return {}; }
void set_test_look(int look) {}
bool alone_in_open_world() { return {}; }
void gravelord_invitation() {}
void test_deed(int deed, int units, bool forest) {}
void test_curse(int seconds) {}
void test_indicted() {}
void test_invader(int n) {}
void test_nan_copy() {}
void test_forest(const char* map, const char* host, int ring) {}
void test_invade(const char* host) {}
void reconfigure(const Config& cfg) {}
std::string game_tag() { return {}; }
void tick() {}
void test_say(const std::string& utf8) {}
void host() {}
void join() {}
void invade() {}
bool group_invade_open() { return {}; }
void leave() {}
void close_world() {}
void cycle_rules() {}
void taunt() {}
void curse_world() {}
bool homeward(HomewardKind kind) { return {}; }
bool homeward_open() { return {}; }
bool trip_slot_busy() { return {}; }
bool in_session() { return {}; }
uint64_t world_owner() { return {}; }
bool hosting() { return {}; }
bool guest() { return {}; }
std::vector<SummonSign> summon_signs() { return {}; }
void set_knell_sign(uint64_t owner) {}
const char* place_summon_sign() { return {}; }
const char* sign_refusal() { return {}; }
KnellMary knell_bloody_mary(bool sign) { return {}; }
int knell_bloody_mary_answer() { return {}; }
int near_count(uint32_t handle) { return {}; }
bool coop_guest_in_world() { return {}; }
bool active() { return {}; }
bool idle() { return {}; }
bool invader() { return {}; }
void knell_watching(uint64_t target) {}
int remote_player_down(uintptr_t chr, std::string* name) { return {}; }
int net_rate() { return {}; }
bool seal_boss_fogs() { return {}; }
std::vector<std::wstring> panel_lines(int mode) { return {}; }
const std::vector<PeerInfo>& peers() { static std::vector<PeerInfo> value{}; return value; }
bool install_nameplate() { stub_note(); return true; }
bool install_invader_bars() { stub_note(); return true; }
void remember_rest_point() {}
void note_guest_rest(int object_id) {}
void note_guest_respawn(int bonfire) {}
int guest_respawn_bonfire() { return {}; }
void invader_leaving() {}
bool team_respawn_wait() { return {}; }
bool team_respawn_go() { return {}; }
void note_respawn_went(bool kept) {}
bool wipe_reload(double fell_at) { return {}; }
bool invader_team_fell() { return {}; }
void set_reset_phase(uint8_t phase) {}
void report_reset_phase() {}
bool resets_ready() { return {}; }
std::string reset_phase_missing() { return {}; }
bool fallen_at_respawn() { return {}; }
bool others_wait_on_reset() { return {}; }
int travel_hold() { return {}; }
bool darksign_held() { return {}; }
bool reload_hold() { return {}; }
int bone_hold() { return {}; }
const wchar_t* travel_hold_text(int hold) { return {}; }
}  // namespace coop::session
