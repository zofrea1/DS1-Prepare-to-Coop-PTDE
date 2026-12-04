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
#include <vector>

namespace coop::pulldb {

// Game thread: our own messages (the message database's list of those we wrote, at most its 6, and its items marked
// ours, each id once), each in its node packet's layout (pullitems.h); only those whose author is our Steam id.
std::vector<std::vector<uint8_t>> own_messages();

// Game thread, while Remastered games are linked: a diagnostic line about our messages (xplay21k, 2026-12-03: one on
// the ground reached no Remastered game and no line said why): the database, the write's gate, its own requests (the
// first node's and request's bytes), its items marked ours (the first one's bytes) and how many own_messages gave
// (`carried`). When the counts change, else once a minute (at most 60 of those).
void own_messages_state(size_t carried);

// Game thread: a Remastered game's message (pullitems::message_ok passed) into our game, as the kind-0 node packet a
// linked game sends. False if the game had no message database or the call failed.
bool add_message(const uint8_t* data);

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
