// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Aimed projectiles in the other players' games. A Soul Arrow cast at a locked-on enemy narrowly missed it on the
// other player's screen (2026-11-28 report, 60 tick). Each game makes its own copy of another player's bullet, and that
// copy leaves along the caster's character as our game shows it: the turn is close (the smoothed facing, a few
// degrees), but the pitch toward the target is not there (37 degrees down instead of the caster's 73 in the 2026-11-29
// two-PC test), and the copy has no target to home in on (handle -1, only a point; the caster's has the enemy). The
// caster's game now tells the others how each of its locked-on bullets left (direction, speed, the target as the
// enemy's net handle or the player's Steam id), and their games give their copy the same launch and the same target.
// Enemies' aimed bullets too (2.8.0, 2026-11-29 report: the Moonlight Butterfly's spread of wisps flew straight out of
// it on the guest's screen while the host's game moved it, and at the host on the host's): only the game that moves an
// enemy has its target, so a copy elsewhere left unaimed. That game now reports its enemy's aimed bullets with the
// enemy's net handle, and the others give their copies (the enemy moved by the network there) the same launch and
// target.

#include <cstddef>
#include <cstdint>

namespace coop::aimsync {

#pragma pack(push, 1)
// One of our bullets as it left (kBulletAim, session.cpp).
struct Aim {
    int32_t param = -1;     // its BulletParam id
    float vel[3] = {};      // its velocity (m/s)
    float quat[4] = {};     // its orientation
    uint8_t kind = 0;       // its target: 0 a point only, 1 an enemy (net), 2 a player (player)
    uint16_t net = 0;       // the enemy's net handle (chr+0x78)
    uint64_t player = 0;    // the player's Steam id
    float offset[4] = {};   // the target's offset (its lock-on point on the character)
    float point[4] = {};    // the target point (the game's default when it has a character)
    float age = 0;          // seconds from its birth to this report
    // Appended in 2.8.0's enemy reports (a shorter message reads as a player's: caster 0).
    uint8_t caster = 0;      // 0 the sender's own character, 1 an enemy the sender's game moves
    uint16_t caster_net = 0; // that enemy's net handle (chr+0x78)
};
#pragma pack(pop)

// Wraps the bullet initialization (both calls of 0x4241D0; PTDE 0xDA8170). False when the game's bytes differ.
bool install();
// Every frame on the game thread while in a session (`active`): our own aimed bullets born since the last frame go out
// through `send`, and the other players' reports are matched with their bullets' copies here.
void tick(bool active, void (*send)(const Aim& aim));
// Another player's report (from the message), matched on the next frames with their bullet's copy in our game.
void on_aim(uint64_t from, const Aim& aim);

}  // namespace coop::aimsync
