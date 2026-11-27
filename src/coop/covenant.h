// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The covenants in Prepare to Co-op (2.8.0).
//
// The game's own covenant duties ran on its own multiplayer: a Darkwraith's Red Eye Orb invasion, the Forest
// Hunters' and the Darkmoon Blades' automatic summons, the Dragon Eye's duel, the Gravelord's curse, the Warriors
// of Sunlight helping at a boss. That multiplayer is off while Prepare to Co-op is on (vanillamp.cpp), and a mod's
// player base is far too small to split nine ways anyway. So the duties ride on what the mod has: its invasions,
// its sessions and its boss fights pay each player in the coin of the covenant they are in, and more of it than
// the game did (CovenantRewards), so that a covenant can be levelled with the players there are.
//
// What a deed pays, per covenant (one unit = one co-op player defeated, one invader repelled, one boss felled):
//   An invasion won            Darkwraith: Humanity; Blade of the Darkmoon: Souvenir of Reprisal; Gravelord Servant:
//                              Eye of Death; Path of the Dragon: Dragon Scale; Forest Hunter in the Darkroot Garden:
//                              a covenant rank point with Alvina and a roll of the game's own Forest Hunter reward;
//                              everyone else a Humanity, as before.
//   An invader repelled        Blade of the Darkmoon: Souvenir of Reprisal (the invader is the guilty one); Gravelord
//                              Servant: Eye of Death; Path of the Dragon: Dragon Scale; everyone else a Humanity.
//   A boss felled in a session Warrior of Sunlight: Sunlight Medal; and, as in the game, one for everybody else in
//                              a session that has a Warrior of Sunlight in it.
// A covenant's own coin comes CovenantRewards times (2 by default); a Humanity that is not a covenant's coin comes
// once, as it always did.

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

enum class Deed { InvasionWon, InvaderRepelled, BossFelled };

struct Pay {
    int32_t goods = 500;               // the item one unit pays (goods id)
    int per = 1;                       // ... and how many of it
    const wchar_t* item = L"Humanity"; // its name, for the line
    const wchar_t* items = L"Humanity"; // ... and for more than one
    int rank_points = 0;               // covenant rank points on top, per unit (the Forest Hunters')
    int lot = 0;                       // an item lot of the game's rolled on top, per unit (0: none)
};

// What one unit of DEED pays a player of VOW. SCALE = CovenantRewards (0: the covenants pay nothing of their own).
// FOREST: the deed was done in the Darkroot Garden. SUNLIGHT_HERE: a Warrior of Sunlight is in the session (the
// game's own rule for the medal). `per` 0: nothing.
Pay pay_for(Deed deed, int vow, int scale, bool forest, bool sunlight_here);

// The game's AddCurrentVowRankPoint, N times: N rank points in the covenant the player is in now.
void add_rank_points(int n);

constexpr int32_t kHumanity = 500;
constexpr int32_t kEyeOfDeath = 109;
constexpr int32_t kSouvenir = 374;
constexpr int32_t kSunlightMedal = 375;
constexpr int32_t kDragonScale = 1110;
// The game's own reward lots (global_event.lua: GetRateItem_IgnoreMultiPlay).
constexpr int kForestLot = 5000;

}  // namespace coop::covenant
