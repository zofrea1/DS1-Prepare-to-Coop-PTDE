// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered port, temporary: rules.cpp is ported in two translation units, rules.cpp = PTDE rules.cpp lines
// 1-4078 (agent "rules") and rules_part2.cpp = lines 4079-8848 (agent "rules2", which include every public rules.h
// function). PTDE keeps the helpers both halves share in anonymous namespaces of one file; while the halves are
// apart they are declared here. The leader merges the halves into one rules.cpp (and drops this header) when both
// are ported.
#pragma once

#include "game.h"
#include "rules.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace coop::rules::detail {

// ---- first half (defined in rules.cpp; agent "rules")
// What rules_part2.cpp takes from PTDE rules.cpp lines 1-4078, in the PTDE file's order (PTDE line). Variables that
// PTDE keeps in its anonymous namespace are defined in this namespace instead while the halves are apart.

extern State g_state;                      // PTDE 40
extern bool g_seamless_hosted;             // PTDE 67
extern int g_flag_quiet;                   // PTDE 69
bool seamless_rules();                     // PTDE 73
extern bool g_invader_knell_load;          // PTDE 81
struct SafeSpot {                          // PTDE 303
    double at;
    game::Vec3 pos;
    int map;
};
extern SafeSpot g_spots[32];               // PTDE 308
extern int g_spot_next, g_spot_count;      // PTDE 309
extern double g_last_spot;                 // PTDE 310
double seconds();                          // PTDE 312
extern bool g_stain_this_death;            // PTDE 418
bool local_alive();                        // PTDE 420
extern bool g_death_respawn;               // PTDE 564
extern const char* g_knell_what;           // PTDE 580
bool kick_prepare(bool dead);              // PTDE 642
constexpr int kDeathLatch = 4000;          // PTDE 671
extern std::set<int> g_awake_bosses;       // PTDE 673
extern std::map<uintptr_t, int> g_boss_of_chr;  // PTDE 674
extern bool g_reset_reload;                // PTDE 675
extern bool g_trip_reload;                 // PTDE 676
extern volatile LONG g_placements;         // PTDE 786
extern int g_join_bonfire;                 // PTDE g_join_bonfire
void arm_knell_place(int map, float x, float y, float z, float angle);  // PTDE 872
void set_chr_type(uintptr_t pgd, int chr_type);                       // PTDE 916
uint8_t look_of(uintptr_t chr);                                       // PTDE 962
void set_looks_impl(const std::vector<ChrLook>& looks);               // PTDE 1019
extern uint8_t g_hold_runs;                // PTDE 1070
extern bool g_applying_remote;             // PTDE 1074
extern DWORD g_main_thread;                // PTDE 1075
bool personal_flag(int id);                // PTDE 1104
bool talk_flag(int id);                    // PTDE 1144
extern std::map<int, std::pair<ULONGLONG, int>> g_flag_churn;  // PTDE 1151
extern std::set<int> g_contested;          // PTDE 1152
void note_flag_change(int id);             // PTDE 1154
bool shared_flag(int id);                  // PTDE 1168
extern uintptr_t g_cur_event;              // PTDE 1177 (the event the dispatcher runs; set by the event-step hook)
extern std::set<uintptr_t> g_mirroring_events;  // PTDE 1179
extern bool g_lift_someone;                // PTDE 1182
extern std::set<uintptr_t> g_unaligned_events;  // PTDE 1274
extern uint8_t g_strict;                   // PTDE 1449
extern volatile LONG g_own_read_thread;    // PTDE 1651
extern uint32_t g_npc_people;              // PTDE 1701
extern uint32_t g_npc_people_logged;       // PTDE 1702
extern std::set<uintptr_t> g_host_killed;  // PTDE 1970
extern ULONGLONG g_world_reset_at;         // PTDE 1971
uintptr_t chr_by_entity(int entity);       // PTDE 1973
bool world_resetting();                    // PTDE 1989
int host_reported_hp(uintptr_t chr);       // PTDE 2089
extern ULONGLONG g_load_began_at;          // PTDE 2116
void npc_death_tick();                     // PTDE 2162
void set_chr_disabled(uintptr_t chr, int disabled);  // PTDE 2225
void disable_chr(uintptr_t chr);           // PTDE 2239
void beaten_boss_tick();                   // PTDE 2241
uintptr_t obj_by_entity(int entity);       // PTDE 2697
void invader_walls_tick();                 // PTDE 2729
constexpr int kWarpEntries = 20;           // PTDE 2791
extern const uintptr_t kRetWarpList;       // PTDE 2792: return address of the warp list's GetEventFlag call (RVA)
extern const uintptr_t kRetWarpCount;      // PTDE 2793: the same for the warp count's (RVA)
constexpr int kFlagLordvessel = 710;       // PTDE 2794
constexpr int kFlagWarpSpot = 717;         // PTDE 2795
extern bool g_host_world_known;            // PTDE 2797
extern bool g_host_lordvessel;             // PTDE 2798
extern uint32_t g_host_warps;              // PTDE 2799
struct WarpEntry {                         // PTDE 2801
    int32_t flag;
    int32_t bonfire;
    int32_t text;
};
const WarpEntry* warp_list();              // PTDE 2807
int warp_index_of_flag(int id);            // PTDE 2821
bool travel_closed(int id);                // PTDE 2832
using IntStdFn = void (*)(int);            // PTDE 2844 (stdcall there)
extern IntStdFn g_bonfire_warp_orig;       // PTDE 2845
extern IntStdFn g_bonfire_lit_orig;        // PTDE 2846
extern bool g_remote_call;                 // PTDE 2851
extern std::vector<RemotePlayer> g_remote;  // PTDE 2914
bool is_remote_player(uintptr_t chr);      // PTDE 2917
void apply_teams();                        // PTDE 2969
extern const int kDisasterFlags[16];       // PTDE 3174
constexpr int kDisasterEnd = 735;          // PTDE 3181
extern const int kDisasterEndMaps[14];     // PTDE 3183
extern const InvaderLift kInvaderLifts[3];  // PTDE 3239
struct InvaderLever {                      // PTDE 3250
    int objact;
    int event;
};
extern const InvaderLever kInvaderLevers[2];  // PTDE 3254
extern std::map<int, double> g_lever_pending;  // PTDE 3259
extern std::set<int> g_invader_lift_ours;  // PTDE 3260
extern bool g_world_events;                // PTDE 3281
extern uint32_t g_held_runs;               // PTDE 3734
constexpr uint32_t kDrivenLiftMap = 0x0E010000;  // PTDE 3849
extern bool g_lift_ours;                   // PTDE 3851
extern uintptr_t g_lift_driver_chr;        // PTDE 3852
struct HeldRun {                           // PTDE 3855
    int event = 0;
    uint32_t wait = 0;    // the wait that run passed (the sender's wait field)
    uint16_t groups = 0;  // its word
    ULONGLONG at = 0;     // 0: none
};
extern HeldRun g_lift_held;                // PTDE 3861
// The first half's hooks, installed from install() (rules_part2.cpp) where PTDE's install() installs them; returns the
// number that failed, as install() counts them.
int install_first_half();

// ---- second half (defined in rules_part2.cpp; agent "rules2")
// What PTDE rules.cpp lines 1-4078 take from lines 4079-8848 (besides the public rules.h functions).
void clear_guest_item_handles();           // PTDE 4848
int clear_visited_temporary_flags();       // PTDE 5126
bool gauge_boss(int entity);               // PTDE 6380
// The listeners the public setters fill (set_flag_listener, set_bonfire_*_listener, set_lever_listener; PTDE 5577,
// 5604-5607, 8635). PTDE defines them in its first half (lines 1073, 2848-2850, 3258), where they are called; while the
// halves are apart they are defined with their setters in rules_part2.cpp.
extern void (*g_flag_listener)(int id, bool on);  // PTDE 1073
extern void (*g_bonfire_warp_fn)(int bonfire);    // PTDE 2848
extern void (*g_bonfire_lit_fn)(int bonfire);     // PTDE 2849
extern void (*g_bonfire_kindle_fn)(int bonfire);  // PTDE 2850
extern void (*g_lever_listener)(int objact);      // PTDE 3258

}  // namespace coop::rules::detail
