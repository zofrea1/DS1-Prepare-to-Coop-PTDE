// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): the first half of rules.cpp (PTDE lines 1-4078, agent "rules"), until src/dsr/coop/rules.cpp
// is ported. It holds no public rules.h function (PTDE defines all of them from line 5184 on, so they are in
// rules_part2.cpp); it defines, doing nothing, the first-half helpers that rules_part2.cpp needs (declared in
// rules_internal.h, block "first half"), with PTDE's initial values.
#include "../rules.h"
#include "../rules_internal.h"

#include <windows.h>

namespace coop::rules::detail {

State g_state;
bool g_seamless_hosted = false;
int g_flag_quiet = 0;
bool seamless_rules() { return g_state.active && !g_state.leaving && !g_state.invader; }
bool g_invader_knell_load = false;
SafeSpot g_spots[32];
int g_spot_next = 0, g_spot_count = 0;
double g_last_spot = 0;
double seconds() { return GetTickCount64() / 1000.0; }
bool g_stain_this_death = false;
bool local_alive() { return false; }
bool g_death_respawn = false;
const char* g_knell_what = "Death Knell";
bool kick_prepare(bool) { return false; }
std::set<int> g_awake_bosses;
std::map<uintptr_t, int> g_boss_of_chr;
bool g_reset_reload = false;
bool g_trip_reload = false;
volatile LONG g_placements = 0;
void arm_knell_place(int, float, float, float, float) {}
void set_chr_type(uintptr_t, int) {}
uint8_t look_of(uintptr_t) { return 0; }
void set_looks_impl(const std::vector<ChrLook>&) {}
uint8_t g_hold_runs = 0;
bool g_applying_remote = false;
DWORD g_main_thread = 0;
bool personal_flag(int) { return false; }
bool talk_flag(int) { return false; }
std::map<int, std::pair<ULONGLONG, int>> g_flag_churn;
std::set<int> g_contested;
void note_flag_change(int) {}
bool shared_flag(int) { return false; }
uintptr_t g_cur_event = 0;
std::set<uintptr_t> g_mirroring_events;
bool g_lift_someone = false;
std::set<uintptr_t> g_unaligned_events;
uint8_t g_strict = 1;
volatile LONG g_own_read_thread = 0;
uint32_t g_npc_people = 0;
uint32_t g_npc_people_logged = 0;
std::set<uintptr_t> g_host_killed;
ULONGLONG g_world_reset_at = 0;
uintptr_t chr_by_entity(int) { return 0; }
bool world_resetting() { return false; }
int host_reported_hp(uintptr_t) { return -1; }
ULONGLONG g_load_began_at = 0;
void npc_death_tick() {}
void set_chr_disabled(uintptr_t, int) {}
void disable_chr(uintptr_t chr) { set_chr_disabled(chr, 1); }
void beaten_boss_tick() {}
uintptr_t obj_by_entity(int) { return 0; }
void invader_walls_tick() {}
const uintptr_t kRetWarpList = 0;
const uintptr_t kRetWarpCount = 0;
bool g_host_world_known = false;
bool g_host_lordvessel = false;
uint32_t g_host_warps = 0;
const WarpEntry* warp_list() { return nullptr; }
int warp_index_of_flag(int) { return -1; }
bool travel_closed(int) { return false; }
IntStdFn g_bonfire_warp_orig = nullptr;
IntStdFn g_bonfire_lit_orig = nullptr;
bool g_remote_call = false;
std::vector<RemotePlayer> g_remote;
bool is_remote_player(uintptr_t) { return false; }
void apply_teams() {}
const int kDisasterFlags[16] = {11000050, 11010050, 11100050, 11200050, 11210080, 11300050, 11310060, 11325090,
                                11400080, 11410050, 11500050, 11510050, 11600050, 11700050, 11800050, 11815090};
const int kDisasterEndMaps[14] = {0x0A000000, 0x0A010000, 0x0B000000, 0x0C000000, 0x0C010000,
                                  0x0D000000, 0x0D010000, 0x0E000000, 0x0E010000, 0x0F000000,
                                  0x0F010000, 0x10000000, 0x11000000, 0x12000000};
const InvaderLift kInvaderLifts[3] = {{11020301, 0x0A020000, 0x0A010000},
                                      {11600200, 0x10000000, 0x0A020000},
                                      {11510220, 0x0F010000, 0x0F010000}};
const InvaderLever kInvaderLevers[2] = {{11020202, 11600200}, {11600203, 11600200}};
std::map<int, double> g_lever_pending;
std::set<int> g_invader_lift_ours;
bool g_world_events = true;
uint32_t g_held_runs = 0;
bool g_lift_ours = false;
uintptr_t g_lift_driver_chr = 0;
HeldRun g_lift_held;
int install_first_half() { return 0; }

}  // namespace coop::rules::detail
