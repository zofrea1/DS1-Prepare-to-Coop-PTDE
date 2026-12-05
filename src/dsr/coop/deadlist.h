// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// A death in a session keeps the world as it is: the characters that died since the last rest stay dead in the
// reload of the player who fell, host or guest, as they do in every other game of the session. The game has the
// means: the list of a world's dead characters that a host sends a summoned phantom ("CHR " list, WorldChrMan
// 0xE3E540), which a load applies (0xE40EC0: the own world's list, or the host's in someone else's world). The
// host's list now comes with every death of a guest, the guests' with the host's, and the reload takes our own
// world's list merged with theirs. A team wipe still starts the world over, and so does a rest.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace coop::deadlist {

// The dead characters of the world in this game, as the game lists them for a phantom; empty while loading or
// unreadable. Game thread.
std::vector<uint8_t> build();
// Another player's list arrived: the host's (we are a co-op guest), or a co-op guest's (we host). Kept while we
// are dead; a reload that is still to take its list takes the new one.
void note_list(uint64_t from, bool from_host, const uint8_t* data, size_t size);
// A rest, ours or another player's: the world starts over in every game, and the lists from before it are void.
void note_rest();
// Our death's respawn warp goes (an individual death in a session, not a team wipe): the reload keeps the world's
// dead, ours merged with the host's (a guest) or the guests' (the host). False when it does not (a rest during our
// death, or no list): the reload starts the world over.
bool arm(bool own_world);
// A load that is neither a death nor a rest (the Death Knell's load to a far teammate or summon sign): the game's
// warp loads every map fresh, so each character our game had dead stood again in our game alone (2026-11-18: the
// host knelled to the guest in Firelink by a load, and the hollows the host had killed stood whole for the host,
// dead for the guest). Our game's list of the world's dead goes with the load, as with a death's reload, and our
// hurt enemies keep their health. False when there was nothing to give (the load starts the world over).
bool keep_for_load(bool own_world, const char* why);
// Per frame, game thread: drops the kept lists once we live again, and a list the load did not take.
void tick();
// A load of ours is to keep the world (a death's reload in a session, the Death Knell's load): a list was handed to
// the game for it and not taken yet.
bool keeps_world();

// The hurt enemies go with it. A reload makes every character it brings back whole: an enemy a teammate had worn
// down stood at full health in the fallen player's game only, while the other games went on from where it was
// (2026-10-23: the Black Knight the guest had hit stood whole for the guest after its death, and died in the
// host's game part of the way through the guest's fight). While a teammate is down each game sends them its hurt
// enemies (net handle, HP, max HP), as with the dead, and the reload that keeps the world puts that health back:
// each enemy's once our game has it with its co-op scaling in place, however far it is (its wounds last in the other
// games until a rest), and only up to a rest or our next load that starts the world over.
std::vector<uint8_t> build_hurt();
void note_hurt(uint64_t from, bool from_host, const uint8_t* data, size_t size);

}  // namespace coop::deadlist
