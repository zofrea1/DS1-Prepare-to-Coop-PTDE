// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Cross-play, the PTDE half (ds1sc-re/remastered-port/crossplay-design.md section 10, decisions D2, D46, D47, D65):
// a Remastered player in our PTC session becomes a member of the game's own session, made by the game's DLNR accept
// and connected without a handshake. Its session frames travel on PTC's channel as GameFrames (protocol.h), already
// in PTDE's layout: the Remastered build translates both ways.
//
// Nothing here touches the game until the first Remastered player is seen: then the hooks go in, once, after every
// site's bytes were checked. With no Remastered player in the session every hook passes straight through, so
// PTDE<->PTDE play is the same as without this file.

#include <cstdint>

namespace coop::crossplay {

// How a frame leaves (session.cpp): GameFrameMsg{game kGamePtde, kind 0, sub 1 reliable / 0 not, flags} around one
// canonical frame [u32 type][u32 size][payload].
using FrameSender = bool (*)(uint64_t to, const uint8_t* frame, uint32_t size, bool reliable);
void set_frame_sender(FrameSender fn);

// A PTC peer of our session and its game (Hello / Welcome `game`, protocol.h Game). A Remastered one gets a
// member in the game's session while we are in one.
void peer_game(uint64_t peer, uint8_t game);
// The peer left our PTC session (or was dropped): its member leaves the game's session as a lobby member would.
void peer_gone(uint64_t peer);
// A kGameFrame from a peer (any thread): held until the game's next receive poll hands it to the member's queue.
void on_game_frame(uint64_t from, uint8_t game, uint8_t kind, uint8_t sub, uint8_t flags, const uint8_t* data,
                   uint32_t size);
// Game thread, every frame: hooks in on the first Remastered peer, members made and removed, the log.
void tick();

// True for a peer seen running Remastered (still in the session or not).
bool is_remastered_peer(uint64_t peer);

// Our game's own session lobby (the Steam lobby id SteamSessionLight keeps at +0x1A0, stored by its create and join
// tasks), 0 outside a session: WelcomeMore2.game_lobby for a Remastered guest (session-design 13.6). Only reads.
uint64_t game_lobby();

}  // namespace coop::crossplay
