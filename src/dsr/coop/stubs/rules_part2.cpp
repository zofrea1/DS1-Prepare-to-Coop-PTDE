// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): rules.h's functions, doing nothing, until src/dsr/coop/rules_part2.cpp is ported. While the
// port is under way, rules.cpp is ported in two translation units: rules.cpp = PTDE rules.cpp lines 1-4078 (agent
// "rules") and rules_part2.cpp = lines 4079-8848, which hold every public rules.h function (agent "rules2"); helpers
// one half takes from the other are declared in rules_internal.h (namespace coop::rules::detail). The leader merges
// the two into one rules.cpp when both are done. build_dsr.bat compiles this file only while
// src/dsr/coop/rules_part2.cpp does not exist.
#include "../rules.h"
#include "../rules_internal.h"

#include "log.h"

#include <atomic>

namespace {
void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] rules (part 2, the public functions): not ported to Remastered yet (stub)");
}
}  // namespace

namespace coop::rules::detail {

// The second-half helpers and listener pointers the first half takes from rules_part2.cpp (rules_internal.h, block
// "second half"), doing nothing.
void clear_guest_item_handles() {}
int clear_visited_temporary_flags() { return 0; }
bool gauge_boss(int) { return false; }
void (*g_flag_listener)(int id, bool on) = nullptr;
void (*g_bonfire_warp_fn)(int bonfire) = nullptr;
void (*g_bonfire_lit_fn)(int bonfire) = nullptr;
void (*g_bonfire_kindle_fn)(int bonfire) = nullptr;
void (*g_lever_listener)(int objact) = nullptr;

}  // namespace coop::rules::detail

namespace coop::rules {

State& state() { static State value{}; return value; }
bool halve_bloodstain(int* souls_was, int* humanity_was, int* souls_now, int* humanity_now) { return {}; }
int end_disasters(bool cursed_here) { return {}; }
bool disasters_active() { return {}; }
int install() { stub_note(); return {}; }
void set_guest_world_events(bool on) {}
void set_anim_done_listener(void (*fn)(int entity, int anim)) {}
void remote_anim_done(int entity, int anim) {}
void tick() {}
void set_flag_listener(void (*fn)(int id, bool on)) {}
void hold_event_runs(bool on) {}
uint32_t take_held_runs() { return {}; }
void note_world_reset() {}
void set_cutscene_listener(void (*fn)(int map, int point)) {}
bool take_failed_cutscene(int* map, int* point) { return {}; }
bool cutscene_loading() { return {}; }
bool cutscene_playing() { return {}; }
int world_map() { return {}; }
void apply_remote_flag(int id, bool on) {}
std::vector<uint8_t> world_flag_snapshot() { return {}; }
int apply_world_flag_snapshot(const uint8_t* data, size_t size) { return {}; }
std::vector<uint8_t> world_global_snapshot() { return {}; }
int apply_world_globals(const uint8_t* data, size_t size, std::string* changes) { return {}; }
bool gauge_boss_dead(uint32_t handle) { return {}; }
void gauge_boss_chrs(std::vector<uintptr_t>* out) {}
uintptr_t chr_of_handle(uint32_t handle) { return {}; }
void log_chr_state(int entity) {}
uintptr_t chr_by_net_handle(uint32_t handle) { return {}; }
int host_hp_report(uintptr_t chr) { return {}; }
void set_bonfire_warp_listener(void (*fn)(int bonfire)) {}
bool own_lordvessel() { return {}; }
uint32_t own_warps() { return {}; }
bool warp_destination(int bonfire) { return {}; }
void set_host_world(bool known, bool lordvessel, uint32_t warps) {}
void set_bonfire_lit_listener(void (*fn)(int bonfire)) {}
void set_bonfire_kindle_listener(void (*fn)(int bonfire)) {}
void remote_bonfire_warp(int bonfire) {}
void remote_bonfire_lit(int bonfire) {}
void set_separation_listener(void (*fn)(bool host)) {}
bool prepare_warp_kick(bool dead) { return {}; }
void place_next_load_at(int map, float x, float y, float z, float angle) {}
void place_next_load_home(int map, float x, float y, float z, float angle) {}
int placements() { return {}; }
int awake_boss() { return {}; }
int own_gauge_boss() { return {}; }
void note_teammate_boss(int entity) {}
bool lizards_tick(bool in_session) { return {}; }
std::vector<int> escaped_lizards() { return {}; }
void note_escaped_lizards(const int32_t* entities, size_t count, const char* from) {}
void clear_escaped_lizards(const char* why) {}
std::vector<int> lizards_free_to_return(int* kept) { return {}; }
void lizards_return(const int32_t* entities, size_t count, const char* why) {}
void test_remake(int entity) {}
void arm_reset_reload() {}
void arm_trip_reload() {}
const char* draw_from(uintptr_t chr, bool stream, bool* streamed) { return {}; }
const char* draw_from_hit(uintptr_t hit, bool stream, bool* streamed) { return {}; }
int view_map(int map) { return {}; }
bool view_only_floor(uintptr_t chr) { return {}; }
bool view_only_hit(uintptr_t hit) { return {}; }
void view_loaded_clear() {}
bool floor_ready(uintptr_t hit) { return {}; }
bool floor_id(uintptr_t hit, int* map, int* index) { return {}; }
uintptr_t floor_by_id(int map, int index) { return {}; }
const char* give_floor(uintptr_t chr, uintptr_t hit, bool* changed) { return {}; }
const char* find_floor(uintptr_t chr, bool* changed) { return {}; }
void clear_floor(uintptr_t chr) {}
long tick_loss() { return {}; }
uintptr_t floor_at(const float* pos) { return {}; }
bool effect_at(uint8_t* handle, int id, const float* pos) { return {}; }
void effect_end(uint8_t* handle) {}
bool map_in_use(int map) { return {}; }
void note_event_anim(uintptr_t chr, int anim, bool loop) {}
void set_event_lead_listener(void (*fn)(uint32_t handle, int entity, int anim, bool start)) {}
void remote_event_lead(uint32_t handle, int entity, int anim, bool start, uint64_t leader) {}
void track_safe_position() {}
void set_remote_players(const std::vector<RemotePlayer>& players) {}
bool set_player_chr_type(int chr_type) { return {}; }
uint32_t driven_lift_map() { return {}; }
void set_looks(const std::vector<ChrLook>& looks) {}
uint8_t chr_look(uintptr_t chr) { return {}; }
std::vector<LoopPhase> loop_phases(uint32_t map) { return {}; }
bool loop_map(uint32_t map) { return {}; }
void set_loop_phase(int entity, float time, float duration, const char* from) {}
const InvaderLift* invader_lifts(size_t* n) { return {}; }
void set_invader_lift_caller(int event, bool ours) {}
void set_lever_listener(void (*fn)(int objact)) {}
void invader_pulled_lever(int objact) {}
void set_lift_driver(bool someone, bool ours, uintptr_t chr, const std::string& who) {}
void set_peer_spots(const std::vector<PeerSpot>& spots) {}
uint32_t bid_for(uintptr_t chr) { return {}; }
bool enemy_ai_off(uintptr_t chr) { return {}; }
}  // namespace coop::rules
