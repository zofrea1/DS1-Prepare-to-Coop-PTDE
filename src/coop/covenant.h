// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The covenants in Prepare to Co-op (2.8.0).
//
// The game's own covenant duties ran on its own multiplayer: a Darkwraith's Red Eye Orb invasion, the Forest
// Hunters' and the Darkmoon Blades' automatic summons, the Dragon Eye's duel, the Gravelord's curse, the Warriors
// of Sunlight helping at a boss. That multiplayer is off while Prepare to Co-op is on (vanillamp.cpp), and a mod's
// player base is far too small to split nine ways anyway. So the duties ride on what the mod has: its invasions,
// its sessions and its boss fights pay each player a covenant reward on top of what they paid before, so that a
// covenant can be levelled with the players there are.
//
// What a deed pays (one unit = one co-op player defeated, one invader repelled). The amounts are ours, the same for
// every player (no setting; CovenantRewards in the 2.8.0 test builds is gone). Every deed pays a Humanity per unit, as
// before the covenants, and the covenant's own reward comes on top of it:
//   Darkwraith            an invasion won: one Humanity more per unit
//   Chaos Servant         any deed: one Humanity more per unit
//   Blade of the Darkmoon any deed: 2 Souvenirs of Reprisal per unit
//   Gravelord Servant     an invasion won: 1 Eye of Death per invasion (not per unit, and none for an invader
//                         repelled: the eye curses other players' worlds)
//   Path of the Dragon    any deed: 2 Dragon Scales per unit
//   Forest Hunter         an invasion won with the host in the Darkroot Garden: 2 rank points with Alvina and a roll
//                         of the game's own Forest Hunter reward per unit
// A boss felled in a session: 2 Sunlight Medals for a Warrior of Sunlight, and, as in the game, one for everybody
// else in a session that has a Warrior of Sunlight in it (sunlight_medals).

#include <cstdint>

namespace coop::covenant {

// PlayerGameData+0x10B, the game's own numbering (GetLocalPlayerVowType).
enum Vow : int {
    kNone = 0,
    kWayOfWhite = 1,
    kPrincessGuard = 2,
    kSunlight = 3,
    kDarkwraith = 4,
    kDragon = 5,
    kGravelord = 6,
    kForest = 7,
    kDarkmoon = 8,
    kChaos = 9,
};

// The local player's covenant (kNone without a character).
int vow();
const wchar_t* vow_name(int vow);

enum class Deed { InvasionWon, InvaderRepelled };

struct Pay {
    int humanity = 1;                   // Humanity per unit (always)
    int32_t coin = 0;                   // the covenant's own reward (goods id; 0: none)
    int coin_per_unit = 0;              // ... per unit
    int coin_per_win = 0;               // ... per invasion won (the Gravelord Servant's Eye of Death)
    int rank_points = 0;                // covenant rank points per unit (the Forest Hunters')
    int lot = 0;                        // an item lot of the game's rolled per unit (0: none)
};

// What DEED pays a player of VOW. FOREST: the invasion was won with its host in the Darkroot Garden.
Pay pay_for(Deed deed, int vow, bool forest);
// The Sunlight Medals a boss felled in a session pays a player of VOW (0: none). SUNLIGHT_HERE: a Warrior of Sunlight
// is in the session (the game's own rule for the medal).
int sunlight_medals(int vow, bool sunlight_here);
// An item's name for the reward line ("Humanity", "Souvenirs of Reprisal", ...), singular for N == 1.
const wchar_t* item_name(int32_t goods, int n);

// The game's AddCurrentVowRankPoint, N times: N rank points in the covenant the player is in now.
void add_rank_points(int n);

constexpr int32_t kHumanity = 500;
constexpr int32_t kEyeOfDeath = 109;
constexpr int32_t kSouvenir = 374;
constexpr int32_t kSunlightMedal = 375;
constexpr int32_t kDragonScale = 1110;
// The game's own reward lots (global_event.lua: GetRateItem_IgnoreMultiPlay).
constexpr int kForestLot = 5000;
// How many of a covenant's own reward a unit pays (Souvenirs, Dragon Scales, rank points, a Warrior's medals).
constexpr int kCovenantRewards = 2;

}  // namespace coop::covenant
