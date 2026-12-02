// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Spectating, as in Remastered Seamless Co-op: bosses and invaders are fought as one team. A co-op player (the host
// or a guest) who falls during a boss fight or an invasion while another co-op player still stands does not die
// yet: the game's death event (the global Lua OnEvent_4000: "YOU DIED", the lost souls, the trip to the bonfire) is
// held back, and the camera follows a living teammate. The death goes ahead once the fight is decided: the boss is
// gone and no invader is left, every co-op player has fallen (a team wipe), someone rests at a bonfire, the session
// ends, or after ten minutes. After a team wipe the respawns wait for each other, so that every game reloads its
// world at once (session::team_respawn_wait, world.cpp). Invaders are a team of their own (1.3.0, a host of 1.3.0 or
// later): an invader who falls while another invader stands spectates them until the invasion is decided.

#include <cstdint>
#include <string>
#include <vector>

namespace coop::spectate {

struct Teammate {
    uint64_t id = 0;
    std::wstring name;
    uintptr_t chr = 0;    // their character in our world (0 none: another map, or not built yet)
    bool alive = false;  // as they report it
    // Where they stand as they report it every second (Info), for the Death Knell (knell.cpp).
    int map = -1;          // area << 24 | block << 16 ..., -1 unknown
    float pos[3] = {};
    double pos_at = 0;     // when map and pos came (GetTickCount64 seconds), 0 never
    bool boss_fight = false;  // a boss gauge is up in their game
    bool cutscene = false;    // a cutscene plays in their game (where they stand and their map do not go together)
    bool loading = false;     // they are in a load (no character of theirs anywhere; their position is not yet theirs)
    // The floor collision their own game has them on (rules::floor_by_id), -1 unknown; as fresh as their reports.
    int floor_map = -1;
    int floor_index = -1;
};

bool install();
// SpectateStreaming (default on): following a teammate (our death's view, the Death Knell's) keeps their map loaded and
// has the characters around them updated and drawn as the ones around us are.
void set_streaming(bool on);
// Every frame on the game thread, before tick(): the other co-op players of the session (invaders not included).
void set_teammates(const std::vector<Teammate>& teammates);
// While we invade: the co-op players of the world, whom the Death Knell's view watches (1.5.0); empty otherwise.
void set_targets(const std::vector<Teammate>& targets);
void tick();
// Another player rested at a bonfire: a death that waits goes ahead.
void someone_rested();
// The host's trip home (Homeward Bone, Darksign, Homeward miracle) reached us while we are down: our death goes
// ahead now and is not held again until we live (we follow once back on our feet).
void trip_release();
// Our death waits (we spectate).
bool holding();
// The camera is on a teammate, or is to be: our death waits, or the Death Knell's view is open. While our death waits
// WorldChrMan's pass takes their character for ours (SpectateStreaming), so what runs here is around them, not around
// our body. The Death Knell's view leaves the pass to our standing character, whom the enemies around keep fighting,
// and has the characters around the teammate it shows updated every frame.
bool viewing();
// The Death Knell's view fixed this character's update rate (one around the teammate it shows): our game updates it
// for the view only, it does not run it (world.cpp's vicinity list leaves it out).
bool view_pinned(uintptr_t chr);
// The death event can be held. Without it, world.cpp holds the respawn warp instead (the old limbo).
bool installed();
// The other co-op players as set_teammates last gave them.
const std::vector<Teammate>& teammates();
// The co-op players as set_targets last gave them (we invade).
const std::vector<Teammate>& targets();
// The Death Knell's view (knell.cpp): the camera follows `chr` (a teammate's character in our world) while we stand;
// 0 gives the camera back. Ignored while our death waits (that view comes first).
void knell_view(uintptr_t chr);
// The Death Knell's view on a summon sign (knell.cpp): the camera turns around `pos` (x, y, z) instead of our character,
// the sign's map (area << 24 | block << 16) is kept loaded, and the world is drawn from the floor under it (its owner's
// floor, floor_map / floor_index as rules::floor_by_id names it, -1 unknown: then by a cast). Null gives it back. A
// teammate's character given to knell_view comes first.
void knell_point(const float* pos, int map, int floor_map, int floor_index);
// D-pad left or right (any controller) or the arrow keys pressed since the last call, while the game has the focus:
// -1, 1, or 0. The spectating view and the Death Knell's take turns (never both at once).
int switch_step();
// The controllers' buttons (XINPUT_GAMEPAD bits of every connected pad, polled every 30 ms).
uint16_t pad_buttons();

}  // namespace coop::spectate
