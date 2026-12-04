// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The pull databases on Remastered (online-extras-design.md section 3; D4): the online extras the game asked
// FromSoftware's server for and got in its list replies. The server is cut off (D50), so Prepare to Co-op stands in
// for it: our own items go to the games we are linked with (session.cpp's carrier, NetExtra), and theirs come into our
// game's lists as the server's replies did, at the game's own interval and per-area counts. Messages, bloodstains
// (with the replay their ghost plays), wandering ghosts (into the list as they come) and curse statues.
// PTDE twin: src/coop/pulldb.h (its node network carries the items between PTDE games; it hands its own to Remastered
// games and takes theirs).

#include <cstddef>
#include <cstdint>
#include <vector>

namespace coop::pulldb {

// Writes the patches (once, from the session's first frame): a message and a bloodstain written offline, a bloodstain
// touched offline, and the register, replay, ghost upload and statue register requests kept from FromSoftware's
// server. False if this build does not match.
bool install();

// Game thread: our own messages (the game's list of those we wrote, at most its 6), each in PTDE's layout
// (pullitems.h) with our Steam id as its author and the area it was written in behind it when that is known.
// `listed`, when given, is set when the game's list was read (then an empty result means it holds none of ours).
std::vector<std::vector<uint8_t>> own_messages(bool* listed = nullptr);

// Game thread: a linked game's message (pullitems::message_ok passed, `size` bytes with the area behind it if one
// came; `seq` its NetExtra seq), kept for our game's next list.
void message_received(const uint8_t* data, size_t size, uint32_t seq);

// Game thread: a writer's list of its own messages (pullitems::own_list_read passed, `n` ids; `seq` its NetExtra seq):
// the messages of that writer kept for our game's lists that it does not name, and that came before it, are kept no
// longer (erased, or the oldest of seven). The game's own copy goes at its own time.
void messages_listed(uint64_t author, uint32_t seq, const uint64_t* ids, int n);

// Game thread: our own bloodstain (the game's own list holds the last one) in PTDE's layout, with our Steam id as its
// author and its replay inflated by the game, in PTDE's form and stored (pullitems::make_stain); empty if there is
// none. The game's inflate runs once for each of our stains.
std::vector<uint8_t> own_stain();

// Game thread: a linked game's bloodstain (pullitems::stain_ok passed, `size` bytes, its area behind it if one came),
// its replay in Remastered's form, kept for our game's next list.
void stain_received(const uint8_t* data, size_t size);

// Game thread: our own newest wandering ghost (the game adds ours to its list every 25 s) in PTDE's layout, with our
// Steam id as its author and its replay inflated by the game, in PTDE's form and stored; empty if there is none. The
// game's inflate runs once for each of our ghosts.
std::vector<uint8_t> own_ghost();

// Game thread: a linked game's wandering ghost (pullitems::ghost_ok passed, `size` bytes). One with no area (or one
// below 0 that is not ours: a PTDE floor's id Remastered may give another) goes into the game's list at once, as a
// list reply's entry, its replay in Remastered's form; one with an area waits for the game's ghost list round while
// we stand in that area (the game asks for its own area's only), and while the game asks for no lists (an arena quick
// match, or a floor of no area: 0x7F7A30) every one waits. The newest of each writer waits, at most the seconds it
// lasts.
enum class GhostFate { kIn, kTurnedDown, kWaits };
GhostFate ghost_received(const uint8_t* data, size_t size);

// Game thread: our own curse statues (the statue database's own list) in PTDE's layout, with our Steam id as their
// author.
std::vector<std::vector<uint8_t>> own_statues();

// Game thread: a linked game's curse statue (pullitems::statue_ok passed, `size` bytes, its area behind it if one
// came), kept for the game's next list rounds (the newest 64).
void statue_received(const uint8_t* data, size_t size);

// Game thread, every frame: the messages, bloodstains, curse statues and waiting wandering ghosts kept go into the
// game's lists at their own list intervals and counts, while the game would ask for lists (0x7F7A30: no arena quick
// match, a floor with an area); while it would not, the intervals wait.
void tick();

}  // namespace coop::pulldb
