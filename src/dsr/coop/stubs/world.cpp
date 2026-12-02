// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): world.h's functions, doing nothing, until src/dsr/coop/world.cpp is ported. build_dsr.bat
// compiles this file only while src/dsr/coop/world.cpp does not exist; the porting agent adds that file and deletes
// this one. Generated from the header; install functions report success and log once.
#include "../world.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] world: not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::world {

bool install() { stub_note(); return true; }
void configure(const Config& cfg) {}
void set_bloody(int count) {}
int bloody() { return {}; }
void set_host_scaling(const int* scaling) {}
void tick() {}
bool boss_defeat_flag(int id) { return {}; }
bool goes_home_witnessed(int id) { return {}; }
bool world_progress_flag(int id) { return {}; }
bool world_event_flag(int id) { return {}; }
const char* world_event_name(int id) { return {}; }
bool world_event_clears(int id, int* lo, int* hi) { return {}; }
bool npc_death_flag(int id, int* lo, int* hi) { return {}; }
int world_event_needs(int id, const WorldEventNeed** needs) { return {}; }
void boss_defeat_handled(int entity) {}
bool own_boss_souls(int souls) { return {}; }
void remote_boss_souls(int souls, int flag) {}
void set_boss_souls_listener(void (*fn)(int souls, int flag)) {}
void defeat_rebase() {}
void set_session(bool active, bool invader, bool invader_present) {}
void set_players(int coop_players) {}
void set_vicinity(bool on) {}
void near_handles(std::vector<uint16_t>* out) {}
void set_everyone_dead(bool all_dead) {}
void set_rest_handler(void (*fn)()) {}
void set_before_rest_handler(void (*fn)()) {}
void set_death_handler(void (*fn)()) {}
void set_blossom_counter(int (*fn)()) {}
void set_blossom_wither(void (*fn)()) {}
void set_blossom_give(bool (*fn)()) {}
bool give_knell_blossom() { return {}; }
int blossoms_held() { return {}; }
void clear_death_debuff() {}
void remote_rest() {}
void session_over_blossoms(const char* why) {}
std::vector<uint8_t> bonfire_points() { return {}; }
bool bonfires_changed() { return {}; }
void set_host_bonfires(const uint8_t* data, uint32_t size) {}
bool bonfire_lit(int object) { return {}; }
void note_lit_here(int object) {}
void note_own_kindle(int object) {}
bool kindle_for_guest(int object) { return {}; }
bool boss_fight() { return {}; }
bool scale_ready(uintptr_t chr) { return {}; }
bool local_dead() { return {}; }
bool has_effect(uintptr_t chr, int id) { return {}; }
bool team_wipe_death() { return {}; }
bool menu_open() { return {}; }
bool reset_pending() { return {}; }
bool in_limbo() { return {}; }
void trip_release() {}
int local_lights() { return {}; }
void share_lights(const std::vector<RemoteLight>& peers) {}
void set_player_lights(bool on) {}
bool player_lights() { return {}; }
void set_phantom_lights(bool on) {}
bool phantom_lights() { return {}; }
void set_lights_everyone(bool on) {}
void set_own_chameleon_light(bool on) {}
bool own_chameleon_light() { return {}; }
long take_lights_given() { return {}; }
bool set_homeward_state_handler(bool (*fn)()) { return {}; }
void warp_now(int map, int point) {}
void bypass_limbo(bool on) {}
bool apply_own_effect(uintptr_t chr, int id) { return {}; }
}  // namespace coop::world
