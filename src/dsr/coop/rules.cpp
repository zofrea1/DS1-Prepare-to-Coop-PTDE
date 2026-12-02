// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered port of PTDE rules.cpp lines 1-4078 (the first half; rules_part2.cpp holds the rest and every public
// rules.h function). The helpers both halves share are declared in rules_internal.h and defined here in
// coop::rules::detail; what only this half uses stays in anonymous namespaces. Every RVA carries its PTDE address.
#include "rules.h"
#include "rules_internal.h"

#include "deadlist.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "session.h"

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

namespace {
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
// 0x455FC0's call of 0xE84B30 on PGD+0x22C). set_chr_type does those two steps. 0x74BF30 is encrypted in the file;
// Arxan's start-up stub decrypts it before the game's entry point, so its bytes are only seen at run time.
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

// ================================================================ not ported yet
// PTDE rules.cpp lines 945-4078, still the stub's: what rules_part2.cpp takes from them does nothing yet, with PTDE's
// initial values. Each moves up as its section is ported.

uint8_t look_of(uintptr_t) { return 0; }
void set_looks_impl(const std::vector<ChrLook>&) {}
uint8_t g_hold_runs = 0;
bool g_applying_remote = false;
DWORD g_main_thread = 0;
bool personal_flag(int) { return false; }
bool talk_flag(int) { return false; }
std::map<int, std::pair<ULONGLONG, int>> g_flag_churn;
std::set<int> g_contested;
void note_flag_change(int) {}
bool shared_flag(int) { return false; }
uintptr_t g_cur_event = 0;
std::set<uintptr_t> g_mirroring_events;
bool g_lift_someone = false;
std::set<uintptr_t> g_unaligned_events;
uint8_t g_strict = 1;
volatile LONG g_own_read_thread = 0;
uint32_t g_npc_people = 0;
uint32_t g_npc_people_logged = 0;
std::set<uintptr_t> g_host_killed;
ULONGLONG g_world_reset_at = 0;
uintptr_t chr_by_entity(int) { return 0; }
bool world_resetting() { return false; }
int host_reported_hp(uintptr_t) { return -1; }
ULONGLONG g_load_began_at = 0;
void npc_death_tick() {}
void set_chr_disabled(uintptr_t, int) {}
void disable_chr(uintptr_t chr) { set_chr_disabled(chr, 1); }
void beaten_boss_tick() {}
uintptr_t obj_by_entity(int) { return 0; }
void invader_walls_tick() {}
const uintptr_t kRetWarpList = 0x6ED7F0;   // PTDE 0x00C40A5F (call 0x6ED7EB in 0x6ED740, through the wrapper 0x4F57A0)
const uintptr_t kRetWarpCount = 0x6ED296;  // PTDE 0x00C406F2 (call 0x6ED291 in 0x6ED260)
bool g_host_world_known = false;
bool g_host_lordvessel = false;
uint32_t g_host_warps = 0;
const WarpEntry* warp_list() { return nullptr; }
int warp_index_of_flag(int) { return -1; }
bool travel_closed(int) { return false; }
IntStdFn g_bonfire_warp_orig = nullptr;
IntStdFn g_bonfire_lit_orig = nullptr;
bool g_remote_call = false;
std::vector<RemotePlayer> g_remote;
bool is_remote_player(uintptr_t) { return false; }
void apply_teams() {}
const int kDisasterFlags[16] = {11000050, 11010050, 11100050, 11200050, 11210080, 11300050, 11310060, 11325090,
                                11400080, 11410050, 11500050, 11510050, 11600050, 11700050, 11800050, 11815090};
const int kDisasterEndMaps[14] = {0x0A000000, 0x0A010000, 0x0B000000, 0x0C000000, 0x0C010000,
                                  0x0D000000, 0x0D010000, 0x0E000000, 0x0E010000, 0x0F000000,
                                  0x0F010000, 0x10000000, 0x11000000, 0x12000000};
const InvaderLift kInvaderLifts[3] = {{11020301, 0x0A020000, 0x0A010000},
                                      {11600200, 0x10000000, 0x0A020000},
                                      {11510220, 0x0F010000, 0x0F010000}};
const InvaderLever kInvaderLevers[2] = {{11020202, 11600200}, {11600203, 11600200}};
std::map<int, double> g_lever_pending;
std::set<int> g_invader_lift_ours;
bool g_world_events = true;
uint32_t g_held_runs = 0;
bool g_lift_ours = false;
uintptr_t g_lift_driver_chr = 0;
HeldRun g_lift_held;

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
    LOG_INFO("[coop] Rules, first half: PTDE lines 945-4078 are not ported to Remastered yet (their hooks are not in)");
    return failed;
}

}  // namespace coop::rules::detail
