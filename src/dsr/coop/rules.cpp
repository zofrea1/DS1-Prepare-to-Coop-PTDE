// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered port of PTDE rules.cpp lines 1-4078 (the first half; rules_part2.cpp holds the rest and every public
// rules.h function). The helpers both halves share are declared in rules_internal.h and defined here in
// coop::rules::detail; what only this half uses stays in anonymous namespaces. Every RVA carries its PTDE address.
#include "rules.h"
#include "rules_internal.h"

#include "bells.h"
#include "deadlist.h"
#include "drops.h"
#include "farenemies.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "motion.h"
#include "partylist.h"
#include "session.h"
#include "spectate.h"
#include "summons.h"
#include "text.h"
#include "world.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#pragma intrinsic(_ReturnAddress)

namespace coop::rules::detail {

namespace {

// The game's own functions, called by RVA.
template <typename Fn>
Fn game_fn(uintptr_t rva) {
    return reinterpret_cast<Fn>(image() + rva);
}

// An RVA as the Remastered RE notes write it (image base 0x140000000), for the log.
unsigned long long note_va(uintptr_t rva) { return 0x140000000ull + rva; }

// The return address of the call that brought a mid-hook at a function's first instruction there, as an RVA.
uintptr_t caller_rva(const Regs& r) { return *ptr<uintptr_t>(r.rsp) - image(); }

int install_one(const char* what, bool ok) {
    if (!ok) LOG_ERROR("[coop] Hook not installed: %s (code does not match this build)", what);
    return ok ? 0 : 1;
}

// One hook of an install_* function: a failure says which site and why (hook.h's last_error).
bool hooked(bool ok, uintptr_t rva) {
    if (!ok) LOG_ERROR("[coop] Hook at %llX not installed: %s", note_va(rva), last_error());
    return ok;
}

}  // namespace

State g_state;

// ---------------------------------------------------------------- leaving the session
// FrpgSessionManagerImp's leave (0x50B420, rcx = manager) is called from many rules. In a seamless session the ones
// that end co-op by design are skipped; network failures, invasions and our own leave still run.
//
// Remastered: LeaveSession (Lua) and WarpNextStageKick do not call the leave and the PartyMemberInfo reset one after the
// other as PTDE's do (0xD62914/0xD6291A, 0xD6297F/0xD62985); both go to one helper (0x2EA820: the leave, then a jump to
// the reset), and LeaveSession reaches it by a jump of its own (0x4AED22), so it has no return address there. Its rule
// is applied in the native (hk_lua_leave) and WarpNextStageKick's at its call of the helper (hk_warp_kick_leave), once
// for both halves: PTDE's two rules (allow_leave, allow_party_reset) give the same answer at these four sites. The
// helper's own leave call is then not decided again.
namespace {
constexpr uintptr_t kLeave = 0x50B420;  // PTDE 0x00D2B460
// Return addresses (RVAs) of the calls that are skipped.
constexpr uintptr_t kRetLuaLeave = 0x4AED22;     // PTDE 0x00D62919 Lua LeaveSession (boss kill, phantom rules): its jump
constexpr uintptr_t kRetWarpKick = 0x4AEA3A;     // PTDE 0x00D62984 WarpNextStageKick away from someone's world
constexpr uintptr_t kRetStepEnd = 0x28C8A3;      // PTDE 0x00EE2A97 in-game step ends (any map load by the host)
constexpr uintptr_t kRetIdleTimer = 0x50FB7C;    // PTDE 0x00D2D0EC session idle timer
constexpr uintptr_t kRetRoomTimeout = 0x50BC77;  // PTDE 0x00D2EE69 host: nobody joined the room in time
constexpr uintptr_t kRetMapChange = 0x25009A;    // PTDE 0x00EFDDE9 host walked into another map block
constexpr uintptr_t kRetAfterLoad = 0x2510A9;    // PTDE 0x00EFCC22 after a load with fewer than two members
constexpr uintptr_t kRetWarpRestart = 0x480647;  // PTDE 0x00D742CA event restart warp
// PartyMemberInfo reset (0x2EA860, rcx = PartyMemberInfo, dl) that follows three of those leaves. The first two are the
// helper's (above), named by the same sites.
constexpr uintptr_t kPartyReset = 0x2EA860;            // PTDE 0x00EA1CB0
constexpr uintptr_t kRetLuaLeaveParty = kRetLuaLeave;  // PTDE 0x00D6291F
constexpr uintptr_t kRetWarpKickParty = kRetWarpKick;  // PTDE 0x00D6298A
constexpr uintptr_t kRetMapChangeParty = 0x2500A9;     // PTDE 0x00EFDDFA
// The helper, its own leave call's return, LeaveSession's native at the instruction after its PartyMemberInfo read
// (rsp = its frame: sub rsp,28h), and WarpNextStageKick's call of the helper.
constexpr uintptr_t kLeavePartyHelper = 0x2EA820;  // PTDE 0x00EA1F20 (the same pair, which LeaveSession did not use)
constexpr uintptr_t kRetHelperLeave = 0x2EA83C;    // PTDE 0x00EA1F2D
constexpr uintptr_t kLuaLeaveSite = 0x4AED19;      // PTDE 0x00D62914 (the leave call)
constexpr uintptr_t kWarpKickLeaveSite = 0x4AEA35;  // PTDE 0x00D6297F

int g_blocked_leaves = 0;
// The helper's leave call that follows a decision made by its caller (same thread, straight after).
thread_local bool t_leave_decided = false;
using LeavePartyFn = uint8_t (*)(uintptr_t party, uint8_t flag);
uintptr_t g_leave_party_helper = 0;
}  // namespace

// Set while this process hosts a seamless session, and cleared only once the game session is solo.
// Survives finish() clearing the role, so a guest disconnect that arrives a moment later still does not
// take the host to the title screen.
bool g_seamless_hosted = false;
// Item own-world writes (see below) must not be broadcast as shared progress.
int g_flag_quiet = 0;

bool seamless_rules() { return g_state.active && !g_state.leaving && !g_state.invader; }

// An invader's Death Knell to a summon sign in a map not loaded here (1.5.0) goes by a load into the host's map, as a
// co-op guest's does (world::warp_now). An invader's leaves are the game's own (seamless_rules), so that load's
// WarpNextStageKick left the session and the invasion ended once the load was over (Grok review 8fcccb69). For that
// one load (armed with the knell's placement, until it is over or kInvaderKnellLoadFor without one) the load's own
// leaves are skipped and the load is marked as the host's world, as for a co-op guest; the invader's death, the host's
// send-home and every other leave stay the game's own.
bool g_invader_knell_load = false;

namespace {
ULONGLONG g_invader_knell_at = 0;
constexpr ULONGLONG kInvaderKnellLoadFor = 30000;

bool invader_knell_load() {
    return g_invader_knell_load && g_state.active && g_state.invader && !g_state.leaving &&
           GetTickCount64() - g_invader_knell_at < kInvaderKnellLoadFor;
}

// An invader stays through two of the game's area rules (1.9.0), as a co-op guest does: walking into another map block
// (kRetMapChange; the multiplayer walls are down for invaders) and the event scripts' matching check. That check is
// eventCommon's OnMatchingCheck and OnMatchingError (Lua event 4064, slots 3 and 4), the only scripts that call
// LeaveSession: when a player arrives (AliveMotion_wait, SummonMotion_wait) the host's game asks IsMatchingMultiPlay
// (PTDE 0xD5ED80 -> 0xDB0720: the vanilla covenant invasions' rules, Forest Hunters, Darkmoon Blades, the Path of the
// Dragon, and the host's play region, PlayerIns+0x284 below -9) and, when it fails, tells that player's game to leave.
// Our invasions are matched by this mod; a Deck invasion of 2026-11-14 ended there 2.5 minutes in. The invader's
// death, the host's send-home, loads and network failures stay the game's own.
bool invader_stays(uintptr_t ret) {
    return g_state.active && g_state.invader && !g_state.leaving && (ret == kRetLuaLeave || ret == kRetMapChange);
}

// A co-op guest's leave_session looks to the host like the whole session ended. These callers then run the
// title leave when only one member remains. Vanilla phantom leave does not title-kick the host; block these
// only for the seamless host, in its own world, while the game session is still hosting.
constexpr uintptr_t kRetMemberLeft = 0x50CCBB;      // PTDE 0x00D2E83F
constexpr uintptr_t kRetMemberLeftMenu = 0x416222;   // PTDE 0x00DB4A4A
constexpr uintptr_t kRetMemberLeftMenu2 = 0x416283;  // PTDE 0x00DB4AD1
// Remastered has a third caller of the same kind (no PTDE twin): sign code that leaves when its sign is gone (+0x168
// 0) and at most one member is left, as 0x416222 does. One calls the leave (0x41964D), one jumps to it (0x4179E9, from
// 0x4179C0) and has no return address of its own: a mid-hook before that jump (kMemberLeftMenu3Jump) asks for it.
constexpr uintptr_t kRetMemberLeftMenu3 = 0x419652;
constexpr uintptr_t kRetMemberLeftMenu3Jump = 0x4179E9;
constexpr uintptr_t kMemberLeftMenu3Jump = 0x4179DE;  // mov rcx,[SessMan] ; add rsp,28h ; jmp leave
constexpr uintptr_t kMemberLeftMenu3Done = 0x4179EE;  // add rsp,28h ; ret

bool host_stays(uintptr_t ret) {
    if (ret != kRetMemberLeft && ret != kRetMemberLeftMenu && ret != kRetMemberLeftMenu2 &&
        ret != kRetMemberLeftMenu3 && ret != kRetMemberLeftMenu3Jump) {
        return false;
    }
    // A host who is disbanding lets the game end the session when the last guest has left, as it does after
    // the Black Separation Crystal's menu.
    if (g_state.closing) return false;
    if (!g_seamless_hosted || g_state.invader || !game::own_world() || game::session_state() != 3) return false;
    if (++g_blocked_leaves <= 50) LOG_INFO("[coop] Kept the host in the world (leave from %llX skipped)", note_va(ret));
    return true;
}

// The game's own ways out of a session that end a join or an invasion, by the return address of their leave call.
// Remastered's "messages piling up" leave (PTDE 0xD2D310) is a jump (0x50B4D2) with no return address of its own.
const char* leave_name(uintptr_t ret) {
    switch (ret) {
        case 0x50BCD1: return "OnIrregularLeaveSession: network memory low (0x485C10)";
        case 0x50BD66: return "OnBeThxKickOut (0x486160)";
        case kRetLuaLeave: return "LeaveSession, from an event script (0x4AED10: the matching check, Lua event 4064)";
        case kRetMapChange: return "walked into another map block (0x25009A)";
        case kRetWarpKick: return "WarpNextStageKick, an event script sending this player home (0x4AE9C0)";
        case 0x485C5E: return "OnFpsDisconnection (Remastered only)";
        case 0x485CBE: return "OnDSServerDisconnection (Remastered only)";
        case 0x485D1E: return "OnMultiplayerPrivilegesLost (Remastered only)";
        default: return "";
    }
}

bool allow_leave(uintptr_t ret) {
    if (host_stays(ret)) return false;
    if (invader_stays(ret)) {
        if (++g_blocked_leaves <= 50) {
            LOG_INFO("[coop] Kept the invasion (leave from %llX skipped) %s", note_va(ret), leave_name(ret));
        }
        return false;
    }
    if (invader_knell_load() && (ret == kRetWarpKick || ret == kRetStepEnd || ret == kRetMapChange ||
                                 ret == kRetAfterLoad || ret == kRetWarpRestart)) {
        if (++g_blocked_leaves <= 50) {
            LOG_INFO("[coop] Kept the invasion through the Death Knell's load (leave from %llX skipped) %s",
                     note_va(ret), leave_name(ret));
        }
        return false;
    }
    if (!seamless_rules()) {
        // An invader's leaves (and a joiner's that we did not ask for) are the game's own: which one, for the joins that
        // fell through in the 2026-10-25 test.
        static int lines = 0;
        if (g_state.active && !g_state.leaving && ++lines <= 30) {
            LOG_INFO("[coop] Session leave from %llX (the game's own; %u bytes waiting to be sent, session state %d, "
                     "join step %d) %s", note_va(ret), game::pending_send_bytes(), game::session_state(),
                     game::join_step(), leave_name(ret));
        }
        // The game's own way home for an invader (its victory's or its death's WarpNextStageKick, ...): its load is
        // aimed at where we stood before it starts (session.cpp, 1.9.0).
        if (g_state.active && g_state.invader) session::invader_leaving();
        return true;
    }
    switch (ret) {
        case kRetStepEnd:
            // This destructor runs for a map load and again a few seconds after the last guest leaves.
            // leave_session would save a spot with no floor. Ending the session here closed the world on
            // its own, and the next join never got past "host data not received".
            if (++g_blocked_leaves <= 50) LOG_INFO("[coop] Kept the session (leave from %llX skipped)", note_va(ret));
            return false;
        case kRetLuaLeave:
        case kRetWarpKick:
        case kRetIdleTimer:
        case kRetRoomTimeout:
        case kRetMapChange:
        case kRetAfterLoad:
        case kRetWarpRestart:
            if (++g_blocked_leaves <= 50) LOG_INFO("[coop] Kept the session (leave from %llX skipped)", note_va(ret));
            return false;
        default:
            LOG_INFO("[coop] Session leave from %llX allowed (%u bytes waiting to be sent) %s", note_va(ret),
                     game::pending_send_bytes(), leave_name(ret));
            return true;
    }
}

bool allow_party_reset(uintptr_t ret) {
    if (invader_knell_load() && (ret == kRetWarpKickParty || ret == kRetMapChangeParty)) return false;
    if (invader_stays(ret == kRetLuaLeaveParty ? kRetLuaLeave : ret == kRetMapChangeParty ? kRetMapChange : 0)) {
        return false;
    }
    if (!seamless_rules()) return true;
    return ret != kRetLuaLeaveParty && ret != kRetWarpKickParty && ret != kRetMapChangeParty;
}

// The leave's first instruction: [rsp] is the caller's return address. Skipped = return at once (the leave returns
// nothing).
void hk_leave(Regs& r) {
    const uintptr_t from = caller_rva(r);
    const bool decided = t_leave_decided;
    t_leave_decided = false;
    if (decided && from == kRetHelperLeave) return;
    if (!allow_leave(from)) coop::ret(r, r.rax);
}

void hk_party_reset(Regs& r) {
    if (!allow_party_reset(caller_rva(r))) coop::ret(r, r.rax);
}

// LeaveSession's native after its PartyMemberInfo read: skipped = the native returns (its frame is 0x28 bytes), with
// neither the leave nor the reset run.
void hk_lua_leave(Regs& r) {
    if (allow_leave(kRetLuaLeave) && allow_party_reset(kRetLuaLeaveParty)) {
        t_leave_decided = true;
        return;
    }
    set_stack(r, r.rsp + 0x30, *ptr<uintptr_t>(r.rsp + 0x28));
}

uint8_t hk_warp_kick_leave(uintptr_t party, uint8_t flag) {
    if (!allow_leave(kRetWarpKick) || !allow_party_reset(kRetWarpKickParty)) return 0;
    t_leave_decided = true;
    return reinterpret_cast<LeavePartyFn>(g_leave_party_helper)(party, flag);
}

void hk_member_left_menu3(Regs& r) {
    if (host_stays(kRetMemberLeftMenu3Jump)) jump_rva(r, kMemberLeftMenu3Done);
}
}  // namespace

bool install_leave() {
    static const uint8_t k[6] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20};  // push rbx ; sub rsp,20h
    static const uint8_t kLua[5] = {0x33, 0xD2, 0x48, 0x8B, 0xC8};     // xor edx,edx ; mov rcx,rax
    // mov rcx,[SessMan] ; add rsp,28h ; jmp leave
    static const uint8_t kMenu3[16] = {0x48, 0x8B, 0x0D, 0x2B, 0x56, 0x86, 0x01, 0x48,
                                       0x83, 0xC4, 0x28, 0xE9, 0x32, 0x3A, 0x0F, 0x00};
    bool ok = hooked(mid_hook(kLeave, k, sizeof(k), &hk_leave), kLeave);
    ok = hooked(mid_hook(kLuaLeaveSite, kLua, sizeof(kLua), &hk_lua_leave), kLuaLeaveSite) && ok;
    ok = hooked(redirect_call(kWarpKickLeaveSite, kLeavePartyHelper, reinterpret_cast<const void*>(&hk_warp_kick_leave),
                              &g_leave_party_helper), kWarpKickLeaveSite) && ok;
    ok = hooked(mid_hook(kMemberLeftMenu3Jump, kMenu3, sizeof(kMenu3), &hk_member_left_menu3), kMemberLeftMenu3Jump) && ok;
    return ok;
}

bool install_party_reset() {
    static const uint8_t k[5] = {0x40, 0x53, 0x57, 0x41, 0x57};  // push rbx ; push rdi ; push r15
    return hooked(mid_hook(kPartyReset, k, sizeof(k), &hk_party_reset), kPartyReset);
}

// ---------------------------------------------------------------- a guest leaving is not the master leaving
// When a member's character is taken out of the party, 0x485F70 (PTDE 0xD79380) shows the "left" notice and looks at
// that member's summon type (remote player data +0x118, PTDE +0x110). Type 0 means the master of the world: the game
// shows "Disconnected from master of world" (20001025), requests a save, raises flag 4047 and arms the event
// script's OnLeave_Limit for five seconds later. That handler sets the sign warp and kicks the player back to
// where they were summoned from. A co-op guest keeps their own body and is never given a summon type, so on
// the host's side every guest who left looked like the master leaving: five seconds later the host was warped
// to a summon sign that never existed (no map, no floor), and the save made on the way out put them there
// again on the next load. In one's own world nobody else is the master, so the return home is not armed
// there. A co-op guest is taken home by the session code and is not armed either.
//
// Remastered tests the type the other way round (test esi,esi ; jne end ; call save): the mid-hook sits on the save
// call, which only the master reaches, and goes to the function's end when the return home is not armed.
namespace {
constexpr uintptr_t kMasterLeftSite = 0x4860A4;  // PTDE 0x00D79481 (test bl,bl ; je 0xD794E1 ; call 0xD6B2A0)
constexpr uintptr_t kMasterLeftSave = 0x2CA850;  // PTDE 0x00D6B2A0 save request, the first call of the armed branch
constexpr uintptr_t kMasterLeftEnd = 0x48610B;   // PTDE 0x00D794E1

bool arm_master_left() {
    const char* why = nullptr;
    if (game::own_world()) {
        why = "this is our own world";
    } else if (g_state.active && g_state.guest && !g_state.invader) {
        why = "the session takes a co-op guest home";
    }
    if (!why) return true;
    static int lines = 0;
    if (++lines <= 40) LOG_INFO("[coop] A player left: the game's return home is not armed (%s)", why);
    return false;
}

void hk_master_left(Regs& r) {
    if (!arm_master_left()) jump_rva(r, kMasterLeftEnd);
}

// Flag 4047 ("leaving in progress") makes the whole handler return at once in both games (PTDE 0xD793E7; here
// 0x485FBB reads it into bl, and bl or 0x758F80's answer goes to the end). Remastered's Gwyndolin (11510900) and Four
// Kings (11600001) events raise it right after their boss's death cutscene, which PTDE's do not (D57): a member who
// left after those fights would get no notice and no rule here. While 4047 is on only because one of those two set it,
// the handler runs as on PTDE. The flag write hook keeps g_leaving_flag_by_boss (note_leaving_flag); 4047 itself is
// never shared or mirrored (shared_flag, the progress mirror and the flag store switch leave it out).
constexpr uintptr_t kMasterLeftFlagRead = 0x485FC0;  // mov ecx,ebp ; movzx ebx,al (al = flag 4047)
constexpr int kFlagLeaving = 4047;
constexpr int kLeavingFlagBosses[] = {11510900, 11600001};
bool g_leaving_flag_by_boss = false;

void hk_master_left_flag(Regs& r) {
    if ((r.rax & 0xFF) == 0) {
        g_leaving_flag_by_boss = false;
        return;
    }
    if (!g_leaving_flag_by_boss) return;
    r.rax &= ~static_cast<uintptr_t>(0xFF);
    static int lines = 0;
    if (++lines <= 20) {
        LOG_INFO("[coop] A player left while flag 4047 is on from the boss's event (Remastered's Gwyndolin / Four "
                 "Kings): handled as PTDE does without it");
    }
}
}  // namespace

// The flag write hook's report: a write of 4047 by one of those two events (`event` is the event's id, -1 for none).
void note_leaving_flag(int id, bool on, int event) {
    if (id != kFlagLeaving) return;
    bool by_boss = false;
    for (int e : kLeavingFlagBosses) by_boss = by_boss || e == event;
    g_leaving_flag_by_boss = on && by_boss;
}

bool install_master_left() {
    static const uint8_t k[5] = {0xE8, 0xA7, 0x47, 0xE4, 0xFF};      // call 0x2CA850 (kMasterLeftSave)
    static const uint8_t kFlag[5] = {0x8B, 0xCD, 0x0F, 0xB6, 0xD8};  // mov ecx,ebp ; movzx ebx,al
    const bool ok = hooked(mid_hook(kMasterLeftSite, k, sizeof(k), &hk_master_left), kMasterLeftSite);
    return hooked(mid_hook(kMasterLeftFlagRead, kFlag, sizeof(kFlag), &hk_master_left_flag), kMasterLeftFlagRead) && ok;
}

// ---------------------------------------------------------------- a guest's bloodstain
// The death penalty (0x48A5A0, PTDE 0xD78B10, the event script's UpDateBloodMark) writes the bloodstain record
// (position, map, souls, humanity). In one's own world the position is where the player's replay record starts
// (PlayerIns+0x7A0, PTDE +0x5E0: a few seconds before the death). In someone else's world the game takes the place the
// player was summoned from instead, because a phantom's stain belongs in their own world. A co-op guest was never
// summoned from anywhere: the stain went to coordinates that were never filled in, in a map they were not in, and the
// souls could not be found in either world. Remastered Seamless Co-op answers this "own world?" test with "not an
// invader"; a co-op guest's stain is left where they fell, in the world they are playing in, and it is at the same
// place when they are back home.
//
// Remastered asks the own-world getter (0x2CB180) there instead of reading GameMan+0xB4F: the call is redirected.
namespace {
constexpr uintptr_t kBloodWorldSite = 0x48A698;  // PTDE 0x00D78BA0 (cmp byte ptr [eax+0B4Fh],0): call 0x2CB180
constexpr uintptr_t kOwnWorldGetter = 0x2CB180;
constexpr uintptr_t kChrReplay = 0x7A0;          // PTDE 0x5E0
constexpr uintptr_t kReplayStart = 0x44;         // PTDE 0x20 (x, y, z)
constexpr uintptr_t kReplayMap = 0x5C;           // PTDE 0x38
constexpr uintptr_t kChrHp = 0x3E8;              // PTDE 0x2D4
}  // namespace

SafeSpot g_spots[32];
int g_spot_next = 0, g_spot_count = 0;
double g_last_spot = 0;

double seconds() { return GetTickCount64() / 1000.0; }

namespace {
// Where the player stood about three seconds ago (while alive), or false when nothing was recorded.
bool recent_safe_spot(SafeSpot* out) {
    const double t = seconds();
    const SafeSpot* best = nullptr;
    for (int i = 0; i < g_spot_count; ++i) {
        const SafeSpot& s = g_spots[i];
        const double age = t - s.at;
        if (age < 2.5 || age > 30.0) continue;
        if (!best || s.at > best->at) best = &s;
    }
    if (!best) return false;
    *out = *best;
    return true;
}

bool blood_in_own_world() {
    if (game::own_world()) return true;
    if (!g_state.active || !g_state.guest || g_state.invader || game::session_state() != 6) return false;
    const uintptr_t me = game::player();
    uintptr_t replay = 0;
    if (!me || !read_ptr(me + kChrReplay, &replay) || replay < 0x10000) return false;
    // The replay record's start is the game's own choice. In another world it may never have been written:
    // then the stain goes to where the player stood a few seconds ago, or to where they are now.
    game::Vec3 here{}, start{};
    uint32_t start_map = 0;
    if (!game::position(&here, nullptr)) return false;
    bool usable = true;
    __try {
        std::memcpy(&start, reinterpret_cast<const void*>(replay + kReplayStart), sizeof(start));
        start_map = *ptr<uint32_t>(replay + kReplayMap);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    const float dx = start.x - here.x, dy = start.y - here.y, dz = start.z - here.z;
    const float far2 = dx * dx + dy * dy + dz * dz;
    const int map = game::map_id();
    if (far2 > 60.0f * 60.0f || (map != -1 && (start_map & 0xFFFF0000) != (static_cast<uint32_t>(map) & 0xFFFF0000))) {
        usable = false;
    }
    if (!usable) {
        SafeSpot spot{};
        if (!recent_safe_spot(&spot)) {
            spot.pos = here;
            spot.map = map;
        }
        __try {
            std::memcpy(reinterpret_cast<void*>(replay + kReplayStart), &spot.pos, sizeof(spot.pos));
            if (spot.map != -1) *ptr<int>(replay + kReplayMap) = spot.map;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        LOG_INFO("[coop] Bloodstain: the replay record was not usable here; using (%.1f, %.1f, %.1f) map %08X",
                 spot.pos.x, spot.pos.y, spot.pos.z, static_cast<uint32_t>(spot.map));
    } else {
        LOG_INFO("[coop] Bloodstain left in the host's world at (%.1f, %.1f, %.1f) map %08X", start.x, start.y,
                 start.z, start_map);
    }
    return true;
}
}  // namespace

bool install_blood_world() {
    return hooked(redirect_call(kBloodWorldSite, kOwnWorldGetter, reinterpret_cast<const void*>(&blood_in_own_world)),
                  kBloodWorldSite);
}

// UpDateBloodMark (Lua, 0x4AD5A0 -> 0x48A5A0; PTDE 0xD661F0 -> 0xD78B10) is the last step of SoloPlayDeath_2, after
// WarpNextStageKick and the clearing of flag 4000. While our respawn waits (a team wipe, a lost boss fight's reload;
// world.cpp) the kick returns without a warp, the player is still dead, and the death starts over about every five
// seconds ("YOU DIED", then SoloPlayDeath_2 again). Each pass wrote the bloodstain anew with what the first had left:
// 0 souls and 0 humanity (2026-10-23: the guest's 2594 souls and 2 humanity from the Taurus Demon fight were written
// over three times while it waited for the host's reload, and the stain it took back held nothing). One bloodstain per
// death.
namespace {
constexpr uintptr_t kUpdateBloodCall = 0x4AD5BE;  // PTDE 0x00D66204 call 0x48A5A0 (rcx = Lua events, rdx = PlayerIns, r8b = 1)
constexpr uintptr_t kUpdateBlood = 0x48A5A0;      // PTDE 0x00D78B10
using UpdateBloodFn = void (*)(uintptr_t events, uintptr_t chr, uint8_t flag);
uintptr_t g_update_blood = 0;
}  // namespace

bool g_stain_this_death = false;

bool local_alive() {
    const uintptr_t me = game::player();
    uint32_t hp = 0;
    return me && read32(me + kChrHp, &hp) && static_cast<int>(hp) > 0;
}

namespace {
bool stain_allowed() {
    if (!g_stain_this_death) {
        g_stain_this_death = game::player() != 0 && !local_alive();
        return true;
    }
    static int lines = 0;
    if (++lines <= 20) {
        LOG_INFO("[coop] Our death went round again while its respawn waited: the bloodstain stays as it was (souls "
                 "%d, humanity %d now)", game::souls(), game::humanity());
    }
    return false;
}

void hk_update_blood(uintptr_t events, uintptr_t chr, uint8_t flag) {
    if (!stain_allowed()) return;
    reinterpret_cast<UpdateBloodFn>(g_update_blood)(events, chr, flag);
}
}  // namespace

bool install_one_stain() {
    return hooked(redirect_call(kUpdateBloodCall, kUpdateBlood, reinterpret_cast<const void*>(&hk_update_blood),
                                &g_update_blood), kUpdateBloodCall);
}

// ParamInitialize (Lua, 0x4AF660; PTDE 0xD66360) runs on every map load and decides whether our bloodstain stays. A
// human keeps it (0x48AB70 without a new record: the record stays and its marker is put back), and so does a hollow
// alone. A hollow with anyone else in the party (PartyMemberInfo +0x18 members > 1; PTDE +0x14) loses it
// (InvalidMyBloodMarkInfo, 0x48AAE0; PTDE 0xD6D920): in the game's own multiplayer a hollow is never summoned, so that
// stain would belong to another world. A hollow co-op guest, or a hollow host with a guest, is in such a party on every
// load. The guest's stain from the host's world was erased half a second after each load (2026-10-13: "Bloodstain:
// gone" 0.7 s after joining) and only came back at home, from the save. In seamless co-op the party does not count here.
namespace {
constexpr uintptr_t kParamInitParty = 0x4AF697;  // PTDE 0x00D66390 cmp dword ptr [rax+18h],1 ; jg 0x4AF6AD (erase)
constexpr uintptr_t kParamInitKeep = 0x4AF69D;   // the instruction after the jg
constexpr uintptr_t kParamInitErase = 0x4AF6AD;  // PTDE 0x00D663A4
constexpr uintptr_t kPartyMembers = 0x18;        // PTDE 0x14

bool stain_party_erases(uintptr_t party) {
    if (seamless_rules()) {
        static int lines = 0;
        if (++lines <= 10) LOG_INFO("[coop] Our bloodstain stays on this load (hollow, in a co-op party)");
        return false;
    }
    uint32_t members = 0;
    return read32(party + kPartyMembers, &members) && static_cast<int>(members) > 1;
}

// Replaces the compare and the jg (rax = PartyMemberInfo).
void hk_param_party(Regs& r) { jump_rva(r, stain_party_erases(r.rax) ? kParamInitErase : kParamInitKeep); }
}  // namespace

bool install_param_party() {
    static const uint8_t k[6] = {0x83, 0x78, 0x18, 0x01, 0x7F, 0x10};
    return hooked(mid_hook(kParamInitParty, k, sizeof(k), &hk_param_party), kParamInitParty);
}

// The party census (PTDE 0xEA1A70) resolves each member handle and then reads the character's type (chr +0xD4; PTDE
// +0x70). A failed lookup leaves a null character and falls through to that read. Quit destroys the characters first,
// so a handle that was not -1 crashes there. An empty result skips the slot, which is what a missing character
// already means.
//
// Remastered has the census three times: the function (0x2EABC0) and two copies inlined in other PartyMemberInfo code
// (0x2E96A0, 0x2EA9A7). Each copy gets the same guard, at its `mov rcx,rax ; call 0x322180` (the type read).
namespace {
constexpr uintptr_t kPartyCensus = 0x2EABF6;      // PTDE 0x00EA1AE0 (mov eax,[esi+70h] ; sub eax,edi)
constexpr uintptr_t kPartyCensusNext = 0x2EAC1D;  // PTDE 0x00EA1B02
constexpr uintptr_t kPartyCensusA = 0x2E98F9;     // inlined copy (PTDE calls the census from 0xEA2A33 there)
constexpr uintptr_t kPartyCensusANext = 0x2E9922;
constexpr uintptr_t kPartyCensusB = 0x2EAA67;     // inlined copy
constexpr uintptr_t kPartyCensusBNext = 0x2EAA8E;

template <uintptr_t Next>
void hk_party_census(Regs& r) {
    if (!r.rax) jump_rva(r, Next);
}
}  // namespace

bool install_party_census() {
    // mov rcx,rax ; call 0x322180
    static const uint8_t k[8] = {0x48, 0x8B, 0xC8, 0xE8, 0x82, 0x75, 0x03, 0x00};
    static const uint8_t kA[8] = {0x48, 0x8B, 0xC8, 0xE8, 0x7F, 0x88, 0x03, 0x00};
    static const uint8_t kB[8] = {0x48, 0x8B, 0xC8, 0xE8, 0x11, 0x77, 0x03, 0x00};
    bool ok = hooked(mid_hook(kPartyCensus, k, sizeof(k), &hk_party_census<kPartyCensusNext>), kPartyCensus);
    ok = hooked(mid_hook(kPartyCensusA, kA, sizeof(kA), &hk_party_census<kPartyCensusANext>), kPartyCensusA) && ok;
    ok = hooked(mid_hook(kPartyCensusB, kB, sizeof(kB), &hk_party_census<kPartyCensusBNext>), kPartyCensusB) && ok;
    return ok;
}

// ---------------------------------------------------------------- reloads stay in the host's world
// MoveMapStep's constructor (0x24E600; PTDE 0xEFC470) decides own world vs someone else's by the join step being the
// first summon reload's (SessMan+0x2F4 == 4; PTDE +0x194 == 3), which the game only sets for that reload. A later load
// (death, following the host) sets the step to it for that decision and puts it back to the in-session step (5; PTDE
// 4) when the constructor returns. That is all the constructor is for.
//
// The area that streams is chosen earlier. The load starter (0x27AD60; PTDE 0xEF0820) reads the warp map
// (GameMan+0x1C; PTDE +0x14) before it calls the constructor, and a death gets that id from 0x4AEB00 (PTDE 0xD5F680):
// if the sign-warp byte (GameMan+0xB30; PTDE +0xB00) is set it reloads the join map, otherwise it reloads the last
// bonfire. Writing the bonfire map inside the constructor is too late for the first read, so the loading screen and the
// collision stay on the join area while a later step is told a different map. The guest then has no floor.
//
// Where they stand is a separate choice. Once the area is in, the placement (0x25152E; PTDE 0xEFA944) sees own-world
// == 0 and copies the join position (GameMan+0xAE0; PTDE +0xAB0) without looking at the bonfire. A death in the host's
// own area therefore stands on the join point, and a death in another area stands there with that area's collision
// missing. The bonfire case of the regen switch (0x4867E0, via 0x4AEB00; PTDE 0xD763CA, via 0xD5F680) is what a solo
// death uses. A guest death in this test did not take that case: WarpSelfBloodMark (0x4AAFD0; PTDE 0xD649D0) stores
// map 0x01000000 and calls the kick directly. That map has no collision. The kick is aimed at the guest's bonfire
// before its request bit is set.
//
// Every other later load has the same problem. Following the host's bonfire warp streamed the host's destination
// and stood the guest on the join point, over ground that was not loaded: a guest who joined at Firelink Shrine
// and followed the host to the Undead Parish fell through the world (2026-10-18). Those loads take the choice the
// game makes in its own world. The load starter copied the warp point and map into the placement step (+0x50, +0x54;
// PTDE +0x30, +0x34). A point (WarpNextStage_Bonfire stores the bonfire's MSB Player part) goes to the game's own
// lookup at 0x2516B1 (PTDE 0xEFAD38). Without one, the mod's warp_now aimed at a bonfire, and that bonfire is used.
//
// Remastered: the spawn step asks a join-step getter (0x50E990: step == 4) where PTDE compares; that call is
// redirected. The placement's own-world test is a call too (0x2CB180), and the mid-hook sits on it.
namespace {
constexpr uintptr_t kMoveMapCtor = 0x24E600;     // PTDE 0x00EFC470
constexpr uintptr_t kSpawnChoice = 0x27AF9D;     // PTDE 0x00EEFCE1 cmp dword [eax+194h],3: here call 0x50E990
constexpr uintptr_t kJoinStepIsReload = 0x50E990;  // SessMan join step == 4 (PTDE 3)
constexpr uintptr_t kRegenSwitch = 0x4867E0;     // PTDE 0x00D76390 rcx = script, edx picks a warp, 1 = last bonfire
constexpr uintptr_t kChooseWarpMap = 0x4AEB00;   // PTDE 0x00D5F680 (proxy, point): writes the warp map from the bonfire or the sign
constexpr uintptr_t kDeathWarpRet = 0x48683D;    // PTDE 0x00D763DD the bonfire case's call
constexpr uintptr_t kBloodMapWarpRet = 0x4AB111;  // PTDE 0x00D60078 SetSelfBloodMapUid when the death event has no map
constexpr uintptr_t kPlaceChoice = 0x25152E;     // PTDE 0x00EFA944 cmp byte [esi+0xB4F],bl: here call 0x2CB180 (own world?)
constexpr uintptr_t kPlaceBonfire = 0x25155F;    // PTDE 0x00EFAA0C spawn on the last bonfire (its use-bonfire test)
constexpr uintptr_t kPlacePoint = 0x2516B1;      // PTDE 0x00EFAD38 spawn on the step's warp point
constexpr uintptr_t kStepWarpPoint = 0x50;       // PTDE 0x30
constexpr uintptr_t kStepWarpMap = 0x54;         // PTDE 0x34
// GameMan fields beside game.h's (Remastered's are PTDE's + 0x30 here).
constexpr uintptr_t kGmSignWarp = 0xB30;         // PTDE 0xB00 byte: a death reloads the join map
constexpr uintptr_t kGmBonfirePoint = 0xB38;     // PTDE 0xB08 the warp point placed at instead of the bonfire (-1 none)
// The join steps (Remastered numbers them one higher than PTDE from here on; game.h).
constexpr int kStepFirstReload = 4;  // PTDE 3
constexpr int kStepInSession = 5;    // PTDE 4
using MoveMapCtorFn = uintptr_t (*)(uintptr_t self, uintptr_t a, uintptr_t b, uintptr_t c);
using StepTestFn = bool (*)(uintptr_t sess);
using RegenSwitchFn = uintptr_t (*)(uintptr_t script, int which);
using ChooseWarpMapFn = uintptr_t (*)(uintptr_t proxy, int point);
void* g_movemap_orig = nullptr;
uintptr_t g_spawn_orig = 0;
void* g_regen_orig = nullptr;
void* g_choose_orig = nullptr;
bool g_marked = false;
// Set for the constructor only, so a death's spawn step does not copy the join map over the bonfire map.
bool g_bonfire_spawn = false;
}  // namespace

// Set by the death warp, kept until the placement step of that same load.
bool g_death_respawn = false;

namespace {
bool g_place_bonfire = false;
// Set by any other later load in the host's world (a follow, the Parchment), kept until its placement step.
bool g_place_warp = false;
// The placement hook's outcome (place_choice).
constexpr int kPlaceAsGame = 0;
constexpr int kPlaceOnBonfire = 1;
constexpr int kPlaceOnPoint = 2;
// The Death Knell's (knell.cpp): the position and facing below go where the game's own branches put theirs (the
// placement's [rbp-0x30] pos x, y, z, 1 and [rbp-0x20] rotation 0, angle, 0, 0; PTDE [esp+0x10] and [esp+0x20]; the
// join point's branch 0x251537 copies there), MenuMan+0x1105 (PTDE +0x1009) is set as that branch does (0x71D280), and
// the placement's end (0x2516EB; PTDE 0xEFACD0) takes it from there.
constexpr int kPlaceAtPosition = 3;
constexpr uintptr_t kPlaceEnd = 0x2516EB;        // PTDE 0x00EFACD0
constexpr uintptr_t kSetMenuPlaced = 0x71D280;   // PTDE: mov byte ptr [[0x13786D0]+0x1009],1 (cl = 1)
// The join's own load (arm_join_bonfire): the game's bonfire placement, with MenuMan+0x1105 set as the join point's
// branch sets it.
constexpr int kPlaceJoinOnBonfire = 4;
bool g_knell_armed = false;
int g_knell_map = -1;
alignas(16) float g_knell_place[8] = {};
}  // namespace

const char* g_knell_what = "Death Knell";  // whose placement is armed (the log's name)

namespace {
// The regen switch checks GameMan+0xB34 (PTDE +0xB04) before it will call the bonfire case. A guest's rest writes
// that field, and a load clears it again, so it is put back here. The sign-warp byte would make the case reload
// the join map instead of the bonfire; it is cleared so the bonfire is the one that streams.
void note_guest_death_warp() {
    if (!seamless_rules() || !g_state.guest || game::session_state() != 6) return;
    const int bonfire = session::guest_respawn_bonfire();
    const int map = game::bonfire_map(bonfire);
    const uintptr_t gm = game::game_man();
    if (!gm || bonfire < 0 || map == -1) return;
    *ptr<int>(gm + game::kGmLastBonfire) = bonfire;
    *ptr<int>(gm + kGmBonfirePoint) = -1;
    *ptr<uint8_t>(gm + kGmSignWarp) = 0;
}

// Return address of 0x4AEB00 (as an RVA). Two callers reload a dead guest: the bonfire case of the regen switch, and
// SetSelfBloodMapUid when the death event has no map of its own (that one then forces the warp point to -1).
// Every other caller keeps the game's coordinates. The bonfire is written here, before the original body
// reads it; a load clears it, and the sign-warp byte would stream the join map instead.
void note_death_respawn_load(uintptr_t ret) {
    if (ret != kDeathWarpRet && ret != kBloodMapWarpRet) return;
    if (!seamless_rules() || !g_state.guest || game::session_state() != 6) return;
    const int bonfire = session::guest_respawn_bonfire();
    const int map = game::bonfire_map(bonfire);
    const uintptr_t gm = game::game_man();
    if (!gm || bonfire < 0 || map == -1) return;
    *ptr<int>(gm + game::kGmLastBonfire) = bonfire;
    *ptr<int>(gm + kGmBonfirePoint) = -1;
    *ptr<uint8_t>(gm + kGmSignWarp) = 0;
    g_death_respawn = true;
    LOG_INFO("[coop] Death reloads the bonfire's area (bonfire %d, map %08X)", bonfire, static_cast<uint32_t>(map));
}

// WarpSelfBloodMark's map. Area 1 block 0 is not a level; loading it leaves no floor.
constexpr int kEmptyWarpMap = 0x01000000;

// Writes the guest's respawn bonfire into the warp the kick is about to start, and remembers it for the
// placement step. The kick's caller may already have stored the empty map; this runs first and replaces it.
bool arm_guest_death_reload() {
    if (!seamless_rules() || !g_state.guest || game::session_state() != 6) return false;
    const int bonfire = session::guest_respawn_bonfire();
    const int map = game::bonfire_map(bonfire);
    const uintptr_t gm = game::game_man();
    if (!gm || bonfire < 0 || map == -1) return false;
    *ptr<int>(gm + game::kGmLastBonfire) = bonfire;
    *ptr<int>(gm + kGmBonfirePoint) = -1;
    *ptr<uint8_t>(gm + kGmSignWarp) = 0;
    *ptr<uint8_t>(gm + game::kGmUseBonfire) = 1;
    *ptr<int>(gm + game::kGmWarpMap) = map;
    *ptr<int>(gm + game::kGmWarpPoint) = -1;
    if (!g_death_respawn) {
        LOG_INFO("[coop] Death reloads the bonfire's area (bonfire %d, map %08X)", bonfire, static_cast<uint32_t>(map));
    }
    g_death_respawn = true;
    return true;
}
}  // namespace

bool kick_prepare(bool dead) {
    const uintptr_t gm = game::game_man();
    if (!gm) return false;
    // A guest who is still in the session is aimed at their respawn bonfire before the map is checked.
    if (seamless_rules() && dead) arm_guest_death_reload();
    int map = 0;
    if (!read32(gm + game::kGmWarpMap, reinterpret_cast<uint32_t*>(&map)) || map != kEmptyWarpMap) return false;
    // WarpSelfBloodMark stores 01000000. That is not a level. A death reloads the bonfire, including
    // after the world was closed and the session rules are no longer on. A living player's warp to a
    // bloodstain in their own world is left to the game. During a session that warp is not started.
    if (dead && game::own_world()) {
        const int bonfire = game::last_bonfire();
        const int real = game::bonfire_map(bonfire);
        if (real != -1) {
            *ptr<int>(gm + game::kGmLastBonfire) = bonfire;
            *ptr<uint8_t>(gm + game::kGmUseBonfire) = 1;
            *ptr<int>(gm + game::kGmWarpMap) = real;
            *ptr<int>(gm + game::kGmWarpPoint) = -1;
            LOG_INFO("[coop] Death reloads the bonfire's area (bonfire %d, map %08X)", bonfire,
                     static_cast<uint32_t>(real));
            return false;
        }
    }
    if (!dead && !seamless_rules()) return false;
    *ptr<int>(gm + game::kGmWarpMap) = -1;
    LOG_INFO("[coop] Warp to empty map 01000000 was not started");
    return true;
}

// kDeathLatch (rules_internal.h): OnEvent_4000 starts a death only while it is off; a load at home clears it.
// The bosses whose fight began in this game since its last load (mark_awake); every load puts them back to sleep.
std::set<int> g_awake_bosses;
std::map<uintptr_t, int> g_boss_of_chr;  // character -> its gauge boss entity, until the next load
bool g_reset_reload = false;  // this load is a living guest's reload after a lost boss fight (arm_reset_reload)
bool g_trip_reload = false;   // this load follows the host's Homeward Bone or Darksign (arm_trip_reload)

namespace {
void before_map_load() {
    // A load that keeps the world (a death's reload in a session, the Death Knell's load) keeps its escaped lizards;
    // any other starts it over, as the game's own load brings every lizard back.
    if (!deadlist::keeps_world()) clear_escaped_lizards("our load starts the world over");
    g_marked = false;
    g_bonfire_spawn = false;
    g_awake_bosses.clear();
    g_boss_of_chr.clear();
    // A walk, a follow, or the trip home did not come from the death warp. Drop a stale request so the
    // next placement is not pulled onto the bonfire. The death load itself still has the flag, because
    // the warp set it and this constructor is the first step of that load.
    if (g_state.leaving) g_death_respawn = false;
    g_place_bonfire = g_death_respawn;
    g_place_warp = false;
    clear_guest_item_handles();
    // Remember the bonfire for the placement step. The warp map is not written here: the load starter
    // has already read it, and replacing it now streams one area and spawns into another.
    if (g_state.guest && !g_state.invader && !g_state.leaving) {
        const int bonfire = session::guest_respawn_bonfire();
        if (bonfire >= 0) {
            if (const uintptr_t gm = game::game_man()) *ptr<int>(gm + game::kGmLastBonfire) = bonfire;
        }
    }
    if (invader_knell_load() && g_state.guest && game::session_state() == 6 && game::join_step() == kStepInSession) {
        game::set_join_step(kStepFirstReload);
        g_marked = true;
        g_place_warp = false;  // the knell's placement (place_choice) puts us at the sign
        LOG_INFO("[coop] Map load stays in the host's world (the Death Knell, invading)");
    } else if (seamless_rules() && g_state.guest && game::session_state() == 6 &&
               game::join_step() == kStepInSession) {
        game::set_join_step(kStepFirstReload);
        g_marked = true;
        if (g_place_bonfire) g_bonfire_spawn = true;
        g_place_warp = !g_place_bonfire && !g_state.invader && !g_state.leaving;
        LOG_INFO("[coop] Map load stays in the host's world");
        if (!g_place_bonfire && g_trip_reload) {
            // The host's trip was a load at home, which started its maps' temporary flags over; the bone or the
            // Darksign may have left a boss fight, whose working flags would otherwise wake the boss early in our
            // game when we come back.
            const int n = clear_visited_temporary_flags();
            LOG_INFO("[coop] Following the host's trip: the host's world's temporary flags (xxxx5xxx) start over, as "
                     "the host's load did (%d block(s))", n);
        }
        if (g_place_bonfire) {
            const int n = clear_visited_temporary_flags();
            const bool latch = game::flag(kDeathLatch);
            if (latch) game::set_flag(kDeathLatch, false);
            LOG_INFO("[coop] %s: the host's world's temporary flags (xxxx5xxx) start over, as a load at home does (%d "
                     "block(s)%s)", g_reset_reload ? "Reload after a lost boss fight" : "Death reload", n,
                     latch ? "; death flag 4000 cleared" : "");
        }
    }
}

void after_map_load() {
    if (g_marked && game::join_step() == kStepFirstReload) game::set_join_step(kStepInSession);
    g_marked = false;
    g_invader_knell_load = false;  // that load is over
    g_bonfire_spawn = false;
    // The placement step is still ahead of this. It reads g_place_bonfire, which stays set.
    g_death_respawn = false;
    g_reset_reload = false;
    g_trip_reload = false;
}

// True: the spawn step skips the join-map write (the redirected step test answers "not the first reload").
bool use_bonfire_spawn() { return g_bonfire_spawn; }

// True: jump to the bonfire placement. The load clears the use-bonfire byte, so it is set again here,
// after the area has streamed and before the coordinates are chosen.
bool place_at_bonfire() {
    if (!g_place_bonfire) return false;
    g_place_bonfire = false;
    const int bonfire = session::guest_respawn_bonfire();
    const uintptr_t gm = game::game_man();
    if (!gm || bonfire < 0 || game::bonfire_map(bonfire) == -1) return false;
    *ptr<int>(gm + game::kGmLastBonfire) = bonfire;
    *ptr<int>(gm + kGmBonfirePoint) = -1;
    *ptr<uint8_t>(gm + game::kGmUseBonfire) = 1;
    *ptr<uint8_t>(gm + kGmSignWarp) = 0;
    LOG_INFO("[coop] Guest placed at bonfire %d", bonfire);
    return true;
}

// A later load in the host's world that is not a death (see the top of this section). `step` is the map-load
// step, rbx at 0x25152E (PTDE edi at 0xEFA944).
int place_at_destination(uintptr_t step) {
    g_place_warp = false;
    uint32_t point = 0, map = 0;
    if (!read32(step + kStepWarpPoint, &point) || !read32(step + kStepWarpMap, &map)) return kPlaceAsGame;
    if (static_cast<int>(point) >= 0) {
        LOG_INFO("[coop] Guest placed at warp point %d (map %08X)", static_cast<int>(point), map);
        return kPlaceOnPoint;
    }
    // before_map_load wrote the guest's respawn bonfire here; warp_now's callers make that the bonfire they aim at.
    const uintptr_t gm = game::game_man();
    const int bonfire = gm ? *ptr<int>(gm + game::kGmLastBonfire) : -1;
    if (bonfire >= 0 && static_cast<uint32_t>(game::bonfire_map(bonfire)) == (map & 0xFFFF0000u)) {
        *ptr<int>(gm + kGmBonfirePoint) = -1;
        *ptr<uint8_t>(gm + game::kGmUseBonfire) = 1;
        *ptr<uint8_t>(gm + kGmSignWarp) = 0;
        LOG_INFO("[coop] Guest placed at bonfire %d", bonfire);
        return kPlaceOnBonfire;
    }
    LOG_INFO("[coop] Load into map %08X has no warp point and our bonfire %d is elsewhere: placed at the join point",
             map, bonfire);
    return kPlaceAsGame;
}
}  // namespace

volatile LONG g_placements = 0;  // loads that reached their placement step (placements())
int g_join_bonfire = -1;  // armed for the join's load (-1 none; place_join_at_bonfire)

namespace {
// The join's own load (PTDE rules.cpp). The game stands a summoned player on the join point (the own-world call at
// 0x25152E: someone else's world copies GameMan+0xAE0 and checks nothing; PTDE 0xEFA944, +0xAB0); in vanilla that
// point is the summon sign, where that player stood when they put it down. Ours came from the host's welcome: where
// the host last rested, or, when the host had not rested at its last bonfire since its game started, the host's own
// spot, wherever that was. A PTDE guest put on a host standing by Firelink Shrine's lever stood inside the lever
// (2026-12-02 20:54). A co-op guest is now stood where the game stands a player at the host's last bonfire, by the
// game's own bonfire placement (0x25155F, PTDE 0xEFAA0C: the bonfire's spawn point, else the map's default point).
// So is an invader or a blade of the Darkmoon whose host had no black invasion point near it (session.cpp,
// kArrivalBonfire). The bonfire goes in as the one-time point that placement reads before the last bonfire
// (kGmBonfirePoint, put back to -1 as it is read): an invader's own last bonfire stays theirs (a co-op guest's is the
// host's already, guest_on_welcome).
int place_join_at_bonfire(uintptr_t step) {
    if (g_join_bonfire < 0) return kPlaceAsGame;
    const int bonfire = g_join_bonfire;
    g_join_bonfire = -1;
    const uintptr_t gm = game::game_man();
    uint32_t map = 0;
    uint8_t own = 1;
    if (!gm || !read(gm + game::kGmOwnWorld, &own, 1) || own != 0 || !read32(step + kStepWarpMap, &map) ||
        static_cast<uint32_t>(game::bonfire_map(bonfire)) != (map & 0xFFFF0000u)) {
        LOG_INFO("[coop] Joined: this load (map %08X, %s world) is not the join into bonfire %d's map; placed as it "
                 "would be", map, own ? "our own" : "another's", bonfire);
        return kPlaceAsGame;
    }
    *ptr<int>(gm + kGmBonfirePoint) = bonfire;
    *ptr<uint8_t>(gm + game::kGmUseBonfire) = 1;
    *ptr<uint8_t>(gm + kGmSignWarp) = 0;
    LOG_INFO("[coop] Joined: placed where the game places a player at the host's bonfire %d (map %08X), not on the "
             "welcome's point", bonfire, map);
    return kPlaceJoinOnBonfire;
}

int place_choice(uintptr_t step) {
    InterlockedIncrement(&g_placements);
    if (g_knell_armed) {
        g_knell_armed = false;
        uint32_t map = 0;
        const bool read = read32(step + kStepWarpMap, &map);
        if (!g_place_bonfire && read && (map & 0xFFFF0000u) == (static_cast<uint32_t>(g_knell_map) & 0xFFFF0000u)) {
            g_place_warp = false;
            LOG_INFO("[coop] %s: placed at (%.2f, %.2f, %.2f) in map %08X", g_knell_what, g_knell_place[0],
                     g_knell_place[1], g_knell_place[2], map);
            return kPlaceAtPosition;
        }
        LOG_INFO("[coop] %s: this load (map %08X%s) is not the one armed (%08X); placed as it would be", g_knell_what,
                 read ? map : 0, g_place_bonfire ? ", a respawn" : "", static_cast<uint32_t>(g_knell_map));
    }
    if (const int join = place_join_at_bonfire(step)) return join;
    if (place_at_bonfire()) return kPlaceOnBonfire;
    if (g_place_warp) return place_at_destination(step);
    return kPlaceAsGame;
}

// The spawn step's "first summon reload?" test (rcx = SessMan).
bool hk_spawn_choice(uintptr_t sess) {
    if (use_bonfire_spawn()) return false;
    return reinterpret_cast<StepTestFn>(g_spawn_orig)(sess);
}

uintptr_t hk_regen_switch(uintptr_t script, int which) {
    note_guest_death_warp();
    return reinterpret_cast<RegenSwitchFn>(g_regen_orig)(script, which);
}

uintptr_t hk_choose_warp_map(uintptr_t proxy, int point) {
    // the caller's return address (as an RVA)
    note_death_respawn_load(reinterpret_cast<uintptr_t>(_ReturnAddress()) - image());
    return reinterpret_cast<ChooseWarpMapFn>(g_choose_orig)(proxy, point);
}

// At the placement's own-world call (rbx = the map-load step, rbp = its frame). The registers stay as they are for
// every target, as the game's own branches find them.
void hk_place_choice(Regs& r) {
    switch (place_choice(r.rbx)) {
        case kPlaceOnBonfire:
            jump_rva(r, kPlaceBonfire);
            break;
        case kPlaceOnPoint:
            jump_rva(r, kPlacePoint);
            break;
        case kPlaceJoinOnBonfire:
            game_fn<void (*)(uint8_t)>(kSetMenuPlaced)(1);  // as the join point's branch does
            jump_rva(r, kPlaceBonfire);
            break;
        case kPlaceAtPosition:
            std::memcpy(reinterpret_cast<void*>(r.rbp - 0x30), &g_knell_place[0], 16);
            std::memcpy(reinterpret_cast<void*>(r.rbp - 0x20), &g_knell_place[4], 16);
            game_fn<void (*)(uint8_t)>(kSetMenuPlaced)(1);
            jump_rva(r, kPlaceEnd);
            break;
        default:
            break;
    }
}
}  // namespace

void arm_knell_place(int map, float x, float y, float z, float angle) {
    g_knell_what = "Death Knell";
    g_knell_map = map;
    g_knell_place[0] = x;
    g_knell_place[1] = y;
    g_knell_place[2] = z;
    g_knell_place[3] = 1.0f;
    g_knell_place[4] = 0.0f;
    g_knell_place[5] = angle;
    g_knell_place[6] = 0.0f;
    g_knell_place[7] = 0.0f;
    g_knell_armed = true;
    // An invader's: this load stays in the invasion (invader_knell_load).
    g_invader_knell_load = g_state.active && g_state.invader && !g_state.leaving;
    g_invader_knell_at = GetTickCount64();
}

namespace {
uintptr_t hk_movemap(uintptr_t self, uintptr_t a, uintptr_t b, uintptr_t c) {
    before_map_load();
    const uintptr_t made = reinterpret_cast<MoveMapCtorFn>(g_movemap_orig)(self, a, b, c);
    after_map_load();
    return made;
}
}  // namespace

bool install_movemap() {
    // mov [rsp+8],rcx ; push rbx ; push rbp ; push rsi ; push rdi ; push r14 ; sub rsp,30h
    static const uint8_t k[15] = {0x48, 0x89, 0x4C, 0x24, 0x08, 0x53, 0x55, 0x56,
                                  0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x30};
    g_movemap_orig = detour(kMoveMapCtor, k, sizeof(k), reinterpret_cast<void*>(&hk_movemap));
    return hooked(g_movemap_orig != nullptr, kMoveMapCtor);
}

bool install_spawn_choice() {
    return hooked(redirect_call(kSpawnChoice, kJoinStepIsReload, reinterpret_cast<const void*>(&hk_spawn_choice),
                                &g_spawn_orig), kSpawnChoice);
}

bool install_regen_switch() {
    // mov [rsp+8],rbx ; push rdi ; sub rsp,20h ; mov rbx,rcx ; mov edi,edx
    static const uint8_t k[15] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83,
                                  0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x8B, 0xFA};
    g_regen_orig = detour(kRegenSwitch, k, sizeof(k), reinterpret_cast<void*>(&hk_regen_switch));
    return hooked(g_regen_orig != nullptr, kRegenSwitch);
}

bool install_choose_warp_map() {
    // mov [rsp+8],rbx ; mov [rsp+10h],rsi ; push rdi ; sub rsp,20h
    static const uint8_t k[15] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74,
                                  0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20};
    g_choose_orig = detour(kChooseWarpMap, k, sizeof(k), reinterpret_cast<void*>(&hk_choose_warp_map));
    return hooked(g_choose_orig != nullptr, kChooseWarpMap);
}

bool install_place_choice() {
    static const uint8_t k[5] = {0xE8, 0x4D, 0x9C, 0x07, 0x00};  // call 0x2CB180
    return hooked(mid_hook(kPlaceChoice, k, sizeof(k), &hk_place_choice), kPlaceChoice);
}

// ---------------------------------------------------------------- the guest keeps their own body
// On arrival in the host's world (PTDE 0xD2DED0) the game turns the summoned player into a phantom of the join type
// (0x2EB5C0; PTDE 0xEA15B0: chr type 1 white, 2 black ...). A co-op guest keeps their own type (human or hollow). A
// blade of the Darkmoon (2.8.0) arrives as a white phantom (1), the game's own co-op phantom, so that nobody takes them
// for one of the co-op party; the way home gives their own type back (session.cpp warp_home: GameDataMan+0x9C, PTDE
// +0x60), as for anyone. (The game's own Darkmoon ring summon arrives as type 12, which the game treats like a dark
// spirit's: no health bars for it, as for an invader; not taken for an ally.)
//
// Remastered reaches the join-type function only by a jump (0x2EB787, rcx = the out pointer), so it is detoured at its
// entry instead of at a call; and its chr type setter (PTDE 0x455FC0) is inlined at every caller (0x2EB68A, 0x4AEA17,
// 0x250F24, ...): the type into PlayerGameData+0xA4 (PTDE +0x9C), then 0x74BF30(PGD+0x280, byte PGD+0xCA, type) (PTDE
// 0x455FC0's call of 0xE84B30 on PGD+0x22C). set_chr_type does those two steps. 0x74BF30 is encrypted in the file
// (Arxan's start-up stub decrypts it before the game's entry point); the unwrapped image shows (rcx, edx = the byte
// or -1, r8d = the type or -1), as the inlined callers pass them (movzx edx).
namespace {
constexpr int kChrTypeWhitePhantom = 1;
constexpr uintptr_t kArrivalType = 0x2EB5C0;  // PTDE 0x00EA15B0 (uint32_t* out); PTDE's call site 0x00D2DF0F
constexpr uintptr_t kChrTypeApply = 0x74BF30;  // PTDE 0x00455FC0's body (the setter itself is inlined here)
constexpr uintptr_t kPgdChrType = 0xA4;        // PTDE 0x9C
constexpr uintptr_t kPgdChrTypeArg = 0x280;    // PTDE 0x22C
constexpr uintptr_t kPgdChrTypeByte = 0xCA;    // PTDE 0xC2
constexpr uintptr_t kPgdArrivalOut = 0x94;     // PTDE 0x8C (what the join-type function hands back)
constexpr uintptr_t kGdmNextChrType = 0x9C;    // PTDE 0x60 (no pending "next" type)
using ArrivalFn = void (*)(uint32_t* out);
using ChrTypeApplyFn = void (*)(uintptr_t pgd_part, uint8_t b, int type);
void* g_arrival_orig = nullptr;
}  // namespace

void set_chr_type(uintptr_t pgd, int chr_type) {
    *ptr<int>(pgd + kPgdChrType) = chr_type;
    game_fn<ChrTypeApplyFn>(kChrTypeApply)(pgd + kPgdChrTypeArg, *ptr<uint8_t>(pgd + kPgdChrTypeByte), chr_type);
}

namespace {
void hk_arrival(uint32_t* out) {
    if (g_state.active && g_state.guest && !g_state.invader && g_state.own_chr_type >= 0) {
        const uintptr_t pgd = game::player_game_data();
        const int type = g_state.protector ? kChrTypeWhitePhantom : g_state.own_chr_type;
        if (pgd) {
            set_chr_type(pgd, type);
            if (out) *out = *ptr<uint32_t>(pgd + kPgdArrivalOut);
        }
        const uintptr_t gdm = game::game_data_man();
        if (gdm) *ptr<int>(gdm + kGdmNextChrType) = -1;  // no pending "next" type that would override it
        LOG_INFO("[coop] Arrived in the host's world as chr type %d%s", type,
                 g_state.protector ? " (a blade of the Darkmoon: a white phantom by the game's rules, drawn blue)" : "");
        return;
    }
    reinterpret_cast<ArrivalFn>(g_arrival_orig)(out);
}
}  // namespace

bool install_arrival() {
    // mov [rsp+8],rbx ; mov [rsp+10h],rsi ; push rdi ; sub rsp,20h
    static const uint8_t k[15] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74,
                                  0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20};
    g_arrival_orig = detour(kArrivalType, k, sizeof(k), reinterpret_cast<void*>(&hk_arrival));
    return hooked(g_arrival_orig != nullptr, kArrivalType);
}

// ---------------------------------------------------------------- the phantom colours by role (2.8.0)
// A character's update (0x5749D0, r13 = its model's update: [r13+0x140] the character, [r13+0xB8] its draw record;
// PTDE 0xE4F380, ebx = the character) asks whether it is drawn as a phantom (into its draw record +0x90: 1 for chr
// types 1-4 and 10-13, and for a living or hollow one only in its "iron" state; 0x20BA40 -> 0x1C9800, PTDE 0xF65F10)
// and which ghost shader (+0x91: 2 White, 3 Black (the red), 7 Iron_White, 0x12 Blue, 0x13 Iron_Blue, 0x14
// Black_White (dark with a white rim), 0x15 Iron_Black_White ...; 0x20BB00 -> 0x1C9890, PTDE 0xF65E00, from the iron
// state, the chr type, the covenant, the way a dark spirit came and, on Remastered, the team table): white phantoms
// White (Sunlight's gold for covenant 3), dark spirits Black, or Blue, Black_White or White by the way they came, type
// 12 Black_White. Both are wrapped: a character with a look of its own (session.cpp own_look and the others' InfoMore6)
// is drawn so, the rest as the game chooses. Only the drawing changes.
//
// Remastered: neither call has the character as an argument. The first is answered at its call with the chr type of a
// white phantom (1, which 0x1C9800 always draws as one; the wrapper uses the type for nothing else). For the second,
// the call into the wrapper notes the character, and the wrapper's call of the slot choice (0x20BB38: 0x57570E is the
// wrapper's only caller) is redirected.
namespace {
constexpr uintptr_t kGhostOnCall = 0x57562C;    // PTDE 0x00E4F5E0 call 0x20BA40 (rcx record, edx chr type, r8d, r9b iron)
constexpr uintptr_t kGhostOn = 0x20BA40;        // PTDE 0x00F65F10 (here the wrapper; its test is 0x1C9800)
constexpr uintptr_t kGhostSlotCall = 0x57570E;  // PTDE 0x00E4F65E call 0x20BB00
constexpr uintptr_t kGhostSlotTest = 0x20BB38;  // call 0x1C9890 in that wrapper
constexpr uintptr_t kGhostSlot = 0x1C9890;      // PTDE 0x00F65E00 (ecx type, edx, r8d, r9d, 5th, 6th byte = iron)
constexpr uintptr_t kModelChr = 0x140;          // the model update's character (r13 + 0x140)
constexpr int kMaxLooks = 72;
ChrLook g_looks[kMaxLooks];
volatile LONG g_look_count = 0;
thread_local uintptr_t t_ghost_chr = 0;
using GhostSlotFn = uint32_t (*)(uint32_t type, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint8_t iron);
uintptr_t g_ghost_slot_orig = 0;
}  // namespace

uint8_t look_of(uintptr_t chr) {
    const LONG n = g_look_count;
    for (LONG i = 0; i < n; ++i) {
        if (g_looks[i].chr == chr) return g_looks[i].look;
    }
    return kLookGame;
}

namespace {
uint32_t ghost_slot_for(uintptr_t chr, uint32_t iron, uint32_t slot) {
    const bool i = (iron & 0xFF) != 0;
    switch (look_of(chr)) {
        case kLookBlue: return i ? 0x13 : 0x12;
        case kLookWhite: return i ? 0x07 : 0x02;
        case kLookDark: return i ? 0x15 : 0x14;
        default: return slot;
    }
}

void hk_ghost_on(Regs& r) {
    if (look_of(*ptr<uintptr_t>(r.r13 + kModelChr)) != kLookGame) r.rdx = kChrTypeWhitePhantom;
}

void hk_ghost_slot_call(Regs& r) { t_ghost_chr = *ptr<uintptr_t>(r.r13 + kModelChr); }

uint32_t hk_ghost_slot(uint32_t type, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint8_t iron) {
    const uint32_t slot = reinterpret_cast<GhostSlotFn>(g_ghost_slot_orig)(type, a, b, c, d, iron);
    const uintptr_t chr = t_ghost_chr;
    t_ghost_chr = 0;
    return chr ? ghost_slot_for(chr, iron, slot) : slot;
}
}  // namespace

void set_looks_impl(const std::vector<ChrLook>& looks) {
    const LONG n = static_cast<LONG>((std::min)(looks.size(), static_cast<size_t>(kMaxLooks)));
    InterlockedExchange(&g_look_count, 0);
    for (LONG i = 0; i < n; ++i) g_looks[i] = looks[i];
    InterlockedExchange(&g_look_count, n);
}

bool install_ghost_on() {
    static const uint8_t k[5] = {0xE8, 0x0F, 0x64, 0xC9, 0xFF};  // call 0x20BA40 (kGhostOn)
    return hooked(mid_hook(kGhostOnCall, k, sizeof(k), &hk_ghost_on), kGhostOnCall);
}

bool install_ghost_slot() {
    static const uint8_t k[5] = {0xE8, 0xED, 0x63, 0xC9, 0xFF};  // call 0x20BB00
    const bool ok = hooked(mid_hook(kGhostSlotCall, k, sizeof(k), &hk_ghost_slot_call), kGhostSlotCall);
    return hooked(redirect_call(kGhostSlotTest, kGhostSlot, reinterpret_cast<const void*>(&hk_ghost_slot),
                                &g_ghost_slot_orig), kGhostSlotTest) && ok;
}

// ---------------------------------------------------------------- the host's death does not end the session
// The host's death script broadcasts LuaCallStart(4000, 1), which runs HostDead on every guest (send home).
namespace {
constexpr uintptr_t kLuaCallStart = 0x4AB400;  // PTDE 0x00D66290 (proxy, id, param) -> bool
using LuaCallStartFn = bool (*)(uintptr_t proxy, int id, int param);
void* g_lua_call_start = nullptr;

bool hk_lua_call_start(uintptr_t self, int id, int param) {
    if (seamless_rules() && g_state.host && id == 4000 && param == 1) {
        LOG_INFO("[coop] Host death: guests stay (event 4000/1 not sent)");
        return true;
    }
    return reinterpret_cast<LuaCallStartFn>(g_lua_call_start)(self, id, param);
}

// LockSession (boss fights lock the room) is a no-op in seamless co-op, so players can join any time.
constexpr uintptr_t kLuaLockSession = 0x4B0980;  // PTDE 0x00D5EE60 (Lua native: -> 0x490710 -> 0x50E770(SessMan))
using VoidFn = uintptr_t (*)();
void* g_lock_orig = nullptr;

uintptr_t hk_lock_session() {
    if (seamless_rules()) return 0;
    return reinterpret_cast<VoidFn>(g_lock_orig)();
}
}  // namespace

bool install_lua_call_start() {
    // sub rsp,38h ; mov r9d,r8d ; mov dword ptr [rsp+20h],0
    static const uint8_t k[15] = {0x48, 0x83, 0xEC, 0x38, 0x45, 0x8B, 0xC8, 0xC7,
                                  0x44, 0x24, 0x20, 0x00, 0x00, 0x00, 0x00};
    g_lua_call_start = detour(kLuaCallStart, k, sizeof(k), reinterpret_cast<void*>(&hk_lua_call_start));
    return hooked(g_lua_call_start != nullptr, kLuaCallStart);
}

bool install_lock_session() {
    // mov rcx,[Lua events] ; jmp 0x490710 (the native is only these two instructions)
    static const uint8_t k[12] = {0x48, 0x8B, 0x0D, 0x29, 0xA8, 0x7C, 0x01, 0xE9, 0x84, 0xFD, 0xFD, 0xFF};
    g_lock_orig = detour(kLuaLockSession, k, sizeof(k), reinterpret_cast<void*>(&hk_lock_session));
    return hooked(g_lock_orig != nullptr, kLuaLockSession);
}

// ---------------------------------------------------------------- progress carries home
// The event flag setter (0x4F22B0: rcx = EventFlagMan, edx id, r8b value, r9b create; PTDE 0xD38CB0: eax =
// EventFlagMan, cl, push value, push id). While a co-op guest is in the host's world (active store = the other-world
// store at +0x120; PTDE +0x90), every flag it sets is written to the guest's own world store (+0x28; PTDE +0x14) too,
// except the flags of the host's world's disasters (see kDisasterFlags) and 4047 (D57, below).
//
// Remastered keeps the active store's index (+0x220: 0 own, 1 visited) beside its pointer (+0x218; PTDE +0x10C) and
// switches the two together (0x4F2D63-0x4F2E24); so does the switch below.
namespace {
constexpr uintptr_t kSetFlag = 0x4F22B0;       // PTDE 0x00D38CB0
constexpr uintptr_t kEfmOwnStore = 0x28;       // PTDE 0x14
constexpr uintptr_t kEfmVisitedStore = 0x120;  // PTDE 0x90
constexpr uintptr_t kEfmActive = 0x218;        // PTDE 0x10C
constexpr uintptr_t kEfmActiveIndex = 0x220;   // Remastered only
using SetFlagFn = uintptr_t (*)(uintptr_t efm, int id, uint8_t value, uint8_t create);
void* g_set_flag_orig = nullptr;

// Set around a write the setter hook stays out of (an event's done flag, hk_event_done).
thread_local bool t_straight_flag = false;

void call_set_flag(uintptr_t efm, int id, uint32_t value) {
    reinterpret_cast<SetFlagFn>(g_set_flag_orig)(efm, id, static_cast<uint8_t>(value), 0);
}

// Our own world's store as the active one while this lives, switched as the game switches it (pointer and index).
struct OwnStoreActive {
    uintptr_t efm, active;
    int32_t index;
    explicit OwnStoreActive(uintptr_t e)
        : efm(e), active(*ptr<uintptr_t>(e + kEfmActive)), index(*ptr<int32_t>(e + kEfmActiveIndex)) {
        *ptr<uintptr_t>(efm + kEfmActive) = efm + kEfmOwnStore;
        *ptr<int32_t>(efm + kEfmActiveIndex) = 0;
    }
    ~OwnStoreActive() {
        *ptr<uintptr_t>(efm + kEfmActive) = active;
        *ptr<int32_t>(efm + kEfmActiveIndex) = index;
    }
    OwnStoreActive(const OwnStoreActive&) = delete;
    OwnStoreActive& operator=(const OwnStoreActive&) = delete;
};

void set_home_needs(uintptr_t efm, int id);  // a world event taken home: what it needs there (below)
}  // namespace

bool host_disaster_flag(int id);  // a flag of the host's world's disaster (see kDisasterFlags)
uint8_t g_hold_runs = 0;          // a co-op guest's copy of the host's world is not the host's yet (hold_event_runs)

// Shared progress: flags changed in the host's world travel to the other players (guest -> host -> guests).
// (g_flag_listener is rules_part2.cpp's, beside its setter.)
bool g_applying_remote = false;
DWORD g_main_thread = 0;

namespace {
int g_old_value = -1;
}  // namespace

// Flags that describe one player rather than the world. Common events set them in each game from that
// game's own player, and the bonfire talk uses some of them as signals:
//   250-258 owned items the bonfire menu asks for (smithboxes, Repair Box, Rite of Kindling, Bottomless Box)
//   702, 706, 710, 715, 717, 719, 740 derived from the local player: where they stand, the Lordvessel
//     (bonfire warp), covenant items, anything that can be attuned, the Pyromancer class
//   750-755, 757-765 the local player's curse and parasite, Oswald's absolution (755: event 770 resets the
//     player's sin), curse removal (754), status messages, and the bonfire ceremonies in progress: kindling
//     (760) and Reverse Hollowing (762, 764). Common event 763 plays the Reverse Hollowing ceremony and then the
//     sitting loop on the local player whenever 762 is set, so a guest's 762 made the host sit down wherever
//     they stood.
// Shared, a guest's Lordvessel gave the host bonfire warp, a host's Bottomless Box was written into a guest's
// own world, and the status flags were sent back and forth as each game put its own player's value back.
//
// The rest of common.emevd's flags that each game works out from its own player (the game runs that script
// on the host only; seamless co-op runs it in every game):
//   259, 711-714, 720 (and 11020102), 722, 780-793: items the player holds; 716, 810: lots the player got
//   280-290 the starting class; 830, 831, 11510150 where the player is; 840-849 gesture triggers
//   850-859 the player's covenant (event 870): a guest in Way of White and a host with none sent 851 back
//     and forth dozens of times a second from the moment the guest arrived (2026-10-12 test)
//   600-603 a counter each game raises itself from the boss flags; 721, 723-728, 730-735 worked out from
//     other flags in each game
//   5000, 5001 the notices of a disaster starting and ending: each game's own disaster events set them and its
//     own notice clears them (see kDisasterEndFlags). Shared, a guest's 5001 arrived after the host's game had
//     shown and cleared its own and showed the host the notice again.
//   6000-8999: the visited world's store has no block of its own for these; the engine points it at the
//     player's own world (PTDE 0xD384E7), so another player's value would be written into this player's save.
bool personal_flag(int id) {
    if (id >= 250 && id <= 259) return true;
    switch (id) {
        case 702: case 706: case 710: case 715: case 716: case 717: case 719: case 740: case 810:
        case 830: case 831: case 11020102: case 11510150:
            return true;
        default:
            break;
    }
    return (id >= 280 && id <= 290) || (id >= 600 && id <= 603) || (id >= 711 && id <= 714) ||
           (id >= 720 && id <= 735) || (id >= 750 && id <= 755) || (id >= 757 && id <= 765) ||
           (id >= 780 && id <= 793) || (id >= 840 && id <= 859) || id == 5000 || id == 5001 ||
           (id >= 6000 && id <= 8999);
}

namespace {
// Item flags (5xxxxxxx: item lots and treasure taken) and conversation flags (7xxxxxxx) belong to each player:
// a co-op guest keeps them in their own world (see hk_flag_store).
bool player_flag_group(int id) { return (id >= 50000000 && id < 60000000) || (id >= 70000000 && id < 80000000); }

// The talk scripts' own map flags: each NPC's memory of a talk kept in its map's flags (a merchant's "greeted on this
// visit", most in a map's 6100s, a few in its 5000 block), set and read by the talk scripts and used by no map event
// (every flag a talk script sets, against every map's and the common events, 2026-11-15: Remastered's scripts, then
// PTDE's own from its archives, which give the same list: no PTDE event uses one, and every flag a Remastered event
// uses is used by a PTDE event too).
// A talk script reads them together with the conversation flags (7xxxxxxx), which are each player's own
// (player_flag_group), and some of its states expect the two to agree. The Undead Merchant in the Burg (t101623)
// greets a player he has not met (71010070 off) only while 11016100 (greeted this visit) is off: his greeting sets
// both, and no state of his starts a talk with 11016100 on and 71010070 off. Shared, the host's greeting set 11016100
// in the game of a guest who had not met him at home, and the guest could neither talk to him nor trade (a player's
// report; reproduced 2026-11-15, host 5800X3D, guest Steam Deck). These flags belong to each player now: they are not
// shared, and a co-op guest's talk scripts read them in its own world (guest_flag_answer), where its own talks have
// kept them (after_set_flag), beside its own conversation flags.
constexpr int kTalkFlags[] = {
    11006100, 11015020, 11015021, 11016100, 11016101, 11016102, 11016103, 11016111, 11020593, 11025021, 11025022,
    11026100, 11026102, 11026103, 11026104, 11026105, 11026106, 11026107, 11026108, 11026109, 11026110, 11026112,
    11100590, 11200595, 11200597, 11206100, 11206101, 11206102, 11206103, 11206104, 11215200, 11215201, 11215202,
    11216100, 11216101, 11216102, 11216103, 11305020, 11306100, 11405020, 11405021, 11406100, 11406101, 11406102,
    11406103, 11406104, 11406106, 11505020, 11506100, 11510591, 11515020, 11516100, 11516101, 11516102, 11606100,
    11706100, 11815020, 11816100};
// Remastered only (D71): the talk scripts set a covenant-join flag when a player joins a covenant, and common event
// 911 (slots 49-57) awards that covenant's item on it (lots 1800-1880, goods 131-139). Prepare to Die Edition has
// none of these. Shared, one player's joining made every other player's event 911 award the item; covenants are each
// player's own, so these flags are too.
constexpr int kCovenantJoinFlags[] = {11010905, 11020905, 11200905, 11300906, 11320905,
                                      11400905, 11510905, 11510906, 11600905};
}  // namespace

bool talk_flag(int id) {
    return std::binary_search(std::begin(kTalkFlags), std::end(kTalkFlags), id) ||
           std::binary_search(std::begin(kCovenantJoinFlags), std::end(kCovenantJoinFlags), id);
}

// A flag the games keep setting against each other is not world progress either: each game works it out from
// its own player. 11815396 ("the player is in the Asylum Demon's arena", set and cleared by the network-sync-off
// events 11815394/11815395 from the local player's position) went back and forth about 130 times a second
// between a guest inside the arena and a host outside it (2026-10-13 test), as 851 did before it. Eight changes
// of one flag within two seconds take it out of the sharing for the rest of the session.
std::map<int, std::pair<ULONGLONG, int>> g_flag_churn;
std::set<int> g_contested;

void note_flag_change(int id) {
    const ULONGLONG t = GetTickCount64();
    auto& c = g_flag_churn[id];
    if (t - c.first > 2000) {
        c.first = t;
        c.second = 0;
    }
    if (++c.second >= 8 && g_contested.insert(id).second) {
        LOG_INFO("[coop] Flag %d keeps flipping between the games: each game keeps its own from now on", id);
    }
}

// Lua multiplayer state (4000-4999) is per player and never shared, nor are the personal flags above, nor the talk
// scripts' own (talk_flag). (4047, which two of Remastered's boss events raise (D57), is among the first.)
bool shared_flag(int id) {
    return id >= 0 && !(id >= 4000 && id <= 4999) && !personal_flag(id) && !player_flag_group(id) &&
           !talk_flag(id) && !g_contested.count(id);
}

// The map event whose instruction is running: the EMEVD dispatcher (0x7CDCE0: rcx, xmm1 dt, r8 = the event; its only
// caller is the event update's 0x7D414A; PTDE 0xBC3AB0, called from 0xBBF3B0 with the event in eax). 0 outside map
// events (Lua, talk, the engine).
namespace {
constexpr uintptr_t kEventStepCall = 0x7D414A;  // PTDE 0x00BC3AB0's call in 0x00BBF3B0
constexpr uintptr_t kEventStep = 0x7CDCE0;      // PTDE 0x00BC3AB0
// FrpgEventIns, Remastered [PTDE]: +0x20 the run word's pointer [+0x20], +0x30 id [+0x28], +0x34 slot [+0x2C], +0x70
// network sync [+0x50], +0xB0 the instruction [+0x78].
constexpr uintptr_t kEventRunWord = 0x20;
constexpr uintptr_t kEventId = 0x30;
constexpr uintptr_t kEventSync = 0x70;
constexpr uintptr_t kEventInstr = 0xB0;
using EventStepFn = uintptr_t (*)(uintptr_t self, float dt, uintptr_t ev, uintptr_t d);
uintptr_t g_event_step_orig = 0;
}  // namespace

uintptr_t g_cur_event = 0;
// Map events whose run mirrored a flag into a co-op guest's own world (see after_set_flag, mirror_event_done).
std::set<uintptr_t> g_mirroring_events;

// The Demon Ruins lift's look at where it stands, before each of its instructions (one game moves the lift, below).
bool g_lift_someone = false;
void lift_step(uintptr_t ev);

namespace {
uintptr_t hk_event_step(uintptr_t self, float dt, uintptr_t ev, uintptr_t d) {
    const uintptr_t outer = g_cur_event;
    g_cur_event = ev;
    if (g_lift_someone) lift_step(ev);
    const uintptr_t done = reinterpret_cast<EventStepFn>(g_event_step_orig)(self, dt, ev, d);
    g_cur_event = outer;
    return done;
}

// The id of the map event that is running, -1 outside map events.
int cur_event_id() {
    uint32_t id = 0;
    return g_cur_event && read32(g_cur_event + kEventId, &id) ? static_cast<int>(id) : -1;
}
}  // namespace

bool install_event_step() {
    return hooked(redirect_call(kEventStepCall, kEventStep, reinterpret_cast<const void*>(&hk_event_step),
                                &g_event_step_orig), kEventStepCall);
}

// The 5000 block of a map's flags (xxxx5xxx) is its working state: timers, who stands where, which attack
// comes next. Such a flag stays in the game that set it when
//  * the event that set it switched its network sync off (2000[02] Set Network Sync State: FrpgEmkEventIns+0x70
//    = 0 (PTDE +0x50), checked by the sender 0x7CA5D0 (PTDE 0xBC42D0)): the game then never tells the other players
//    about that run. The Hellkite's 20 s and 60 s timers are such flags (11015305 from event 11015304, 11015315 from
//    11010852). Sent across, the timer of the host's game, far away at Firelink, started the guest's dragon on the
//    bridge (2026-10-13 test);
//  * or the event belongs to a map our player is not in: that game judged "who stands where" from afar.
//    The host at Firelink and the guest on the bridge sent 11015306 and 11015309 (from 11015303 and 11015308)
//    back and forth until they were taken out of the sharing (2026-10-13, both tests), and every change made the
//    dragon's events re-plan its AI.
// Flags outside the 5000 block are kept shared from all events: boss kills (9, 10, 11) and arrivals
// (11020001) are set by sync-off events, and a player whose game never saw the kill still needs them.
int event_map(int id);

namespace {
bool local_working_flag(int id) {
    if (!g_cur_event || id < 10000000 || (id / 1000) % 10 != 5) return false;
    uint32_t sync = 1, event_id = 0;
    if (!read32(g_cur_event + kEventSync, &sync) || !read32(g_cur_event + kEventId, &event_id)) return false;
    const char* why = nullptr;
    if ((sync & 0xFF) == 0) {
        why = "does not sync its runs";
    } else {
        const int map = event_map(static_cast<int>(event_id));
        const int here = game::map_id();
        if (map != -1 && here != -1 && (static_cast<uint32_t>(here) & 0xFFFF0000) != static_cast<uint32_t>(map)) {
            why = "belongs to a map we are not in";
        }
    }
    if (!why) return false;
    static std::set<int> logged;
    if (logged.size() < 40 && logged.insert(id).second) {
        LOG_INFO("[coop] Flag %d stays in this game (event %d %s)", id, static_cast<int>(event_id), why);
    }
    return true;
}

// A one-time drop's flag (drops.cpp) as it was before the set in progress (-1: not one of them). Its changes reach
// drops.cpp whoever made them: our own scripts or another player's, applied here.
int g_drop_old = -1;

// ---------------------------------------------------------------- an NPC's step goes home when it lines up
// An NPC's story is a range of flags in 1000-1999 with one on: their state (Lautrec 1570-1599, the Firekeeper
// 1140-1169). A step clears the range and sets the next state (Batch Set Event Flags through the setter, 0x7D0AA5;
// PTDE 0xBC209D, then Set Event Flag), from a map event or a talk. A guest's own world takes a step its game made in
// the host's world only when the NPC stood at the same point in both before it: the whole range alike in the two
// stores. A step that does not line up stays in the host's world, and the guest's quest stays where it was at home;
// one that does advances it there too, and so does the next while they stay in step. Until 1.4.0 every step went
// home, back or forward: a veteran guest's Lautrec, long dead at home, could be back at Firelink after a newcomer's
// Gargoyles. The ranges are those the map scripts' NPC events are started with (start, end, next state), merged where
// they overlap; a flag in none of them is its block of ten.
const int16_t kNpcRanges[][2] = {
    {1000, 1029}, {1030, 1036}, {1060, 1074}, {1090, 1109}, {1110, 1119}, {1120, 1139}, {1140, 1169}, {1170, 1189},
    {1190, 1209}, {1210, 1219}, {1220, 1229}, {1230, 1239}, {1240, 1249}, {1250, 1259}, {1270, 1279}, {1280, 1289},
    {1290, 1309}, {1310, 1319}, {1320, 1339}, {1340, 1343}, {1360, 1363}, {1380, 1399}, {1400, 1409}, {1410, 1413},
    {1420, 1429}, {1430, 1459}, {1460, 1489}, {1490, 1514}, {1540, 1569}, {1570, 1599}, {1600, 1619}, {1620, 1631},
    {1640, 1649}, {1670, 1678}, {1690, 1693}, {1700, 1709}, {1760, 1769}, {1820, 1839}, {1840, 1859}, {1860, 1869},
    {1870, 1889}};

// Sub-block 1 of the general block (flags 1000-1999) in a store (+0x28 own, +0x120 visited; PTDE 0x14, 0x90), 0 if
// unreadable; as general_block (the world state, below) reads it. Remastered's store: group 0's areas pointer at +0,
// sub-blocks of 0x10 bytes (pointer, size; PTDE 8), as the lookup 0x4F39A0 walks them.
uintptr_t npc_block(uintptr_t efm, uintptr_t store) {
    uintptr_t areas = 0, block = 0;
    uint32_t size = 0;
    if (!read_ptr(efm + store, &areas) || !areas || !read_ptr(areas + 0x10, &block) || !read32(areas + 0x18, &size) ||
        size != 128) {
        return 0;
    }
    return block;
}

// -1: not an NPC's flag, or not a guest's game in the host's world; 1: the NPC stands at the same point at home; 0: not.
int g_npc_aligned = -1;
}  // namespace

std::set<uintptr_t> g_unaligned_events;  // map events that made a step that did not line up (not done at home)

namespace {
int npc_alignment(int id) {
    if (id < 1000 || id > 1999 || !g_state.guest || g_state.invader || !seamless_rules()) return -1;
    const uintptr_t efm = game::event_flag_man();
    uintptr_t active = 0;
    if (!efm || !read_ptr(efm + kEfmActive, &active) || active != efm + kEfmVisitedStore) return -1;
    int lo = id / 10 * 10, hi = lo + 9;
    for (const auto& r : kNpcRanges) {
        if (id >= r[0] && id <= r[1]) {
            lo = r[0];
            hi = r[1];
            break;
        }
    }
    const uintptr_t own = npc_block(efm, kEfmOwnStore), visited = npc_block(efm, kEfmVisitedStore);
    if (!own || !visited || own == visited) return -1;
    for (int f = lo; f <= hi; ++f) {
        const int idx = f - 1000;
        uint32_t a = 0, b = 0;
        if (!read32(own + (idx >> 5) * 4, &a) || !read32(visited + (idx >> 5) * 4, &b)) return -1;
        const uint32_t mask = 1u << (31 - (idx & 31));  // the getter's bit (0x4F23D0; PTDE 0xD38C40)
        if ((a & mask) != (b & mask)) return 0;
    }
    return 1;
}

void before_set_flag(int id) {
    g_old_value = -1;
    g_drop_old = -1;
    g_npc_aligned = -1;
    if (g_flag_quiet) return;
    if (GetCurrentThreadId() == g_main_thread) g_npc_aligned = npc_alignment(id);
    if (GetCurrentThreadId() == g_main_thread && drops::watched(id)) g_drop_old = game::flag(id) ? 1 : 0;
    if (GetCurrentThreadId() != g_main_thread || !g_flag_listener || g_applying_remote) return;
    if (!seamless_rules() || !shared_flag(id) || local_working_flag(id)) return;
    g_old_value = game::flag(id) ? 1 : 0;
}

void after_set_flag(uintptr_t efm, int id, uint32_t value) {
    if (g_flag_quiet) return;
    if (!g_applying_remote && GetCurrentThreadId() == g_main_thread) bells::flag_set_here(id, (value & 0xFF) != 0);
    if (g_drop_old >= 0) {
        const bool on = (value & 0xFF) != 0;
        const bool was = g_drop_old == 1;
        g_drop_old = -1;
        if (on != was) drops::flag_changed(id, on);
    }
    if (!seamless_rules() || !efm) return;
    const bool on = (value & 0xFF) != 0;
    if (g_old_value >= 0 && g_old_value != (on ? 1 : 0) && GetCurrentThreadId() == g_main_thread) {
        g_old_value = -1;
        note_flag_change(id);
        if (!g_contested.count(id)) g_flag_listener(id, on);
    }
    // D57: 4047 ("leaving in progress") is not taken home either: Remastered's Gwyndolin and Four Kings events raise it
    // in the host's world (note_leaving_flag), and in our own world it would skip the game's leave handling.
    if (!g_state.guest || host_disaster_flag(id) || id == kFlagLeaving) return;
    // Home keeps what our own game did in the host's world: our map events (also on a run another player's game
    // started in a map we were in), our talks, our pickups. A change another player's game made and only sent us
    // (applied here, apply_remote_flag) stays in the host's world, but a boss's defeat: a boss that dies while we are
    // in the world is dead for us too, wherever we stood (its souls and items come as well: world.cpp, drops.cpp).
    // Until 1.4.0 every change of the session went home, and with it what our game merely heard of: angeline's own
    // world took Lautrec's murder of the Firekeeper from damn_vix's on 2026-11-02, zofrea1's from 6700k's.
    // Since 2026-11-25 (the user's rule) all world progress witnessed in the session goes home: bosses, the named world
    // events and a map's world flags (world::goes_home_witnessed: not the endgame, the NPCs' questlines or event state).
    // An invader takes none of the invaded world's progress home but a boss's defeat, as before.
    // An NPC's step another player's game made goes home when the NPC stood on the same step at home as in the host's
    // world (npc_alignment 1, the user's choice 2026-11-25: as a step our own game makes); one that does not line up
    // stays in the host's world, as before.
    if (g_applying_remote) {
        const bool boss = world::boss_defeat_flag(id);
        const bool npc_step = id >= 1000 && id <= 1999 && g_npc_aligned == 1;
        if (!boss && (g_state.invader || !(world::goes_home_witnessed(id) || npc_step))) return;
    }
    // An NPC's step that does not line up with their state at home (npc_alignment): not an NPC's death or another
    // named world event, which go home whatever the NPC's state there (the death clears the NPC's other states).
    if (g_npc_aligned == 0 && !world::world_event_flag(id) && !world::npc_death_flag(id, nullptr, nullptr)) {
        static int lines = 0;
        if (++lines <= 40) {
            LOG_INFO("[coop] Flag %d %s: an NPC's step in the host's world that does not line up with ours at home; "
                     "not taken home", id, (value & 0xFF) ? "on" : "off");
        }
        if (g_cur_event && g_unaligned_events.size() < 4096) g_unaligned_events.insert(g_cur_event);
        return;
    }
    // Nor what our game did while its copy of the host's world was not the host's yet (hold_event_runs): judged on
    // what we brought, it is neither the host's world's progress nor ours.
    if (g_hold_runs) return;
    uintptr_t active = 0;
    if (!read_ptr(efm + kEfmActive, &active) || active != efm + kEfmVisitedStore) return;
    {
        const OwnStoreActive own(efm);
        int clear_lo = 0, clear_hi = 0;
        if ((value & 0xFF) && world::world_event_clears(id, &clear_lo, &clear_hi)) {
            ++g_flag_quiet;
            for (int f = clear_lo; f <= clear_hi; ++f) {
                if (f != id) call_set_flag(efm, f, 0);
            }
            --g_flag_quiet;
        }
        call_set_flag(efm, id, value & 0xFF);
        if (value & 0xFF) set_home_needs(efm, id);
    }
    if (g_cur_event && g_mirroring_events.size() < 4096) g_mirroring_events.insert(g_cur_event);
    if (const char* name = world::world_event_name(id)) {
        LOG_INFO("[coop] World event in the host's world (flag %d %s%s): %s in our own world too", id,
                 (value & 0xFF) ? "on" : "off", g_applying_remote ? ", from another player's game" : "", name);
    } else if ((value & 0xFF) && world::npc_death_flag(id, nullptr, nullptr)) {
        LOG_INFO("[coop] An NPC died in the host's world (flag %d%s): dead in our own world too, their other states "
                 "cleared", id, g_applying_remote ? ", from another player's game" : "");
    } else if (g_applying_remote && (world::world_progress_flag(id) || (id >= 1000 && id <= 1999))) {
        static int lines = 0;
        if (++lines <= 120) {
            LOG_INFO("[coop] Witnessed in the host's world (flag %d %s, from another player's game%s): in our own world "
                     "too", id, (value & 0xFF) ? "on" : "off", id < 2000 ? ", an NPC's step on the same step at home" : "");
        }
    }
}

// A world event taken home brings what it stands on there (world::world_event_needs): a flag of the guest's own world
// it needs that is still off there is set too, and only that (the bosses on the way stay as they are). Called with our
// own world's store active (efm+0x218 = efm+0x28).
void set_home_needs(uintptr_t efm, int id) {
    const world::WorldEventNeed* needs = nullptr;
    const int n = world::world_event_needs(id, &needs);
    for (int i = 0; i < n; ++i) {
        const world::WorldEventNeed& need = needs[i];
        if (game::flag(need.flag)) continue;
        // An NPC's step as a need: never over that NPC's death at home (a dead Lautrec stays dead).
        int dead_lo = 0, dead_hi = 0;
        bool dead_here = false;
        for (int f = need.clear_lo; need.clear_lo && f <= need.clear_hi && !dead_here; ++f) {
            dead_here = world::npc_death_flag(f, &dead_lo, &dead_hi) && game::flag(f);
        }
        if (dead_here) {
            LOG_INFO("[coop] Flag %d taken home would need %d there, but that NPC is dead in our own world: left as it is",
                     id, need.flag);
            continue;
        }
        ++g_flag_quiet;
        for (int f = need.clear_lo; need.clear_lo && f <= need.clear_hi; ++f) {
            if (f != need.flag) call_set_flag(efm, f, 0);
        }
        call_set_flag(efm, need.flag, 1);
        --g_flag_quiet;
        const char* what = world::world_event_name(id);
        LOG_INFO("[coop] Flag %d (%s) taken home needs %d there: set in our own world too%s", id, what ? what : "world",
                 need.flag, need.clear_lo ? " (that NPC's other states cleared)" : "");
    }
}

uintptr_t hk_set_flag(uintptr_t efm, int id, uint8_t value, uint8_t create) {
    // An event's done flag (hk_event_done): PTDE wrote it into the store past the setter.
    if (t_straight_flag) return reinterpret_cast<SetFlagFn>(g_set_flag_orig)(efm, id, value, create);
    before_set_flag(id);
    const uintptr_t done = reinterpret_cast<SetFlagFn>(g_set_flag_orig)(efm, id, value, create);
    note_leaving_flag(id, value != 0, cur_event_id());
    after_set_flag(efm, id, value);
    return done;
}
}  // namespace

bool install_set_flag() {
    // mov [rsp+8],rbx ; push rdi ; sub rsp,20h ; cmp byte ptr [rcx+224h],0
    static const uint8_t k[17] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC,
                                  0x20, 0x80, 0xB9, 0x24, 0x02, 0x00, 0x00, 0x00};
    g_set_flag_orig = detour(kSetFlag, k, sizeof(k), reinterpret_cast<void*>(&hk_set_flag));
    return hooked(g_set_flag_orig != nullptr, kSetFlag);
}

// ---------------------------------------------------------------- guests loot like a player
// Enemy drops (0x3FC600; PTDE 0xDC80A0), object drops (0x3FC2F0; PTDE 0xDC8370) and scripted reward items
// (GetRateItem, 0x3FC940; PTDE 0xDC9170) skip a summoned player: "SessMan state == 6" and "PartyMemberInfo+0xB0 !=
// -1" (PTDE +0x7C) checks. A co-op guest loots like the host (each player gets their own drops); invaders keep the
// vanilla rule.
//
// Remastered asks both in one call, IsClient (0x50CEA0: state 6 or the scripted-summon slot; PTDE 0xD2A430), where
// PTDE inlined the two tests, and the item manager's other client checks call the state test (0x50CE80); every such
// call is redirected (D10) to the answer PTDE's patched tests gave.
uint8_t g_strict = 1;  // 0 while a co-op guest's loot rules are relaxed

namespace {
constexpr uintptr_t kStateIs6 = 0x50CE80;   // (SessMan) state == 6; PTDE inlined (cmp dword [reg+90h],6)
constexpr uintptr_t kIsClient = 0x50CEA0;   // PTDE 0x00D2A430: state 6, or summoned by an NPC (PartyMemberInfo slot)
constexpr int kPmiSummonSlot = 0xB0;        // PTDE 0x7C, where the party list (partylist.cpp) has it now
using IsClientFn = bool (*)();

bool state6_strict(int state) { return state == 6 && g_strict; }

// PartyMemberInfo's scripted-summon slot is set (PTDE h_party_summoned without the strict part).
bool summoned_by_npc() {
    const uintptr_t gm = game::game_man();
    uintptr_t party = 0;
    uint32_t slot = 0xFFFFFFFF;
    if (!gm || !read_ptr(gm + game::kGmParty, &party) || !party) return false;
    return read32(party + partylist::field(kPmiSummonSlot), &slot) && slot != 0xFFFFFFFF;
}

// The state test's callers (rcx = SessMan, as 0x50CE80 reads it).
bool h_state6(uintptr_t sess) {
    uint32_t state = 0;
    return read32(sess + game::kSessState, &state) && state6_strict(static_cast<int>(state));
}

// IsClient where PTDE patched only the state test (the slot test after it stayed the game's).
bool h_client(uintptr_t) { return state6_strict(game::session_state()) || summoned_by_npc(); }

// IsClient where PTDE patched both (the drops and the scripted rewards): (state 6 && strict) || (slot && strict).
bool h_loot_client(uintptr_t) { return g_strict && game_fn<IsClientFn>(kIsClient)(); }
}  // namespace

bool install_loot() {
    constexpr uintptr_t kEnemyDrop = 0x3FC66A;   // PTDE 0x00DC8101 / 0x00DC810B
    constexpr uintptr_t kObjectDrop = 0x3FC363;  // PTDE 0x00DC83D1 / 0x00DC83DB
    constexpr uintptr_t kRateItem = 0x3FC99E;    // PTDE 0x00DC91BA / 0x00DC91D3
    int ok = 0;
    ok += hooked(redirect_call(kEnemyDrop, kIsClient, reinterpret_cast<const void*>(&h_loot_client)), kEnemyDrop);
    ok += hooked(redirect_call(kObjectDrop, kIsClient, reinterpret_cast<const void*>(&h_loot_client)), kObjectDrop);
    ok += hooked(redirect_call(kRateItem, kIsClient, reinterpret_cast<const void*>(&h_loot_client)), kRateItem);
    return 3 - ok;
}

// ---------------------------------------------------------------- the guest's own items
// The item manager (dropped items, treasure: handles with the type in the low 4 bits and an id above; PTDE lookup
// 0xDC4AE0) works one way for the session host or a solo player and another for a summoned client (SessMan state
// 6): a client gives new entries no id (every handle id 0), asks the host to pick an item up (packet 0x2A) instead
// of taking it, skips the event-script cleanup when an item goes away and takes the host's item lists. Remastered
// Seamless Co-op answers its "is client" checks with "is invader" for these, so a co-op guest's items are its own,
// as in single player. The drops above already followed the host's rules; with the rest still on the client's,
// the guest's own drops all shared handle id 0 and the area unload walked a broken list (crash at PTDE 0xE94A90).
// Every client check of the item manager follows g_strict now, and the host's item packets are dropped for a guest.
//
// Remastered (D10): the 22 state tests and 6 IsClient calls below are the item manager's client checks, paired with
// PTDE's in order (likely); the item packet reader tests each packet kind (5 calls) where PTDE tested
// once (0xDC9041), and 4 state tests have no PTDE twin (more client checks of the same item manager, which follow
// the same rule). PTDE's area unload (0xE94950) inlined a copy of the removal's first check (0xE94AB8); Remastered's
// (0x305000) calls the chain walk 0x3FB220 and the removal itself (0x3FDB30, PTDE 0xDC76F0), so its check is 0x3FDB72
// below (read in the unwrapped image).
namespace {
struct ClientCheck {
    uintptr_t at;
    bool is_client;  // IsClient (0x50CEA0) rather than the state test (0x50CE80)
};
const ClientCheck kItemClientChecks[] = {
    {0x3FB307, true},   // PTDE 0x00DC4BCD item owner (0x3FB2E0)
    {0x3FB4CB, false},  // PTDE 0x00DC5E88 pickup: event flag of a treasure, item lot
    {0x3FB544, true},   // PTDE 0x00DC64B2 item enable flag (0x3FB510)
    {0x3F9245, true},   // PTDE 0x00DC68C9 new entry: id (0x3F9050)
    {0x3F9903, true},   // PTDE 0x00DC6BA9 new entry: id (0x3F9720)
    {0x3FCBA7, false},  // PTDE 0x00DC7720 removal: event-script cleanup
    {0x3FCCE1, false},  // PTDE 0x00DC778E removal: event flag of the item
    {0x3FCE77, false},  // PTDE 0x00DC78A9 removal (host tells its clients)
    {0x3FD84B, false},  // PTDE 0x00DC7928 client asks the host for its list
    {0x3F9FE5, true},   // PTDE 0x00DC7AE7 new entry: id (0x3F9DE0)
    {0x3FA5D5, true},   // PTDE 0x00DC7C37 new entry: id (0x3FA3D0)
    {0x3FDAC3, false},  // PTDE 0x00DC7D46 pickup
    {0x3FDB72, false},  // PTDE 0x00DC7E0B pickup; also the area unload's (PTDE 0x00E94AB8, inlined there)
    {0x3FDBE3, false},  // PTDE 0x00DC7E76 pickup
    {0x3FDCFC, false},  // PTDE 0x00DC7E9E pickup: client asks the host
    {0x3FDDA8, false},  // PTDE 0x00DC7F7E pickup check
    {0x3FDE07, false},  // PTDE 0x00DC8E35 item lot
    {0x3FDE5C, false},  // PTDE 0x00DC8E86 item lot
    {0x3FDFC8, false},  // PTDE 0x00DC8EBB item lot: client asks the host
    {0x3FD4E4, false},  // PTDE 0x00DC9041 item packets: pickups (one test per packet kind here)
    {0x3FD512, false},  //   "
    {0x3FD57F, false},  //   "
    {0x3FD5B1, false},  //   "
    {0x3FD653, false},  //   "
    {0x3FE0D3, false},  // Remastered only
    {0x3FE2A0, false},  // Remastered only
    {0x3FE304, false},  // Remastered only
    {0x3FE37F, false},  // Remastered only
    {0x3044EF, false},  // PTDE 0x00E94E00 area load: treasure owner (0x3044A0)
};

// The item packet reader (0x3FD43A; PTDE 0xDC8F30) pops each member's packets of type 0x2A with 0x50B540 (sess,
// member, type, buffer, size) -> bytes (PTDE 0xD2A9B0: eax = buffer size, ecx = buffer, stdcall(session, member,
// type)). A co-op guest reads and drops them.
constexpr uintptr_t kPopPacket = 0x50B540;                    // PTDE 0x00D2A9B0
constexpr uintptr_t kItemPopSites[] = {0x3FD46E, 0x3FD71E};  // PTDE 0x00DC8F87, 0x00DC90CB
using PopPacketFn = int (*)(uintptr_t sess, uintptr_t member, int type, void* buf, uint32_t size);
uintptr_t g_pop_packet = 0;

int item_pop(uintptr_t sess, uintptr_t member, int type, void* buf, uint32_t size) {
    const auto pop = reinterpret_cast<PopPacketFn>(g_pop_packet);
    int n = pop(sess, member, type, buf, size);
    if (g_strict) return n;
    static int dropped = 0;
    for (int guard = 0; n > 0 && guard < 256; ++guard) {
        if (++dropped <= 20) LOG_INFO("[coop] Host item packet dropped (the guest's items are its own)");
        n = pop(sess, member, type, buf, size);
    }
    return 0;
}
}  // namespace

int install_items() {
    int bad = 0;
    for (const ClientCheck& site : kItemClientChecks) {
        const bool ok = site.is_client
                            ? redirect_call(site.at, kIsClient, reinterpret_cast<const void*>(&h_client))
                            : redirect_call(site.at, kStateIs6, reinterpret_cast<const void*>(&h_state6));
        if (!hooked(ok, site.at)) ++bad;
    }
    for (uintptr_t at : kItemPopSites) {
        if (!hooked(redirect_call(at, kPopPacket, reinterpret_cast<const void*>(&item_pop), &g_pop_packet), at)) ++bad;
    }
    return bad;
}

// ---------------------------------------------------------------- the guest's own item and conversation flags
// EventFlagMan+0x28 (PTDE +0x14) is the store of the player's own world, +0x120 (PTDE +0x90) the store of the world
// they visit, +0x218 (PTDE +0x10C) the active one. A store has ten groups (a flag's ten-millions digit; entries of
// 0x18 here, PTDE 0xC: areas, count, bytes). The table at 0x1369FC0 (PTDE 0x1160150) gives the visited world's store no
// area at all in group 5 (5xxxxxxx: "already obtained" for item lots and treasure) or group 7 (7xxxxxxx: NPC
// conversations), so the block lookup (0x4F39A0; PTDE 0xD38830) finds nothing there: every such flag reads off and
// every write is lost. A summoned phantom never loots or talks; a co-op guest does. Oscar's Estus (lot 1082) was given
// without being marked, so his key (lot 1080) went on through lots 1081 (Big Pilgrim's Key) and 1082 (five more Estus).
// The Asylum Demon's lot 2660 gave a second Big Pilgrim's Key (left on the floor) and went on to 2661, the Demon's
// Great Hammer that only a kill on the first encounter unlocks (2026-10-12 test). The lookup takes a co-op guest's
// group 5 and 7 blocks from their own world's store: their items and conversations are their own, read and kept there.
//
// Remastered's lookup reads the active store in two places (with and without "create", 0x4F3AD4 and 0x4F3B18: mov
// rax,[rbx+218h], rbx = EventFlagMan, rsi = the group); a mid-hook after each puts the own store in rax.
namespace {
constexpr uintptr_t kFlagBlockStore = 0x4F3ADB;        // PTDE 0x00D388BA (after 0x4F3AD4's read)
constexpr uintptr_t kFlagBlockStoreCreate = 0x4F3B1F;  // the same after 0x4F3B18's
}  // namespace

// The thread reading a flag of its own world (own_flag): every group of its reads takes the own store here, and no
// other thread's. The getter (0x4F23D0; PTDE 0xD38C40) finds the store only at these sites. 0: none.
volatile LONG g_own_read_thread = 0;

namespace {
void hk_flag_store(Regs& r) {
    const uintptr_t group = r.rsi;
    const bool own = static_cast<LONG>(GetCurrentThreadId()) == g_own_read_thread ||
                     (!g_strict && (group == 5 || group == 7));
    if (own) r.rax = r.rbx + kEfmOwnStore;
}
}  // namespace

bool install_flag_store() {
    // lea rcx,[rsi+rsi*2] ; mov r8,[rax+rcx*8]  /  lea rcx,[rsi+rsi*2] ; mov rdx,[rax+rcx*8]
    static const uint8_t k[8] = {0x48, 0x8D, 0x0C, 0x76, 0x4C, 0x8B, 0x04, 0xC8};
    static const uint8_t kCreate[8] = {0x48, 0x8D, 0x0C, 0x76, 0x48, 0x8B, 0x14, 0xC8};
    const bool ok = hooked(mid_hook(kFlagBlockStore, k, sizeof(k), &hk_flag_store), kFlagBlockStore);
    return hooked(mid_hook(kFlagBlockStoreCreate, kCreate, sizeof(kCreate), &hk_flag_store), kFlagBlockStoreCreate) &&
           ok;
}

// ---------------------------------------------------------------- bonfires and NPCs in a session
// HasPartyMembers (0x50BE50; PTDE 0xD2A4B0) disables bonfires (bonfire object +0x49; PTDE +0x35) and makes talk
// scripts (ESD function 0x34) refuse service in multiplayer. Seamless co-op lifts it except while an invader is in.
namespace {
constexpr uintptr_t kHasParty = 0x50BE50;          // PTDE 0x00D2A4B0
constexpr uintptr_t kHasPartyBonfire = 0x4CD653;   // PTDE 0x00D58AE4
constexpr uintptr_t kHasPartyTalk = 0x4DA305;      // PTDE 0x00D4ABFB

bool hk_has_party() {
    if (seamless_rules()) return g_state.invader || g_state.invader_present;
    return game_fn<bool (*)()>(kHasParty)();
}
}  // namespace

bool install_has_party_bonfire() {
    return hooked(redirect_call(kHasPartyBonfire, kHasParty, reinterpret_cast<const void*>(&hk_has_party)),
                  kHasPartyBonfire);
}

bool install_has_party_talk() {
    return hooked(redirect_call(kHasPartyTalk, kHasParty, reinterpret_cast<const void*>(&hk_has_party)), kHasPartyTalk);
}

// ---------------------------------------------------------------- NPCs are people, not ghosts
// A map's character (PTDE made by 0xE5B620, or by 0xE66090 for those built like a player: Oscar, Solaire) becomes a
// wandering ghost (chr type 4: a phantom with NpcParam's ghostModelId, never hit) when NpcParam's
// isChangeWanderGhost (+0x145 bit 7, "a wandering ghost while the player is a client") is set and the game is a
// client (SessMan state 6) or was summoned by an NPC (PartyMemberInfo+0xB0 != -1). A co-op guest met the host's
// NPCs as phantoms it could talk to but not hurt (Remastered Seamless Co-op keeps them so); it now meets them as
// they are, as in the seamless co-op of the later games. Invaders keep the vanilla rule.
//
// Remastered compares the byte (cmp byte [rax+145h],80h) and branches on the carry: at 0x34997C (jb: a person) and
// 0x431B63 (cmovae: type 4). The mid-hooks after each compare set the carry for a co-op guest, so the game's own
// branch keeps the NPC a person. A third copy of the test was moved by Arxan into its own section, obfuscated even in
// the unwrapped image (D12). arxtrace.py shows it: 0x2206F2E tests the NpcParam row (null: 0x31F7DE, nothing), then
// 0x26437E6 compares the byte, and below 0x80 goes to 0x31F7DE, else to 0x31F7D7 (jmp -> or byte [rbx+2AAh],10h, then
// the same return). Another select (0x2DA3DF6, 0x306AB99) reaches 0x31F7D7 directly on ZF. It does not make the NPC
// type 4 but sets chr+0x2AA bit 0x10, whose meaning, and the test on that other path, are not known yet: runtime
// check, not hooked (a 5-byte mid-hook at 0x31F7D7 jumping to 0x31F7DE would be the place).
namespace {
constexpr uintptr_t kWanderGhostSites[] = {0x34997C, 0x431B63};  // PTDE 0x00E5B90D, 0x00E6618F
}  // namespace

uint32_t g_npc_people = 0;         // NPCs kept as people (counted at creation)
uint32_t g_npc_people_logged = 0;

namespace {
int npc_wander_ghost() {
    // The role is set before the join's reload, so the first load into the host's world already sees it.
    if (g_state.active && g_state.guest && !g_state.invader) {
        ++g_npc_people;
        return 0;
    }
    return 1;
}

// After the compare: carry clear = the bit is set (a wandering ghost by the game's rule).
void hk_wander_ghost(Regs& r) {
    if ((r.rflags & 1) == 0 && npc_wander_ghost() == 0) r.rflags |= 1;
}
}  // namespace

int install_wander_ghost() {
    static const uint8_t kA[7] = {0x72, 0x1E, 0xBB, 0x04, 0x00, 0x00, 0x00};        // jb ; mov ebx,4
    static const uint8_t kB[8] = {0xB8, 0x04, 0x00, 0x00, 0x00, 0x0F, 0x43, 0xE8};  // mov eax,4 ; cmovae ebp,eax
    int ok = 0;
    ok += hooked(mid_hook(kWanderGhostSites[0], kA, sizeof(kA), &hk_wander_ghost), kWanderGhostSites[0]);
    ok += hooked(mid_hook(kWanderGhostSites[1], kB, sizeof(kB), &hk_wander_ghost), kWanderGhostSites[1]);
    LOG_INFO("[coop] NPCs are people: the Arxan-moved third NpcParam test (0x26437E6) is a runtime check, not hooked yet");
    return 2 - ok;
}

// ---------------------------------------------------------------- the souls of a kill
// An enemy's souls (0x32F7C0's kill chunk 0x32F93C -> 0x359290; PTDE 0xE78A40 -> 0xE4DE90: NpcParam getSoul x
// soul-rate effects, x1.2 for some enemies) are halved when IsClient (0x50CEA0; PTDE 0xD2A430: SessMan state 6, or
// summoned by an NPC) says the game is a summoned phantom's. A co-op guest got half of the host's souls for every
// enemy (2026-10-13 test; boss souls come from the event scripts and were the same). A co-op guest gets them in full,
// as the host does; invaders keep the vanilla rule.
namespace {
constexpr uintptr_t kKillSoulsClientSite = 0x32F9B1;  // PTDE 0x00E78AC9

// The character offsets of this part (PTDE's in the comments).
constexpr uintptr_t kChrHpMax = 0x3EC;      // PTDE 0x2D8
constexpr uintptr_t kChrTeam = 0xD8;        // PTDE 0x74
constexpr uintptr_t kChrEntity = 0x2B0;     // PTDE 0x208
constexpr uintptr_t kChrRate = 0x164;       // PTDE 0xF4: the update rate, -1 = not run here
constexpr uintptr_t kChrNetHandle = 0xDC;   // PTDE 0x78
constexpr uintptr_t kChrCurCtrl = 0x70;     // PTDE 0x2C: the controller moving it (a qword here)
constexpr uintptr_t kChrOwnCtrl = 0x570;    // PTDE 0x410: its own AI's
constexpr uintptr_t kChrNetCtrl = 0x578;    // PTDE 0x414: another game's

bool hk_kill_souls_client() {
    if (g_state.active && g_state.guest && !g_state.invader) return false;
    return game_fn<bool (*)()>(kIsClient)();
}

int chr_int(uintptr_t chr, uintptr_t offset) {
    uint32_t v = 0;
    return chr && read32(chr + offset, &v) ? static_cast<int>(v) : 0;
}
}  // namespace

// Every game in which an enemy dies pays its own player that enemy's souls (the kill chunk above, from the death
// and its siblings; the local player alive, once per enemy: chr+0x2A8 bit 7, PTDE +0x1FF), and with the Ring of the
// Evil Eye's effect (199) its heal (SpEffect 2241). In the game's co-op every player is near every kill. Here the
// session host's game takes every player's hits on the enemies it has, also those it no longer runs far away
// (WorldChrMan's update gives a character whose map entity is not active, [chr+0x18]+0x10 != 2, the rate -1 at
// chr+0x164: no update at all; 0x36EB5F, PTDE 0xE3F815), and its copy died at once: on 2026-11-01 the host at
// Firelink was paid for every Undead Burg hollow the deck killed (the Taurus Demon there read rate -1 in the host's
// game), while the guests at Firelink, whose games did not have those deaths, got nothing. A kill pays only in a game
// that runs the enemy, as the guests' games did: the souls and the heal are skipped for an enemy at rate -1 (the rest
// of the death goes on: the "souls given" bit, the drop). In a session, for the host and the co-op guests; an invader
// and play outside a session keep the game's rule.
//
// Remastered: the souls are in xmm6 and tested at 0x32F97A (test rdi,rdi: our player; xorps/comiss against 0.0); a
// mid-hook there skips to 0x32FA31 (past the souls and the heal) as PTDE's patch did. The registers come back as they
// were, so the game's own compare follows unchanged.
namespace {
constexpr uintptr_t kKillRewardTest = 0x32F97A;  // PTDE 0x00E78AB1 test rdi,rdi ; je 0x32FA31
constexpr uintptr_t kKillRewardSkip = 0x32FA31;  // PTDE 0x00E78B31

bool kill_reward_here(uintptr_t chr) {
    // An enemy updated here only for the Death Knell's view of a teammate (spectate::view_pinned: its rate fixed by the
    // view, not ours): their kill, as below for one shown for another player (Grok review, 2026-11-26). The body pins
    // around our own standing character are not these and pay as before.
    if (chr && spectate::view_pinned(chr)) {
        static int lines = 0;
        if (++lines <= 30) {
            LOG_INFO("[coop] Enemy %d died where our Death Knell view shows a teammate: no souls for it here",
                     chr_int(chr, kChrEntity));
        }
        return false;
    }
    // An enemy shown here only for another player near it (EnemiesNearOtherPlayers): their kill, far from us, as before
    // it was shown (it was not active here then, and paid nothing).
    if (chr && farenemies::shown_only(chr)) {
        static int lines = 0;
        if (++lines <= 30) {
            LOG_INFO("[coop] Enemy %d died far away (shown here for another player near it): no souls for it here",
                     chr_int(chr, kChrEntity));
        }
        return false;
    }
    if (!g_state.active || g_state.invader || !chr) return true;
    uint32_t rate = 0;
    if (!read32(chr + kChrRate, &rate) || rate != 0xFFFFFFFF) return true;
    static int lines = 0;
    if (++lines <= 30) {
        game::Vec3 at{}, me{};
        const bool where = game::chr_position(chr, &at) && game::position(&me, nullptr);
        const float dx = at.x - me.x, dy = at.y - me.y, dz = at.z - me.z;
        LOG_INFO("[coop] Enemy %d died here, but this game does not run it (another player's kill, %.0f m away): no "
                 "souls for it here", chr_int(chr, kChrEntity),
                 where ? std::sqrt(dx * dx + dy * dy + dz * dz) : -1.0f);
    }
    return false;
}

// rbx = the enemy, rdi = our player (0: none, and the game skips then).
void hk_kill_reward(Regs& r) {
    if (r.rdi && !kill_reward_here(r.rbx)) jump_rva(r, kKillRewardSkip);
}
}  // namespace

bool install_kill_souls_client() {
    return hooked(redirect_call(kKillSoulsClientSite, kIsClient, reinterpret_cast<const void*>(&hk_kill_souls_client)),
                  kKillSoulsClientSite);
}

bool install_kill_reward() {
    // test rdi,rdi ; je 0x32FA31
    static const uint8_t k[9] = {0x48, 0x85, 0xFF, 0x0F, 0x84, 0xAE, 0x00, 0x00, 0x00};
    return hooked(mid_hook(kKillRewardTest, k, sizeof(k), &hk_kill_reward), kKillRewardTest);
}

// ---------------------------------------------------------------- an invader takes no boss rewards
// A boss's death (2003[12] Handle Boss Defeat: Lua event 4050 through 0x4AB4B0; PTDE 0xD66240) runs BlockClear2 in
// every game in the world: the clear bonus (SetClearBonus, the area's GameAreaParam bonusSoul, into PlayerGameData+0xF8;
// PTDE +0xF0) paid by GetClearBonus (0x4AFF20; PTDE 0xD5DEB0: the bonus to the player's souls, PGD+0xF8 zeroed), and a
// black phantom sent home. Its rewards come from common event 970: Award Items (Including Clients) (2003[36],
// 0x4AB380 from 0x7D1793; PTDE 0xD66590 from 0xBC23C0). In vanilla an invader is never there (the host's entry into the
// boss room sends it home first). An invader that arrived in a 1.2.0 host's world while a guest fought the Moonlight
// Butterfly was there when it died 8 s later: sent home with 6500 of its souls (2026-10-26). In a session an invader
// takes neither: the souls of the clear bonus go nowhere and the world's "every player" item awards pass it by. Being
// sent home stays.
// The scripts have three ways to pay the bonus, each PGD+0xF8 to the player's souls and zeroed: GetClearBonus
// (0x4AFF20), GetSoloClearBonus (0x4AFF70) and AddBlockClearBonus (0x4B00D0; PTDE 0xD5DEB0, 0xD5DE60, 0xD5E480), Lua
// natives. Only the first was watched: no game of the 2026-11-02 tests logged a payment of a boss's souls, the game
// that ran the Stray Demon's defeat (Darksim) and Taurus's (Zofrea2) included, so none told the others, and every
// player elsewhere was left with "no player's game told us its souls".
namespace {
constexpr uintptr_t kGetClearBonus = 0x4AFF20;      // PTDE 0x00D5DEB0
constexpr uintptr_t kGetSoloClearBonus = 0x4AFF70;  // PTDE 0x00D5DE60
constexpr uintptr_t kAddBlockClearBonus = 0x4B00D0; // PTDE 0x00D5E480
constexpr uintptr_t kPgdClearBonus = 0xF8;          // PTDE 0xF0 (float)
constexpr uintptr_t kAwardAllSite = 0x7D1793;       // PTDE 0x00BC23C0
constexpr uintptr_t kAwardAll = 0x4AB380;           // PTDE 0x00D66590 (rcx Lua+8, edx lot) -> 1
using NativeFn = uintptr_t (*)(uintptr_t, uintptr_t);
void* g_clear_bonus_orig = nullptr;
void* g_solo_bonus_orig = nullptr;
void* g_block_bonus_orig = nullptr;
// Handle Boss Defeat (2003[12], bank 2003 case 0xC) asks the Lua event system for event 4050 with the boss's entity:
// 0x4AB4B0(Lua+8, 4050, entity) from 0x7D0D86 (PTDE thiscall 0xD66240(4050, entity) from 0xBC1EB2). The boss our
// game's next payment is for (world.cpp own_boss_souls).
constexpr uintptr_t kBossDefeatSite = 0x7D0D86;   // PTDE 0x00BC1EB2
constexpr uintptr_t kLuaEventRequest = 0x4AB4B0;  // PTDE 0x00D66240
using LuaEventFn = char (*)(uintptr_t lua, int event, int entity);
using AwardFn = char (*)(uintptr_t lua, int lot);

bool invader_here() { return g_state.active && g_state.invader; }

char hk_boss_defeat(uintptr_t lua, int event, int entity) {
    world::boss_defeat_handled(entity);
    return game_fn<LuaEventFn>(kLuaEventRequest)(lua, event, entity);
}

// Whether our game's payment of the clear bonus goes ahead (false: zeroed here, the original not called).
bool clear_bonus_goes(const char* via) {
    const uintptr_t pgd = game::player_game_data();
    float due = 0;
    if (pgd) read(pgd + kPgdClearBonus, &due, sizeof(due));
    if (invader_here()) {
        if (pgd) *ptr<float>(pgd + kPgdClearBonus) = 0.0f;
        // The game pays a zero clear bonus at every load as well (2026-11-25 Deck log: on arriving and on going home):
        // only a real one has a line.
        if (due >= 1.0f) {
            LOG_INFO("[coop] A boss died in the world we invade: its %.0f souls are not ours (%s)", due, via);
        }
        return false;
    }
    if (!g_state.active) return true;
    if (due < 1.0f) {
        static int told = 0;
        if (++told <= 20) LOG_INFO("[coop] %s: no souls due", via);
        return true;
    }
    LOG_INFO("[coop] %s pays our player %.0f souls", via, due);
    if (!world::own_boss_souls(static_cast<int>(due))) {
        // This boss's souls were paid here from another game's amount already (world.cpp): only this late payment
        // of the same boss is skipped.
        *ptr<float>(pgd + kPgdClearBonus) = 0.0f;
        return false;
    }
    return true;
}

uintptr_t hk_clear_bonus(uintptr_t a, uintptr_t b) {
    return clear_bonus_goes("GetClearBonus") ? reinterpret_cast<NativeFn>(g_clear_bonus_orig)(a, b) : 0;
}

uintptr_t hk_solo_clear_bonus(uintptr_t a, uintptr_t b) {
    return clear_bonus_goes("GetSoloClearBonus") ? reinterpret_cast<NativeFn>(g_solo_bonus_orig)(a, b) : 0;
}

uintptr_t hk_block_clear_bonus(uintptr_t a, uintptr_t b) {
    return clear_bonus_goes("AddBlockClearBonus") ? reinterpret_cast<NativeFn>(g_block_bonus_orig)(a, b) : 0;
}

// A map script's award in our game, for the one-time drops (drops.cpp): the event running it (g_cur_event: id at
// +0x30, slot in the low half of +0x34; PTDE +0x28 / +0x2C) names the enemy whose death it pays for.
bool drop_award_allowed(int lot) {
    uint32_t id = 0, slot_word = 0;
    if (!g_cur_event || !read32(g_cur_event + 0x30, &id) || !read32(g_cur_event + 0x34, &slot_word)) {
        return drops::allow_award(lot, 0, 0);
    }
    return drops::allow_award(lot, static_cast<int>(id), static_cast<int16_t>(slot_word & 0xFFFF));
}

char hk_award_all(uintptr_t lua, int lot) {
    if (invader_here()) {
        LOG_INFO("[coop] The world we invade awards item lot %d to every player: not to us", lot);
        return 1;
    }
    if (!drop_award_allowed(lot)) return 1;
    return game_fn<AwardFn>(kAwardAll)(lua, lot);
}

// Award Item Lot (2003[04], 0x4AB360 from 0x7D0B29; PTDE 0xD665B0 from 0xBC1D46): one drake's Dragon Scale comes this
// way.
constexpr uintptr_t kAwardLotSite = 0x7D0B29;  // PTDE 0x00BC1D46
constexpr uintptr_t kAwardLot = 0x4AB360;      // PTDE 0x00D665B0

char hk_award_lot(uintptr_t lua, int lot) {
    if (!drop_award_allowed(lot)) return 1;
    return game_fn<AwardFn>(kAwardLot)(lua, lot);
}
}  // namespace

int install_boss_rewards() {
    int f = 0;
    {
        // mov rax,[GameDataMan] ; mov rcx,[rax+10h] ; movss xmm0,[rcx+0F8h]
        static const uint8_t kClear[19] = {0x48, 0x8B, 0x05, 0x09, 0xA6, 0x7D, 0x01, 0x48, 0x8B, 0x48,
                                      0x10, 0xF3, 0x0F, 0x10, 0x81, 0xF8, 0x00, 0x00, 0x00};
        g_clear_bonus_orig = detour(kGetClearBonus, kClear, sizeof(kClear), reinterpret_cast<void*>(&hk_clear_bonus));
        f += install_one("boss clear bonus", hooked(g_clear_bonus_orig != nullptr, kGetClearBonus));
        // cmp qword ptr [Lua events],0 ; je ... ; mov rax,[GameDataMan]
        static const uint8_t kSolo[17] = {0x48, 0x83, 0x3D, 0x38, 0xB2, 0x7C, 0x01, 0x00, 0x74,
                                       0x41, 0x48, 0x8B, 0x05, 0xAF, 0xA5, 0x7D, 0x01};
        g_solo_bonus_orig = detour(kGetSoloClearBonus, kSolo, sizeof(kSolo), reinterpret_cast<void*>(&hk_solo_clear_bonus));
        f += install_one("boss solo clear bonus", hooked(g_solo_bonus_orig != nullptr, kGetSoloClearBonus));
        // mov rcx,[Lua events] ; jmp 0x491590 (the native is only these two instructions)
        static const uint8_t kBlock[12] = {0x48, 0x8B, 0x0D, 0xD9, 0xB0, 0x7C, 0x01, 0xE9, 0xB4, 0x14, 0xFE, 0xFF};
        g_block_bonus_orig = detour(kAddBlockClearBonus, kBlock, sizeof(kBlock), reinterpret_cast<void*>(&hk_block_clear_bonus));
        f += install_one("block clear bonus", hooked(g_block_bonus_orig != nullptr, kAddBlockClearBonus));
        f += install_one("boss defeat (souls)",
                         hooked(redirect_call(kBossDefeatSite, kLuaEventRequest,
                                              reinterpret_cast<const void*>(&hk_boss_defeat)), kBossDefeatSite));
        f += install_one("event item awards (invaders)",
                         hooked(redirect_call(kAwardAllSite, kAwardAll, reinterpret_cast<const void*>(&hk_award_all)),
                                kAwardAllSite));
        f += install_one("event item lot awards",
                         hooked(redirect_call(kAwardLotSite, kAwardLot, reinterpret_cast<const void*>(&hk_award_lot)),
                                kAwardLotSite));
    }
    return f;
}

// ---------------------------------------------------------------- a guest's events do not see a missing character as dead
// EcTestChrHpRate (IF HP Ratio, 4[02]; vtable 0x13FC5E8 slot 1 = 0x7DBF60, rcx = the condition; PTDE 0x11DD450 slot 1
// = 0xBB8380): entity at +0x28, comparison +0x2C, ratio +0x30, result in bit 0 of +0x10 (PTDE +0x18, +0x1C, +0x20, +8).
// The character comes from 0x480EB0 (Lua events, entity; PTDE 0xD6C360, eax = entity); one that is not found counts
// as ratio 0.0, so "HP at most 0" passes. Vanilla never lets a summoned player rest.
// A co-op guest's rest (and the host's, which resets the guest's world too) rebuilds the area's characters, and
// 70 ms after the guest's first rest in the host's world Oscar's death event (11810520: HP ratio <= 0 -> 1060-1074
// off, 1073 on) ran in the guest's game. The flags are shared, so he was dead in the host's world too, and the
// event's next run dropped his Estus and key where he sat (2026-10-13 test). For a co-op guest an HP test does
// not pass while its character is missing or has no maximum HP, nor during a world reset or the 3 s after one.
// The host's game, where the character lives, still decides, and its flags reach the guest.
// The next test (12:51) killed him the same way with the character there and a maximum HP: his HP itself read 0
// in the guest's game 70 ms after the guest's rest, which also reset the host's world (the host owns him). Vanilla
// never resets a world during a session (bonfires are off with phantoms in it). So the death of the host's NPCs
// (team 8 Ally, 9 Hostile Ally) is the host's to see: a guest's "HP equal to / at most 0" test on one of them never
// passes. The host's own event sees a kill the guest makes (the damage reaches the host's character) and its flags
// come back; the guest's hostility tests (HP at most 90 % and hit by the guest) still pass.
//
// Remastered also calls the test directly (the SKIP/END IF builder 0x7DBE30), so it is detoured (D9) where PTDE swapped
// the vtable slot.
namespace {
constexpr uintptr_t kHpRateTest = 0x7DBF60;    // PTDE 0x00BB8380
constexpr uintptr_t kChrByEntity = 0x480EB0;   // PTDE 0x00D6C360 (rcx Lua events, edx entity, r8 0, r9 0) -> character
constexpr uintptr_t kWorldResetField = 0x554;  // WorldChrMan: 0 idle, 1..5 a rest's world reset (0x3707A0; PTDE
                                               // +0x2CC, 0xE40D50)
constexpr uintptr_t kCondResult = 0x10, kCondEntity = 0x28, kCondCmp = 0x2C, kCondRatio = 0x30;
using CondTest = void (*)(uint8_t*, uintptr_t, uintptr_t);
using ChrByEntityFn = uintptr_t (*)(uintptr_t events, int entity, uintptr_t, uintptr_t);
void* g_hp_rate_orig = nullptr;

uintptr_t world_chr_man() {
    uintptr_t wcm = 0;
    return read_ptr(image() + game::kWorldChrManVar, &wcm) ? wcm : 0;
}

uintptr_t chr_by_entity_raw(uintptr_t events, int entity) {
    __try {
        return game_fn<ChrByEntityFn>(kChrByEntity)(events, entity, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
}  // namespace

// The host's NPCs that the host's own report killed in our game (its HP sync, or its list of the dead; see
// set_hp_value). Their death test passes: the host's game has seen the death, and our copy of the death event
// may finish as the host's did (Oscar's 11810520, whose end turns him into his corpse on later loads). Cleared
// on every load (the characters are freed).
std::set<uintptr_t> g_host_killed;
ULONGLONG g_world_reset_at = 0;

uintptr_t chr_by_entity(int entity) {
    uintptr_t events = 0;
    if (!read_ptr(image() + game::kLuaEventsVar, &events) || !events) return 0;
    return chr_by_entity_raw(events, entity);
}

// True during a world reset and for 3 s after it (called every frame from tick, and by the HP test).
bool world_resetting() {
    const uintptr_t wcm = world_chr_man();
    uint32_t state = 0;
    if (wcm && read32(wcm + kWorldResetField, &state) && state != 0) {
        g_world_reset_at = GetTickCount64();
        return true;
    }
    return g_world_reset_at && GetTickCount64() - g_world_reset_at < 3000;
}

namespace {
// A boss with a health bar whose fight has not begun in this game (g_awake_bosses: its gauge here or a teammate's,
// an event animation on it, its AI switched on) is whole as far as the world's events are concerned: an "HP at most
// X" test with X above 0 does not pass on it yet. Such a test belongs to the fight (in vanilla: the Bell Gargoyles'
// 60 % that brings in the second one, 11015396, the Moonlight Butterfly's 10 %, Pinwheel's 30 %). Between games the
// health goes as a number, and a reload makes a boss anew at its unscaled health while the other games' copies are
// scaled: on 2026-10-25 the host's death reload sent the first gargoyle's 999 to the guest, whose copy read 999/2147,
// below 60 %. The second gargoyle came in, and its health bar showed, in both games, while both players fought the
// Hellkite on the Burg bridge 200 m away. Death tests (at most 0) are left alone.
bool hold_unbegun_boss_test(int entity, uint8_t cmp, float ratio) {
    if (ratio <= 0.0f || (cmp != 3 && cmp != 5) || !gauge_boss(entity) || g_awake_bosses.count(entity)) return false;
    static std::set<int> told;
    if (told.size() < 20 && told.insert(entity).second) {
        LOG_INFO("[coop] HP test on boss %d held back: its fight has not begun in this game (at most %.0f %%)", entity,
                 ratio * 100.0f);
    }
    return true;
}

void hk_hp_rate_test(uint8_t* cond, uintptr_t a, uintptr_t b) {
    reinterpret_cast<CondTest>(g_hp_rate_orig)(cond, a, b);
    if (!(cond[kCondResult] & 1) || !g_state.active || g_state.invader) return;
    const int entity = *reinterpret_cast<int*>(cond + kCondEntity);
    if (hold_unbegun_boss_test(entity, cond[kCondCmp], *reinterpret_cast<float*>(cond + kCondRatio))) {
        cond[kCondResult] &= 0xFE;
        return;
    }
    if (!g_state.guest) return;
    const uintptr_t chr = chr_by_entity(entity);
    uint32_t hp = 0, max_hp = 0, team = 0;
    const bool missing = !chr || !read32(chr + kChrHpMax, &max_hp) || static_cast<int>(max_hp) <= 0;
    if (chr) {
        read32(chr + kChrHp, &hp);
        read32(chr + kChrTeam, &team);
    }
    const uint8_t cmp = cond[kCondCmp];
    const float ratio = *reinterpret_cast<float*>(cond + kCondRatio);
    const bool death_test = ratio <= 0.0f && (cmp == 0 || cmp == 5);
    const bool npc = !missing && (team == 8 || team == 9);
    const bool resetting = world_resetting();
    if (npc && death_test && g_host_killed.count(chr)) {
        static std::set<int> told;
        if (told.size() < 20 && told.insert(entity).second) {
            LOG_INFO("[coop] HP test on character %d passes: the host's game reported its death", entity);
        }
        return;
    }
    const char* why = missing ? "the character is not here"
                      : npc && death_test ? "the host's game decides its NPCs' deaths"
                      : resetting ? "the world is resetting"
                                  : nullptr;
    if (!why) return;
    cond[kCondResult] &= 0xFE;
    static std::set<std::pair<int, const char*>> told;  // once per character and reason (the test runs every frame)
    if (told.size() < 30 && told.insert({entity, why}).second) {
        LOG_INFO("[coop] HP test on character %d held back: %s (HP %d/%d, team %u)", entity, why,
                 static_cast<int>(hp), static_cast<int>(max_hp), team);
    }
}
}  // namespace

bool install_hp_rate() {
    // mov [rsp+8],rbx ; push rdi ; sub rsp,20h ; mov rax,[Lua events]
    static const uint8_t k[17] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC,
                                  0x20, 0x48, 0x8B, 0x05, 0x3F, 0xF2, 0x49, 0x01};
    g_hp_rate_orig = detour(kHpRateTest, k, sizeof(k), reinterpret_cast<void*>(&hk_hp_rate_test));
    return hooked(g_hp_rate_orig != nullptr, kHpRateTest);
}

// ---------------------------------------------------------------- the host's NPCs live through a guest's rest
// and through the host's death
// Every HP change goes through 0x322910 (rcx chr, edx hp; PTDE 0xE688E0): clamped to 0..max into +0x3E8, then at 0
// the character's own "cannot die" rules (+0x524 bit 0x40, its param, SpEffect state 0x8F; PTDE +0x3C4) keep 1. The
// SpEffects' per second change dies there too when it reaches 0. Oscar sits with SpEffect 5492 (99.9 % of his HP
// taken, from event 11815010, which restarts on every rest). In the 15:42 test (2026-10-13) the guest healed him
// before its rest as before (heal_host_npcs), yet his HP read 0 78 ms after it, 40 ms after the host's world reset
// that the guest's rest set off, and he stayed pushable and talkable with 0 HP held by the HP test until the
// rest's own heal: a second 5492 (or the host's) landed after the heal. A death in the guest's game during that
// window is never a death the host sees. So while a guest's world resets and for 5 s after, a host NPC (team 8
// or 9) that is alive keeps 1 HP instead of reaching 0 in the guest's game. The rest's heal then fills it up.
// The host's death killed him the same way (2026-10-16 20:53): the host's world reloaded after its death, and a
// second later his HP read 0 in the guest's game (death animation, his items dropped), while the host's Oscar lived
// and still talked to both. The session host is the one whose HP counts: 0x372560 (PTDE 0xE40FE0) sends each
// character's HP when it changes (WorldChrMan+0x528, a u16 per net handle, 0xF987 = none; PTDE +0x2B4) and a guest's
// game sets it (SetHP returning to kRetHpSync). So in a guest's game, with the host in the same map, a host NPC the
// host still reports alive does not die of anything else; the host's report of its death (or the host's list of its
// dead) still kills it.
//
// Remastered kills differently: every direct kill (0x32CA20, an Arxan stub at its entry; PTDE 0xE6B4E0) sets HP 0
// through SetHP itself (call at 0x32CA2B, return 0x32CA30) and then goes on with the death, so a kill cannot be held
// from inside SetHP. Kills are decided at their calls instead (below, with "kill" sources standing for PTDE's
// return addresses), and SetHP lets the kill's own call pass.
namespace {
constexpr uintptr_t kSetHp = 0x322910;            // PTDE 0x00E688E0
constexpr uintptr_t kKillChr = 0x32CA20;          // PTDE 0x00E6B4E0 (rcx chr)
constexpr uintptr_t kRetKillSetHp = 0x32CA30;     // the kill's own SetHP call (0x32CA2B) returns here
constexpr uintptr_t kRetHpSync = 0x3727E7;        // PTDE 0x00E4127B: 0x372560 (PTDE 0xE40FE0), a guest's game takes the
                                                  // host's HP report
constexpr uintptr_t kRetHostDeadList = 0x36AFB5;  // PTDE 0x00E441FC: 0x36AEF0 (PTDE 0xE44150), the host's list of its
                                                  // dead characters (its kill at 0x36AFB0)
constexpr uintptr_t kHpTableField = 0x528;        // WorldChrMan: the HP report table (PTDE 0x2B4)
constexpr uint32_t kHpNone = 0xF987;
using SetHpFn = uintptr_t (*)(uintptr_t chr, int hp);
using KillFn = uintptr_t (*)(uintptr_t chr);
void* g_set_hp_orig = nullptr;
int g_hp_saves = 0;
int g_hp_kept = 0;
// Set while a kill decided at its call runs, so the kill's own SetHP passes (thread_local: kills run on the game's
// threads).
thread_local bool t_kill_decided = false;
}  // namespace

// The host's last HP report for a character, -1 when there is none. Read in place, as the getter 0x3539D0 does
// (PTDE's 0xE551C0 would take the table's "new" mark, which the game's own sync waits for).
int host_reported_hp(uintptr_t chr) {
    uint32_t handle = 0, n1 = 0, n2 = 0, word = 0;
    uintptr_t table = 0, page = 0, entries = 0;
    const uintptr_t wcm = world_chr_man();
    if (!read32(chr + kChrNetHandle, &handle) || static_cast<int>(handle) < 0) return -1;
    if (!wcm || !read_ptr(wcm + kHpTableField, &table) || !table) return -1;
    const uint32_t i1 = (handle >> 11) & 0x1F, i2 = handle & 0x7FF;
    if (!read32(table + 8, &n1) || static_cast<int>(i1) >= static_cast<int>(n1)) return -1;      // PTDE +4
    if (!read_ptr(table + 0x10 + i1 * 8, &page) || !page) return -1;                            // PTDE +8 + i * 4
    if (!read32(page + 0x10, &n2) || static_cast<int>(i2) >= static_cast<int>(n2)) return -1;  // PTDE +8
    if (!read_ptr(page + 0x30, &entries) || !entries || !read32(entries + i2 * 4, &word)) return -1;  // PTDE +0x18
    const uint32_t hp = word & 0xFFFF;
    return hp == kHpNone ? -1 : static_cast<int>(hp);
}

namespace {
// The host stands in the map we are in (its game has the same characters), as it last said.
bool host_in_our_map() {
    const int here = game::map_id();
    return here != -1 && g_state.host_map != -1 &&
           (static_cast<uint32_t>(here) & 0xFFFF0000u) == (static_cast<uint32_t>(g_state.host_map) & 0xFFFF0000u);
}

bool reset_window(ULONGLONG ms) {
    const uintptr_t wcm = world_chr_man();
    uint32_t state = 0;
    if (wcm && read32(wcm + kWorldResetField, &state) && state != 0) return true;
    return g_world_reset_at && GetTickCount64() - g_world_reset_at < ms;
}
}  // namespace

// When the load we are in (or the last one) began (tick); 0 none yet.
ULONGLONG g_load_began_at = 0;

namespace {
// A world reset (a rest) came since the current load began: the host's list of the dead it applies is from before it.
bool rest_during_load() { return g_load_began_at && g_world_reset_at && g_world_reset_at >= g_load_began_at; }

// The host's own scripted NPC deaths (2004[04] Force Character Death: 0x4896D0 sets the souls bit (0x331030) and
// kills (0x32CA20 at 0x489769); PTDE 0xD799E0 set the souls bit at chr+0x200 and called SetHP(chr, 0)) wait while
// another player stands at the NPC. Oscar dies once he has been talked to and the player is in the hall or the
// corridor (11810530: talk flag 11810590-592 and 10000 in 1812121 / 1812990): the player who talked, in vanilla,
// after the talk. In a session the guest's talk flag reached the host's game in the middle of the talk, after the
// Estus and before the key, while the host lay dead in the Asylum Demon's hall (1812990): the host's game killed him
// at once and his death event dropped the key on the floor (2026-10-26). A host standing in the hall would have done
// the same. The death goes ahead once no other player stands within kTalkReach of the NPC (the talker has walked
// away, as the event means), or after kNpcDeathWait.
constexpr uintptr_t kForceDeathKill = 0x489769;  // the kill call of Force Character Death
constexpr uintptr_t kRetForceDeath = 0x48976E;   // PTDE 0x00D79A0C (its SetHP call's return)
constexpr float kTalkReach = 5.0f;
constexpr double kNpcDeathWait = 120.0;
std::map<uintptr_t, double> g_npc_deaths;  // the host's NPC -> since when its scripted death waits (cleared on loads)

bool player_at(uintptr_t chr, float reach) {
    game::Vec3 at{};
    if (!chr || !game::chr_position(chr, &at)) return false;
    for (uintptr_t p : game::remote_player_chrs()) {
        game::Vec3 pos{};
        uint32_t php = 0;
        if (!p || !read32(p + kChrHp, &php) || static_cast<int>(php) <= 0 || !game::chr_position(p, &pos)) continue;
        const float dx = pos.x - at.x, dy = pos.y - at.y, dz = pos.z - at.z;
        if (dx * dx + dy * dy + dz * dz <= reach * reach) return true;
    }
    return false;
}

int npc_entity(uintptr_t chr) { return chr_int(chr, kChrEntity); }

bool hold_npc_death(uintptr_t chr, int cur, uint32_t team) {
    if (!g_state.active || !g_state.host || cur <= 0 || (team != 8 && team != 9)) return false;
    if (!player_at(chr, kTalkReach)) return false;
    if (g_npc_deaths.emplace(chr, seconds()).second) {
        LOG_INFO("[coop] The scripted death of our NPC %d waits: another player stands at it (talking?)",
                 npc_entity(chr));
    }
    return true;
}

// The game's kill, decided by our caller (its own SetHP passes).
void kill_decided(uintptr_t chr) {
    const bool was = t_kill_decided;
    t_kill_decided = true;
    __try {
        game_fn<KillFn>(kKillChr)(chr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    t_kill_decided = was;
}
}  // namespace

void npc_death_tick() {
    if (g_npc_deaths.empty()) return;
    if (game::loading() || !g_state.active) {
        g_npc_deaths.clear();
        return;
    }
    for (auto it = g_npc_deaths.begin(); it != g_npc_deaths.end();) {
        const uintptr_t chr = it->first;
        uint32_t cur = 0;
        if (!read32(chr + kChrHp, &cur) || static_cast<int>(cur) <= 0) {
            it = g_npc_deaths.erase(it);
            continue;
        }
        const bool waited = seconds() - it->second > kNpcDeathWait;
        if (!waited && player_at(chr, kTalkReach + 1.0f)) {
            ++it;
            continue;
        }
        LOG_INFO("[coop] Our NPC %d's scripted death goes ahead (%s)", npc_entity(chr),
                 waited ? "time limit" : "no other player stands at it now");
        it = g_npc_deaths.erase(it);
        // What Force Character Death does after the souls bit (set when it was held): the kill (PTDE: SetHP(chr, 0)).
        kill_decided(chr);
    }
}

// An invader's copies of the bosses the host's world has already beaten (2.8.0). An invader's game runs the host's
// world on whatever its visited-world store held (a host of 2.8.0 sends its flags; an older one does not), so such a
// boss stands alive in it, and the host's HP report (0: the host's game has no such boss) puts it at 0 the moment its
// map loads. Its own map event then takes that for its defeat: the defeat flag, the music, its souls, and the kick
// that sends phantoms home (2026-11-27, the Deck invading kicuch's 2.4.0 world: up the Firelink lift, the Taurus
// Demon and the Bell Gargoyles "died" at once and the invader went home; in Darkroot the Moonlight Butterfly).
// While we invade, a boss with a health bar whose fight has not begun here (g_awake_bosses: our gauge, a co-op
// player's, an event animation on it, its AI on) and while no co-op player is in a boss fight keeps its health
// against that report and is disabled instead, as the beaten boss is in the host's world. A real fight (a co-op
// player's gauge up) lets the report kill it, and the game's own kick follows as in vanilla.
namespace {
std::set<uintptr_t> g_beaten_hide;  // copies to disable at the next tick (not inside the game's SetHP)
std::set<int> g_beaten_told;

bool hold_beaten_boss(uintptr_t chr, int hp, uintptr_t ret, int* keep) {
    if (hp > 0 || !chr || !g_state.active || !g_state.invader) return false;
    if (ret != kRetHpSync && ret != kRetHostDeadList) return false;
    uint32_t cur = 0, entity = 0;
    if (!read32(chr + kChrHp, &cur) || static_cast<int>(cur) <= 0 || !read32(chr + kChrEntity, &entity)) return false;
    const int e = static_cast<int>(entity);
    if (!gauge_boss(e) || g_awake_bosses.count(e) || g_state.teammate_boss_fight) return false;
    for (const spectate::Teammate& t : spectate::targets()) {  // the co-op players of the world we invade
        if (t.boss_fight) return false;
    }
    *keep = static_cast<int>(cur);
    g_beaten_hide.insert(chr);
    if (g_beaten_told.size() < 20 && g_beaten_told.insert(e).second) {
        LOG_INFO("[coop] Boss %d: the host's %s puts it at 0 while its fight has not begun anywhere (beaten in the "
                 "host's world): kept and disabled here, not killed (no defeat, music or kick)", e,
                 ret == kRetHpSync ? "HP report" : "list of the dead");
    }
    return true;
}

constexpr uintptr_t kSetDisabledChr = 0x325B20;  // PTDE 0x00E69A40 (rcx chr, dl disabled; summons.cpp kSetDisabled)
using SetDisabledFn = void (*)(uintptr_t chr, bool disabled);
}  // namespace

void set_chr_disabled(uintptr_t chr, int disabled) {
    __try {
        game_fn<SetDisabledFn>(kSetDisabledChr)(chr, disabled != 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void disable_chr(uintptr_t chr) { set_chr_disabled(chr, 1); }

void beaten_boss_tick() {
    if (g_beaten_hide.empty()) return;
    if (game::loading() || !g_state.invader) {
        g_beaten_hide.clear();
        return;
    }
    for (uintptr_t chr : g_beaten_hide) disable_chr(chr);
    g_beaten_hide.clear();
}

namespace {
int set_hp_value(uintptr_t chr, int hp, uintptr_t ret) {
    int keep = 0;
    if (hold_beaten_boss(chr, hp, ret, &keep)) return keep;
    if (hp <= 0 && chr && ret == kRetForceDeath && g_state.host && !g_state.invader) {
        uint32_t cur = 0, team = 0;
        if (read32(chr + kChrHp, &cur) && read32(chr + kChrTeam, &team) &&
            hold_npc_death(chr, static_cast<int>(cur), team)) {
            return static_cast<int>(cur);
        }
    }
    if (hp > 0 || !chr || !g_state.active || !g_state.guest || g_state.invader) return hp;
    uint32_t cur = 0, team = 0, max_hp = 0;
    if (!read32(chr + kChrHp, &cur) || static_cast<int>(cur) <= 0 || !read32(chr + kChrTeam, &team) ||
        !read32(chr + kChrHpMax, &max_hp) || static_cast<int>(max_hp) <= 0) {
        return hp;
    }
    // The world's enemies through a rest: the host's word about them from before it. The 2026-11-15 reset trace
    // (21:46, host resting at the Burg bonfire, guest by the merchant): 0.3 to 0.6 s after the reset, the host's HP
    // report (kRetHpSync) set the hollows the guest had killed before the rest, back at full health in the guest's
    // game, to 0 (the host's game had not sent their new health yet; it came 1.4 s after the reset). A copy at 0 HP
    // begins its death in its next update; the report's full health came in the middle of it, and the death ended
    // anyway (the kill, 2 to 4 s after the reset) and paid the guest the souls again. The host's copies, moved by the
    // guest's game, died with it, and paid the host too: "they respawn but die instantly". A guest that joined during
    // the host's rest got the same from the host's list of its dead (kRetHostDeadList, 21:42: the list was built
    // before the rest, and the load that applies it ended 5 s after). After a rest every enemy is back; one that is to
    // stay dead (a Black Knight, Capra's second pair of dogs) is disabled and killed again by its own map event in
    // every game (Force Character Death, another caller), before any of this arrives. So a guest keeps the health of
    // a living enemy that the host's report would kill within kStaleReportWindow after a world reset (those reports
    // came 0.0 to 0.6 s after it; the host's next one, its health after the rest, 1.4 s after), and that the host's
    // list would kill in a load a rest came during.
    if (team != 8 && team != 9) {
        constexpr ULONGLONG kStaleReportWindow = 2000;
        const bool stale = (ret == kRetHpSync && reset_window(kStaleReportWindow)) ||
                           (ret == kRetHostDeadList && rest_during_load());
        if (team < 6 || !stale) return hp;
        static int lines = 0;
        if (++lines <= 30) {
            LOG_INFO("[coop] Enemy %p (entity %d, team %u, HP %d/%d): the host's %s from before the rest would kill "
                     "it; it lives on here", reinterpret_cast<void*>(chr), chr_int(chr, kChrEntity), team,
                     static_cast<int>(cur), static_cast<int>(max_hp), ret == kRetHpSync ? "HP report" : "list of the dead");
        }
        return static_cast<int>(cur);
    }
    if (reset_window(5000)) {
        if (++g_hp_saves <= 20) {
            LOG_INFO("[coop] The host's NPC %p (HP %d/%d, team %u) is kept alive during our world reset (the host's "
                     "game decides its NPCs' deaths)", reinterpret_cast<void*>(chr), static_cast<int>(cur),
                     static_cast<int>(max_hp), team);
        }
        return 1;
    }
    if (ret == kRetHpSync || ret == kRetHostDeadList) {
        g_host_killed.insert(chr);  // alive until now: the host's own report kills it here
        return hp;
    }
    if (!host_in_our_map()) return hp;
    // No report at all: the host's game is loading and has not sent this character's HP yet, and it still decides
    // (its report of the death comes through the sync above).
    const int reported = host_reported_hp(chr);
    if (reported == 0) return hp;
    if (++g_hp_kept <= 20) {
        if (reported > 0) {
            LOG_INFO("[coop] The host's NPC %p (HP %d/%d, team %u) stays alive here: the host's game reports it "
                     "alive (HP %d; from %llX)", reinterpret_cast<void*>(chr), static_cast<int>(cur),
                     static_cast<int>(max_hp), team, reported, note_va(ret));
        } else {
            LOG_INFO("[coop] The host's NPC %p (HP %d/%d, team %u) stays alive here: the host's game has not "
                     "reported its HP (loading?; from %llX)", reinterpret_cast<void*>(chr), static_cast<int>(cur),
                     static_cast<int>(max_hp), team, note_va(ret));
        }
    }
    return 1;
}

// The 2026-11-15 tests: Burg hollows that had died before the host's rest came back with it and died again 2 to 3 s
// later, in both games, their souls paid again. Which call takes them back to 0 is not known yet: for 15 s after a
// world reset (ours or another player's), every HP change and direct kill that takes a character other than a
// player (team 6 and up) from above 0 to 0, or brings one at 0 back, is logged with its caller.
int g_reset_trace_lines = 0;

void reset_trace(uintptr_t chr, int result, uintptr_t ret, const char* what) {
    if (g_reset_trace_lines >= 80 || !chr || !g_state.active || !reset_window(15000)) return;
    uint32_t cur = 0, max_hp = 0, team = 0, entity = 0, rate = 0;
    uintptr_t current = 0, own = 0, net = 0;
    if (!read32(chr + kChrHp, &cur) || !read32(chr + kChrTeam, &team) || team < 6) return;
    const bool down = result <= 0 && static_cast<int>(cur) > 0;
    const bool up = result > 0 && static_cast<int>(cur) <= 0;
    if (!down && !up) return;
    ++g_reset_trace_lines;
    read32(chr + kChrHpMax, &max_hp);
    read32(chr + kChrEntity, &entity);
    read32(chr + kChrRate, &rate);
    read_ptr(chr + kChrCurCtrl, &current);
    read_ptr(chr + kChrOwnCtrl, &own);
    read_ptr(chr + kChrNetCtrl, &net);
    const uintptr_t wcm = world_chr_man();
    uint32_t state = 0;
    if (wcm) read32(wcm + kWorldResetField, &state);
    LOG_INFO("[coop] Reset trace: %p (entity %d, team %u) HP %d/%d -> %d by %s from %llX (reset %s, %.1f s after; "
             "moved by %s, rate %d)", reinterpret_cast<void*>(chr), static_cast<int>(entity), team,
             static_cast<int>(cur), static_cast<int>(max_hp), result, what, note_va(ret), state ? "running" : "done",
             (GetTickCount64() - g_world_reset_at) / 1000.0,
             !current ? "nothing" : current == own ? "this game" : current == net ? "another game" : "neither",
             static_cast<int>(rate));
}

bool kill_allowed(uintptr_t chr, uintptr_t ret) {
    const int result = set_hp_value(chr, 0, ret);
    reset_trace(chr, result, ret, "kill");
    return result == 0;
}

int set_hp_traced(uintptr_t chr, int hp, uintptr_t ret) {
    const int result = set_hp_value(chr, hp, ret);
    reset_trace(chr, result, ret, "SetHP");
    return result;
}

// SetHP: rcx = chr, edx = hp; the return address says who asks.
uintptr_t hk_set_hp(uintptr_t chr, int hp) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress()) - image();
    if (ret == kRetKillSetHp) {
        // A kill's own HP 0. Those of the kills below were decided at their calls; one from another caller (an
        // Arxan-hidden one: the kill has 4 static callers here, PTDE's 8) goes ahead as the game's own (PTDE held it
        // as above: runtime check). Its caller's return address is past the kill's frame (push rbx, 20h of shadow).
        if (!t_kill_decided && hp <= 0) {
            static int lines = 0;
            if (++lines <= 20) {
                const uintptr_t from = *reinterpret_cast<uintptr_t*>(
                    reinterpret_cast<uintptr_t>(_AddressOfReturnAddress()) + 0x30);
                LOG_INFO("[coop] Kill of %p (entity %d) from %llX: not a caller the rules know; it goes ahead",
                         reinterpret_cast<void*>(chr), chr_int(chr, kChrEntity), note_va(from - image()));
            }
        }
        return reinterpret_cast<SetHpFn>(g_set_hp_orig)(chr, hp);
    }
    return reinterpret_cast<SetHpFn>(g_set_hp_orig)(chr, set_hp_traced(chr, hp, ret));
}

// The kills that follow a SetHP this hook has ruled on: the world's damage pass (0x36F269, after 0x36F1C0's SetHP), the
// HP sync (0x37284E, after kRetHpSync) and the HP packet (0x3955CE, after 0x3955BD's). The first two kill when the
// character's HP is at 0 after it; the HP packet asks whether the value it set was 0, which a held SetHP did not set:
// as PTDE's HP 0 (where the death followed from the HP alone), the kill goes ahead only at HP 0.
constexpr uintptr_t kKillsAfterSetHp[] = {0x36F269, 0x37284E, 0x3955CE};

uintptr_t hk_kill_after_set_hp(uintptr_t chr) {
    uint32_t cur = 0;
    if (chr && read32(chr + kChrHp, &cur) && static_cast<int>(cur) > 0) return 0;
    kill_decided(chr);
    return 0;
}

// Force Character Death's kill: PTDE's SetHP(chr, 0) there (kRetForceDeath) is ruled on as before; a held one sets
// what PTDE's SetHP set and kills nothing.
uintptr_t hk_kill_force_death(uintptr_t chr) {
    const int result = set_hp_traced(chr, 0, kRetForceDeath);
    if (result <= 0) {
        kill_decided(chr);
    } else {
        __try {
            reinterpret_cast<SetHpFn>(g_set_hp_orig)(chr, result);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return 0;
}

// The host's list of its dead (0x36AEF0, from the reader 0x372D10; PTDE 0xE44150 from 0xE40EC0) kills each with
// 0x32B890(chr, 0, 0, 0) at 0x36AFB0 (an Arxan stub; PTDE: its death cause, then the kill 0xE6B4E0).
constexpr uintptr_t kDeadListKill = 0x36AFB0;
constexpr uintptr_t kDeadListKillFn = 0x32B890;
using DeadListKillFn = uintptr_t (*)(uintptr_t chr, uintptr_t a, uintptr_t b, uintptr_t c);
uintptr_t g_dead_list_kill = 0;

uintptr_t hk_dead_list_kill(uintptr_t chr, uintptr_t a, uintptr_t b, uintptr_t c) {
    if (!kill_allowed(chr, kRetHostDeadList)) return 0;
    const bool was = t_kill_decided;
    t_kill_decided = true;
    const uintptr_t r = reinterpret_cast<DeadListKillFn>(g_dead_list_kill)(chr, a, b, c);
    t_kill_decided = was;
    return r;
}
}  // namespace

bool install_set_hp() {
    // mov [rsp+10h],edx ; push rbx ; sub rsp,20h ; test byte ptr [rcx+524h],40h
    static const uint8_t k[16] = {0x89, 0x54, 0x24, 0x10, 0x53, 0x48, 0x83, 0xEC,
                                  0x20, 0xF6, 0x81, 0x24, 0x05, 0x00, 0x00, 0x40};
    g_set_hp_orig = detour(kSetHp, k, sizeof(k), reinterpret_cast<void*>(&hk_set_hp));
    return hooked(g_set_hp_orig != nullptr, kSetHp);
}

int install_kills() {
    int bad = 0;
    for (uintptr_t site : kKillsAfterSetHp) {
        if (!hooked(redirect_call(site, kKillChr, reinterpret_cast<const void*>(&hk_kill_after_set_hp)), site)) ++bad;
    }
    if (!hooked(redirect_call(kForceDeathKill, kKillChr, reinterpret_cast<const void*>(&hk_kill_force_death)),
                kForceDeathKill)) {
        ++bad;
    }
    if (!hooked(redirect_call(kDeadListKill, kDeadListKillFn, reinterpret_cast<const void*>(&hk_dead_list_kill),
                              &g_dead_list_kill), kDeadListKill)) {
        ++bad;
    }
    return bad;
}

// ---------------------------------------------------------------- a finished event is finished at home too
// When a map event ends (not restarts), the event's finish (FrpgEmkEventIns vt slot 5, 0x7D4230; PTDE vt+0x14,
// 0x528C50) marks it done: the flag "event id + slot" is set in the active store (PTDE 0xBBEEB0 wrote it there
// straight, not through the flag setter), so neither the flag sharing nor the progress mirror (after_set_flag) ever
// sees it. Events test that flag on later loads ("SKIP IF Event ID And Slot Number"): Oscar's death event 11810520
// turns him into his corpse with his loot once it is done. A co-op guest who saw Oscar die in the host's world
// brought his death state home (1073, mirrored) but not the end of the event, so at home Oscar sat in his cell alive
// with nothing left to say (2026-10-16 tests). A map event (id 10000000 and up; common events work from each
// player's own state) finished in the host's world in a guest's game is now marked done in the guest's own world as
// well, when its run there mirrored flags home: its work reached the guest's world, so its end does too. An event
// that only ended (many start with "END IF this event is done" or "END IF the boss is dead", which the host's world
// can answer differently from the guest's) changed nothing at home and stays undone there.
//
// Remastered (D8): the finish writes the flag through SetEventFlag (0x4F5780 -> the setter 0x4F22B0, call at
// 0x7D42CC). The finish is detoured to know the event, and that call is redirected: the write goes through the
// setter as a straight write (the setter hook stays out of it, as PTDE's store write never reached it), with PTDE's
// work around it.
namespace {
constexpr uintptr_t kEventFinish = 0x7D4230;     // vt slot 5 (rcx event, dl restart); PTDE 0x00528C50
constexpr uintptr_t kEventDoneWrite = 0x7D42CC;  // its call of SetEventFlag (PTDE 0x00BBEEB0's store write)
constexpr uintptr_t kSetEventFlag = 0x4F5780;    // (rcx, edx id, r8b value) -> 1
constexpr uintptr_t kEventSlot = 0x34;  // PTDE 0x2C (an int16; the id kEventId above)
using FinishFn = uintptr_t (*)(uintptr_t ev, uintptr_t restart, uintptr_t, uintptr_t);
using SetEventFlagFn = uintptr_t (*)(uintptr_t, int id, uint8_t value);
void* g_event_finish_orig = nullptr;
thread_local uintptr_t t_finishing_event = 0;
int g_done_lines = 0;

bool event_id_slot(uintptr_t ev, int* id, int* slot) {
    uint32_t i = 0, slot_word = 0;
    if (!ev || !read32(ev + kEventId, &i) || !read32(ev + kEventSlot, &slot_word)) return false;
    *id = static_cast<int>(i);
    *slot = static_cast<int16_t>(slot_word & 0xFFFF);
    return true;
}

// The flag an event's end sets (event id + slot), -1: not a map event.
int event_end_flag(uintptr_t ev) {
    int id = 0, slot = 0;
    if (!event_id_slot(ev, &id, &slot) || id < 10000000 || slot < 0) return -1;
    return id + slot;
}

// The same, for a co-op guest's game in a seamless session (-1 otherwise).
int event_done_flag(uintptr_t ev) {
    if (!g_state.guest || g_state.invader || !seamless_rules() || !ev) return -1;
    return event_end_flag(ev);
}

// A boss whose defeat flag is its own event's end (the Stray Demon's 11810900: IF dead, Handle Boss Defeat, END)
// never went home through the flag setter, not even for the player who killed it. One our game saw die here (the
// flag was off when the event ended: not a boss the host's world had killed before we came) goes home as well.
void mirror_event_done(uintptr_t ev, bool was_on) {
    const int flag = event_done_flag(ev);
    if (flag < 0) return;
    const bool mirrored = g_mirroring_events.erase(ev) != 0;
    const bool boss = !was_on && world::goes_home_witnessed(flag);
    // A step of an NPC's that did not line up was not taken home: the event stays undone there, so its step can
    // still come at home.
    if (g_unaligned_events.erase(ev) != 0 && !boss) return;
    if ((!mirrored && !boss) || g_hold_runs) return;
    const uintptr_t efm = game::event_flag_man();
    uintptr_t active = 0;
    if (!efm || !read_ptr(efm + kEfmActive, &active) || active != efm + kEfmVisitedStore) return;
    int id = 0, slot = 0;
    event_id_slot(ev, &id, &slot);
    ++g_flag_quiet;
    {
        OwnStoreActive own(efm);
        call_set_flag(efm, flag, 1);
        set_home_needs(efm, flag);
    }
    --g_flag_quiet;
    if (++g_done_lines <= 40) {
        LOG_INFO("[coop] Event %d (slot %d) finished in the host's world: done in our own world too%s", id, slot,
                 boss && !mirrored ? " (a boss we saw die)" : "");
    }
}

// A boss whose defeat flag is its event's end is set here outside the flag sharing, so the flag sharing never saw it
// either: the Stray Demon died in Darksim's game and a player elsewhere in that world never learned of it (no
// rewards, no souls, alive in their world). Its defeat now goes to the others as a flag of ours. So does the death of
// an enemy that never comes back (drops.cpp's rows: a crystal lizard, a Black Knight, Havel: "IF dead, Award Items,
// END"): the games in its map take the run and end the event too, but a game elsewhere has no copy of the event and
// never heard of it. On 2026-11-02 Darksim killed a crystal lizard and a Black Knight in Darkroot while the others
// stood in Firelink and the Burg: the host's world kept both alive, and nobody else got their drops.
void share_event_end(int flag, bool was_on) {
    if (flag < 0 || was_on || !seamless_rules() || !g_flag_listener) return;
    const bool boss = world::boss_defeat_flag(flag);
    // World progress a game made by ending its event (many doors and lifts set no flag of their own): the others learn
    // of it, so a guest anywhere in the session takes it home (goes_home_witnessed).
    const bool world_event = !g_state.invader && (world::world_event_flag(flag) || world::world_progress_flag(flag));
    if (!boss && !world_event && !drops::watched(flag)) return;
    if (!game::flag(flag) || g_contested.count(flag) || !shared_flag(flag)) return;
    LOG_INFO("[coop] %s flag %d came on as its event ended: shared with the others",
             boss ? "Boss defeat" : world_event ? "World event" : "One-time enemy's death", flag);
    g_flag_listener(flag, true);
}

uintptr_t hk_event_finish(uintptr_t ev, uintptr_t restart, uintptr_t c, uintptr_t d) {
    const uintptr_t outer = t_finishing_event;
    t_finishing_event = ev;
    const uintptr_t r = reinterpret_cast<FinishFn>(g_event_finish_orig)(ev, restart, c, d);
    t_finishing_event = outer;
    return r;
}

// PTDE's hk_event_done, around the finish's write of the done flag.
uintptr_t hk_event_done(uintptr_t a, int id, uint8_t value) {
    const uintptr_t ev = t_finishing_event;
    const int end_flag = event_end_flag(ev);
    const bool end_was_on = end_flag >= 0 && game::flag(end_flag);
    const int flag = event_done_flag(ev);
    const bool was_on = flag >= 0 && game::flag(flag);
    const bool outer = t_straight_flag;
    t_straight_flag = true;
    const uintptr_t r = game_fn<SetEventFlagFn>(kSetEventFlag)(a, id, value);
    t_straight_flag = outer;
    if (GetCurrentThreadId() == g_main_thread) share_event_end(end_flag, end_was_on);
    mirror_event_done(ev, was_on);
    return r;
}
}  // namespace

bool install_event_done() {
    // mov [rsp+8],rbx ; push rdi ; sub rsp,20h ; xor ebx,ebx ; mov rdi,rcx
    static const uint8_t k[15] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83,
                                  0xEC, 0x20, 0x33, 0xDB, 0x48, 0x8B, 0xF9};
    g_event_finish_orig = detour(kEventFinish, k, sizeof(k), reinterpret_cast<void*>(&hk_event_finish));
    const bool finish = hooked(g_event_finish_orig != nullptr, kEventFinish);
    return hooked(redirect_call(kEventDoneWrite, kSetEventFlag, reinterpret_cast<const void*>(&hk_event_done)),
                  kEventDoneWrite) && finish;
}

// ---------------------------------------------------------------- why a throw did not happen (diagnostic)
// A hit that can start a throw (a backstab, a riposte, a plunging attack) asks PTDE's 0xE2E8A0 (eax = the character
// hit, esi = the attacker's action controller, chr+0x28 -> +0x2C, ecx = the hit's throw id) whether a ThrowParam row
// allows it; -1 means none did, and the hit lands as plain damage. On 2026-10-16 a co-op guest's plunging attack
// on the Asylum Demon did its damage without the throw while the host's took. The rows' checks (PTDE 0xE2D640) read
// the characters' throw masks from their effects' states (state 1 none, 2 and 3 more), the target's "can be thrown"
// animation id, its busy bits, both throw nodes (chr+0x330, state +0x10) and the chr+0x202 bit 4 of either side, then
// the two positions. A failed attempt by our own character is logged with all of these.
//
// Remastered: the rows' check is 0x3874F0 (rcx = the attacker's action controller, +0x10 -> +0x10 the attacker; rdx =
// the hit: +0 the character hit, +8 its kind (2 and 4 never throw), +0xC the throw type that ThrowParam's +0x20 is
// compared with), called at 0x3874D0 from a function whose entry Arxan keeps (the unwrapped image and arxtrace.py: a
// row found sets [rbx+0x1DC] bit 0x200000 there). That call is redirected. Of PTDE's checks these are mapped and
// logged: both throw nodes (chr+0x448, both needed), the +0x2AA bit 4 of either side (PTDE +0x202), who moves the
// target, and the positions. The effect states, the "can be thrown" id and the busy bits are not mapped on Remastered
// and are left out.
namespace {
constexpr uintptr_t kThrowTrySite = 0x3874D0;  // PTDE 0x00E2E8A0 was detoured; here its one call
constexpr uintptr_t kThrowTry = 0x3874F0;
constexpr uintptr_t kChrThrowNode = 0x448;     // PTDE 0x330
constexpr uintptr_t kChrThrowBits = 0x2AA;     // PTDE 0x202 (bit 4: no throw)
using ThrowTryFn = int (*)(uintptr_t action, uintptr_t hit, uintptr_t, uintptr_t);
int g_throw_lines = 0;

void throw_failed(uintptr_t action, uintptr_t hit) {
    if (g_throw_lines >= 30 || !g_state.active) return;
    uintptr_t a1 = 0, attacker = 0, target = 0;
    if (!read_ptr(action + 0x10, &a1) || !a1 || !read_ptr(a1 + 0x10, &attacker) || attacker != game::player()) return;
    if (!read_ptr(hit, &target) || !target) return;
    ++g_throw_lines;
    uint32_t kind = 0, throw_type = 0;
    read32(hit + 8, &kind);
    read32(hit + 0xC, &throw_type);
    uintptr_t t_node = 0, a_node = 0, current = 0, own_ai = 0, net_ai = 0;
    read_ptr(target + kChrThrowNode, &t_node);
    read_ptr(attacker + kChrThrowNode, &a_node);
    uint8_t t_bits = 0, a_bits = 0;
    read8(target + kChrThrowBits, &t_bits);
    read8(attacker + kChrThrowBits, &a_bits);
    read_ptr(target + 0x70, &current);
    read_ptr(target + kChrOwnCtrl, &own_ai);
    read_ptr(target + kChrNetCtrl, &net_ai);
    const char* control = current && current == own_ai ? "this game" : current && current == net_ai ? "another game" : "?";
    game::Vec3 tp{}, ap{};
    const bool pos = game::chr_position(target, &tp) && game::chr_position(attacker, &ap);
    const float dx = ap.x - tp.x, dz = ap.z - tp.z;
    LOG_INFO("[coop] Our throw attempt (throw type %u, hit kind %u) on character %d found no throw: target moved by %s, "
             "throw node %s, 0x2AA %02X; ours: throw node %s, 0x2AA %02X; we are %.2f m above it, %.2f m away%s",
             throw_type, kind, chr_int(target, kChrEntity), control, t_node ? "yes" : "none", t_bits,
             a_node ? "yes" : "none", a_bits, pos ? ap.y - tp.y : 0.0f, pos ? std::sqrt(dx * dx + dz * dz) : 0.0f,
             pos ? "" : " (positions unknown)");
}

int hk_throw_try(uintptr_t action, uintptr_t hit, uintptr_t c, uintptr_t d) {
    const int row = game_fn<ThrowTryFn>(kThrowTry)(action, hit, c, d);
    if (row == -1) throw_failed(action, hit);
    return row;
}
}  // namespace

bool install_throw_try() {
    const bool ok = redirect_call(kThrowTrySite, kThrowTry, reinterpret_cast<const void*>(&hk_throw_try));
    if (!ok) LOG_ERROR("[coop] Throw diagnostic did not match this build");
    return ok;
}

// ---------------------------------------------------------------- a respawn point set by the world's events
// Set Player Respawn Point (EMEVD 2003[23], bank 2003 case 0x17: 0x492090 from 0x7D129B, -> 0x2C9BF0) writes
// GameMan+0xB34 (PTDE: the case at 0xBC20B2 wrote +0xB04). A co-op guest's respawn is the mod's own
// (session::guest_respawn_bonfire, written back on every load), and it followed only the guest's rests: after the
// crow's flight to Firelink Shrine (event 11810000 sets 1022960) a guest who died there came back in the Undead Asylum
// (2026-10-13 test). The event's point becomes the guest's respawn. (0x492090's other caller, a talk script's, is
// not the event's and stays as it is, as on PTDE.)
namespace {
constexpr uintptr_t kRespawnPointSite = 0x7D129B;  // PTDE 0x00BC20BB
constexpr uintptr_t kSetRespawnPoint = 0x492090;   // (rcx Lua events, edx point)
using SetRespawnFn = uintptr_t (*)(uintptr_t, int point);

void note_event_respawn(int point) {
    if (!seamless_rules() || !g_state.guest || point < 0) return;
    if (point == session::guest_respawn_bonfire()) return;
    session::note_guest_respawn(point);
    LOG_INFO("[coop] The world's events set our respawn to %d", point);
}

uintptr_t hk_respawn_point(uintptr_t a, int point) {
    const uintptr_t r = game_fn<SetRespawnFn>(kSetRespawnPoint)(a, point);
    note_event_respawn(point);
    return r;
}
}  // namespace

bool install_respawn_point() {
    return hooked(redirect_call(kRespawnPointSite, kSetRespawnPoint, reinterpret_cast<const void*>(&hk_respawn_point)),
                  kRespawnPointSite);
}

// ---------------------------------------------------------------- a death is a death, not a phantom's
// The event script's HavePartyMember (Lua native 0x4AC270: PartyMemberInfo+0x18 > 1; PTDE 0xD5E1D0, +0x14) decides
// how a player dies: without a party, or as the host, the death is counted and the game respawns them
// (SoloPlayDeath); a summoned player with a party dies as a phantom (PartyGhostDeath: OnGameLeave on every player,
// ReqularLeavePlayer, home). That took a co-op guest out of the session on its first death (and the host saw it
// vanish). Remastered Seamless Co-op answers HavePartyMember with "we invade" in a session, so hosts and co-op guests
// die as in single player (counted, respawned at the bonfire) and invaders keep the game's rules. The guest's join
// also asks it (SummonReloadStart reloads into the host's world only with a party), so a guest is answered this way
// only once it has arrived (join step 5 here, PTDE 4).
namespace {
constexpr uintptr_t kHavePartyMember = 0x4AC270;  // PTDE 0x00D5E1D0
using BoolFn = bool (*)(uintptr_t, uintptr_t);
BoolFn g_have_party_orig = nullptr;

bool hk_have_party_member(uintptr_t a, uintptr_t b) {
    if (seamless_rules() && (g_state.host || (g_state.guest && game::join_step() == kStepInSession))) return false;
    return g_have_party_orig(a, b);
}
}  // namespace

bool install_have_party_member() {
    // sub rsp,28h ; call 0x2C9C90 (PartyMemberInfo) ; cmp dword ptr [rax+18h],1 ; setg al
    static const uint8_t k[16] = {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0xDA, 0xE1,
                                  0xFF, 0x83, 0x78, 0x18, 0x01, 0x0F, 0x9F, 0xC0};
    g_have_party_orig = reinterpret_cast<BoolFn>(
        detour(kHavePartyMember, k, sizeof(k), reinterpret_cast<void*>(&hk_have_party_member)));
    return hooked(g_have_party_orig != nullptr, kHavePartyMember);
}

// ---------------------------------------------------------------- no multiplayer walls
// OnEvent_4034 (OnSessionJustIn: a session starts) raises the white walls that keep phantoms in the host's area
// (Lua_MultiWall: collision, drawing and the wall's SFX on), once per wall GetMultiWallNum (0x4B1460 -> 0x481740;
// PTDE 0xD5DC40) counts for the map (a fixed table: m10_01 has 11). It runs when IsClient() is false, so the host
// raises them and every player in the host's world meets them. Remastered Seamless Co-op has none: the count is 0 in
// any seamless role.
namespace {
constexpr uintptr_t kMultiWallNum = 0x4B1460;  // PTDE 0x00D5DC40
using IntFn = int (*)(uintptr_t, uintptr_t);
IntFn g_multiwall_orig = nullptr;

int hk_multiwall_num(uintptr_t a, uintptr_t b) {
    if (g_state.active && !g_state.leaving) return 0;
    return g_multiwall_orig(a, b);
}

// The walls are map objects that stand by default (entity area * 100000 + block * 10000 + 1974..1998, their SFX at
// id + 1). Each map's event 0 takes them down unless the game is a client ("SKIP IF Multiplayer State Client"; m10_01
// skips 22 lines), and the host's OnSessionJustIn raises them again. A co-op guest's events see no client
// (hk_multiplay_test) and take them down too; an invader's game keeps the vanilla answer, so for the invader alone
// the walls stood, and the host and guests could stay behind one the invader could not pass (2026-10-16, Undead
// Burg). In some maps that event-0 test also guards host-only flags (401, 404, 405, the Asylum's item events), so
// the answer stays as it is: the invader's game takes down every wall standing in a loaded map itself, as
// Lua_InvalidMultiWall does (collision off, drawing off, InvalidSfx(id + 1, true)).
struct MapWalls {
    int map;    // area << 24 | block << 16
    int count;  // walls the map's event 0 takes down (the first of kWallOffsets)
};
constexpr MapWalls kMapWalls[] = {{0x0A000000, 2}, {0x0A010000, 11}, {0x0C000000, 5}, {0x0C010000, 5},
                                  {0x0D000000, 1}, {0x0D010000, 1},  {0x0D020000, 1}, {0x0E000000, 3},
                                  {0x0E010000, 7}, {0x0F000000, 1},  {0x0F010000, 1}, {0x10000000, 3},
                                  {0x11000000, 2}, {0x12000000, 1}};
constexpr int kWallOffsets[] = {1994, 1996, 1998, 1988, 1986, 1984, 1982, 1980, 1978, 1976, 1974};  // the Lua order
// The one-time fog walls ("Traverse the white light", gone for good once walked through): each map's event 0 starts
// its template event (area/block 0090, one slot per wall: m10_01 has two, 11010090 slot 0 and 1) with the wall object,
// its SFX (object + 1) and the two action areas. When the event's flag is on the wall comes down (2005[03] the object,
// 2006[01] its SFX); otherwise it waits for the action button (3[18], ActionButtonParam 10010403 / 10010407, reaction
// attribute 48: the world's own player only), plays 7410 and then takes the wall down. An invader can never take
// that action, and its game answers the wall's flag from what it knows of the world, so a wall the host's party had
// walked through long ago could stand for the invader alone, for good (2026-11-18: Undead Burg). From Remastered's
// event scripts (the same ids as Prepare to Die Edition's); m12_01's 11219114 (the Abyss portal's warp) is not one.
constexpr int kOnceFogs[] = {1001700, 1011700, 1011702, 1101702, 1201700, 1301700, 1311700, 1321700,
                             1401702, 1501700, 1501702, 1511700, 1511702, 1601700, 1601702, 1701706};
// PTDE's object-by-entity (0xD6B830) is inlined here (SetColiEnable 0x47FD20): the world object manager's handle of
// the entity, then its object.
constexpr uintptr_t kWorldObjManVar = 0x1C75DD8;
constexpr uintptr_t kObjHandleOf = 0x30C1B0;    // (WorldObjMan, entity) -> handle
constexpr uintptr_t kObjOfHandle = 0x30C290;    // (WorldObjMan, handle) -> object or 0
constexpr uintptr_t kObjCollision = 0x46;       // bit 0x04: collision on (PTDE +0x2E)
constexpr uintptr_t kSetColiEnable = 0x4AAD80;  // PTDE 0x00D60090 (edx entity, r8b on)
constexpr uintptr_t kSetDrawEnable = 0x4AAD20;  // PTDE 0x00D600B0
constexpr uintptr_t kInvalidSfx = 0x4AD520;     // PTDE 0x00D5F780 (edx entity, r8b flag)
using ObjHandleFn = uint32_t (*)(uintptr_t wom, int entity);
using ObjOfFn = uintptr_t (*)(uintptr_t wom, uint32_t handle);
using EntityNativeFn = bool (*)(uintptr_t, int entity, uint8_t on);
ULONGLONG g_walls_at = 0;
int g_walls_lines = 0;
}  // namespace

uintptr_t obj_by_entity(int entity) {
    uintptr_t wom = 0;
    if (!read_ptr(image() + kWorldObjManVar, &wom) || !wom) return 0;
    __try {
        const uint32_t handle = game_fn<ObjHandleFn>(kObjHandleOf)(wom, entity);
        return game_fn<ObjOfFn>(kObjOfHandle)(wom, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

namespace {
bool lower_wall(int id) {
    __try {
        game_fn<EntityNativeFn>(kSetColiEnable)(0, id, 0);
        game_fn<EntityNativeFn>(kSetDrawEnable)(0, id, 0);
        game_fn<EntityNativeFn>(kInvalidSfx)(0, id + 1, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// The one-time fog walls taken down in this load (their objects; a load makes new ones). Their own state does not
// show in the object's collision bit as the multiplayer walls' does (a standing one reads 0 there too), so each is
// taken down once per object: the natives do nothing to a wall that is already down.
uintptr_t g_fogs_down[sizeof(kOnceFogs) / sizeof(kOnceFogs[0])] = {};
}  // namespace

// Once a second while we invade: the standing walls of every loaded map come down.
void invader_walls_tick() {
    if (game::loading()) std::memset(g_fogs_down, 0, sizeof(g_fogs_down));
    if (!g_state.active || !g_state.invader || g_state.leaving || game::loading() || !game::in_game() ||
        game::own_world()) {
        return;
    }
    const ULONGLONG t = GetTickCount64();
    if (t - g_walls_at < 1000) return;
    g_walls_at = t;
    uintptr_t lua = 0;
    if (!read_ptr(image() + game::kLuaEventsVar, &lua) || !lua) return;  // the natives need the event system
    int lowered = 0, first = 0;
    for (const MapWalls& m : kMapWalls) {
        const int area = (m.map >> 24) & 0xFF, block = (m.map >> 16) & 0xFF;
        for (int i = 0; i < m.count; ++i) {
            const int id = area * 100000 + block * 10000 + kWallOffsets[i];
            const uintptr_t obj = obj_by_entity(id);
            uint8_t flags = 0;
            if (!obj || !read8(obj + kObjCollision, &flags) || !(flags & 0x04)) continue;
            if (lower_wall(id)) {
                if (!lowered) first = id;
                ++lowered;
            }
        }
    }
    if (lowered && g_walls_lines < 20) {
        ++g_walls_lines;
        LOG_INFO("[coop] Multiplayer walls taken down for us (invader): %d (first %d)", lowered, first);
    }
    // The one-time fog walls too: an invader cannot walk through them (the wall's own player only), whatever the
    // world's party has done with them.
    int fogs = 0, first_fog = 0;
    for (size_t i = 0; i < sizeof(kOnceFogs) / sizeof(kOnceFogs[0]); ++i) {
        const int id = kOnceFogs[i];
        const uintptr_t obj = obj_by_entity(id);
        if (!obj || obj == g_fogs_down[i]) continue;
        if (lower_wall(id)) {
            g_fogs_down[i] = obj;
            if (!fogs) first_fog = id;
            ++fogs;
        }
    }
    if (fogs && g_walls_lines < 20) {
        ++g_walls_lines;
        LOG_INFO("[coop] One-time fog walls taken down for us (invader): %d (first %d)", fogs, first_fog);
    }
}

bool install_multiwall() {
    // mov rcx,[Lua events] ; jmp 0x481740 (the native is only these two instructions)
    static const uint8_t k[12] = {0x48, 0x8B, 0x0D, 0x49, 0x9D, 0x7C, 0x01, 0xE9, 0xD4, 0x02, 0xFD, 0xFF};
    g_multiwall_orig = reinterpret_cast<IntFn>(detour(kMultiWallNum, k, sizeof(k), reinterpret_cast<void*>(&hk_multiwall_num)));
    return hooked(g_multiwall_orig != nullptr, kMultiWallNum);
}

// ---------------------------------------------------------------- bonfire travel and lighting
// WarpNextStage_Bonfire (0x4AAF30, rcx the script, edx bonfire; PTDE 0xD62CA0, stdcall(bonfire)) is the bonfire menu's
// warp: the warp list's pick runs Lua_Warp (the warp animation 7725), whose animation calls Lua_Warp_1 ->
// WarpNextStage_Bonfire(bonfire - 980, the bonfire's Player part). In a seamless session the whole party travels
// together, to a bonfire of the host's world: the host's warp takes the guests along, and a guest's warp asks the
// host to take everyone (session: kTravel), which the host's game checks against its own world (warp_destination,
// the Lordvessel). Remastered Seamless Co-op lets only the host travel; a guest's own warp did nothing there and here
// up to 1.1.0. Nobody travels while a living teammate fights a boss: the trip would take them out of the fight.
namespace {
constexpr uintptr_t kBonfireWarp = 0x4AAF30;  // PTDE 0x00D62CA0
// The warp list (0x1A325C0, 20 entries {flag, bonfire object, text}, as PTDE's 0x12DE888): an entry is offered while
// its flag (200-219) is on in the world's store (0x6ED740 builds the list, 0x6ED260 counts it; PTDE 0xC40A50,
// 0xC406D0). A rest sets it (straight into the store, past the flag hooks), so these flags tell where the player of
// that world has rested. A guest's store has the host's from the join on, plus the guest's own rests there.
constexpr uintptr_t kWarpList = 0x1A325C0;  // PTDE 0x012DE888
}  // namespace

const uintptr_t kRetWarpList = 0x6ED7F0;   // PTDE 0x00C40A5F (call 0x6ED7EB in 0x6ED740, through the wrapper 0x4F57A0)
const uintptr_t kRetWarpCount = 0x6ED296;  // PTDE 0x00C406F2 (call 0x6ED291 in 0x6ED260)
// A guest: what the host's world has, as the host reports it (kHostWorld; unknown from a 1.1.0 host).
bool g_host_world_known = false;
bool g_host_lordvessel = false;
uint32_t g_host_warps = 0;

const WarpEntry* warp_list() {
    static const WarpEntry* list = [] {
        const uintptr_t at = image() + kWarpList;
        int32_t first[2] = {};
        if (!read32(at, reinterpret_cast<uint32_t*>(&first[0])) ||
            !read32(at + 4, reinterpret_cast<uint32_t*>(&first[1])) || first[0] != 200 || first[1] != 1021960) {
            LOG_ERROR("[coop] The bonfire warp list does not match this build: guests cannot ask for travel");
            return static_cast<const WarpEntry*>(nullptr);
        }
        return reinterpret_cast<const WarpEntry*>(at);
    }();
    return list;
}

int warp_index_of_flag(int id) {
    const WarpEntry* list = warp_list();
    for (int i = 0; list && i < kWarpEntries; ++i) {
        if (list[i].flag == id) return i;
    }
    return -1;
}

// The warp rows of the bonfire menu stay shut while travel waits (session::travel_hold: a boss fight, an invasion, a
// reload after a lost fight, a teammate down), and for a guest whose host has no Lordvessel, whose game would turn
// the travel down.
bool travel_closed(int id) {
    if (!seamless_rules()) return false;
    if (session::travel_hold() != session::kHoldNone) return true;
    return g_state.guest && id == kFlagLordvessel && g_host_world_known && !g_host_lordvessel;
}

// Util_RequestLevelUpFirst (native 0x4B1260 -> 0x7A4430, edx bonfire; PTDE 0xD5D850, stdcall(bonfire)): a bonfire
// lit for the first time (OnEvent_BonfireFirstLvUp). Lighting one lights it for every player in the session. The
// request is 10 points on the bonfire whatever it has (world.cpp): another player's light is taken only for a bonfire
// not lit here, or it kindled ours (2026-11-02). Util_RequestLevelUp (0x4B1270 -> 0x7A4440; PTDE 0xD5D830, the same,
// and a humanity): a co-op guest's Kindle in the host's world goes to the host too, whose world it is.
//
// Remastered's natives take the bonfire as their second argument; g_bonfire_warp_orig and g_bonfire_lit_orig (the
// originals, for the others' requests: rules_part2.cpp) keep PTDE's one-argument form through small adapters.
namespace {
constexpr uintptr_t kBonfireLit = 0x4B1260;     // PTDE 0x00D5D850
constexpr uintptr_t kBonfireKindle = 0x4B1270;  // PTDE 0x00D5D830
using BonfireNativeFn = uintptr_t (*)(uintptr_t, int bonfire);
BonfireNativeFn g_warp_trampoline = nullptr;
BonfireNativeFn g_lit_trampoline = nullptr;
BonfireNativeFn g_kindle_trampoline = nullptr;

// WarpNextStage_Bonfire's first argument as Lua_Warp_1 passes it (the script, Lua events +8); unused by it.
uintptr_t warp_script() {
    uintptr_t events = 0, script = 0;
    if (read_ptr(image() + game::kLuaEventsVar, &events) && events) read_ptr(events + 8, &script);
    return script;
}

void bonfire_warp_orig(int bonfire) { g_warp_trampoline(warp_script(), bonfire); }
void bonfire_lit_orig(int bonfire) { g_lit_trampoline(0, bonfire); }
}  // namespace

IntStdFn g_bonfire_warp_orig = nullptr;
IntStdFn g_bonfire_lit_orig = nullptr;
bool g_remote_call = false;

namespace {
uintptr_t hk_bonfire_warp(uintptr_t script, int bonfire) {
    if (!g_remote_call && seamless_rules()) {
        if (const int hold = session::travel_hold()) {
            LOG_INFO("[coop] Bonfire warp to %d: travel waits (%d)", bonfire, hold);
            text::show(session::travel_hold_text(hold));
            return 0;
        }
        if (!g_state.host) {
            LOG_INFO("[coop] Bonfire warp to %d: the host is asked to take everyone there", bonfire);
            if (g_bonfire_warp_fn) g_bonfire_warp_fn(bonfire);
            return 0;
        }
        LOG_INFO("[coop] Host warps to bonfire %d; guests follow", bonfire);
        if (g_bonfire_warp_fn) g_bonfire_warp_fn(bonfire);
    }
    return g_warp_trampoline(script, bonfire);
}

uintptr_t hk_bonfire_lit(uintptr_t a, int bonfire) {
    if (!g_remote_call && g_state.active && !g_state.invader && g_bonfire_lit_fn) {
        LOG_INFO("[coop] Bonfire %d lit for everyone", bonfire);
        world::note_lit_here(bonfire);
        g_bonfire_lit_fn(bonfire);
    }
    return g_lit_trampoline(a, bonfire);
}

uintptr_t hk_bonfire_kindle(uintptr_t a, int bonfire) {
    // The game's Kindle takes a humanity, and none is done without one (the bonfire's update tests PlayerGameData's
    // humanity).
    const bool can_pay = game::player_game_data() != 0 && game::humanity() > 0;
    if (can_pay && g_state.active && g_state.guest && !g_state.invader && !game::own_world() && g_bonfire_kindle_fn) {
        LOG_INFO("[coop] Bonfire %d kindled in the host's world: the host's game adds it", bonfire);
        world::note_own_kindle(bonfire);
        g_bonfire_kindle_fn(bonfire);
    }
    return g_kindle_trampoline(a, bonfire);
}
}  // namespace

int install_bonfires() {
    int failed = 0;
    {
        // test edx,edx ; js 0x4AAFBC ; mov [rsp+8],rbx ; push rdi
        static const uint8_t kWarp[14] = {0x85, 0xD2, 0x0F, 0x88, 0x84, 0x00, 0x00, 0x00, 0x48, 0x89, 0x5C, 0x24, 0x08, 0x57};
        g_warp_trampoline = reinterpret_cast<BonfireNativeFn>(
            detour(kBonfireWarp, kWarp, sizeof(kWarp), reinterpret_cast<void*>(&hk_bonfire_warp)));
        if (g_warp_trampoline) g_bonfire_warp_orig = &bonfire_warp_orig;
        failed += install_one("bonfire warp", hooked(g_warp_trampoline != nullptr, kBonfireWarp));
    }
    {
        // mov ecx,edx ; jmp 0x7A4430 (the native is only these two instructions)
        static const uint8_t kLit[7] = {0x8B, 0xCA, 0xE9, 0xC9, 0x31, 0x2F, 0x00};
        g_lit_trampoline = reinterpret_cast<BonfireNativeFn>(
            detour(kBonfireLit, kLit, sizeof(kLit), reinterpret_cast<void*>(&hk_bonfire_lit)));
        if (g_lit_trampoline) g_bonfire_lit_orig = &bonfire_lit_orig;
        failed += install_one("bonfire lit for everyone", hooked(g_lit_trampoline != nullptr, kBonfireLit));
    }
    {
        // mov ecx,edx ; jmp 0x7A4440
        static const uint8_t kKindle[7] = {0x8B, 0xCA, 0xE9, 0xC9, 0x31, 0x2F, 0x00};
        g_kindle_trampoline = reinterpret_cast<BonfireNativeFn>(
            detour(kBonfireKindle, kKindle, sizeof(kKindle), reinterpret_cast<void*>(&hk_bonfire_kindle)));
        failed += install_one("a guest's kindle goes to the host", hooked(g_kindle_trampoline != nullptr, kBonfireKindle));
    }
    return failed;
}

// ---------------------------------------------------------------- teams (Ominous Tome, invaders)
// Who may hit whom comes from the team relation table (0x1A2B020, 19 x 19 bytes, row attacker, column target,
// 1 = hostile; PTDE 0x12DF268), read with each character's team (chr+0xD8, PTDE +0x74; 0x322380 returns it, or 0xF
// while state 0x84 is on; PTDE 0xE68C80). Most callers inline that lookup, so the team itself is changed on the
// characters. Players are team 1 (4 hollow). Remastered Seamless Co-op puts allies on 0xF ("allies hostile") or 0x12
// ("teams") and invaders on 0x10: Remastered has a second, more hostile relation table in which 0xF is hostile to every
// team. PTDE has only the first table, where 0xF is friendly to players; its team hostile to everyone (players,
// enemies, bosses and itself) is 13, and 16 (invaders) is hostile to players and to itself (and to 13 .. 18), the
// game's own black phantoms 3 to players and to 13 .. 18 only. (PTC uses PTDE's teams on Remastered too: the first
// table is the same.)
// Invaders in one world (2.8.0, the user's wish: a band of invaders must mind its swings): each invader's game used to
// keep the others on the game's own team 3 and itself on 16, and the table has 3 -> 16 hostile but 16 -> 3 not, so one
// game took the other invader for an enemy and the other for an ally: a backstab began and did no damage (2026-11-26,
// a band of three). Now each invader's game puts the other invaders on 16 too, when their game does the same
// (RemotePlayer::friendly_fire), and 16 harms 16 both ways in every game. Lock-on keeps them out (teams_neutral), as it
// keeps allies out under the Ominous Tome's friendly fire: they are still one team.
namespace {
constexpr uintptr_t kTeamType = 0x322380;  // PTDE 0x00E68C80 (rcx chr) -> team
constexpr uintptr_t kTeamOffset = 0xD8;    // PTDE 0x74
constexpr int kTeamEveryone = 13;
constexpr int kTeamInvader = 16;
using TeamFn = int (*)(uintptr_t chr);
void* g_team_orig = nullptr;
std::map<uintptr_t, int> g_team_saved;  // character -> its team before we changed it
// WorldChrMan's players (PTDE +0x24 count, +0x28 array of 0x20-byte records): the character first in each record.
constexpr uintptr_t kWcmPlayerCount = 0x38, kWcmPlayers = 0x40, kWcmPlayerSize = 0x38;
}  // namespace

std::vector<RemotePlayer> g_remote;

bool is_remote_player(uintptr_t chr) {
    const uintptr_t wcm = world_chr_man();
    uint32_t n = 0;
    uintptr_t arr = 0;
    if (!wcm || !read32(wcm + kWcmPlayerCount, &n) || !read_ptr(wcm + kWcmPlayers, &arr) || !arr) return false;
    for (uint32_t i = 1; i < n && i < 8; ++i) {
        uintptr_t p = 0;
        if (read_ptr(arr + i * kWcmPlayerSize, &p) && p == chr) return true;
    }
    return false;
}

namespace {
// The team a player's character gets under the session's rules, -1 = the game's own.
int wanted_team(uintptr_t chr) {
    if (!g_state.active || g_state.leaving || !chr) return -1;
    if (chr == game::player()) return g_state.invader ? kTeamInvader : -1;
    for (const auto& r : g_remote) {
        if (r.chr != chr || !r.known) continue;
        // We invade: the world's players keep a player team, hostile to ours; another invader shares ours (when their
        // game does the same: see above).
        if (g_state.invader) return r.invader && r.friendly_fire ? kTeamInvader : -1;
        if (r.invader) return kTeamInvader;
        // Allies hostile, or free for all: everyone fights everyone.
        if (g_state.world_rules == 1 || g_state.world_rules == 3) return kTeamEveryone;
        if (g_state.world_rules == 2) {
            // Teams: the host against the guests.
            if (g_state.host) return kTeamEveryone;
            return r.host ? kTeamEveryone : -1;
        }
        return -1;
    }
    return -1;
}

// The world rules make another player hostile for fighting only (friendly fire): checks that are not about
// hitting someone run with the teams the game gave the characters (see teams_neutral).
int g_neutral = 0;

int team_override(uintptr_t chr) {
    if (!g_state.active || g_state.leaving || !chr || g_neutral) return -1;
    if (chr != game::player() && !is_remote_player(chr)) return -1;
    return wanted_team(chr);
}

void write_team(uintptr_t chr, int team) {
    __try {
        *ptr<int>(chr + kTeamOffset) = team;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
}  // namespace

// Every frame: the wanted teams on the characters, the old ones back when the rules no longer apply.
void apply_teams() {
    if (game::loading()) {
        g_team_saved.clear();  // the characters are gone
        return;
    }
    std::vector<uintptr_t> chrs;
    if (const uintptr_t me = game::player()) chrs.push_back(me);
    for (const auto& r : g_remote) {
        if (r.chr && is_remote_player(r.chr)) chrs.push_back(r.chr);
    }
    for (uintptr_t chr : chrs) {
        const int want = wanted_team(chr);
        auto it = g_team_saved.find(chr);
        if (want >= 0) {
            uint32_t cur = 0;
            if (!read32(chr + kTeamOffset, &cur)) continue;
            if (it == g_team_saved.end()) {
                g_team_saved[chr] = static_cast<int>(cur);
                LOG_INFO("[coop] Team of %s character %p: %u -> %d", chr == game::player() ? "our" : "a remote",
                         reinterpret_cast<void*>(chr), cur, want);
            }
            if (static_cast<int>(cur) != want) write_team(chr, want);
        } else if (it != g_team_saved.end()) {
            write_team(chr, it->second);
            LOG_INFO("[coop] Team of character %p back to %d", reinterpret_cast<void*>(chr), it->second);
            g_team_saved.erase(it);
        }
    }
    // Characters that left keep nothing of ours.
    for (auto it = g_team_saved.begin(); it != g_team_saved.end();) {
        bool present = false;
        for (uintptr_t c : chrs) present |= c == it->first;
        it = present ? std::next(it) : g_team_saved.erase(it);
    }
}

namespace {
// Friendly fire (Ominous Tome, world rules 1) puts allies on team 13 so they can hurt each other. Lock-on and the
// bonfire's "an enemy is here" check are not part of that: they run with the teams the game gave the characters.
// Teams mode (world rules 2) keeps team 13 for those checks, so opponents lock on and a nearby opponent blocks a rest,
// and so does free for all (world rules 3, 1.4.0): the same teams as friendly fire, with every ally to lock on to.
bool friendly_fire_only() { return g_state.active && g_state.world_rules == 1; }

// A character whose team the world rules or an invasion changed for fighting only: an ally under the Tome's friendly
// fire, or another invader in our invader's game (2.8.0).
bool fighting_only(uintptr_t chr, int want) {
    if (want == kTeamEveryone) return friendly_fire_only();
    return want == kTeamInvader && g_state.invader && chr != game::player();
}

void teams_neutral() {
    if (g_neutral++ != 0) return;
    for (const auto& [chr, saved] : g_team_saved) {
        if (fighting_only(chr, wanted_team(chr))) write_team(chr, saved);
    }
}

void teams_restore() {
    if (g_neutral <= 0 || --g_neutral != 0) return;
    for (const auto& [chr, saved] : g_team_saved) {
        const int want = wanted_team(chr);
        if (fighting_only(chr, want)) write_team(chr, want);
    }
}

// Lock-on (0x40B0F0: rcx LockTgtMan, xmm1 dt, r8; PTDE 0xDBACD0, called every frame at 0xE4025B and 0xE41BD9; here
// from the WorldChrMan update at 0x36E602 and 0x36E88F) keeps the lockable points whose character is hostile to the
// player. Friendly fire (the Ominous Tome, and invaders among themselves since 2.8.0) lets allies hurt each other but
// not lock on to each other, so the lock-on runs with the teams the game gave them.
constexpr uintptr_t kLockOn = 0x40B0F0;                        // PTDE 0x00DBACD0
constexpr uintptr_t kLockOnSites[] = {0x36E602, 0x36E88F};  // PTDE 0x00E41BD9, 0x00E4025B
using LockOnFn = void (*)(uintptr_t ltm, float dt, uintptr_t arg);

void hk_lock_on(uintptr_t ltm, float dt, uintptr_t arg) {
    teams_neutral();
    game_fn<LockOnFn>(kLockOn)(ltm, dt, arg);
    teams_restore();
}

// The bonfire refuses a rest while a character hostile to players is about and fighting (0x372320: rcx WorldChrMan,
// edx block, called from the bonfire object at 0x4CD6AC, which keeps the answer at bonfire+0x4B; PTDE 0xE3DF90 from
// 0xD58B49: a "yes" offers the bonfire's "cannot use" prompt instead of the rest, as HasPartyMembers does). A player
// made hostile by the world rules does not count, so a companion does not lock the bonfire. A living co-op teammate
// in a boss fight does: a rest resets every player's world, the boss's and its arena's too in the middle of that
// fight, while a boss fight is won or lost by the team together (spectate.cpp). A teammate who fell and spectates
// does not count, so a rest still ends a fight nobody is left to finish.
// The same answer is what stands a sitting player up: every shop of the bonfire talk (Level Up, Attune Magic,
// the Bottomless Box, Reinforce, Repair, the warp list) leaves through its closing states as soon as the bonfire's
// button is unavailable (talk function 37, the button's state), the game's own way out when an enemy comes near. A
// player who sat down before the fight began keeps the bonfire instead: the rest that resets the world is behind
// them, and what the menu does after it is their own (the warp rows close for the fight, see travel_closed).
constexpr uintptr_t kBonfireFoes = 0x372320;      // PTDE 0x00E3DF90
constexpr uintptr_t kBonfireFoesSite = 0x4CD6AC;  // PTDE 0x00D58B49
using BonfireFoesFn = bool (*)(uintptr_t wcm, uintptr_t block);

// The local player sits at a bonfire, past its rest: the sitting loop (7701, 7711, 7721: the three ways to sit) or a
// ceremony played seated, kindling (7699) or Reverse Hollowing (7697). Not sitting down (7700, 7710, 7720: the rest
// happens during it), the first lighting (7698, which leads into a rest), standing up (7702, 7712, 7722) or the warp
// (7725). Between a seated ceremony and the loop that follows it no event animation may be held for a moment, which
// is bridged for a second.
bool seated_anim(int anim) {
    return anim == 7701 || anim == 7711 || anim == 7721 || anim == 7699 || anim == 7697;
}

bool at_bonfire() {
    static ULONGLONG seated_at = 0;
    const int anim = motion::remote_open_anim(game::player());
    const ULONGLONG t = GetTickCount64();
    if (seated_anim(anim)) {
        seated_at = t;
        return true;
    }
    return anim == 0 && seated_at != 0 && t - seated_at < 1000;
}

bool teammate_boss_fight() {
    return seamless_rules() && !g_state.invader && g_state.teammate_boss_fight && !at_bonfire();
}

bool hk_bonfire_foes(uintptr_t wcm, uintptr_t block) {
    teams_neutral();
    const bool foes = game_fn<BonfireFoesFn>(kBonfireFoes)(wcm, block);
    teams_restore();
    return foes || teammate_boss_fight();
}

int hk_team(uintptr_t chr) {
    const int team = team_override(chr);
    return team != -1 ? team : reinterpret_cast<TeamFn>(g_team_orig)(chr);
}
}  // namespace

bool install_bonfire_foes() {
    return hooked(redirect_call(kBonfireFoesSite, kBonfireFoes, reinterpret_cast<const void*>(&hk_bonfire_foes)),
                  kBonfireFoesSite);
}

int install_lock_on() {
    int bad = 0;
    for (uintptr_t site : kLockOnSites) {
        if (!hooked(redirect_call(site, kLockOn, reinterpret_cast<const void*>(&hk_lock_on)), site)) ++bad;
    }
    return bad;
}

bool install_team() {
    // push rbx ; sub rsp,20h ; mov ebx,[rcx+0D8h] ; mov rcx,[rcx+278h]
    static const uint8_t k[19] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x99, 0xD8, 0x00,
                                  0x00, 0x00, 0x48, 0x8B, 0x89, 0x78, 0x02, 0x00, 0x00};
    g_team_orig = detour(kTeamType, k, sizeof(k), reinterpret_cast<void*>(&hk_team));
    return hooked(g_team_orig != nullptr, kTeamType);
}

// ---------------------------------------------------------------- world tendency (Cursed Pendant)
// EcTestTendency (event condition, vtable 0x1400B48 slot 1 = 0x7EA870, rcx = the condition; PTDE vtable 0x11DE5F0
// slot 1 = 0xBB1810): condition +0x28 tendency (0 white, 1 black), +0x29 comparison, result in bit 0 of +0x10 (PTDE
// +0x18, +0x19, +8). Remastered Seamless Co-op replaces world tendency: white tests are never true; black "above" (2)
// is true and black "at most" (5) is false exactly while the host's world is cursed by the Cursed Pendant; other black
// tests keep their result.
// The game's own test runs first (it computes the result from the world's tendency, 0x4EA0E0; PTDE 0xD3DFD0), so those
// other black tests have a result of this evaluation. Until 2.9.0 it never ran (PTDE too), and they kept whatever bit
// 0 held before.
namespace {
constexpr uintptr_t kTendencyVtable = 0x1400B48;  // PTDE 0x011DE5F0
constexpr uintptr_t kTendencyTest = 0x7EA870;     // PTDE 0x00BB1810
uintptr_t g_tendency_orig = 0;  // the slot's value when it was swapped (the game's test)

void hk_tendency(uint8_t* cond, uintptr_t a, uintptr_t b) {
    if (g_tendency_orig) reinterpret_cast<void (*)(uint8_t*, uintptr_t, uintptr_t)>(g_tendency_orig)(cond, a, b);
    const uint8_t type = cond[0x28];
    const uint8_t cmp = cond[0x29];
    if (type == 0) {
        cond[kCondResult] &= 0xFE;
        return;
    }
    if (cmp == 2) {
        cond[kCondResult] = (cond[kCondResult] & 0xFE) | (g_state.infection ? 1 : 0);
    } else if (cmp == 5) {
        cond[kCondResult] = (cond[kCondResult] & 0xFE) | (g_state.infection ? 0 : 1);
    }
}
}  // namespace

bool install_tendency() {
    return hooked(swap_pointer(kTendencyVtable + 8, kTendencyTest, reinterpret_cast<const void*>(&hk_tendency),
                               &g_tendency_orig), kTendencyVtable + 8);
}

// The disasters themselves are the maps' events. In 14 maps one event waits for black tendency over 50 for six
// frames in a row and then sets the map's disaster flag (e.g. 11010050, the Undead Burg's 13 black phantoms),
// which another event turns into enabled black phantoms; after 600 s it ends the disaster only if the
// tendency is no longer black (flag 1xx15075). A third event ends it at once when 1xx15075 or the global flag
// 735 is on: it clears 735, the disaster flag and 1xx15075, and kills the phantoms. Ash Lake and the Undead
// Asylum have one phantom each, enabled while black and killed when the tendency drops, behind a flag that
// stays on. The disaster flags are saved like any other, so a map that was cursed and is not loaded would bring
// its phantoms back for another 600 s on the next visit. Lifting the curse therefore clears every map's disaster
// flag, and sets 735 when the current map has the event that ends its disaster at once. A guest's game copies the
// flags set in the host's world into the guest's own world (after_set_flag), but not these: a disaster of the host's
// world, from the curse or the host's own black tendency, would otherwise follow the guest home and bring the
// phantoms there for 600 s.
const int kDisasterFlags[16] = {11000050, 11010050, 11100050, 11200050, 11210080, 11300050, 11310060, 11325090,
                                11400080, 11410050, 11500050, 11510050, 11600050, 11700050, 11800050, 11815090};

namespace {
bool disaster_flag(int id) {
    return std::find(std::begin(kDisasterFlags), std::end(kDisasterFlags), id) != std::end(kDisasterFlags);
}
}  // namespace

// Maps (area << 24 | block << 16) whose events end the disaster when flag 735 (kDisasterEnd) is on.
const int kDisasterEndMaps[14] = {0x0A000000, 0x0A010000, 0x0B000000, 0x0C000000, 0x0C010000,
                                  0x0D000000, 0x0D010000, 0x0E000000, 0x0E010000, 0x0F000000,
                                  0x0F010000, 0x10000000, 0x11000000, 0x12000000};

// The rest of a disaster stays in the host's world as well: each map's "ended" flag (1xx15075 above; the id
// differs per map), 735, and 5000 / 5001, which the events set when a disaster starts and ends. The game shows
// "Disasters are gone after the defeat of the Gravelord Servant" whenever 5001 is on (PTDE 0xD78E85), then clears
// 4300, 5000 and 5001 straight in the active store (PTDE 0xD60190, not through the flag setter). Copied into a guest's
// own world, 5001 was never cleared there and showed that notice at home; lifting a host's curse (735 -> the end
// event -> 5001) did it every time. A 735 copied home and not cleared by the end event here (it had already run on
// this load) ended the guest's own next disaster at once.
namespace {
constexpr int kDisasterEndFlags[] = {11005085, 11015075, 11105075, 11205085, 11215095, 11305069, 11315045,
                                     11405095, 11415095, 11505095, 11515045, 11605095, 11705085, 11805095};
}  // namespace

bool host_disaster_flag(int id) {
    return disaster_flag(id) || id == kDisasterEnd || id == 5000 || id == 5001 ||
           std::find(std::begin(kDisasterEndFlags), std::end(kDisasterEndFlags), id) != std::end(kDisasterEndFlags);
}

// ---------------------------------------------------------------- world events run in every player's game
// Map events (EMEVD) test the session with EcTestMultiplayState::Test (0x7E6CE0, vtable 0x13FFB80 slot 1: rcx cond,
// xmm1 dt, r8 event; cond+0x28 kind: 0 host, 1 client, 2 multiplayer, 3 single player (4 and 5 Remastered's own,
// kept); result in bit 0 of cond+0x10; PTDE 0xBB3130, thiscall(cond, dt, event), +0x18 and +8). The SKIP/END IF
// variants call it directly (0x7E6BFC; PTDE 0xBB3200). The game's co-op stops most events on clients ("END IF
// client"): only the host's game runs them and the network passes on what it can, so a guest walking alone onto the
// Undead Burg bridge meets no Hellkite and a guest-only boss fight never starts. Remastered Seamless Co-op answers the
// test for every event: "host" passes and "client" fails, so each player's game runs the world's events; its two
// event lists below change the rest. The event id is FrpgEventIns+0x30 (+0x34 slot; PTDE +0x28, +0x2C).
namespace {
constexpr uintptr_t kMultiplayTest = 0x7E6CE0;  // PTDE 0x00BB3130
constexpr uintptr_t kCondKind = 0x28;           // PTDE +0x18
// FrpgEventIns, Remastered [PTDE]: +0x40 the wait it is at (the index of the instruction) [+0x34], +0x44 the wait a
// run passed [+0x38], +0x58 "the player" of its run (10000 ours, 10001 + a remote character's slot) [+0x44].
constexpr uintptr_t kEventWait = 0x40, kEventPassedWait = 0x44, kEventPlayer = 0x58;
// A player character's slot (PTDE chr+0x410): "the player" of a run from that player's game is 10001 + it
// (0x7CA59A).
constexpr uintptr_t kChrSlot = 0x570;
// Every multiplayer test of these events fails (they act as neither host nor client, single nor multi):
// e.g. the crow that carries the player out of the Undead Asylum (11810150). Ids PTDE does not have are kept.
constexpr int kEventsNoMultiplay[] = {11005844, 11015846, 11105846, 11205846, 11215846, 11305846,
                                      11315846, 11405846, 11415846, 11505846, 11510460, 11515846,
                                      11605846, 11600250, 11705846, 11810150};
// These act as in single player (lifts and warps the game keeps from multiplayer, e.g. 11020301, 11600200).
constexpr int kEventsSinglePlayer[] = {11020301, 11200005, 11200006, 11305000, 11510230, 11600200};
}  // namespace
// The lifts an invader may call (2.8.0). An invader's game keeps the vanilla answers (seamless_rules), and these two
// lifts start only for "single player": an invader could ride them but never call them, and waited at Firelink's for
// the party to send it down (the Deck, 2026-11-27). Of the lifts in the maps' scripts (an object moved between three
// or more positions, or two with a player's area), only these two test the session: the Demon Ruins', Sen's
// Fortress's and New Londo's other lifts test nothing, and the blades of the Darkmoon, co-op players by these rules,
// pass these as every co-op player does. Firelink's up to the Undead Parish (m10_02, areas 1022000-1022003, flag
// 11020302) and New Londo's up to Firelink (m16_00, flag 11600201); each has its other end in another map.
// An invader's run of a map event never reaches the co-op games (an invader's game is a client to them; cov20's test:
// the lift went in the invader's game alone). So a co-op game calls it for the invader: one co-op game standing in
// either of the lift's maps (session.cpp picks it: the host there, else the guest of the lowest id) passes the lift's
// "player in the call area" tests (EcTestRegionSide) for an invader standing in that area too, and its run reaches
// every game, the invader's included, as the co-op players' runs of a lift always did. An invader's own game calls the
// lift itself only while no co-op player is in either map (nobody whose lift could disagree with its own).
// Anor Londo's lift by the first bonfire (event 11510220, object 1511050, area 1512350; m15_01) tests no session:
// "the player" stepping onto it plays its ride down once, and the event's flag keeps it down. An invader's own run of
// it already reaches a co-op game in the same map (hk_event_sync takes any remote player's run there: the two-PC test
// of 2026-11-27 22:08, an invader first on it in a fresh world, the host took "a run from player 10003" and its lift
// went down too). Listed here as well, so that a co-op game also calls it for an invader standing on it whose run it
// did not take; the copy that has run already lets the other pass (a one-time event).
const InvaderLift kInvaderLifts[3] = {{11020301, 0x0A020000, 0x0A010000},
                                      {11600200, 0x10000000, 0x0A020000},
                                      {11510220, 0x0F010000, 0x0F010000}};
// The levers that call New Londo's lift (11600200's "IF ObjAct Executed": Firelink's 11020202, New Londo's 11600203).
// That test (EcTestObjActExecuted, vtable 0x13FFD58, slot 1 = 0x7E7460, rcx cond; +0x28 the ObjAct id; PTDE vtable
// 0x11DE238, slot 1 = 0xBB2D80, +0x18) passes the frame our own player executes it: the Lua event system's +0x390
// holds the id and +0x38C is 0 (0x491830; PTDE [0x137D790]+0x230 / +0x22C). Another player's pull never goes
// through there: an invader pulled Firelink's lever in a host's world (the user's Deck, 2026-11-27), the lever was
// used up in the host's game, and its lift event never saw it ("The contraption does not move" for the invader, the
// lever dead for the host). So an invader's game tells the session when its player pulls one (session.cpp
// kLiftLever), and the co-op game that calls the lift for the invaders passes the lever's test once, as if its own
// player had pulled it.
const InvaderLever kInvaderLevers[2] = {{11020202, 11600200}, {11600203, 11600200}};
namespace {
constexpr uintptr_t kObjActRecord = 0x38C;      // in the Lua event system: +0 0 = executed by our player this frame,
                                                // +4 the id (PTDE +0x22C / +0x230)
constexpr uintptr_t kObjActTestVtable = 0x13FFD58;  // PTDE 0x011DE238
constexpr uintptr_t kObjActTest = 0x7E7460;         // PTDE 0x00BB2D80
using CondTestFn = void (*)(uint8_t* cond, float dt, uint8_t* event);
}  // namespace
std::map<int, double> g_lever_pending;  // ObjAct id -> when an invader pulled it (the co-op game that calls the lift)
std::set<int> g_invader_lift_ours;      // the lifts this co-op game calls for the invaders

namespace {
const InvaderLift* invader_lift(int id) {
    for (const InvaderLift& l : kInvaderLifts) {
        if (l.event == id) return &l;
    }
    return nullptr;
}

bool in_lift_maps(const InvaderLift& l, int map) {
    const uint32_t m = static_cast<uint32_t>(map) & 0xFFFF0000u;
    return map != -1 && (m == l.map || m == l.other_map);
}

// A co-op player of the session stands in either of the lift's maps (as their game last reported it).
bool coop_player_at_lift(const InvaderLift& l) {
    for (const RemotePlayer& r : g_remote) {
        if (r.known && !r.invader && in_lift_maps(l, r.map)) return true;
    }
    return false;
}
}  // namespace
bool g_world_events = true;
namespace {
CondTestFn g_multiplay_orig = nullptr;

template <size_t N>
bool in_list(const int (&list)[N], int id) {
    for (int v : list) {
        if (v == id) return true;
    }
    return false;
}

int event_id_of(const uint8_t* event) {
    uint32_t id = 0xFFFFFFFF;
    if (event) read32(reinterpret_cast<uintptr_t>(event) + kEventId, &id);
    return static_cast<int>(id);
}

void hk_multiplay_test(uint8_t* cond, float dt, uint8_t* event) {
    g_multiplay_orig(cond, dt, event);
    if (!g_world_events || !cond || !g_state.active) return;
    const int eid = event_id_of(event);
    if (!seamless_rules()) {
        // New Londo's lift has a companion event (11600250) that shows "The contraption does not move" (10010170) to
        // a player in multiplayer standing in its call areas; the co-op games fail its multiplayer tests
        // (kEventsNoMultiplay), and an invader's game now does too: the invader saw it on stepping onto the lift
        // that a co-op game then moved for them (the user's test, 2026-11-27).
        if (g_state.invader && !g_state.leaving && eid == 11600250) {
            cond[kCondResult] &= 0xFE;
            return;
        }
        const InvaderLift* lift = invader_lift(eid);
        if (!g_state.invader || g_state.leaving || !lift) return;
        // Our player pulled one of this lift's levers this frame: the session is told (the co-op game that calls the
        // lift for us moves it; our own copy follows its run).
        {
            uintptr_t lua = 0;
            uint32_t who = 1, objact = 0;
            if (read_ptr(image() + game::kLuaEventsVar, &lua) && lua && read32(lua + kObjActRecord, &who) &&
                who == 0 && read32(lua + kObjActRecord + 4, &objact)) {
                for (const InvaderLever& lv : kInvaderLevers) {
                    if (lv.event != eid || lv.objact != static_cast<int>(objact)) continue;
                    static double told_at = 0;
                    static int told_id = 0;
                    if (lv.objact != told_id || seconds() - told_at > 2.0) {
                        told_id = lv.objact;
                        told_at = seconds();
                        LOG_INFO("[coop] Lift %d: we pulled its lever %d: the session is told", eid, lv.objact);
                        if (g_lever_listener) g_lever_listener(lv.objact);
                    }
                }
            }
        }
        // A co-op player near the lift calls it for us (their game sees us in its call area): our own copy follows
        // their runs, as it always followed the co-op players' trips.
        const bool coop_near = coop_player_at_lift(*lift);
        static std::map<int, int> told;  // event -> 1 calls itself, 2 through a co-op game
        const int how = coop_near ? 2 : 1;
        if (told.size() < 8 && told[eid] != how) {
            told[eid] = how;
            LOG_INFO("[coop] Lift %d: %s", eid,
                     coop_near ? "a co-op player is in its maps: their game calls it for us"
                               : "no co-op player in its maps: our game calls it itself");
        }
        if (coop_near) return;
    }
    bool pass;
    if (in_list(kEventsNoMultiplay, eid)) {
        pass = false;
    } else {
        switch (cond[kCondKind]) {
            case 0: pass = true; break;   // host
            case 1: pass = false; break;  // client
            case 2:                       // multiplayer
                if (!in_list(kEventsSinglePlayer, eid)) return;
                pass = false;
                break;
            case 3:  // single player
                if (!in_list(kEventsSinglePlayer, eid)) return;
                pass = true;
                break;
            default:
                return;
        }
    }
    cond[kCondResult] = static_cast<uint8_t>((cond[kCondResult] & 0xFE) | (pass ? 1 : 0));
}

// The NPC invasions (Kirk twice in the Demon Ruins, Paladin Leeroy, Maneater Mildred, Xanthous King Jeremiah, and the
// one in the Depths) are map events that place a black NPC summon sign (2003[25], sign type 1) once the player
// walks into an area, if the game is the host or alone and the player is in human form: "IF Character Type
// (10000, Alive)" (EcTestChrType, vtable 0x13FCF18 slot 1 = 0x7DDE70, rcx cond: +0x28 entity, +0x2C type, result in
// bit 0 of +0x10; PTDE vtable 0x11DD660, 0xBB75D0, +0x18, +0x1C, +8). The game has no other test for it (SosSignMan's
// black sign summons whoever placed it). While the world is cursed by the Cursed Pendant, that test passes for a
// hollow player too in these events, so the dark spirits invade the hollow as well (user request, 2026-10-23); a
// world without the curse keeps the game's own rule.
constexpr uintptr_t kChrTypeVtable = 0x13FCF18;  // PTDE 0x011DD660
constexpr uintptr_t kChrTypeTest = 0x7DDE70;     // PTDE 0x00BB75D0
constexpr int kNpcInvasionEvents[] = {11005039, 11105030, 11315030, 11405035, 11415035, 11415038};
constexpr int kChrTypeAlive = 0, kChrTypeHollow = 8;

void hk_chr_type_test(uint8_t* cond, float dt, uint8_t* event) {
    game_fn<CondTestFn>(kChrTypeTest)(cond, dt, event);
    if (!g_state.infection || !cond || !event || (cond[kCondResult] & 1)) return;
    const int entity = *reinterpret_cast<int*>(cond + 0x28);
    const int wanted = static_cast<int8_t>(cond[0x2C]);
    if (entity != 10000 || wanted != kChrTypeAlive) return;
    const int id = event_id_of(event);
    if (!in_list(kNpcInvasionEvents, id)) return;
    if (game::chr_type() != kChrTypeHollow) return;
    cond[kCondResult] |= 1;
    static int lines = 0;
    static int last_id = 0;
    if (id != last_id && ++lines <= 20) {
        last_id = id;
        LOG_INFO("[coop] The world is cursed: NPC invasion event %d takes us as human although we are hollow", id);
    }
}

// The summon signs' filter (SosSignMan, 0x416830: rcx man, rdx sign, r8b placing; PTDE 0xDB1050), on every sign as
// it is placed and as it is shown: a game in a session as a client (IsClient 0x50CEA0: SessMan state 6, or the
// scripted summon's party slot in use; PTDE 0xD2A430) or in another player's world (GameMan+0xB7F == 0, 0x2CB180;
// PTDE +0xB4F) gets none, and a player who is not human (chr type != 0) none but the hollow's own sign type 3. A co-op
// guest is both, so the NPC signs its game places (Solaire's and the others', whose events run here as for the host)
// never showed, and the NPC invasions' black signs never came: only the host could summon an NPC. For a co-op guest
// an NPC's sign (+0xA8 = the NPC's entity, -1 a player's own sign; PTDE +0x88) is filtered as in the host's game;
// the scripted summon still keeps them all away. Players' signs keep the game's rule (a guest's game cannot open a
// session of its own).
// While the world is cursed (Cursed Pendant) an NPC invasion's black sign (type 1) is placed for a hollow player too,
// as its event's "human" test passes for them then (hk_chr_type_test): until 1.4.0 the event placed it and this filter
// threw it away, so the curse brought no NPC invader to a hollow player, host or guest.
constexpr uintptr_t kSignSession = 0x416873;    // test rcx,rcx (SessMan) ; je ok (5 bytes; the test runs to ok)
constexpr uintptr_t kSignSessionOk = 0x416892;  // PTDE 0x00DB10C8
constexpr uintptr_t kSignChrType = 0x4168BB;    // cmp eax,8 ; jne refused (5 bytes; then cmp byte [rbx+22h],3 ; jne)
constexpr uintptr_t kSignChrTypeOk = 0x4168C6;  // PTDE 0x00DB10EE
constexpr uintptr_t kSignRefused = 0x416939;    // PTDE 0x00DB116B
constexpr uintptr_t kSignEntity = 0xA8;         // PTDE +0x88
constexpr uintptr_t kSignKind = 0x22;
constexpr uint8_t kBlackSign = 1;

bool npc_sign(uintptr_t sign) {
    uint32_t entity = 0xFFFFFFFF;
    return sign && read32(sign + kSignEntity, &entity) && static_cast<int32_t>(entity) >= 0;
}

void log_sign(const char* what, uintptr_t sign) {
    static std::set<std::pair<uint32_t, const char*>> told;
    uint32_t entity = 0;
    read32(sign + kSignEntity, &entity);
    if (told.size() < 40 && told.insert({entity, what}).second) {
        LOG_INFO("[coop] NPC sign of %d: %s", static_cast<int>(entity), what);
    }
}

// The game's session and world test, true when it refuses the sign.
bool sign_session_refused(uintptr_t sign, uintptr_t sess) {
    // A summon outlives the loads in a session (summons.cpp), and the NPC's map's load event places his sign again
    // whenever he stands at home in the host's eyes (m10_01 11015100): no sign for an NPC who is summoned now.
    uint32_t entity = 0xFFFFFFFF;
    if (seamless_rules() && npc_sign(sign) && read32(sign + kSignEntity, &entity) &&
        summons::npc_summoned(static_cast<int32_t>(entity))) {
        log_sign("not placed: that NPC is summoned in this world already", sign);
        return true;
    }
    if (!sess) return false;
    const bool client = game_fn<IsClientFn>(kIsClient)();
    const bool special = summoned_by_npc();
    const bool own = game_fn<bool (*)()>(kOwnWorldGetter)();
    if (!client && own) return false;
    if (special || !npc_sign(sign) || !g_state.active || !g_state.guest || g_state.invader || !seamless_rules()) {
        if (npc_sign(sign)) {
            log_sign(special ? "not placed: a scripted summon holds the party's slot"
                             : "not placed: the game's session test (not a co-op guest of a session)",
                     sign);
        }
        return true;
    }
    log_sign("placed for us, a co-op guest, as in the host's game", sign);
    return false;
}

// rcx = [SessMan], rbx = the sign.
void hk_sign_session(Regs& r) {
    jump_rva(r, sign_session_refused(r.rbx, r.rcx) ? kSignRefused : kSignSessionOk);
}

bool hollow_black_sign(uintptr_t sign) {
    if (!g_state.infection || !npc_sign(sign)) return false;
    log_sign("an NPC invasion's sign for us although we are hollow: the world is cursed", sign);
    return true;
}

// eax = our character's type (not 0), rbx = the sign.
void hk_sign_chr_type(Regs& r) {
    uint8_t kind = 0;
    read8(r.rbx + kSignKind, &kind);
    const bool ok = static_cast<uint32_t>(r.rax) == 8 && (kind == 3 || (kind == kBlackSign && hollow_black_sign(r.rbx)));
    jump_rva(r, ok ? kSignChrTypeOk : kSignRefused);
}

// Before the filter, PTDE's sign maker asks which kinds of sign may stand now (the census 0xDB56D0 at 0xDB3A48,
// 0xDB30E8 and 0xDB42A6, whose client test 0xDB53E6 a co-op guest's NPC sign census passes as the host's). Remastered
// restructured it: a table of 26 sign kinds (0x1A2D820) read by per-kind methods (0x41ABD0, 0x41AC90, ...) that test
// the session's state themselves. Not ported: whether a co-op guest's game makes Solaire's sign at all, so that it
// reaches the filter above, is a check at run time first (map-rules.md 4.1).
}  // namespace

bool install_sign_filter() {
    // test rcx,rcx ; je 0x416892
    static const uint8_t kSession[5] = {0x48, 0x85, 0xC9, 0x74, 0x1A};
    // cmp eax,8 ; jne 0x416939
    static const uint8_t kType[5] = {0x83, 0xF8, 0x08, 0x75, 0x79};
    return hooked(mid_hook(kSignSession, kSession, sizeof(kSession), &hk_sign_session), kSignSession) &&
           hooked(mid_hook(kSignChrType, kType, sizeof(kType), &hk_sign_chr_type), kSignChrType);
}

// A run of a map event that another player's game started reaches this game as an event sync (FrpgEmkEventIns
// slot 4, 0x7CA4C0: rcx event, rdx connection, r8w type, r9 data, size on the stack; PTDE 0xBC4000). Types 1 and 2
// write the condition groups that passed there (the u16 that +0x20 points at, "line" in the lines below: AND n is
// bit n-1, OR n bit 7+n, as PTDE's 0xBC3EC0 reads it) and the wait they passed at (+0x44), and set its player (+0x58
// = 10001 + that player's slot, so "the player" 10000 of the run is them); type 1 only when the event waits where the
// sender's did (+0x40, the index of the instruction it waits at), type 2 only in a client's game (0x50CE80,
// Remastered's own). In the game's co-op only the host's game runs most map events, so what arrives is the world's
// own state. In seamless co-op every game runs them, also for maps its player is not in: the host standing at
// Firelink still ran the Undead Burg's Hellkite events, judged their "every player outside the bridge" tests from
// there, and those runs reached the guest on the bridge, whose dragon then played the host's moves on top of its own
// (2026-10-13 test, 19:24-19:27). A run counts for the other games only if the player whose game ran it stands in
// that event's map; any other run is put back here and this game's copy of the event goes on from where it was.
// Common events (ids below 10000000) belong to no map and always count, as does a run whose player's map is not known.
namespace {
constexpr uintptr_t kEmkEventVtable = 0x13FABF8;  // PTDE 0x011DCDA8
constexpr uintptr_t kEventSyncFn = 0x7CA4C0;      // PTDE 0x00BC4000
using EventSyncFn = void (*)(uintptr_t ev, uintptr_t conn, uint32_t type, uintptr_t data, uint32_t size);
uintptr_t g_event_sync_orig = 0;
}  // namespace

// The map of a map event: ids 1AABxxxx are area AA, block B (11015302: m10_01, 0A010000). -1 for common events.
int event_map(int id) {
    if (id < 10000000 || id >= 20000000) return -1;
    return ((id / 100000) % 100) << 24 | ((id / 10000) % 10) << 16;
}

namespace {
// The lifts between two maps: the event is one map's, and its other end stands in the other one, where the rider who
// calls it from there is. Firelink's lift up to the Undead Parish (11020301, m10_02, flag 11020302) and New Londo's
// up to Firelink (11600200, m16_00, flag 11600201). A run from that end was put back as one from another map: the
// rider's lift went, the others' stood where it was, and the lift's flag, which every game shares, said it had gone.
// Their copy then answered calls for the other end only (its tests read that flag), or showed the lift up while it
// was down (2026-11-02, both lifts). A run carries the conditions that passed (the bits under the event's +0x20), so
// a game that takes it rides the lift the same way the rider's did.
struct CrossLift {
    int event;
    int other_map;
};
constexpr CrossLift kCrossLifts[] = {{11020301, 0x0A010000}, {11600200, 0x0A020000}};

bool lift_end_map(int event, int map) {
    for (const CrossLift& l : kCrossLifts) {
        if (l.event == event && (static_cast<uint32_t>(map) & 0xFFFF0000) == static_cast<uint32_t>(l.other_map)) {
            return true;
        }
    }
    return false;
}

// The map last reported by the player whose character is "the player" entity of a run (10001 + slot), -1 unknown.
int remote_player_map(int entity) {
    const int slot = entity - 10001;
    for (const RemotePlayer& r : g_remote) {
        uint32_t s = 0;
        if (r.known && r.chr && read32(r.chr + kChrSlot, &s) && static_cast<int>(s) == slot) return r.map;
    }
    return -1;
}

void hold_lift_run(uintptr_t e, uint32_t type, uintptr_t data, uint32_t size);  // one game moves the lift (below)

// The run word of an event: its pointer at +0x20 (a qword here, PTDE a dword), 0 none.
uintptr_t run_word(uintptr_t ev) {
    uintptr_t pc = 0;
    return ev && read_ptr(ev + kEventRunWord, &pc) ? pc : 0;
}

void hk_event_sync(uintptr_t e, uintptr_t conn, uint32_t type, uintptr_t data, uint32_t size) {
    hold_lift_run(e, type, data, size);
    uint32_t who = 0, seq = 0;
    const uintptr_t pc = run_word(e);
    const bool saved = pc && read32(e + kEventPlayer, &who) && read32(e + kEventPassedWait, &seq);
    const uint16_t at = saved ? *ptr<uint16_t>(pc) : 0;
    uint32_t wait_before = 0;
    if (e) read32(e + kEventWait, &wait_before);
    reinterpret_cast<EventSyncFn>(g_event_sync_orig)(e, conn, type, data, size);
    // An invader's game and a lift it may call (2.8.0): what came of each run of it (the co-op game that calls it
    // for us sends its runs; up to 30 lines).
    if (saved && g_state.invader && invader_lift(*ptr<int>(e + kEventId))) {
        static int lines = 0;
        uint32_t sent_wait = 0, word = 0;
        if (size >= 4 && data) read32(data, &sent_wait);
        if (size >= 8 && data) read32(data + 4, &word);
        if (++lines <= 30) {
            LOG_INFO("[coop] Lift %d: a run came (type %u, size %u, its wait %u, groups %04X; ours was at wait %u, now %u; "
                     "word %04X -> %04X, player %d)", *ptr<int>(e + kEventId), type & 0xFFFF, size, sent_wait,
                     word & 0xFFFF, wait_before, *ptr<uint32_t>(e + kEventWait), at, *ptr<uint16_t>(pc),
                     *ptr<int>(e + kEventPlayer));
        }
    }
    if (!saved || !g_world_events || !seamless_rules()) return;
    const int by = *ptr<int>(e + kEventPlayer);
    if (by < 10001 || by > 10010) return;
    if (static_cast<uint32_t>(by) == who && *ptr<uint16_t>(pc) == at) return;  // the packet changed nothing
    const int id = *ptr<int>(e + kEventId);
    const int map = event_map(id);
    if (map == -1) return;
    const int theirs = remote_player_map(by);
    if (theirs == -1) {
        // No map for the run's player: no character here has the run's slot (chr+0x570; PTDE +0x410), or their game
        // has not told us its map yet. A remote player's slot is 1..10 in the lines below (PTDE 2026-11-02), and
        // runs matched by it were logged "in its map", "at the lift's other end" and "not taken here". Logged a few
        // times.
        static int told = 0;
        if (told < 5) {
            ++told;
            char ids[160] = "";
            size_t used = 0;
            for (const RemotePlayer& r : g_remote) {
                uint32_t pid = 0;
                if (!r.known || !r.chr || !read32(r.chr + kChrSlot, &pid) || used + 32 >= sizeof(ids)) continue;
                used += std::snprintf(ids + used, sizeof(ids) - used, "%s%u (map %08X)", used ? ", " : "", pid, r.map);
            }
            LOG_INFO("[coop] Event %d: a run from player %d taken (map not known); remote player ids: %s", id, by,
                     used ? ids : "none");
        }
        return;
    }
    if ((static_cast<uint32_t>(theirs) & 0xFFFF0000) == static_cast<uint32_t>(map) || lift_end_map(id, theirs)) {
        // Taken: this game's copy of the event goes on from the line that game reached, its conditions testing that
        // player from now on. Logged the first two times for each event (the sleeping ambush, track_sleepers).
        static std::map<int, int> taken;
        static int lines = 0;
        if (taken.size() < 200 && ++taken[id] <= 2 && ++lines <= 100) {
            LOG_INFO("[coop] Event %d: a run from player %d (%s) taken here: line %u -> %u", id, by,
                     lift_end_map(id, theirs) ? "at the lift's other end" : "in its map", at, *ptr<uint16_t>(pc));
        }
        return;
    }
    *ptr<uint16_t>(pc) = at;
    *ptr<uint32_t>(e + kEventPlayer) = who;
    *ptr<uint32_t>(e + kEventPassedWait) = seq;
    static std::map<int, int> counts;
    const int n = ++counts[id];
    if (counts.size() <= 40 && (n == 1 || n == 10 || n == 100)) {
        LOG_INFO("[coop] Event %d: a run from a player in map %08X is not taken here (the event is map %08X's; %d so far)",
                 id, theirs, map, n);
    }
}

// Our game passed a map event's condition and tells the other players (0x7CA5D0, rcx = the event, from the event
// update after +0x58 = 10000; PTDE 0xBC42D0 from 0xBBF447: packet 0x2F to every session member, sync type 1). A
// co-op guest's game holds these back from its join until its copy of the host's world is the host's (session.cpp
// hold_event_runs): until then its events judge the host's world from what the guest brought (its own progress, or
// another world it visited), and the others' games take the runs as the host's world's. On 2026-11-02 Darksim's
// game, joining, passed Firelink's Lautrec and Firekeeper events, and every game of both sessions took the runs: the
// Firekeeper dead in two hosts' worlds and in two guests' own. A held run stays in our game (its event goes on here;
// what it changes there is replaced by the host's state).
constexpr uintptr_t kRunSend = 0x7CA5D0;  // PTDE 0x00BC42D0
using RunSendFn = void (*)(uintptr_t ev);
RunSendFn g_run_send_orig = nullptr;
}  // namespace
uint32_t g_held_runs = 0;

namespace {
void hk_run_send(uintptr_t ev) {
    if (g_hold_runs) {
        ++g_held_runs;
        return;
    }
    g_run_send_orig(ev);
}

// Randomly Set Event Flag In Range (2003[17]: 0x4924F0 called from 0x7D0ED4, rcx Lua events, edx first, r8d last,
// r9b on; the event is the one the dispatcher runs, g_cur_event; PTDE 0xD6C9C0 from 0xBC1FA6). In the game's co-op
// it runs on the host only (a "SKIP IF client" before it), so one game picks and the pick reaches the others with
// the run's other flags. In seamless co-op the run that one game started ran again in the other game (event sync)
// and picked again: the guest's game picked 11015322 for the Hellkite, the host's copy of the same run picked
// 11015333, both flags reached both games and two attack events fired at once (2026-10-13, 19:27:00). A run that
// another player's game started (its player is that player, not 10000) leaves the pick to that game, whose flag
// arrives here.
constexpr uintptr_t kRandomFlagSite = 0x7D0ED4;  // PTDE 0x00BC1FA6
constexpr uintptr_t kRandomFlag = 0x4924F0;      // PTDE 0x00D6C9C0
using RandomFlagFn = uintptr_t (*)(uintptr_t lua, int first, int last, uint8_t on);

// Lautrec at Firelink Shrine. Each load of Firelink rolls whether he is away this time (m10_02 event 11020588, from
// its second load on: present 1572/1577 -> one in three 1573 and his character 6301 disabled; away 1573 -> back on
// the next load, enabled). In the game only the world's own player loads that world. Here every game that loads
// Firelink in the host's world rolled for itself, and the roll and its return reached the other games only as state
// flags, never as his character's enable state, which each game had set on its own load: the guest's roll put him away
// (1573 everywhere) while the host's game still showed him, then a load put him back in one game and not the other.
// A player's report (2.7.x, 2026-11-30): Lautrec stood at Firelink for the host and not for the guest who freed him.
// In the 2026-11-05 test logs the two games sent 1573 and 1577 back and forth within seconds of their loads. Now
// only the host's game rolls (a guest's run leaves the pick to the host, whose flag comes as any other), and in a
// session his presence in every game follows the state the games share (lautrec_tick).
constexpr int kLautrecRoll = 11020588;

bool guest_in_hosts_world() { return g_state.active && g_state.guest && !g_state.invader && !game::own_world(); }

bool random_pick_here(uintptr_t ev, int first, int last) {
    if (!g_world_events || !seamless_rules() || !ev) return true;
    uint32_t by = 10000, id = 0;
    read32(ev + kEventId, &id);
    if (static_cast<int>(id) == kLautrecRoll && guest_in_hosts_world()) {
        static int told = 0;
        if (++told <= 10) {
            LOG_INFO("[coop] Event %d: Lautrec's roll at Firelink is the host's game's (flags %d-%d); ours waits for it",
                     kLautrecRoll, first, last);
        }
        return false;
    }
    if (!read32(ev + kEventPlayer, &by) || static_cast<int>(by) < 10001 || by > 10010) return true;
    static int lines = 0;
    if (++lines <= 30) {
        LOG_INFO("[coop] Event %d: the random pick among flags %d-%d is left to the game that started this run",
                 static_cast<int>(id), first, last);
    }
    return false;
}

uintptr_t hk_random_flag(uintptr_t lua, int first, int last, uint8_t on) {
    if (!random_pick_here(g_cur_event, first, last)) return 0;
    return game_fn<RandomFlagFn>(kRandomFlag)(lua, first, last, on);
}

// Waits for the host's approval (WAIT For Network Approval, 1000[09]: 0x7D36D0 case 9, at 0x7D3A34; PTDE 0xBBFBF5): at
// once while the session has fewer than two members (0x50BD90, rcx = SessMan; PTDE 0xD28DF0), as alone; the host
// (SessMan+0xF8 == 3, 0x50CDE0) approves (0x7CA720; PTDE 0xBC4240) and goes on; any other game waits (event +0xC8 set;
// PTDE +0x88) for the host's approval or the timeout (3 s). See PTDE's rules.cpp: a co-op guest's game passes it as
// alone, and so does an invader's copy of a lift the co-op games call for it (kInvaderLifts). The user's guest waited
// the whole 3 s on every ride of New Londo's lift (PTDE, 2026-12-02).
constexpr uintptr_t kApprovalMembersSite = 0x7D3A61;  // PTDE 0x00BBFC0E
constexpr uintptr_t kSessionMembers = 0x50BD90;       // PTDE 0x00D28DF0
using SessionMembersFn = int (*)(uintptr_t sess);

bool approval_alone(uintptr_t ev) {
    if (!g_world_events || !g_state.active || g_state.leaving || !ev) return false;
    uint32_t id = 0;
    if (!read32(ev + kEventId, &id)) return false;
    const bool alone = seamless_rules() ? g_state.guest
                                        : g_state.invader && invader_lift(static_cast<int>(id)) != nullptr;
    if (alone) {
        static std::map<int, int> told;
        if (told.size() < 40 && ++told[static_cast<int>(id)] <= 3) {
            LOG_INFO("[coop] Event %d: its wait for the host's approval passes at once, as alone", static_cast<int>(id));
        }
    }
    return alone;
}

// The bank's handler runs inside the event step (hk_event_step): g_cur_event is the event that waits.
int hk_approval_members(uintptr_t sess) {
    if (approval_alone(g_cur_event)) return 1;
    return game_fn<SessionMembersFn>(kSessionMembers)(sess);
}
}  // namespace

// ---------------------------------------------------------------- one game moves the Demon Ruins lift
// The lift that works once the Centipede Demon is dead (object 1411400 in m14_01, event 11410400; 11410410 sets flag
// 11410410 at the demon's death) moves toward the player of the game that runs it: "IF In/Outside Area" of the player
// (10000) in four areas, against flag 11410401 (on: it stands at the end of animation 3), in four AND groups. Groups 1
// and 4 (flag on, the player on it or calling it from the other end) set the flag off and play animation 1, groups 2
// and 3 the other way with animation 3; then it waits for every player to be off and restarts, and a restart with the
// flag on puts it there at once (Reproduce Object Animation 0). Every game runs the event, the flag is shared, and the
// runs of anyone in the map are taken (hk_event_sync). The lift went back and forth and jumped between the ends
// (report after 1.5.0) in two ways:
//  * two games passed the test at once for their own players (one on each landing) and sent opposite trips;
//  * the flag's change came before the run (the mod's message and the game's packet race: 7 ms ahead at the New
//    Londo lift on 2026-11-05), and line 18 (SKIP IF flag 11410401 on) of the game taking the run then read the flag
//    the other game had already turned: the trip the other way, its flag sent back, and the next restart put the lift
//    at that end in the first game.
// So one game moves the lift while players stand in its map (session.cpp picks it: the host there, else a co-op guest
// there, else an invader; a player alone in the map is it): its test passes for any player there it sees in the area,
// and the other games' own tests never pass, so they only take its runs (they take a run: its player is in the map).
// Before line 18, the flag is the one the run's groups start from (lift_step). A run that comes while a game's copy
// is still finishing the last trip (its wait for every player to be off is behind the other game's by the network's
// lag) is not taken by the game (0x7CA4C0 type 1 takes a run only at the same wait: event +0x40) and was lost; it is
// held and handed to the copy once it waits for the next call.
//
// EcTestRegionSide (3[02]; vtable 0x14006C0, slot 1 = 0x7E9B70, rcx cond; PTDE vtable 0x11DE4F4, 0xBB1D30): +0x28 mode
// (0, which nothing changes), +0x29 the state wanted (1 inside), +0x2C the entity, +0x30 the area (PTDE +0x18, +0x19,
// +0x1C, +0x20); result in bit 0 of +0x10. 0x488D30 (rcx Lua events, edx entity, r8d area -> al inside; PTDE 0xD6DF10)
// finds the character: 10000 ours, 10001 + chr+0x570 another player's.
// A run's word (*[event+0x20], u16) holds the groups that passed: AND n is bit n-1, OR n bit 7+n. The run writes it,
// +0x58 (the player: 10001 + its slot) and +0x44 (the wait it passed); a restart clears it (0x7D4230).
namespace {
constexpr uintptr_t kRegionSideVtable = 0x14006C0;  // PTDE 0x011DE4F4
constexpr uintptr_t kRegionSideTest = 0x7E9B70;     // PTDE 0x00BB1D30
constexpr uintptr_t kInRegion = 0x488D30;           // PTDE 0x00D6DF10
using InRegionFn = bool (*)(uintptr_t lua, int entity, int area);
// The region test's fields.
constexpr uintptr_t kRegionMode = 0x28, kRegionWanted = 0x29, kRegionEntity = 0x2C, kRegionArea = 0x30;

struct DrivenLift {
    int event;
    int flag;           // where it stands
    uint16_t from_on;   // the groups whose trip starts with the flag on
    uint16_t from_off;  // and with it off
};
constexpr DrivenLift kDrivenLifts[] = {{11410400, 11410401, 0x0009, 0x0006}};
}  // namespace

bool g_lift_ours = false;         // our game moves it (g_lift_someone: some game does)
uintptr_t g_lift_driver_chr = 0;  // that game's player's character here, when it is another game's

// A run our copy could not take yet (it was still finishing the last trip): HeldRun (rules_internal.h).
HeldRun g_lift_held;

namespace {
constexpr ULONGLONG kHeldRunMs = 15000;

// The lift rules hold in a session, for invaders too (they ride the same lift in the same world).
bool lift_rules() { return g_state.active && !g_state.leaving && g_world_events; }

const DrivenLift* driven_lift(int id) {
    for (const DrivenLift& l : kDrivenLifts) {
        if (l.event == id) return &l;
    }
    return nullptr;
}

bool chr_in_region(int entity, int area) {
    uintptr_t lua = 0;
    if (!read_ptr(image() + game::kLuaEventsVar, &lua) || !lua) return false;
    __try {
        return game_fn<InRegionFn>(kInRegion)(lua, entity, area);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A run of the lift (type 1: {the wait it passed, its word}) that our copy cannot take where it waits now: it is still
// finishing the last trip, and the game would let the run go (0x7CA4C0 compares the waits). Held for it.
void hold_lift_run(uintptr_t e, uint32_t type, uintptr_t data, uint32_t size) {
    if (!g_lift_someone || g_lift_ours || !e || (type & 0xFFFF) != 1 || size < 8 || !data || !lift_rules()) return;
    uint32_t id = 0, wait = 0, mine = 0, word = 0;
    if (!read32(e + kEventId, &id) || !driven_lift(static_cast<int>(id)) || !read32(data, &wait) ||
        !read32(data + 4, &word) || !read32(e + kEventWait, &mine) || wait == mine) {
        return;
    }
    g_lift_held.event = static_cast<int>(id);
    g_lift_held.wait = wait;
    g_lift_held.groups = static_cast<uint16_t>(word & 0xFFFF);
    g_lift_held.at = GetTickCount64();
    LOG_INFO("[coop] Event %d: a run (groups %04X, from wait %u) came while our copy is at wait %u: held until it is back",
             static_cast<int>(id), g_lift_held.groups, wait, mine);
}

// The held run goes to our copy once it waits where that run was sent from: what the game's sync writes for it.
void hand_held_run(uintptr_t ev, int id) {
    if (!g_lift_held.at || g_lift_held.event != id) return;
    if (GetTickCount64() - g_lift_held.at > kHeldRunMs) {
        LOG_INFO("[coop] Event %d: the held run (groups %04X) is dropped: our copy did not come back to its wait in %llu s",
                 id, g_lift_held.groups, kHeldRunMs / 1000);
        g_lift_held = {};
        return;
    }
    uint32_t wait = 0;
    const uintptr_t word = run_word(ev);
    if (!read32(ev + kEventWait, &wait) || wait != g_lift_held.wait || !word) return;
    uint32_t slot = 0;
    if (g_lift_driver_chr && read32(g_lift_driver_chr + kChrSlot, &slot) && slot < 64) {
        *ptr<uint32_t>(ev + kEventPlayer) = 10001 + slot;
    }
    *ptr<uint32_t>(ev + kEventPassedWait) = g_lift_held.wait;
    *ptr<uint16_t>(word) = g_lift_held.groups;
    LOG_INFO("[coop] Event %d: the held run (groups %04X, %llu ms old) handed to our copy, back at its wait %u", id,
             g_lift_held.groups, GetTickCount64() - g_lift_held.at, wait);
    g_lift_held = {};
}

// The entity id (10001 ..) by which the game's area tests find another player's character: 10001 + chr+0x570, checked
// with the game's own lookup (chr_by_entity), else the id the lookup gives it; 0 none.
int player_entity(uintptr_t chr) {
    uint32_t slot = 0;
    if (read32(chr + kChrSlot, &slot) && slot < 64 && chr_by_entity(10001 + static_cast<int>(slot)) == chr) {
        return 10001 + static_cast<int>(slot);
    }
    for (int e = 10001; e <= 10010; ++e) {
        if (chr_by_entity(e) == chr) return e;
    }
    return 0;
}

// This co-op game calls a cross-map lift for the invaders (kInvaderLifts): an invader standing in one of its call
// areas passes the test as our own player would, and our run then reaches every game. After a trip the lift waits for
// "the player" to be off its two cages ("Outside Area" tests) before it listens again; here that is our player, who is
// not the rider, so an invader standing on the cage that brought them called it straight back (the two-PC test,
// 2026-11-27 18:12: up with the invader, and 19 s later down again without them in our game). Those tests wait for
// every invader to be off as well.
void invader_lift_test(uint8_t* cond, uint8_t* event) {
    if (g_invader_lift_ours.empty() || g_state.invader) return;
    if (cond[kRegionMode] != 0 || *reinterpret_cast<int32_t*>(cond + kRegionEntity) != 10000) return;
    const bool inside_test = cond[kRegionWanted] == 1;
    if (cond[kRegionWanted] > 1 ||
        (inside_test ? (cond[kCondResult] & 1) != 0 : (cond[kCondResult] & 1) == 0)) {
        return;
    }
    const int id = event_id_of(event);
    if (!g_invader_lift_ours.count(id)) return;
    const int area = *reinterpret_cast<int32_t*>(cond + kRegionArea);
    for (const RemotePlayer& r : g_remote) {
        if (!r.known || !r.invader || !r.chr) continue;
        uint32_t hp = 0;
        if (!read32(r.chr + kChrHp, &hp) || static_cast<int>(hp) <= 0) continue;
        const int pe = player_entity(r.chr);
        if (!pe || !chr_in_region(pe, area)) continue;
        if (!inside_test) {
            cond[kCondResult] &= 0xFE;  // an invader is still on it: not yet
            return;
        }
        cond[kCondResult] |= 1;
        static ULONGLONG last = 0;
        static int last_area = 0;
        const ULONGLONG t = GetTickCount64();
        if (area != last_area || t - last > 10000) {
            last = t;
            last_area = area;
            LOG_INFO("[coop] Lift %d: an invader stands in its call area %d: our game calls it for them", id, area);
        }
        return;
    }
}

void hk_objact_test(uint8_t* cond, float dt, uint8_t* event) {
    game_fn<CondTestFn>(kObjActTest)(cond, dt, event);
    if (!cond || !event || (cond[kCondResult] & 1) || g_lever_pending.empty() || g_state.invader || !lift_rules()) {
        return;
    }
    const int objact = *reinterpret_cast<int32_t*>(cond + 0x28);
    const auto it = g_lever_pending.find(objact);
    if (it == g_lever_pending.end()) return;
    if (seconds() - it->second > 3.0) {
        g_lever_pending.erase(it);
        return;
    }
    const int id = event_id_of(event);
    if (!g_invader_lift_ours.count(id)) return;
    cond[kCondResult] |= 1;
    g_lever_pending.erase(it);
    LOG_INFO("[coop] Lift %d: an invader pulled its lever %d: our game calls it for them", id, objact);
}

void hk_region_side_test(uint8_t* cond, float dt, uint8_t* event) {
    game_fn<CondTestFn>(kRegionSideTest)(cond, dt, event);
    if (cond && event && lift_rules()) invader_lift_test(cond, event);
    if (!g_lift_someone || !cond || !event || !lift_rules()) return;
    if (cond[kRegionMode] != 0 || cond[kRegionWanted] != 1 || *reinterpret_cast<int32_t*>(cond + kRegionEntity) != 10000) {
        return;
    }
    const uintptr_t ev = reinterpret_cast<uintptr_t>(event);
    const DrivenLift* lift = driven_lift(event_id_of(event));
    if (!lift) return;
    if (!g_lift_ours) {
        // Our player calls it through the game that moves it, which sees them in the area.
        cond[kCondResult] &= 0xFE;
        hand_held_run(ev, lift->event);
        return;
    }
    if (cond[kCondResult] & 1) return;  // our own player is there
    const int area = *reinterpret_cast<int32_t*>(cond + kRegionArea);
    for (const RemotePlayer& r : g_remote) {
        if (!r.known || !r.chr || r.map == -1 || (static_cast<uint32_t>(r.map) & 0xFFFF0000) != kDrivenLiftMap) continue;
        uint32_t slot = 0, hp = 0;
        if (!read32(r.chr + kChrSlot, &slot) || slot >= 64 || !read32(r.chr + kChrHp, &hp) ||
            static_cast<int>(hp) <= 0) {
            continue;
        }
        if (!chr_in_region(10001 + static_cast<int>(slot), area)) continue;
        cond[kCondResult] |= 1;
        static int lines = 0;
        static int last_area = 0;
        if (area != last_area && ++lines <= 40) {
            last_area = area;
            LOG_INFO("[coop] Event %d: another player (character %p) is in area %d: the lift answers them", lift->event,
                     reinterpret_cast<void*>(r.chr), area);
        }
        return;
    }
}
}  // namespace

// Before each instruction of the lift's event: its looks at the flag (SKIP IF Event Flag) read the flag the trip
// starts from. Line 18, after the call, has the groups that passed in the word: they say where the lift stood when
// the game that moved it sent the run, and the flag that game sent may have come first. The restart's look (line 0,
// which puts the lift at the flag's end at once) has none; with a run held for our copy, the next trip starts where
// ours ended, and the flag the other game sent for that trip (already here) would put the lift at its far end for a
// moment, under a player standing on it.
void lift_step(uintptr_t ev) {
    if (!ev || !lift_rules()) return;
    uint32_t id = 0;
    if (!read32(ev + kEventId, &id)) return;
    const DrivenLift* lift = driven_lift(static_cast<int>(id));
    if (!lift) return;
    uintptr_t instr = 0;
    uint32_t bank = 0, index = 0;
    if (!read_ptr(ev + kEventInstr, &instr) || !instr || !read32(instr, &bank) || !read32(instr + 4, &index)) return;
    if (bank != 1003 || index != 1) return;  // SKIP IF Event Flag
    const uintptr_t word = run_word(ev);
    if (!word) return;
    uint16_t groups = *ptr<uint16_t>(word);
    const char* why = "the flag had changed before the run came";
    if (!(groups & (lift->from_on | lift->from_off)) && !g_lift_ours && g_lift_held.at &&
        g_lift_held.event == lift->event) {
        groups = g_lift_held.groups;
        why = "the held run starts there";
    }
    const bool from_on = (groups & lift->from_on) != 0, from_off = (groups & lift->from_off) != 0;
    if (from_on == from_off) return;
    if (game::flag(lift->flag) == from_on) return;
    ++g_flag_quiet;
    game::set_flag(lift->flag, from_on);
    --g_flag_quiet;
    static int lines = 0;
    if (++lines <= 40) {
        LOG_INFO("[coop] Event %d: flag %d %s again for this trip (groups %04X; %s)", lift->event, lift->flag,
                 from_on ? "on" : "off", groups, why);
    }
}

// The world events' hooks, before the event step (PTDE install(), in its order).
int install_world_events() {
    int failed = 0;
    failed += install_one("NPC invasions in a cursed world",
                          hooked(swap_pointer(kChrTypeVtable + 8, kChrTypeTest,
                                              reinterpret_cast<const void*>(&hk_chr_type_test)),
                                 kChrTypeVtable + 8));
    failed += install_one("NPC summon signs for co-op guests", install_sign_filter());
    {
        // push rbx ; sub rsp,20h ; movzx eax,byte ptr [rcx+28h] ; xor r8b,r8b ; mov rbx,rcx
        static const uint8_t k[16] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB6,
                                      0x41, 0x28, 0x45, 0x32, 0xC0, 0x48, 0x8B, 0xD9};
        g_multiplay_orig = reinterpret_cast<CondTestFn>(
            detour(kMultiplayTest, k, sizeof(k), reinterpret_cast<void*>(&hk_multiplay_test)));
        failed += install_one("world events (multiplayer state test)",
                              hooked(g_multiplay_orig != nullptr, kMultiplayTest));
    }
    return failed;
}

// After the event step (PTDE's order): the runs between the games.
int install_event_runs() {
    int failed = 0;
    {
        // push rbx ; sub rsp,130h ; mov rax,[__security_cookie]
        static const uint8_t k[16] = {0x40, 0x53, 0x48, 0x81, 0xEC, 0x30, 0x01, 0x00,
                                      0x00, 0x48, 0x8B, 0x05, 0x40, 0x12, 0x2E, 0x01};
        g_run_send_orig = reinterpret_cast<RunSendFn>(detour(kRunSend, k, sizeof(k), reinterpret_cast<void*>(&hk_run_send)));
        failed += install_one("a joining guest's event runs held", hooked(g_run_send_orig != nullptr, kRunSend));
    }
    failed += install_one("map event runs from another map",
                          hooked(swap_pointer(kEmkEventVtable + 4 * 8, kEventSyncFn,
                                              reinterpret_cast<const void*>(&hk_event_sync), &g_event_sync_orig),
                                 kEmkEventVtable + 4 * 8));
    failed += install_one("one game moves the Demon Ruins lift",
                          hooked(swap_pointer(kRegionSideVtable + 8, kRegionSideTest,
                                              reinterpret_cast<const void*>(&hk_region_side_test)),
                                 kRegionSideVtable + 8));
    return failed;
}

// After the ghost hooks, as in PTDE's install().
int install_world_events_late() {
    int failed = 0;
    failed += install_one("a lift's lever an invader pulled",
                          hooked(swap_pointer(kObjActTestVtable + 8, kObjActTest,
                                              reinterpret_cast<const void*>(&hk_objact_test)),
                                 kObjActTestVtable + 8));
    failed += install_one("random picks of another game's runs",
                          hooked(redirect_call(kRandomFlagSite, kRandomFlag, reinterpret_cast<const void*>(&hk_random_flag)),
                                 kRandomFlagSite));
    failed += install_one("a co-op guest's waits for the host's approval",
                          hooked(redirect_call(kApprovalMembersSite, kSessionMembers,
                                               reinterpret_cast<const void*>(&hk_approval_members)),
                                 kApprovalMembersSite));
    return failed;
}

// ================================================================ install
// The first half's hooks, in the order PTDE's install() puts them in (rules_part2.cpp's install() calls this where
// PTDE installs the first of them); returns the number that failed.
int install_first_half() {
    int failed = 0;
    failed += install_one("session leave guard", install_leave());
    failed += install_one("party reset guard", install_party_reset());
    failed += install_one("member left (no return home for the master of the world)", install_master_left());
    failed += install_one("guest bloodstain position", install_blood_world());
    failed += install_one("one bloodstain per death", install_one_stain());
    failed += install_one("bloodstain kept in a co-op party", install_param_party());
    failed += install_one("party census null character", install_party_census());
    failed += install_one("map load world choice", install_movemap());
    failed += install_one("guest bonfire spawn", install_spawn_choice());
    failed += install_one("guest death bonfire", install_regen_switch());
    failed += install_one("death area choice", install_choose_warp_map());
    failed += install_one("guest placement", install_place_choice());
    failed += install_one("arrival chr type", install_arrival());
    failed += install_one("LuaCallStart filter", install_lua_call_start());
    failed += install_boss_rewards();
    failed += install_one("LockSession", install_lock_session());
    failed += install_one("event flag dual write", install_set_flag());
    {
        const int bad = install_loot();
        if (bad) LOG_ERROR("[coop] %d of 3 loot rule patches did not match this build", bad);
        failed += install_one("loot rules", bad == 0);
    }
    failed += install_one("guest's own items", install_items() == 0);
    failed += install_one("guest's own item and conversation flags", install_flag_store());
    failed += install_one("bonfire party check", install_has_party_bonfire());
    failed += install_one("bonfire foes check", install_bonfire_foes());
    failed += install_one("lock-on (friendly fire)", install_lock_on() == 0);
    failed += install_one("HavePartyMember (deaths)", install_have_party_member());
    failed += install_one("talk party check", install_has_party_talk());
    failed += install_one("NPCs are people for a co-op guest", install_wander_ghost() == 0);
    failed += install_one("a guest's kills give full souls", install_kill_souls_client());
    failed += install_one("a kill pays only in a game that runs the enemy", install_kill_reward());
    failed += install_one("a guest's HP tests skip missing characters", install_hp_rate());
    failed += install_one("the host's NPCs live through a guest's rest", install_set_hp());
    failed += install_one("the host's NPCs live through a guest's rest (kills)", install_kills() == 0);
    failed += install_one("finished events are finished at home too", install_event_done());
    install_throw_try();  // a diagnostic: its failure does not stop the co-op
    failed += install_one("respawn points set by events", install_respawn_point());
    failed += install_one("multiplayer walls", install_multiwall());
    failed += install_bonfires();
    failed += install_one("teams", install_team());
    failed += install_one("world tendency", install_tendency());
    failed += install_world_events();
    failed += install_one("map event working flags stay local", install_event_step());
    failed += install_event_runs();
    failed += install_one("phantom colours by role: drawn as a phantom", install_ghost_on());
    failed += install_one("phantom colours by role: the ghost shader", install_ghost_slot());
    failed += install_world_events_late();
    return failed;
}

}  // namespace coop::rules::detail
