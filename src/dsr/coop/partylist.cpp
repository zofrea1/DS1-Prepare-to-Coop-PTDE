// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// The party list (Remastered).
//
// PTDE (src/coop/partylist.cpp) widens PartyMemberInfo ([GameMan+0xBEC], four entries) to kWide (72) entries: the
// fields after the entries move before the list, every access to them gets a new displacement and every loop bound
// over the entries a new immediate, from a sweep of the party's code.
//
// Remastered's PartyMemberInfo ([GameMan+0xCC8], getter 0x2C9C90) holds six entries of 0x14 bytes from +0x1C {handle,
// type 0 own / 1 player / 2 NPC, state, f1, f2} (PTDE four from +0x18), its counts at +0x14 / +0x18 (PTDE +0x10 /
// +0x14), and its own fields after the entries: the NPC summons' handles +0x94 .. +0xA4 and their count +0xA8 (PTDE
// +0x68 .. +0x70, +0x74), the scripted summon +0xAC .. +0xB8 (state, the slot +0xB0 that "is client" tests read, flag,
// id; PTDE +0x78 .. +0x84). Every offset this module takes or gives is Remastered's.
//
// The same widening on Remastered needs the same sweep of Remastered's party code (D5), which is not done yet: until
// then the list keeps the game's six (five other players with an entry; a player past them has none, as a fifth
// player had none on PTDE before 1.4.0), install() says so, and entries() / field() answer for the game's own list.
#include "partylist.h"

#include "log.h"

namespace coop::partylist {

namespace {

constexpr int kVanilla = 6;  // PTDE 4
bool g_widened = false;
int g_npc_test = 0;  // set_npc_test: NPC adds past the NPC handles (needs the widened add's own test)

}  // namespace

bool install() {
    LOG_INFO("[coop] Party list: the game's %d entries (widening it to %d is not on Remastered yet)", kVanilla, kWide);
    return false;
}

bool widened() { return g_widened; }

int entries() { return g_widened ? kWide : kVanilla; }

void set_npc_test(bool on) {
    g_npc_test = on ? 1 : 0;
    if (on) LOG_INFO("[coop] Party list: NPC adds past the NPC handles need the widened list; not on Remastered yet");
}

// Remastered's own offsets in, the place in the list as it is now out (the game's own list: unchanged).
int field(int offset) { return offset; }

}  // namespace coop::partylist
