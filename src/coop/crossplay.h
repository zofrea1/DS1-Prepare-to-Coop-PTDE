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
#include <string>
#include <utility>
#include <vector>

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

// True for a peer of our session now running Remastered (one who left is asked again when they come back: their game
// says which edition it is this time).
bool is_remastered_peer(uint64_t peer);

// Our game's own session lobby (the Steam lobby id SteamSessionLight keeps at +0x1A0, stored by its create and join
// tasks), 0 outside a session: WelcomeMore2.game_lobby for a Remastered guest (session-design 13.6). Only reads.
// With 0, `why` (if given) says in words what is missing: the session, its SteamSessionLight, or its lobby.
uint64_t game_lobby(std::string* why = nullptr);

// ---- A Remastered host (crossplay-design 10.3, D47): our game joins its session through a lobby no Steam lobby is.
// One of our own invitations (host_answer, while our game hosts; `self` our Steam id): kept as the fallback pattern,
// and checked once against ours made for the same lobby and host (the layout's runtime cross-check). Logs only a
// fault: with the check holding, a run with no Remastered player has no line from it.
void note_invitation(const uint8_t* data, uint32_t size, uint64_t self);
// The synthetic lobby for a Remastered host: an id in Steam's lobby form that no lobby has (host's account number).
uint64_t synthetic_lobby(uint64_t host);
// Game thread: an invitation for `lobby` hosted by `host` ([join type][flag][search result], what
// game::join_from_invitation reads), made with the game's own functions whether or not it ever hosted; the kept
// pattern if that fails. False: neither.
bool make_invitation(uint64_t lobby, uint64_t host, int32_t join_type, int32_t flag, std::vector<uint8_t>* out);
// Game thread, right before the game is handed that invitation: our game's Steam matchmaking answers for `lobby`
// (JoinLobby 0, members = `members` with the host first, owner = the host, its data empty, LeaveLobby ends it) and the
// lobby entry the join waits for is handed to the game once it asked to join (0x728750). Every member is then made
// by the game's own join; the host's (a Remastered player) connects without a handshake. False: hooks not in.
// host 0 cancels.
bool enter_remastered_session(uint64_t host, uint64_t lobby, const std::vector<uint64_t>& members);
// Game thread, every frame while we are a guest of a Remastered host (else once with none): the other PTDE players of
// our PTC lobby (not the host, not one dropped), `arrived` for one the host told us arrived whose Info said PTDE.
// While our game is in the synthetic lobby's session, an arrived one is made a member as a lobby's entry event would
// (its record sends our connect info), a record the game's packet path made for any of them gets that entry event,
// and one no longer listed leaves the game's session as a lobby's leave event would (two PTDE guests of a Remastered
// host see each other).
void set_ptde_fellows(const std::vector<std::pair<uint64_t, bool>>& fellows);

// ---- Remastered's own bonfire (crossplay-design.md section 8). Remastered has one bonfire our maps lack: the
// Catacombs' third, in Vamos's forge. A Remastered player names it by its warp id 1302962 (Welcome, kHomeward,
// kCutFollow: where to stand and respawn) or by its warp point 1300982 (the bonfire's Player part, the argument of
// WarpNextStage_Bonfire: kBonfireWarp, kTravel), and the Remastered build passes both on as they are. Our game, told
// either, would load m13_00 and find no such spot (it stands the player at the map's default start, a fall to death).
// It is given an id of its own instead (the Catacombs' first bonfire 1302960 as a respawn, the map's start 1300999 as
// a warp point) and the player is stood where a Remastered player arrives at that bonfire: its Player part's place
// (21.60, -157.30, 252.70), facing 0. That floor is ours too: m13_00's collisions, map pieces and navmesh are the same
// in both games. Only a Remastered player names these ids, so PTDE<->PTDE play never meets them.
struct StandIn {
    int32_t own;  // what our game is given instead: a bonfire (warp id) or a warp point
    int32_t map;  // the map it is in (area and block)
    float x, y, z, angle;
};
// `id` (a warp id or a warp point) is Remastered's own: true, and its stand-in in `out`.
bool stand_in(int32_t id, StandIn* out);
// What our game is given for `id`: its stand-in's own id, else `id` itself.
int32_t own_bonfire(int32_t id);

}  // namespace coop::crossplay
