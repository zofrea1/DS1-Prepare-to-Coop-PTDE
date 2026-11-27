// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "covenant.h"

#include "game.h"
#include "log.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace coop::covenant {

namespace {

// GetLocalPlayerVowType (0xD5FB20, no arguments): the local player's covenant, [[0x137D644]+0x3C] method +0x2E4.
constexpr uint32_t kGetVow = 0x00D5FB20;
// AddCurrentVowRankPoint (0xD600D0, no arguments): one rank point in the covenant the local player is in. The game's
// scripts call it for a Forest Hunter's kill (global_event.lua, OnDeadEvent_HostDead, INVADE_TYPE_ThievesGuild).
constexpr uint32_t kAddRankPoint = 0x00D600D0;

int call_vow() {
    int v = 0;
    __try {
        v = reinterpret_cast<int (__cdecl*)()>(kGetVow)() & 0xFF;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        v = 0;
    }
    return v;
}

bool call_rank_point() {
    __try {
        reinterpret_cast<void (__cdecl*)()>(kAddRankPoint)();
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

Pay pay_for(Deed deed, int v, int scale, bool forest, bool sunlight_here) {
    Pay pay;
    if (deed == Deed::BossFelled) {
        // The game's own rule (BlockClear2_1): a boss cleared with a Warrior of Sunlight in the party pays everyone
        // the Sunlight Medal's lot. The warrior's own comes CovenantRewards times.
        pay.goods = kSunlightMedal;
        pay.item = L"Sunlight Medal";
        pay.items = L"Sunlight Medals";
        pay.per = scale <= 0 ? 0 : v == kSunlight ? scale : sunlight_here ? 1 : 0;
        return pay;
    }
    if (scale <= 0) return pay;  // a Humanity, as before the covenants paid
    switch (v) {
        case kDarkwraith:
            if (deed == Deed::InvasionWon) pay.per = scale;
            break;
        case kChaos:
            // Humanity is the Chaos Servant's own coin too (offered to the Fair Lady): any deed pays it in full.
            pay.per = scale;
            break;
        case kDarkmoon:
            pay.goods = kSouvenir;
            pay.item = L"Souvenir of Reprisal";
            pay.items = L"Souvenirs of Reprisal";
            pay.per = scale;
            break;
        case kGravelord:
            pay.goods = kEyeOfDeath;
            pay.item = L"Eye of Death";
            pay.items = L"Eyes of Death";
            pay.per = scale;
            break;
        case kDragon:
            pay.goods = kDragonScale;
            pay.item = L"Dragon Scale";
            pay.items = L"Dragon Scales";
            pay.per = scale;
            break;
        case kForest:
            if (deed == Deed::InvasionWon && forest) {
                pay.rank_points = scale;
                pay.lot = kForestLot;
            }
            break;
        default:
            break;
    }
    return pay;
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
