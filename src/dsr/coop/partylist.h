// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

#include <cstdint>

// The game's party list (PartyMemberInfo, [GameMan+0xCC8]; PTDE [GameMan+0xBEC]) with 72 members instead of the
// game's six (partylist.cpp): every player of a full session (players::kMaxPlayers, 64) and room for NPC phantoms
// beside them. Every offset here is Remastered's (PTDE's in partylist.cpp's notes).

namespace coop::partylist {

constexpr int kWide = 72;

// From DllMain, before the game makes GameMan (and with it the party list). All or nothing: false when this build
// of the game differs, and the list keeps the game's four.
bool install();
bool widened();
// The member entries (from +0x1C, 0x14 bytes each; PTDE +0x18): kWide widened, else the game's 6 (PTDE 4).
int entries();
// The offset of one of the list's own fields after the entries (Remastered's 0x94 .. 0xB8: the NPC summons' handles
// +0x94 .. +0xA4 and count +0xA8, the scripted summon +0xAC .. +0xB8 with its slot +0xB0; PTDE 0x68 .. 0x88) in the
// list as it is now: moved before the list when widened.
int field(int vanilla_offset);
// Test only (the `npcs` remote command, stress.cpp): the party's add takes NPC phantoms past the list's three NPC
// handles (the game's phantom limit), so many can stand in for players.
void set_npc_test(bool on);

}  // namespace coop::partylist
