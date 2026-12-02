// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "vanillamp.h"

#include "hook.h"
#include "log.h"

#include <windows.h>

#include <cstring>

namespace coop::vanillamp {

namespace {

// Every vanilla summon and invasion is a sign: a white or red soapstone's, a covenant's invisible one (the Forest
// Hunters' automatic summons), or an invader's (the Red Eye, Cracked Red Eye, Blue Eye Orbs and the Dragon Eye), which
// the world it goes to summons as soon as it arrives. Two steps make it a session:
//  * The summoner's game touches the sign (0x417D70, PTDE 0xDB3590). For a player's sign (+0xA8 == -1; PTDE +0x88) it
//    first opens its session (CreateSession, 0x50A740, at 0x417DDB; PTDE 0xD2D4F0 at 0xDB3613) and gives up when that
//    fails; an NPC's sign (and an NPC invader's black sign) has its entity there and makes no session. Here the call
//    fails for every player's sign.
//  * The sign owner's game gets the session's invitation in the sign manager's update and joins (PTDE 0xDB4250, read
//    at 0xDB4815, the drop at 0xDB481C). On Remastered that invitation comes from FromSoftware's server, which the
//    cut-off stops (cutoff.cpp), and its read has no twin mapped: no guard is placed there (map-sess.md 1d).
// The mod's own sessions open and join through game.cpp (create_session, join), never through these sites. The
// game's own lobbies are shared only among Prepare to Co-op players (steam.cpp), so both ends of a vanilla summon run
// these patches.
constexpr uintptr_t kTouchCreate = 0x417DDB;    // PTDE 0x00DB3613: call CreateSession (the only one in 0x417D70)
constexpr uintptr_t kCreateSession = 0x50A740;  // PTDE 0x00D2D4F0 (sess, timeout)

LONG g_summons = 0;

void note_summon() {
    const LONG n = InterlockedIncrement(&g_summons);
    if (n <= 5 || n % 100 == 0) {
        LOG_INFO("[coop] A player's summon sign was touched: the game's own summoning is off (%ld so far)", n);
    }
}

// In place of CreateSession at the touch: al = 0 (failed). PTDE's naked stub also popped its two arguments; on x64
// they are in registers, so a plain function does.
bool hk_touch_create(uintptr_t, uintptr_t) {
    note_summon();
    return false;
}

}  // namespace

bool install() {
    const bool ok = redirect_call(kTouchCreate, kCreateSession, reinterpret_cast<void*>(&hk_touch_create));
    if (ok) {
        LOG_INFO("[coop] The game's own summon signs and invasions are off (the co-op items take their place; its "
                 "invitations come only from FromSoftware's server, which is cut off)");
    } else {
        LOG_ERROR("[coop] The game's own summoning step does not match this build (%s); vanilla summons are not blocked",
                  last_error());
    }
    return ok;
}

const wchar_t* item_note(int32_t goods) {
    switch (goods) {
        case 100:  // White Sign Soapstone
        case 101:  // Red Sign Soapstone
            return L"Vanilla summons are off: use the Blessed or Crystal Eye Orb";
        case 102:  // Red Eye Orb
        case 111:  // Cracked Red Eye Orb
        case 113:  // Blue Eye Orb
        case 114:  // Dragon Eye
            return L"Vanilla invasions are off: use the Chaos Eye Orb";
        default:
            return nullptr;
    }
}

}  // namespace coop::vanillamp
