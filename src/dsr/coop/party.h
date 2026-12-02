// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The other players' characters in our world. PTDE creates a session member's character once, when the
// member joins: the member goes on the session's waiting list (SessMan+0x118) and the in-game step (0xEE2B10)
// builds the character as soon as the member's player data is complete. A map load (death, bonfire travel)
// throws every character away and nobody is put on the list again, so after a death the players no longer
// see each other. This module puts members whose character is missing back on that list, and removes and
// rebuilds the character of a player who died and came back (the old one stays dead otherwise).

#include <cstdint>
#include <string>
#include <vector>

namespace coop::party {

struct Remote {
    int slot = -1;          // the member's slot in the remote player data (0 .. MaxPlayers - 2)
    uintptr_t chr = 0;       // their PlayerIns in our world (0 = none)
    std::wstring name;      // the name in their record: their Steam name, cut to 16 characters
    uint64_t steam_id = 0;  // their Steam id, from the session's member id (0 not readable)
    bool data_ready = false;
};

// Session members that have a slot, with their character in our world.
std::vector<Remote> remotes();
// Our own character name (PlayerGameData+0xA0).
std::wstring local_name();
// The remote player data record of a slot (Remote::slot), 0 none: a PlayerGameData of the game's own layout.
uintptr_t remote_record(int slot);

// What the session knows about a player, by character name.
struct PeerState {
    bool known = false;
    uint64_t id = 0;        // their Steam id
    bool invader = false;
    bool alive = false;     // reports being alive and has done so for a moment
    bool dead = false;      // reports being dead, or loading after a death (no respawned character yet)
    int deaths = -1;        // their death count as they report it (-1 unknown)
    int death_events = -1;  // deaths they told the session about (kDead), -1 unknown
    int map = -1;           // the map they report being in (-1 unknown)
    double up_for = 0;      // how long they have reported being alive (0 dead or unknown)
    int event_anim = -1;    // the event animation their own character holds, as they report it (0 none, -1 unknown)
    bool settled = false;   // alive and out of event animations (the rise after a respawn included) for a moment
    bool away = false;      // in a load or a cutscene, as they report it: no character of theirs in the world yet
};

// Every frame on the game thread while a seamless session is established. `peer` answers for a member record (its
// character, the name in it, its Steam id) which session player it belongs to.
void tick(bool active, PeerState (*peer)(uintptr_t chr, const std::wstring& name, uint64_t steam_id));

}  // namespace coop::party
