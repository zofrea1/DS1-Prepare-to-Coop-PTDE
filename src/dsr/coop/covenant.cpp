// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "covenant.h"

#include "game.h"
#include "hook.h"
#include "log.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace coop::covenant {

namespace {

// GetLocalPlayerVowType (no arguments): the local player's covenant, the local player (chr by entity 10000) method
// +0x5D8 (PTDE [[0x137D644]+0x3C] method +0x2E4). Remastered's Lua natives take the script context in rcx and ignore
// it here (0x4AC310 reads no argument).
constexpr uintptr_t kGetVow = 0x4AC310;  // PTDE 0xD5FB20
// AddCurrentVowRankPoint (no arguments): one rank point in the covenant the local player is in. The game's scripts
// call it for a Forest Hunter's kill (global_event.lua, OnDeadEvent_HostDead, INVADE_TYPE_ThievesGuild).
constexpr uintptr_t kAddRankPoint = 0x4AA800;  // PTDE 0xD600D0

int call_vow() {
    int v = 0;
    __try {
        v = reinterpret_cast<int (*)(uintptr_t)>(va(kGetVow))(0) & 0xFF;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        v = 0;
    }
    return v;
}

bool call_rank_point() {
    __try {
        reinterpret_cast<void (*)(uintptr_t)>(va(kAddRankPoint))(0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

int vow() {
    if (!game::in_game() || !game::player()) return kNone;
    const int v = call_vow();
    return v >= kNone && v <= kChaos ? v : kNone;
}

const wchar_t* vow_name(int v) {
    switch (v) {
        case kWayOfWhite: return L"Way of White";
        case kPrincessGuard: return L"Princess's Guard";
        case kSunlight: return L"Warrior of Sunlight";
        case kDarkwraith: return L"Darkwraith";
        case kDragon: return L"Path of the Dragon";
        case kGravelord: return L"Gravelord Servant";
        case kForest: return L"Forest Hunter";
        case kDarkmoon: return L"Blade of the Darkmoon";
        case kChaos: return L"Chaos Servant";
        default: return L"no covenant";
    }
}

Pay pay_for(Deed deed, int v, bool forest) {
    Pay pay;
    const bool won = deed == Deed::InvasionWon;
    switch (v) {
        case kDarkwraith:
            if (won) {
                pay.coin = kHumanity;
                pay.coin_per_unit = 1;
            }
            break;
        case kChaos:
            // Humanity is the Chaos Servant's own reward too (offered to the Fair Lady): one more for any deed.
            pay.coin = kHumanity;
            pay.coin_per_unit = 1;
            break;
        case kDarkmoon:
            pay.coin = kSouvenir;
            pay.coin_per_unit = kCovenantRewards;
            break;
        case kGravelord:
            if (won) {
                pay.coin = kEyeOfDeath;
                pay.coin_per_win = 1;
            }
            break;
        case kDragon:
            pay.coin = kDragonScale;
            pay.coin_per_unit = kCovenantRewards;
            break;
        case kForest:
            if (won && forest) {
                pay.rank_points = kCovenantRewards;
                pay.lot = kForestLot;
            }
            break;
        default:
            break;
    }
    return pay;
}

int sunlight_medals(int v, bool sunlight_here) {
    // The game's own rule (BlockClear2_1): a boss cleared with a Warrior of Sunlight in the party pays everyone the
    // Sunlight Medal's lot. The warrior's own comes kCovenantRewards times.
    return v == kSunlight ? kCovenantRewards : sunlight_here ? 1 : 0;
}

const wchar_t* item_name(int32_t goods, int n) {
    const bool one = n == 1;
    switch (goods) {
        case kHumanity: return L"Humanity";
        case kSouvenir: return one ? L"Souvenir of Reprisal" : L"Souvenirs of Reprisal";
        case kEyeOfDeath: return one ? L"Eye of Death" : L"Eyes of Death";
        case kDragonScale: return one ? L"Dragon Scale" : L"Dragon Scales";
        case kSunlightMedal: return one ? L"Sunlight Medal" : L"Sunlight Medals";
        default: return one ? L"item" : L"items";
    }
}

void add_rank_points(int n) {
    int done = 0;
    for (int i = 0; i < n; ++i) {
        if (!call_rank_point()) break;
        ++done;
    }
    LOG_INFO("[coop] Covenant: %d rank point(s) added (%ls)", done, vow_name(vow()));
}

}  // namespace coop::covenant
