// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// NetworkEventLog: the game's own online extras in the log, as they arrive from the other Prepare to Co-op players
// the game is linked with (its "nodes": steam.cpp shares the game's lobbies among every Prepare to Co-op player).
// Prepare to Die Edition keeps them in network databases (FrpgNet*Db) that travel between the players' games over
// those links: the shared events (the Undead Parish's bell, multiplayer event 10010), vagrants, miracle resonance
// rings, Gravelord Servants' invitations, bonfire kindling and the Oolacile arena's entrants each have a line as they
// come; messages, bloodstains, ghosts, signs, curse statues, covenant rankings and the node lists are counted and
// summed up every five minutes. The bell being rung here (the event that sends 10010) has a line too, and
// so do the games it is linked with (its node's table: who joins and leaves, and whether each is a Prepare to Co-op
// player's) and the distance it searches.
//
// Remastered: the game has no node network (its extras came from FromSoftware's server, which is cut off), so
// Prepare to Co-op carries them itself (D4: session.cpp's carrier, its capture of the game's relay requests and its
// injection through the databases' push handlers). The carrier hands each item to extra() below, in Prepare to Die
// Edition's layout, and the lines are PTDE's.

#include <cstddef>
#include <cstdint>

namespace coop::netlog {

// PTDE: hooks each database's packet handler and the multiplayer event's trigger. Remastered: nothing to hook (the
// carrier calls extra()); `on`: NetworkEventLog.
void install(bool on);
// Every frame (the game thread): the map for the lines, and the five-minute summary.
void tick();
// The game's own lobby data as it sets it (steam.cpp); its neighbour keys are no longer logged.
void lobby_data(uint64_t lobby, const char* key, const char* value);
// The distance the game's node search asks Steam for (0 close, 1 default, 2 far, 3 worldwide), logged on change.
void search_distance(int value);
// How many other games the game is linked with now (PTDE: its node table; Remastered: Prepare to Co-op's links, D31).
int link_count();
// Diagnostics (RemoteControl "msgtrace N"): the next N new messages and bloodstains from linked games in the log, each
// with its first 64 bytes and the game that sent it (do games pass on what others wrote?).
void trace_messages(int lines);
// Remastered: an online extra (D4) in PTDE's layout (D2), from the carrier (any thread). `sent`: our own game's,
// captured; else it came from another Prepare to Co-op game, `peer` its Steam id (0 for our own). `db`: NetExtraMsg's
// database (protocol.h kDb*, PTDE's FrpgNetManImp order); `kind`: the item's kind (FrpgNetDbPacket +4 on PTDE;
// EventMeddle 0 is a multiplayer event, data[0..3] its id); `data`, `size`: the item. An arrival also goes where PTDE's
// database hooks sent it: a multiplayer event to the bells (bells::received), a Gravelord Servant's invitation to the
// world's curse (session::gravelord_invitation). False: leave the arrival out (a Gravelord Servant's end of disasters
// whose curse we did not take); a sent item is never left out.
bool extra(bool sent, int db, int kind, const uint8_t* data, size_t size, uint64_t peer);

}  // namespace coop::netlog
