// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The pull databases on Remastered (online-extras-design.md section 3; D4): the online extras the game asked
// FromSoftware's server for and got in its list replies. The server is cut off (D50), so Prepare to Co-op stands in
// for it: our own items go to the games we are linked with (session.cpp's carrier, NetExtra), and theirs come into our
// game's lists as the server's replies did, at the game's own interval and per-area counts. Messages and bloodstains
// (with the replay their ghost plays) for now.
// PTDE twin: src/coop/pulldb.h (its node network carries the items between PTDE games; it hands its own to Remastered
// games and takes theirs).

#include <cstddef>
#include <cstdint>
#include <vector>

namespace coop::pulldb {

// Writes the patches (once, from the session's first frame): a message and a bloodstain written offline, a bloodstain
// touched offline, and the register and replay requests kept from FromSoftware's server. False if this build does not
// match.
bool install();

// Game thread: our own messages (the game's list of those we wrote, at most its 6), each in PTDE's layout
// (pullitems.h) with our Steam id as its author.
std::vector<std::vector<uint8_t>> own_messages();

// Game thread: a linked game's message (pullitems::message_ok passed), kept for our game's next list.
void message_received(const uint8_t* data);

// Game thread: our own bloodstain (the game's own list holds the last one) in PTDE's layout, with our Steam id as its
// author and its replay inflated by the game, in PTDE's form and stored (pullitems::make_stain); empty if there is
// none. The game's inflate runs once for each of our stains.
std::vector<uint8_t> own_stain();

// Game thread: a linked game's bloodstain (pullitems::stain_ok passed, `size` bytes), its replay in Remastered's form,
// kept for our game's next list.
void stain_received(const uint8_t* data, size_t size);

// Game thread, every frame: the messages and bloodstains kept go into the game's lists at their own list intervals
// and per-area counts.
void tick();

}  // namespace coop::pulldb
