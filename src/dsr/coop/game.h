// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Dark Souls Remastered (DarkSoulsRemastered.exe 1.03.1, Steam, x64) addresses and thin wrappers used by the seamless
// co-op module: the Remastered twin of src/coop/game.h. Addresses are RVAs (image() + rva, hook.h); the PTDE address
// of each is in its comment. Every one was matched in the Remastered code (map:
// ds1sc-re/remastered-port/map-found.md); the few marked "not found" return their "none" value until they are.
// Functions run on the game's main thread only (call them from the co-op tick).

#include <cstdint>
#include <vector>

namespace coop::game {

// Singletons (pointer variables), RVAs.
constexpr uintptr_t kGameManVar = 0x1C74E08;       // PTDE 0x013784A0 FrpgGameMan (warp requests, summon data, party)
constexpr uintptr_t kGameDataManVar = 0x1C8A530;   // PTDE 0x01378700 GameDataMan (+0x10 PlayerGameData; PTDE +8)
constexpr uintptr_t kWorldChrManVar = 0x1C77E50;   // PTDE 0x0137D644 WorldChrMan (+0x68 local PlayerIns; PTDE +0x3C)
constexpr uintptr_t kSessManVar = 0x1C7D010;       // PTDE 0x0137D82C FrpgSessionManagerImp
constexpr uintptr_t kEventFlagManVar = 0x1C7C5F0;  // PTDE 0x0137D7D4 EventFlagMan (+0x218 active store: +0x28 own
                                                   // world, +0x120 other; PTDE +0x10C, +0x14, +0x90)
constexpr uintptr_t kLuaEventsVar = 0x1C7B1B0;     // PTDE 0x0137D790 Lua event system (+8 the script; PTDE +4)
// FrpgMenuMan and its loading screen's state (2.9.0): 0 none, 1 fading in, 2 up, 3 fading out, 4 gone (the dialog
// still open). FrpgMenuDlgNowLoading's update (0x6FEC50; PTDE 0xC383C0) moves it on through 0x71B600 / 0x71B640, and
// its destructor (0x6FE950) sets it back to 0. The game's own HUD waits for 0 (0x138807, 0x138AD6).
constexpr uintptr_t kMenuManVar = 0x1C88D98;       // PTDE 0x013786D0
constexpr uintptr_t kMenuLoadingScreen = 0x800;    // PTDE 0x7EC
// Not mapped yet (PTDE 0x0137E204 FrpgNetManImp, 0x0137D5F8 WorldObjMan): no Remastered user so far.

// FrpgSessionManagerImp fields (PTDE offsets in the comments).
constexpr uintptr_t kSessState = 0xF8;       // PTDE 0x90: 0 none, 1 creating, 2 create failed, 3 hosting, 4 joining,
                                             // 5 join failed, 6 joined (guest), 7 leaving (same numbering)
constexpr uintptr_t kSessMaxMembers = 0xF4;  // PTDE 0x8C (Remastered's default is 6, PTDE's 4)
// PTDE 0x194. The steps are numbered differently: Remastered 1 joined, 2 host data received, 3 (Remastered only,
// 0x50E8F0), 4 reload into the host's world requested (PTDE 3), 5 in the host's world / hosting (PTDE 4).
constexpr uintptr_t kSessJoinStep = 0x2F4;
constexpr uintptr_t kSessRoomTimer = 0x328;  // PTDE 0x1BC host: seconds left until an empty room closes (<0 = never)
// PTDE 0x1EC: the session's lone-member timer. The member-left handler (0x50CA90; PTDE 0xD2E841) sets 10 s here; the
// idle check (0x50FB10; PTDE 0xD2D080) counts it down and leaves the session unless the join is in the host's world.
// See src/coop/game.h for the 1.6.0 finding (a join within 10 s of a leave was ended at 10.6 s).
constexpr uintptr_t kSessIdleTimer = 0x364;
constexpr uintptr_t kSessLocked = 0x32D;     // PTDE 0x1C2 LockSession: refuse new members (Remastered's also kicks)
constexpr uintptr_t kSessMembersBegin = 0x1F0, kSessMembersEnd = 0x1F8;  // PTDE 0x100/0x104: 0x40-byte records
constexpr uintptr_t kSessMemberSize = 0x40;                              // PTDE 0x24

// FrpgGameMan fields.
constexpr uintptr_t kGmWarpRequest = 0x19;    // PTDE 0x11 byte: move to another map/point
constexpr uintptr_t kGmWarpMap = 0x1C;        // PTDE 0x14 map id (area << 24 | block << 16)
constexpr uintptr_t kGmWarpPoint = 0x20;      // PTDE 0x18 warp point entity id, -1 = map default
constexpr uintptr_t kGmLastBonfire = 0xB34;   // PTDE 0xB04 bonfire entity id of the last rest (-1 none)
constexpr uintptr_t kGmUseBonfire = 0xB32;    // PTDE 0xB02 byte: spawn at the last bonfire
constexpr uintptr_t kGmOwnWorld = 0xB7F;      // PTDE 0xB4F byte: 1 own world, 0 someone else's (getter 0x2CB180)
constexpr uintptr_t kGmParty = 0xCC8;         // PTDE 0xBEC PartyMemberInfo* (getter 0x2C9C90)
constexpr uintptr_t kGmJoinType = 0xCC0;      // PTDE 0xBE4 summon type, -1 white, -2 black (setter 0x2CAD10, getter 0x2CAD30)
constexpr uintptr_t kGmJoinFlag = 0xCC4;      // PTDE 0xBE8 byte (setter 0x2CAD70, getter 0x2CAD90)

struct Vec3 {
    float x, y, z;
};

uintptr_t game_man();
uintptr_t game_data_man();
uintptr_t sess_man();
uintptr_t event_flag_man();
uintptr_t player();             // local PlayerIns, 0 while loading
uintptr_t player_game_data();   // GameDataMan+0x10

int session_state();
int join_step();                // Remastered numbering (see kSessJoinStep)
void set_join_step(int step);
int member_count();             // session members including us
// PTDE: the bytes waiting in the session's per-member queues. Remastered queues failed sends in one list
// (SessMan+0x180, its count +0x188; more than 1000 make the game leave the session, 0x50F0B0): this returns that count.
// Diagnostics only (the leave log lines).
uint32_t pending_send_bytes();
bool own_world();
// A ring worn now (either finger). PTDE: PlayerGameData +0x280 and +0x284; Remastered +0x288 and +0x28C (likely, the
// +8 shift of PlayerGameData's fields; not read in a running game yet).
bool ring_equipped(int id);
// Diagnostics: writes the first ring slot's id (-1: none); the ring is not taken from or added to the inventory.
void test_wear_ring(int id);
constexpr int kRingDarkmoonBlade = 102;  // Darkmoon Blade Covenant Ring
constexpr int kRingCatCovenant = 103;    // Cat Covenant Ring
int chr_type();                // PlayerIns+0xD4 (PTDE +0x70): 0 human, 1 white, 2 black, 8 hollow, 12 intruder
int map_id();                  // PlayerIns+0x5D0 (PTDE +0x444): (area << 24) | (block << 16); -1 without a player
bool position(Vec3* pos, float* angle);
// Another character's position (ChrIns: +0x68 ChrCtrl, its +0x28 the physics body, +0x10 position; PTDE +0x28, +0x1C,
// +0x10).
bool chr_position(uintptr_t chr, Vec3* pos);
// The action (animation id) a character plays now, -1 none or unreadable: [ChrCtrl+0x48]+0x80 (PTDE ActionCtrl+0x60,
// ActionCtrl = ChrCtrl+0x2C; see src/coop/game.h for why not ChrCtrl+0x350 there).
int chr_action(uintptr_t chr);
// The local player's play region (PlayerIns+0x354, PTDE +0x284; the collision's PlayRegionID: area/block * 1000 +
// region, e.g. 101010 in the Undead Burg), -1 none.
int play_region();
// A black invasion point (MSB regions named 黒侵入ポイント, entity = map base + 4000..4999, one per play region):
// the one of play region `region` wherever it is, else the nearest to `from` in map `map` (-1 any) within
// `max_dist` across and `max_rise` up or down, among the loaded maps. Firelink Shrine, the Undead Asylum and Ash
// Lake have none.
struct InvasionPoint {
    int id = -1;
    int map = -1;      // the point's map (area << 24 | block << 16)
    Vec3 pos{};
    float angle = 0;   // facing, radians
    bool exact = false;  // the play region's own point
    float dist = 0;    // squared distance from `from`
};
bool invasion_point(int region, const Vec3& from, int map, float max_dist, float max_rise, InvasionPoint* out);
// The other players' characters in our world: WorldChrMan's player set past entry 0 (+0x38 count, +0x40 array of
// 0x38-byte entries, the character first; PTDE +0x24, +0x28, 0x20).
std::vector<uintptr_t> remote_player_chrs();
// True for another player's character (WorldChrMan's player set past our own entry); no allocation, for per-character
// hooks.
bool is_remote_player(uintptr_t chr);
// A character's current animation on layer 0 or 1, packed as the network samples carry it (PTDE 0xE2C030: anim id in
// the low 16 bits), 0xFFFFFFFF none. Remastered 0x3853C0([[chr+0x68]+0x48], layer), the same packing.
uint32_t anim_state(uintptr_t chr, int layer);
// A character's controller manipulators (PTDE ChrCtrl +0x54 its own, +0x244 an override); Remastered [chr+0x68] +0x88
// and +0x298.
uintptr_t manipulator(uintptr_t chr);
uintptr_t override_manipulator(uintptr_t chr);
int last_bonfire();
bool loading();                // no local player (map load in progress)
bool in_game();                // a character is loaded (not title/menu)
bool loading_screen();         // the game's loading screen is up (kMenuLoadingScreen not 0), its fades included

// Host: starts a session (state 1 -> 3), like touching a white sign. Remastered's CreateSession (0x50A740) takes no
// map: `map` is ignored. Timeout in s.
bool create_session(int map, float timeout);
// PTDE: the bytes the game sends a summoned player (join type, flag, NRSessionSearchResult of our session), and the
// guest's join from them. Remastered's session design carries the lobby id instead (session-design.md): these return
// false until the session port replaces them.
bool build_invitation(int join_type, int flag, std::vector<uint8_t>* out);
bool join_from_invitation(const uint8_t* data, uint32_t size, int map, const Vec3& pos, float angle);
// Stops a lone-member timer left from an earlier session (kSessIdleTimer: -1, as the session's own setup sets it).
// Returns the seconds it had left (0 when it was off).
float stop_idle_timer();
// The game's own leave (also used for invasion endings and genuine disconnects). Sets the session to
// "leaving", which takes the host to the title screen.
void leave_session();
// Back to a solo session (state 0) without that leave. The host stays in the world.
void abort_session();
// Stop new members and the empty-room countdown.
void keep_room_open();

// Event flags.
bool flag(int id);
void set_flag(int id, bool on);           // active store (whatever world is loaded)
void set_own_world_flag(int id, bool on);  // store of the player's own world, even while away

// Warps the local player to `map` at warp point `point` (a bonfire's entity id), or the map default.
void warp(int map, int point);
// Map id of a bonfire entity id (e.g. 1012961 -> m10_01).
int bonfire_map(int bonfire);

// Runs a global function of the game's event script by name (like the game's own OnIrregularLeaveSession).
bool call_lua(const char* name);

// The local player's soul level, souls held and death count.
int soul_level();
int souls();
void set_souls(int value);
// The local player's (soft) humanity.
int humanity();
void set_humanity(int value);
int death_count();
// The NG cycle of the loaded playthrough: 0 the first, 1 NG+, ... (GameDataMan's clear count).
int ng_cycle();

}  // namespace coop::game
