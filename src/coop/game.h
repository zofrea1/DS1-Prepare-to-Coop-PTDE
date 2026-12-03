// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Prepare to Die Edition (DARKSOULS.exe 1.0.2.0, Steam) addresses and thin wrappers used by the seamless
// co-op module. Every address was found by reverse engineering the PTDE executable; the matching
// Remastered functions are noted where they were the starting point. Functions run on the game's main
// thread only (call them from the co-op tick).

#include <cstdint>
#include <vector>

namespace coop::game {

// Singletons (pointer variables).
constexpr uint32_t kGameManVar = 0x013784A0;       // FrpgGameMan (warp requests, summon data, party info)
constexpr uint32_t kGameDataManVar = 0x01378700;   // GameDataMan (+8 PlayerGameData, +0xC remote players)
constexpr uint32_t kWorldChrManVar = 0x0137D644;   // WorldChrMan (+0x3C local PlayerIns)
constexpr uint32_t kSessManVar = 0x0137D82C;       // FrpgSessionManagerImp
constexpr uint32_t kNetManVar = 0x0137E204;        // FrpgNetManImp
constexpr uint32_t kEventFlagManVar = 0x0137D7D4;  // EventFlagMan (+0x10C active store: +0x14 own world, +0x90 other)
constexpr uint32_t kLuaEventsVar = 0x0137D790;     // Lua event system (+0x1D8 temporary summon parameter)
constexpr uint32_t kWorldObjManVar = 0x0137D5F8;
// FrpgMenuMan and its loading screen's state (2.9.0): 0 none, 1 fading in, 2 up, 3 fading out, 4 gone (the dialog
// still open). FrpgMenuDlgNowLoading's update (0xC383C0) moves it on; it is 0 again once the dialog is closed.
constexpr uint32_t kMenuManVar = 0x013786D0;
constexpr uint32_t kMenuLoadingScreen = 0x7EC;

// FrpgSessionManagerImp fields.
constexpr uint32_t kSessState = 0x90;       // 0 none, 1 creating, 2 create failed, 3 hosting, 4 joining,
                                            // 5 join failed, 6 joined (guest), 7 leaving
constexpr uint32_t kSessMaxMembers = 0x8C;
constexpr uint32_t kSessJoinStep = 0x194;   // guest: 1 joined, 2 host data received, 3 reload into the host's
                                            // world requested, 4 in the host's world
constexpr uint32_t kSessRoomTimer = 0x1BC;  // host: seconds left until an empty room closes (<0 = never)
// The session's lone-member timer (1.6.0 finding): when a session's member count drops to one, the member handler
// (0xD2E841) sets 10 s here; 0xD2D080 counts it down and, at 0, ends the session (0xD2B460, returning to 0xD2D0EC)
// unless the join is at step 3, then sets -1 (off). Nothing a join or a session's creation does sets it back, so a
// player who left a session (a guest going home, an invader whose invasion ended) and joined another within 10 s had
// that join ended 10.6 s after the leave, still at join step 2: a group's second invader every time, the first
// invasion after an invasion (2026-10-25, 2026-11-07 x4).
constexpr uint32_t kSessIdleTimer = 0x1EC;
constexpr uint32_t kSessLocked = 0x1C2;     // LockSession: refuse new members
constexpr uint32_t kSessMembersBegin = 0x100, kSessMembersEnd = 0x104;  // 0x24-byte member records

// FrpgGameMan fields.
constexpr uint32_t kGmWarpRequest = 0x11;    // byte: move to another map/point
constexpr uint32_t kGmWarpMap = 0x14;        // map id (area << 24 | block << 16)
constexpr uint32_t kGmWarpPoint = 0x18;      // warp point entity id, -1 = map default
constexpr uint32_t kGmLastBonfire = 0xB04;   // bonfire entity id of the last rest (-1 none)
constexpr uint32_t kGmUseBonfire = 0xB02;    // byte: spawn at the last bonfire
constexpr uint32_t kGmOwnWorld = 0xB4F;      // byte: 1 own world, 0 someone else's
constexpr uint32_t kGmJoinType = 0xBE4;      // summon type (-1 white, -2 black ...)
constexpr uint32_t kGmJoinFlag = 0xBE8;
constexpr uint32_t kGmParty = 0xBEC;         // PartyMemberInfo*

struct Vec3 {
    float x, y, z;
};

uint32_t game_man();
uint32_t game_data_man();
uint32_t sess_man();
uint32_t event_flag_man();
uint32_t player();             // local PlayerIns, 0 while loading
uint32_t player_game_data();   // GameDataMan+8

int session_state();
int join_step();
void set_join_step(int step);
int member_count();            // session members including us
// The session's messages waiting for a member's connection: SessMan+0xBC lists one queue per member (+0x34 its
// bytes), plus +0xD4 (0xD29450 adds them). A reliable message that finds more than 1000 waiting leaves the session
// (0xD2DAD1 -> 0xD2D2F0: Lua OnIrregularLeaveSession, then 0xD2B460).
uint32_t pending_send_bytes();
bool own_world();
// A ring worn now (either finger): PlayerGameData +0x280 and +0x284 hold the two rings' ids (-1: none).
bool ring_equipped(int id);
// Diagnostics: writes the first ring slot's id (-1: none); the ring is not taken from or added to the inventory.
void test_wear_ring(int id);
constexpr int kRingDarkmoonBlade = 102;  // Darkmoon Blade Covenant Ring
constexpr int kRingCatCovenant = 103;    // Cat Covenant Ring
int chr_type();                // PlayerIns+0x70: 0 human, 1 white, 2 black, 8 hollow, 12 intruder
int map_id();                  // PlayerIns+0x444
bool position(Vec3* pos, float* angle);
// Another character's position (PlayerIns/ChrIns: +0x28 controller, +0x1C physics, +0x10 position).
bool chr_position(uint32_t chr, Vec3* pos);
// The action (animation id) a character plays now, -1 none or unreadable: ActionCtrl+0x60, ActionCtrl = ChrCtrl+0x2C.
// Not ChrCtrl+0x350: that is the same field only while the ActionCtrl sits right after the ChrCtrl in the character's
// own block, as a load makes it; a character a rest makes again (WorldChrMan's world reset, or rules' make_again) gets
// both from the heap, and ChrCtrl+0x350 then reads someone else's memory for the rest of its life (2026-11-29: every
// enemy back from a rest read "animation 9xxxxxxxx", so the attack hold never held them).
int chr_action(uint32_t chr);
// The local player's play region (PlayerIns+0x284, the collision's PlayRegionID: area/block * 1000 + region, e.g.
// 101010 in the Undead Burg), -1 none.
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
// The other players' characters in our world: WorldChrMan's player slots 1.. (+0x24 count, +0x28 array of
// 0x20-byte entries; slot 0 is the local player).
std::vector<uint32_t> remote_player_chrs();
// True for another player's character (WorldChrMan's player list past our own entry); no allocation, for per-character
// hooks.
bool is_remote_player(uint32_t chr);
// A character's current animation on layer 0 or 1, packed as the network samples carry it (0xE2C030: anim id in
// the low 16 bits), 0xFFFFFFFF none.
uint32_t anim_state(uint32_t chr, int layer);
// A character's controller (+0x28) manipulators: +0x54 its own (PadManipulator for the local player,
// NetworkManipulator for another player), +0x244 an override that drives it instead while set.
uint32_t manipulator(uint32_t chr);
uint32_t override_manipulator(uint32_t chr);
int last_bonfire();
bool loading();                // no local player (map load in progress)
bool in_game();                // a character is loaded (not title/menu)
bool loading_screen();         // the game's loading screen is up (kMenuLoadingScreen not 0), its fades included

// Host: starts a session (state 1 -> 3), like touching a white sign. `map` from map_id(), timeout in s.
bool create_session(int map, float timeout);
// Host: the bytes the game sends a summoned player (join type, flag, NRSessionSearchResult of our session).
bool build_invitation(int join_type, int flag, std::vector<uint8_t>* out);
// Guest: joins the session an invitation describes (the vanilla guest code path), then sets the spawn point.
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
