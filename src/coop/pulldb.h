// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The pull databases' items with Remastered games (2.9.0; online-extras-design.md section 5). PTDE's game passes its
// messages to the games it is linked with as node packets, as in 2.8.0; Remastered games are not on its node network,
// and their own game asked FromSoftware's server for these items (src/dsr/coop/pulldb.h). So Prepare to Co-op hands
// our own items to the Remastered games we are linked with (session.cpp's carrier, NetExtra) and gives theirs to our
// game as a linked game's node packet. Between PTDE games nothing changes. Messages for now.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace coop::pulldb {

// Game thread: our own messages (the message database's list of those we wrote, at most its 6), each in its node
// packet's layout (pullitems.h); only those whose author is our Steam id.
std::vector<std::vector<uint8_t>> own_messages();

// Game thread: a Remastered game's message (pullitems::message_ok passed) into our game, as the kind-0 node packet a
// linked game sends. False if the game had no message database or the call failed.
bool add_message(const uint8_t* data);

}  // namespace coop::pulldb
