// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "players.h"

#include "game.h"
#include "hook.h"
#include "partylist.h"
#include "log.h"

#include <windows.h>

#include <cstdint>

// More players in a session than the game holds (MaxPlayers up to 64). PTDE's game holds four: itself and three
// others. Remastered's holds six: itself and five others (D35: the same design as PTDE's, starting from six).
//  * The game session's member limit, SessMan+0xF4 (PTDE +0x8C), is 6 on Remastered (PTDE 4).
//  * The network library (DLNRD) makes each session object with a pool of member objects, made up front for a number
//    of people (PTDE: SteamMatchingSystem's slot 9, 0x722940, people - 1 and people; the game's four and one to
//    spare). A member the pool has no object for is not added and its join falls through.
//  * The network library allocates from the game's network heap (PTDE [0x13787F8], made once with 4 MB); every frame
//    of a session the game asks it for its free space and leaves the session when under 64 KB.
//  * GameDataMan keeps the other players' PlayerGameData in one block: on Remastered +0x18 (PTDE +0xC), five records
//    of 0x660 bytes (PTDE three of 0x4C0) after a 0x10-byte head with the count at block+8 (PTDE +0xC), made by the
//    constructor 0x754B10 (PTDE 0xC06710) as 0x1FF0 bytes (PTDE 0x10 + 0xE40); a state byte for each at +0x28 (PTDE
//    +0x10; five bytes, PTDE three). Remastered's users index the block (imul 0x660) where PTDE's walked it to its end.
//  * WorldChrMan's player characters live in a set (PTDE +0x24, four of 0x20).
// PTDE widens all of it before the game makes these objects (from DllMain), each patch checked against the bytes it
// replaces; nothing changes at four. On Remastered nothing needs to change up to six, which is what this port does
// today (step 1 of D35, the leader's plan of 2026-12-01). The widening past six (step 2: the records' block, its
// count and the slot bounds, the state bytes, the session's member limit and its network session size, the network
// heap, the players' character set, the floating health bars and the HUD's gauges) is added site by site with
// run-time byte checks; until then MaxPlayers above six is held at six and the log says so. D5 needs eight before a
// release, so step 2 is not optional.
//
// TODO(step 2) The PTDE sites still to match on Remastered (map-feat.md section 5 follows them):
//   - kLastSlot (16 x `cmp reg, 2`), kSlotCount (3 x `cmp reg, 3`), kBlockEnd (9 x `cmp reg, 0E40h`): Remastered's
//     bounds are 4 / 5 / 0x1FE0 where they exist (most of its users index the block instead of walking it).
//   - kSlotBytes / kResetBytes / kResetCalls (the inline slot bytes GameDataMan+0x84..+0x86, the two unrolled
//     resets 0xD29940 / 0xD2D200 and their tail 0xD29590).
//   - The three written-out readers 0xC5AF40 (co-op records), 0xD59B7E (a dark spirit's record), 0xD6A850 (summon
//     type count).
//   - The constructor's block 0xC06848 / count 0xC068A9 / loop 0xC068A4 / state bytes 0xC068C3 (Remastered 0x754B10:
//     alloc 0x1FF0, loop < 5, count 5, state bytes 5).
//   - The character set 0xE63CA6 / 0xE63CBA / 0xE63CC1 (WorldChrMan's players).
//   - The network sessions' size kFactorySlot 0x10FDE60 (SteamMatchingSystem vtable 0x10FDE3C slot 9; Remastered's
//     vtable from RTTI 0x15D7A60), the network heap 0xF8B595 / 0x40A50F / 0x40A530 and its variables 0x13787F8 /
//     0x137CDD8, the network library's error lines 0x7075F0.
//   - The floating health bars (filler 0x1012C30, records MenuMan+0x8F4, update 0xFA89C0, placing 0xFA86F0, getter and
//     setter 0xC29D62 / 0xC29D84, line-of-sight test 0x1013474, the kind test 0x1012D03) and the HUD's extra gauges
//     (FrpgMenuDlgFloatingPCGauge, Remastered RTTI 0x13C8928; EzMenuDlgObj 0x14F23A8, EzMenuDialog 0x14F2098,
//     CMenuNestedDialog 0x14F6568; the menus' draw buffers 0xC2471C..).
//   - The party list's scripted-summon slot (PTDE +0x7C, g_party_slot) for the summon type count.

namespace coop::players {

namespace {

constexpr int kGameMax = 6;  // Remastered's own (PTDE 4): itself and five others

int g_max = kGameMax;           // players in a session
int g_remote = kGameMax - 1;    // the others (g_max - 1)
int g_asked = kGameMax;         // MaxPlayers as the INI asked (above g_max until step 2 is in)
bool g_ok = false;              // every patch in place (step 2)

// ---------------------------------------------------------------- the floating health bars
// The HUD's floating bars over other players (and NPC phantoms): PTDE's filler 0x1012C30 fed record `slot` from party
// entry `slot` while `slot` < the party's count, so an NPC phantom in one of the party's entries could leave a player
// without a bar; PTDE feeds the filler from bar_list instead (every other player first, then the party's NPC
// phantoms). TODO(step 2): Remastered's filler and records (FrpgMenuDlgFloatingPCGauge's update, vt+0x80 for PTDE's
// vt+0x40) are not matched yet; until they are the game's own filler runs and bars_fed() is false (session.cpp then
// reads the party's entries, as the game does).
constexpr int kGameBars = 7;  // PTDE's seven; Remastered's count is not matched yet
bool g_bars = false;
int32_t g_all_bars = 0;
int g_want_extra = 0;

}  // namespace

bool install_early(int max_players) {
    // The party list first, at any player count (partylist.cpp).
    partylist::install();
    g_asked = max_players < kGameMax ? kGameMax : max_players > kMaxPlayers ? kMaxPlayers : max_players;
    g_max = kGameMax;
    g_remote = g_max - 1;
    if (g_asked > kGameMax) {
        // Step 1 of D35: the widening past Remastered's six is not ported yet (see the top).
        LOG_INFO("[coop] More players: MaxPlayers %d is held at %d on Remastered for now (the game's own six; the "
                 "widening past six is not ported yet)", g_asked, kGameMax);
    }
    return true;
}

int max_players() { return g_max; }

bool bars_fed() { return g_bars; }

uintptr_t bar_chr(int) { return 0; }

uintptr_t bar_record(int) { return 0; }  // TODO(step 2): MenuMan's records (PTDE +0x8F4 + 0x20 * slot)

int bar_slot(uintptr_t) { return -1; }

int gauges() { return kGameBars; }

void show_all_bars(bool on) { g_all_bars = on ? 1 : 0; }

void want_bars(int extra) {
    g_want_extra = extra < 0 ? 0 : extra;
    g_all_bars = extra > 0 ? 1 : 0;
}

void tick() {
    // TODO(step 2): the network heap's lowest free space each minute (PTDE net_heap_free) and the state bytes past
    // the game's own five.
}

void log_status() {
    if (g_max == kGameMax) return;
    LOG_INFO("[coop] More players: up to %d in a session", g_max);
}

}  // namespace coop::players
