// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The pull databases' items with Remastered games (2.9.0; online-extras-design.md section 5). PTDE's game passes its
// messages to the games it is linked with as node packets, as in 2.8.0; Remastered games are not on its node network,
// and their own game asked FromSoftware's server for these items (src/dsr/coop/pulldb.h). So Prepare to Co-op hands
// our own items to the Remastered games we are linked with (session.cpp's carrier, NetExtra) and gives theirs to our
// game as a linked game's node packet. Between PTDE games nothing changes. Messages, bloodstains, wandering ghosts and
// curse statues.

#include <cstddef>
#include <cstdint>
#include <set>
#include <vector>

namespace coop::pulldb {

// Game thread: our own messages (the message database's list of those we wrote, at most its 6), each in its node
// packet's layout (pullitems.h) with the area it was written in behind it when that is known; only those whose author
// is our Steam id. `listed`, when given, is set when the whole list was read (then an empty result means it holds none
// of ours).
std::vector<std::vector<uint8_t>> own_messages(bool* listed = nullptr);

// Game thread, every second also with no Remastered game linked: the areas of our own messages, bloodstain, newest
// wandering ghost and curse statues noted as they first show in our game's own lists (the floor we stand on then),
// so that one made before a link still goes with its area (pullitems.h).
void note_own_areas();

// Game thread: a Remastered game's message (pullitems::message_ok passed; `seq` its NetExtra seq, `via` the linked
// game it came from) into our game, as the kind-0 node packet a linked game sends, and kept (the newest 64, as the
// statues) for messages_again. False if the game had no message database or the call failed.
bool add_message(const uint8_t* data, uint32_t seq, uint64_t via);

// Game thread: a Remastered writer's list of its own messages (pullitems::own_list_read passed, `n` ids; `seq` its
// NetExtra seq, `via` the linked game it came from). The kept messages of that writer it does not name, and that came
// before it, are kept no longer (erased, or the oldest of seven); our game's copy goes at its own time. The list also
// says the writer's game is still there (messages_again).
void messages_listed(uint64_t author, uint32_t seq, const uint64_t* ids, int n, uint64_t via);

// Game thread, every 20 s: the kept messages into our game again, as a linked PTDE game's node packets bring its
// messages again (one still in the game's list is merged away), each while its writer's game is there: the game its
// last list or message came from is in `linked`, and that came within the last 300 s (the list goes every 120 s).
// The number handed over.
int messages_again(const std::set<uint64_t>& linked);

// Game thread: our own bloodstain (the bloodstain database's own list holds the last one), in its node packet's
// layout with its replay inflated and stored (pullitems::make_stain); empty if there is none, or its author is not
// our Steam id. The game's inflate runs once for each of our stains.
std::vector<uint8_t> own_stain();

// Game thread: a Remastered game's bloodstain (pullitems::stain_ok passed, `size` bytes) into our game, as the kind-0
// node packet a linked game sends. Its replay is checked whole again first (pullitems::stain_replay), as PTDE's
// reader trusts a replay's frame count. False if it is not one, or the call failed.
bool add_stain(const uint8_t* data, size_t size);

// Game thread: our own newest wandering ghost (the ghost database's items marked taken whose author is our Steam id),
// in its node packet's layout with its replay inflated and stored; empty if there is none. The game's inflate runs
// once for each of our ghosts.
std::vector<uint8_t> own_ghost();

// Game thread: a Remastered game's wandering ghost (pullitems::ghost_ok passed, `size` bytes) into our game, as the
// kind-1 node packet a linked game sends. Its replay is checked whole again first. False if it is not one, or the
// call failed (the game may still turn it down: out of the place range, or more seconds than its 40).
bool add_ghost(const uint8_t* data, size_t size);

// Game thread: our own curse statues (the statue database's own list), each in its node packet's layout
// (pullitems.h); only those whose author is our Steam id.
std::vector<std::vector<uint8_t>> own_statues();

// Game thread: a Remastered game's curse statue (pullitems::statue_ok passed) into our game at once, as the kind-0
// node packet a linked game sends, and kept (the newest 64, the database's +0x2C) for statues_again. False if the
// game had no statue database or the call failed.
bool add_statue(const uint8_t* data);

// Game thread: the kept statues into our game again, as a linked PTDE game sends its list again (every 20 s in the
// 2026-11-25 logs); one still in the list is merged away by the game. The number handed over.
int statues_again();

}  // namespace coop::pulldb
