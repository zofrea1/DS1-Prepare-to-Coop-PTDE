// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered port of PTDE src/coop/rules.cpp. Structure, names and comments follow PTDE; addresses are Remastered RVAs
// with the PTDE address next to each (`// PTDE 0x...`), and the comments say where Remastered's code differs. The port
// was two translation units until D54; the first part (PTDE's rules.cpp up to the lifts and the first half of its
// install()) is still in coop::rules::detail, the rest, with every public rules.h function, in coop::rules.
#include "rules.h"

#include "bells.h"
#include "deadlist.h"
#include "drops.h"
#include "farenemies.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "motion.h"
#include "netrate.h"
#include "partylist.h"
#include "players.h"
#include "session.h"
#include "spectate.h"
#include "steam.h"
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
#include <iterator>
#include <map>
#include <set>
#include <unordered_map>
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
void clear_guest_item_handles();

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
// An invader's game armed it for any player who left: every Prepare to Co-op player has type 0 (guests, blades of the
// Darkmoon and invaders alike; none comes through a sign), and cross-play carries the type as it is. In xplay21f
// (2026-12-03) a PTDE invader of a Remastered host's Firelink was sent home by its OnLeave_Limit (WarpNextStageKick)
// five seconds after the blade tst left; this game does the same. In vanilla only the master's leaving does that, so
// for an invader it is armed only when the player who left is the host (session::host_number, by the record's player
// number +0x10, which ebp holds here: 0x485F6B). The host's leaving still takes the invader home the game's way.
//
// Remastered tests the type the other way round (test esi,esi ; jne end ; call save): the mid-hook sits on the save
// call, which only the master reaches, and goes to the function's end when the return home is not armed.
namespace {
constexpr uintptr_t kMasterLeftSite = 0x4860A4;  // PTDE 0x00D79481 (test bl,bl ; je 0xD794E1 ; call 0xD6B2A0)
constexpr uintptr_t kMasterLeftSave = 0x2CA850;  // PTDE 0x00D6B2A0 save request, the first call of the armed branch
constexpr uintptr_t kMasterLeftEnd = 0x48610B;   // PTDE 0x00D794E1

bool arm_master_left(int number) {
    const char* why = nullptr;
    if (game::own_world()) {
        why = "this is our own world";
    } else if (g_state.active && g_state.guest && !g_state.invader) {
        why = "the session takes a co-op guest home";
    } else if (g_state.active && g_state.invader && !session::host_number(number)) {
        why = "we invade, and the player who left is not the host";
    }
    if (!why) return true;
    static int lines = 0;
    if (++lines <= 40) LOG_INFO("[coop] A player left: the game's return home is not armed (%s)", why);
    return false;
}

void hk_master_left(Regs& r) {
    if (!arm_master_left(static_cast<int>(static_cast<uint32_t>(r.rbp)))) jump_rva(r, kMasterLeftEnd);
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

struct SafeSpot {
    double at;
    game::Vec3 pos;
    int map;
};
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

int clear_visited_temporary_flags();  // the death reload's reset of the maps' xxxx5xxx flags (below)
constexpr int kDeathLatch = 4000;     // OnEvent_4000 starts a death only while it is off; a load at home clears it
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
    // has already read it, and replacing it now streams one area and spawns into another. Only once the join has
    // taken us into the host's world (join step kStepInSession, PTDE 4): the join's own load is placed by
    // arm_join_bonfire (GameMan+0xB38, PTDE +0xB08), and a load at home while the join waits is our own world's (our
    // last bonfire stays ours until guest_arrived).
    if (g_state.guest && !g_state.invader && !g_state.leaving && game::join_step() == kStepInSession) {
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
void (*g_flag_listener)(int id, bool on) = nullptr;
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

// The shops' limited stock: a ShopLineupParam row with an eventFlag (129 rows, 117 flags; 121 sell one, eight sell
// 3-13) counts what was bought in the eight flags from its eventFlag up, bit i in eventFlag + i (0x6D2E90 reads
// them, 0x6D2F30 writes them; PTDE 0xC51A20 / 0xC519D0). A quantity-1 row's first flag on is "sold out". They
// are in each map's x7000 block (11007xxx-11807xxx), the same numbers in both games. Purchases are each player's own:
// shared, one player's purchase sold the item out for everyone (a player's report, 2026-12-04). Not shared now; a
// co-op guest's shop reads them in its own world (guest_flag_answer), where its own purchases are kept
// (after_set_flag), as the talk flags above. The map events that use them (both games' scripts, 2026-12-04): common
// 8300 sets a row's flag when the player has the item already, 819 keeps the two Repairbox rows together, 721-724 and
// 728 count a teacher's stock bought (personal_flag), and five boss events clear the stock that their boss unlocks
// (Domhnall's armour sets, 11807020-11807240, and the DLC's 11217060-11217090, which the new game's common event 50
// locks): that unlock goes home with the boss (note_boss_brought).
bool shop_flag(int id) {
    static constexpr int kStock[] = {
        11007000, 11007010, 11007020, 11017020, 11017030, 11017040, 11017050, 11017060, 11017070, 11017080, 11017090,
        11017100, 11017110, 11017120, 11017130, 11017140, 11017150, 11017160, 11017170, 11017180, 11017190, 11027020,
        11027040, 11027050, 11027090, 11027100, 11027130, 11027140, 11027150, 11027160, 11027170, 11027180, 11027190,
        11027200, 11027210, 11027220, 11027230, 11027240, 11027260, 11027270, 11027280, 11027290, 11207000, 11207010,
        11207020, 11207030, 11207040, 11217000, 11217010, 11217020, 11217060, 11217070, 11217080, 11217090, 11217100,
        11307000, 11307010, 11307020, 11407000, 11407030, 11407040, 11407050, 11407060, 11407070, 11407080, 11407090,
        11407100, 11407120, 11407130, 11407140, 11407150, 11407160, 11407170, 11407180, 11407190, 11507030, 11507040,
        11607000, 11607020, 11607030, 11607050, 11607060, 11607080, 11607110, 11607120, 11607130, 11707000, 11707010,
        11707020, 11707030, 11707040, 11707050, 11707060, 11707070, 11707090, 11707100, 11707110, 11807020, 11807030,
        11807040, 11807050, 11807060, 11807070, 11807080, 11807090, 11807100, 11807110, 11807120, 11807130, 11807170,
        11807180, 11807190, 11807200, 11807210, 11807220, 11807230, 11807240};
    const int* p = std::upper_bound(std::begin(kStock), std::end(kStock), id);
    return p != std::begin(kStock) && id - p[-1] < 8;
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
           !talk_flag(id) && !shop_flag(id) && !g_contested.count(id);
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
// Map events whose run another player's game started: hk_event_sync took it, or the Demon Ruins lift's held run was
// handed to our copy (hand_held_run). What our copy writes for that run is witnessed, not our own doing
// (after_set_flag, mirror_event_done). Our own run of the event (hk_run_send) or its finish ends it; cleared on loads.
std::set<uintptr_t> g_taken_runs;

// True while the event's current run is another player's game's (the run's player +0x58, kEventPlayer: 10000 is
// ours; the host's approval of our own run names us by its own numbering, so that alone does not count).
bool taken_run(uintptr_t ev) {
    uint32_t who = 0;
    return ev && g_taken_runs.count(ev) != 0 && read32(ev + 0x58, &who) && who != 10000;
}

// A run of another player's game taken by our copy. A type 2 (the host's approval) of a run of ours keeps it ours.
void note_taken_run(uintptr_t ev, uint32_t type, uint32_t who) {
    if ((type & 0xFFFF) != 1 && who == 10000) return;
    if (g_taken_runs.size() < 4096) g_taken_runs.insert(ev);
}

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

// A boss's defeat that came home from the host's world and was not there yet brings home the stock its run unlocks
// (shop_flag): Domhnall's armour of that boss, which the run's Set Event Flag off frees. Witnessed offs stay in the
// host's world otherwise, and a boss already dead at home keeps its stock as bought. The defeat may arrive first as the
// host's change (apply_remote_flag) and then from our copy's run of the boss's event; both within a minute count.
std::map<int, ULONGLONG> g_bosses_brought;
uintptr_t g_unlock_run = 0;  // the taken run that brought a boss's defeat home

void note_boss_brought(int id, bool from_run) {
    const ULONGLONG now = GetTickCount64();
    if (!game::flag(id)) g_bosses_brought[id] = now;  // our own world's store is active here
    const auto it = g_bosses_brought.find(id);
    if (from_run && g_cur_event && it != g_bosses_brought.end() && now - it->second < 60000) {
        g_unlock_run = g_cur_event;
        LOG_INFO("[coop] Boss flag %d came home from the host's world: the stock its run unlocks comes too", id);
    }
}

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

// The flags in a map flag's range (world::world_progress_flag) that the maps' own scripts turn off again: Set Event
// Flag or Batch Set Event Flags off or flipped, and the event value counters, with each event's parameters taken from
// its Initialize Event lines. They are states, not progress: a lift's end (Firelink's 11020302, the Demon Ruins'
// 11410401, New Londo's 11600201-11600231), an object's position or toggle (Sen's Fortress, the Duke's Archives, the
// DLC), a pulse that one event sets and the next clears (the Undead Burg's 11010605), the flags a map's load resets
// (event 0: the Catacombs' 11300000, Anor Londo's 11510301-11510304), random rolls (11026211-11026213), and events that
// other events re-arm (11010782, 11810211). They were generated from both games' map scripts on 2026-12-03: PTDE's 84,
// and Remastered's 142, which adds its Battle of Stoicism and other events of its own; PTDE never sets those.
constexpr int kScriptClearedFlags[] = {
    11000000, 11000050, 11009000, 11009001, 11009002, 11009010, 11009011, 11009012, 11010050, 11010605, 11010782,
    11010791, 11020302, 11026211, 11026212, 11026213, 11100050, 11100410, 11200050, 11200210, 11200211, 11200212,
    11200213, 11200215, 11210063, 11210064, 11210065, 11210066, 11210067, 11210068, 11210069, 11210070, 11210071,
    11210072, 11210073, 11210080, 11210101, 11210111, 11210121, 11210131, 11210141, 11210340, 11210341, 11210342,
    11210343, 11210344, 11210345, 11210709, 11210810, 11211900, 11212778, 11212785, 11214350, 11214351, 11214352,
    11214353, 11214354, 11214355, 11214356, 11214357, 11214358, 11214359, 11217060, 11217070, 11217080, 11217090,
    11218000, 11218001, 11218102, 11218103, 11218145, 11218348, 11218349, 11218350, 11218351, 11218352, 11218353,
    11218360, 11218501, 11218502, 11218503, 11218504, 11218505, 11218506, 11218511, 11218512, 11218513, 11218514,
    11218515, 11218516, 11218990, 11218991, 11218992, 11218993, 11218994, 11218995, 11218996, 11218997, 11218998,
    11218999, 11219000, 11219902, 11300000, 11300050, 11300402, 11300403, 11310000, 11310050, 11310060, 11313398,
    11313399, 11400080, 11410050, 11410401, 11500050, 11500101, 11500803, 11500806, 11500809, 11500812, 11510050,
    11510150, 11510301, 11510302, 11510303, 11510304, 11510460, 11600050, 11600201, 11600211, 11600221, 11600231,
    11700050, 11700100, 11700102, 11700205, 11810112, 11810211, 11810220, 11810310, 11810314, 11810315
};

bool script_cleared_flag(int id) {
    return std::binary_search(std::begin(kScriptClearedFlags), std::end(kScriptClearedFlags), id);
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
    // Home keeps what our own game did in the host's world: our map events (not a run another player's game started,
    // which is witnessed: below), our talks, our pickups. A change another player's game made and only sent us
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
    // Witnessed progress only ever adds (2026-12-03). Until now an off went home as well. A debug reset of the Burg
    // gate's 11010621 on a host turned it off in the guest's own world (xplay18), and the maps' scripts turn off states
    // in these ranges in normal play (kScriptClearedFlags). Neither undoes anything at home now. Another player's off
    // never goes home, and neither do those states, on or off: the guest's own world's scripts decide them there.
    // An NPC's aligned step keeps both: its old state's off is part of the step.
    // A run another player's game started is witnessed too, whatever writes its flags here (xplay20, 2026-12-03: the
    // host's lift ride still came home). Our copy took that run (hk_event_sync, g_taken_runs) and writes its Set Event
    // Flag and Batch Set Event Flags itself, through this setter (0x7D0AA5 and 0x7D1260; PTDE 0xBC1CEA and 0xBC209D);
    // its end goes through mirror_event_done. The event value counters (2003[31], 2003[32]) write their bits past the
    // setter in both games and never come home. A run our own game started (hk_run_send) goes home as before, on and
    // off.
    const bool from_run = !g_applying_remote && GetCurrentThreadId() == g_main_thread && taken_run(g_cur_event);
    const bool witnessed = g_applying_remote || from_run;
    const char* from = from_run ? "a run another player's game started" : "another player's game";
    if (witnessed) {
        const bool boss = world::boss_defeat_flag(id);
        const bool npc_step = id >= 1000 && id <= 1999 && g_npc_aligned == 1;
        const bool unlock = from_run && !(value & 0xFF) && shop_flag(id) && g_unlock_run == g_cur_event;
        if (!unlock && !boss && (g_state.invader || !(world::goes_home_witnessed(id) || npc_step))) return;
        if (!unlock && !npc_step && (!(value & 0xFF) || script_cleared_flag(id))) {
            static int lines = 0;
            if (++lines <= 40) {
                LOG_INFO("[coop] Flag %d %s in the host's world, from %s: not taken home (%s)", id,
                         (value & 0xFF) ? "on" : "off", from,
                         (value & 0xFF) ? "a state the maps' scripts turn off again; ours decide it at home"
                                        : "witnessed progress only adds");
            }
            return;
        }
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
        if (witnessed && (value & 0xFF) && world::boss_defeat_flag(id)) note_boss_brought(id, from_run);
        call_set_flag(efm, id, value & 0xFF);
        if (value & 0xFF) set_home_needs(efm, id);
    }
    if (g_cur_event && g_mirroring_events.size() < 4096) g_mirroring_events.insert(g_cur_event);
    if (const char* name = world::world_event_name(id)) {
        LOG_INFO("[coop] World event in the host's world (flag %d %s%s%s): %s in our own world too", id,
                 (value & 0xFF) ? "on" : "off", witnessed ? ", from " : "", witnessed ? from : "", name);
    } else if ((value & 0xFF) && world::npc_death_flag(id, nullptr, nullptr)) {
        LOG_INFO("[coop] An NPC died in the host's world (flag %d%s%s): dead in our own world too, their other states "
                 "cleared", id, witnessed ? ", from " : "", witnessed ? from : "");
    } else if (witnessed && (world::world_progress_flag(id) || (id >= 1000 && id <= 1999))) {
        static int lines = 0;
        if (++lines <= 120) {
            LOG_INFO("[coop] Witnessed in the host's world (flag %d %s, from %s%s): in our own world too", id,
                     (value & 0xFF) ? "on" : "off", from, id < 2000 ? ", an NPC's step on the same step at home" : "");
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

bool gauge_boss(int entity);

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
// flag was off when the event ended: not a boss the host's world had killed before we came) goes home as well, and so
// does other world progress our game saw end here (goes_home_witnessed: the Catacombs' lever wall 11300900, xplay15b).
void mirror_event_done(uintptr_t ev, bool was_on) {
    const int flag = event_done_flag(ev);
    if (flag < 0) return;
    const bool mirrored = g_mirroring_events.erase(ev) != 0;
    // The end of a run another player's game started comes home only as progress (after_set_flag): not a state the
    // maps' scripts clear again (an event that others re-arm, 11010782).
    const bool witnessed =
        !was_on && world::goes_home_witnessed(flag) && !(taken_run(ev) && script_cleared_flag(flag));
    // A step of an NPC's that did not line up was not taken home: the event stays undone there, so its step can
    // still come at home.
    if (g_unaligned_events.erase(ev) != 0 && !witnessed) return;
    if ((!mirrored && !witnessed) || g_hold_runs) return;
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
                 !witnessed || mirrored          ? ""
                 : world::boss_defeat_flag(flag) ? " (a boss we saw die)"
                                                 : " (world progress we saw)");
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
    if (!g_taken_runs.empty()) g_taken_runs.erase(ev);  // the next run says whose it is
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

// ---------------------------------------------------------------- a join keeps its summon type through the rise
// PTDE's rules.cpp has the full account (2026-12-04, a PTDE guest's group invasion stood at join step 2 for two
// minutes). The event script's ResetSummonParam (0x48FC00; PTDE 0xD5EB80) clears the temporary summon type (Lua events
// +0x318; PTDE +0x1D8) and the summon type (GameMan+0xCC0 through its setter 0x2CAD10), which picks the join's arrival
// script when the join moves to step 3 (0x50E8F0 -> 0x4869A0; PTDE step 2). AliveMotion_End calls it as the rise after
// a load (6950) ends without a party; a group's guest knocks right after its trip home, before that rise has begun, so
// the reset could take the type of a join already under way and leave it with no arrival script. A join that has not
// run its arrival script yet (session joining or joined, step below 3) keeps its type; the temporary one is cleared as
// the game does.
namespace {
constexpr uintptr_t kResetSummonParam = 0x48FC00;  // PTDE 0x00D5EB80 (rcx = Lua events)
constexpr uintptr_t kLuaEventsTempSummon = 0x318;  // PTDE 0x1D8
constexpr int kStepArrivalScript = 3;              // PTDE 2
using ResetSummonFn = void (*)(uintptr_t events);
ResetSummonFn g_reset_summon_orig = nullptr;

void hk_reset_summon_param(uintptr_t events) {
    const int state = game::session_state();
    const int step = game::join_step();
    const uintptr_t gm = game::game_man();
    const int type = gm ? *ptr<int>(gm + game::kGmJoinType) : 0;
    if ((state == 4 || state == 6) && step < kStepArrivalScript && type != 0) {
        if (events) *ptr<int>(events + kLuaEventsTempSummon) = 0;
        LOG_INFO("[coop] The rise after our last load ended as this join began (session state %d, join step %d): the "
                 "join keeps its summon type %d for its arrival",
                 state, step, type);
        return;
    }
    g_reset_summon_orig(events);
}
}  // namespace

bool install_reset_summon_param() {
    // mov dword ptr [rcx+318h],0 ; xor ecx,ecx ; jmp 0x2CAD10 (the summon type's setter)
    static const uint8_t k[17] = {0xC7, 0x81, 0x18, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00,
                                  0x00, 0x33, 0xC9, 0xE9, 0xFF, 0xB0, 0xE3, 0xFF};
    g_reset_summon_orig = reinterpret_cast<ResetSummonFn>(
        detour(kResetSummonParam, k, sizeof(k), reinterpret_cast<void*>(&hk_reset_summon_param)));
    return hooked(g_reset_summon_orig != nullptr, kResetSummonParam);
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
// The warp list (0x1A325C0, 21 entries {flag, bonfire object, text}; PTDE's 0x12DE888 has the first 20, the same, and
// the 21st, {220, 1301962, 2020}, is Remastered's own Catacombs bonfire at Vamos's forge): an entry is offered while
// its flag (200-220) is on in the world's store (0x6ED740 builds the list, 0x6ED260 counts it; PTDE 0xC40A50,
// 0xC406D0). A rest sets it (straight into the store, past the flag hooks), so these flags tell where the player of
// that world has rested. A guest's store has the host's from the join on, plus the guest's own rests there.
constexpr uintptr_t kWarpList = 0x1A325C0;  // PTDE 0x012DE888
}  // namespace

// Up to 2026-12-04 20: a guest's warp list showed the Vamos bonfire by the guest's own flag 220, not the host's, and
// a host refused a guest's travel there (warp_destination). kHostWorld.warps bit 20 is that entry (the Remastered
// build clears it toward PTDE, crossplay.cpp).
constexpr int kWarpEntries = 21;
const uintptr_t kRetWarpList = 0x6ED7F0;   // PTDE 0x00C40A5F (call 0x6ED7EB in 0x6ED740, through the wrapper 0x4F57A0)
const uintptr_t kRetWarpCount = 0x6ED296;  // PTDE 0x00C406F2 (call 0x6ED291 in 0x6ED260)
constexpr int kFlagLordvessel = 710;  // the player owns the Lordvessel (common event 710): the bonfire menu's Warp
constexpr int kFlagWarpSpot = 717;    // the Warp row of a place that travels without it (common event 717)
// A guest: what the host's world has, as the host reports it (kHostWorld; unknown from a 1.1.0 host).
bool g_host_world_known = false;
bool g_host_lordvessel = false;
uint32_t g_host_warps = 0;

struct WarpEntry {
    int32_t flag;
    int32_t bonfire;
    int32_t text;
};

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
// originals, for the others' requests: below) keep PTDE's one-argument form through small adapters.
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

using IntStdFn = void (*)(int);  // PTDE void(__stdcall*)(int)
IntStdFn g_bonfire_warp_orig = nullptr;
IntStdFn g_bonfire_lit_orig = nullptr;
void (*g_bonfire_warp_fn)(int bonfire) = nullptr;
void (*g_bonfire_lit_fn)(int bonfire) = nullptr;
void (*g_bonfire_kindle_fn)(int bonfire) = nullptr;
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

constexpr int kDisasterEnd = 735;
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
struct InvaderLever {
    int objact;
    int event;
};
const InvaderLever kInvaderLevers[2] = {{11020202, 11600200}, {11600203, 11600200}};
namespace {
constexpr uintptr_t kObjActRecord = 0x38C;      // in the Lua event system: +0 0 = executed by our player this frame,
                                                // +4 the id (PTDE +0x22C / +0x230)
constexpr uintptr_t kObjActTestVtable = 0x13FFD58;  // PTDE 0x011DE238
constexpr uintptr_t kObjActTest = 0x7E7460;         // PTDE 0x00BB2D80
using CondTestFn = void (*)(uint8_t* cond, float dt, uint8_t* event);
}  // namespace
void (*g_lever_listener)(int objact) = nullptr;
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

// The player of a run another player's game started (+0x58, kEventPlayer): 10001 + that player's slot (chr+0x570,
// kChrSlot), and a session has up to players::kMaxPlayers players (MaxPlayers), slots 0..63. 10000 is ours. Until now
// the checks here stopped at 10010 (slot 9, from before 64 players): a run from a later slot was taken anywhere,
// without the map test.
constexpr int kFirstRemotePlayer = 10001, kLastRemotePlayer = 10000 + players::kMaxPlayers;
bool remote_run_player(int by) { return by >= kFirstRemotePlayer && by <= kLastRemotePlayer; }
constexpr uint32_t kSlotsEnd = players::kMaxPlayers;  // a player's slot is below it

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
    if (!remote_run_player(by)) return;
    if (static_cast<uint32_t>(by) == who && *ptr<uint16_t>(pc) == at) return;  // the packet changed nothing
    const int id = *ptr<int>(e + kEventId);
    const int map = event_map(id);
    if (map == -1) {
        note_taken_run(e, type, who);  // not a map's event: taken wherever its player is
        return;
    }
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
        note_taken_run(e, type, who);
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
        note_taken_run(e, type, who);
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
    if (!g_taken_runs.empty()) g_taken_runs.erase(ev);  // our own run of the event: what it writes is ours again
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
    if (!read32(ev + kEventPlayer, &by) || !remote_run_player(static_cast<int>(by))) return true;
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
constexpr uint32_t kDrivenLiftMap = 0x0E010000;  // event_map of each of them
}  // namespace

bool g_lift_ours = false;         // our game moves it (g_lift_someone: some game does)
uintptr_t g_lift_driver_chr = 0;  // that game's player's character here, when it is another game's

// A run our copy could not take yet (it was still finishing the last trip).
struct HeldRun {
    int event = 0;
    uint32_t wait = 0;    // the wait that run passed (the sender's wait field)
    uint16_t groups = 0;  // its word
    ULONGLONG at = 0;     // 0: none
};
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
    if (g_lift_driver_chr && read32(g_lift_driver_chr + kChrSlot, &slot) && slot < kSlotsEnd) {
        *ptr<uint32_t>(ev + kEventPlayer) = 10001 + slot;
        if (g_taken_runs.size() < 4096) g_taken_runs.insert(ev);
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
    if (read32(chr + kChrSlot, &slot) && slot < kSlotsEnd && chr_by_entity(10001 + static_cast<int>(slot)) == chr) {
        return 10001 + static_cast<int>(slot);
    }
    for (int e = kFirstRemotePlayer; e <= kLastRemotePlayer; ++e) {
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

// Firelink's lift and New Londo's (kCrossLifts) run in every co-op game as in single player. After a trip Firelink's
// waits for "the player" to be off its cars ("IF Outside Area" of 10000, lines 22-23 and 29-30) before it listens
// again. Each game's copy tests its own player there, and the run of that wait reaches the other games, whose copies
// take it at the same wait (the sync receiver 0x7CA4C0, PTDE 0xBC4000): the host standing elsewhere let the guest's
// copy go on while the guest still stood on the car, the guest's copy restarted, found the guest on the car and called
// it again, and the lift went up and down every 22 s for as long as anyone stood on it, alone or together (xplay14,
// 2026-12-03). Alone, the lift waits until the player steps off; New Londo's lift, the other one the game keeps from
// multiplayer, waits for every player ("IF All Players In/Outside Area", 3[07]). That wait now waits for every other
// player whose character is here as well, as invader_lift_test does for the invaders: one rider off no longer sends it
// back under the others.
void rider_lift_test(uint8_t* cond, uint8_t* event) {
    if (!seamless_rules() || g_remote.empty()) return;
    if (cond[kRegionMode] != 0 || cond[kRegionWanted] != 0 ||
        *reinterpret_cast<int32_t*>(cond + kRegionEntity) != 10000 || !(cond[kCondResult] & 1)) {
        return;  // only an "outside" test our own player passes
    }
    const int id = event_id_of(event);
    bool lift = false;
    for (const CrossLift& l : kCrossLifts) lift = lift || l.event == id;
    if (!lift) return;
    const int area = *reinterpret_cast<int32_t*>(cond + kRegionArea);
    for (const RemotePlayer& r : g_remote) {
        if (!r.known || !r.chr) continue;
        uint32_t hp = 0;
        if (!read32(r.chr + kChrHp, &hp) || static_cast<int>(hp) <= 0) continue;
        const int pe = player_entity(r.chr);
        if (!pe || !chr_in_region(pe, area)) continue;
        cond[kCondResult] &= 0xFE;  // another player is still on it: not yet
        static ULONGLONG last = 0;
        const ULONGLONG t = GetTickCount64();
        if (t - last > 10000) {
            last = t;
            LOG_INFO("[coop] Lift %d: another player's character %p is still in area %d: it waits for every player "
                     "to be off", id, reinterpret_cast<void*>(r.chr), area);
        }
        return;
    }
}

void hk_region_side_test(uint8_t* cond, float dt, uint8_t* event) {
    game_fn<CondTestFn>(kRegionSideTest)(cond, dt, event);
    if (cond && event && lift_rules()) invader_lift_test(cond, event);
    if (cond && event && lift_rules()) rider_lift_test(cond, event);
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
        if (!read32(r.chr + kChrSlot, &slot) || slot >= kSlotsEnd || !read32(r.chr + kChrHp, &hp) ||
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
// The first part's hooks, in the order PTDE's install() puts them in (install() below calls this where PTDE
// installs the first of them); returns the number that failed.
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
    failed += install_one("a join keeps its summon type through the rise", install_reset_summon_param());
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

namespace coop::rules {

using namespace detail;

namespace {

// Addresses in log lines (PTDE printed 32-bit ones with %08X).
inline unsigned long long hx(uintptr_t v) { return static_cast<unsigned long long>(v); }

// The map the local player is in. PTDE reads it from the player (game::map_id, PlayerIns+0x444); game.cpp has not
// found that field on Remastered yet (-1), and until it does the map WorldRes is in stands for it (world_map(), the
// same map but for the frames of an in-place map switch).
int world_map_now();
int here_map() {
    const int map = game::map_id();
    return map != -1 ? map : world_map_now();
}

// ---------------------------------------------------------------- a cutscene that leaves the map takes everyone
// Play Cutscene and Warp Player (EMEVD 2002[04], case 0xBC0356) plays a cutscene for one player and moves them;
// every use in PTDE names "the player" (10000) of the event, the one whose game ran it. When another player's game
// ran the event first, the network hands it on (FrpgEmkEventIns, 0xBC4000) with "the player" set to that
// player's character (type 1: 10001 + its slot) or to whatever entity that game sent (type 2), and from the
// instruction that game had reached. The Undead Asylum's crow (event 11810000) took the guest to Firelink Shrine
// and left the host behind twice: the host's game marked the Asylum as left and moved its respawn, but never
// warped (2026-10-12 and 2026-10-13 tests; the redirect below never ran on the host). So a cutscene that moves
// our own player into another map is announced: once we are there, every other player is warped after us
// (session, kCutFollow). One set off by another player's character is still turned onto ours. A warp inside the
// same map (the Seath capture, Anor Londo) moves only the player who set it off.
// Remastered: the 2002[04] case is in the 2002 handler 0x7D29A0; its instruction's entity goes through the event's
// entity resolve (0x7C9910(event+0x50, id), which also turns 10000 into the event's player, as PTDE's
// `cmp eax,2710h ; jne ; mov eax,[esi+44h]` did) and the mid-hook runs right after it: rax = the entity, r14d the
// cutscene, ebp the playback method, esi the point, bl the area and dil the block (the request's map is built from
// them at 0x7D2B62).
constexpr uintptr_t kCutWarpSite = 0x7D2B58;  // PTDE 0xBC0378: xor ecx,ecx ; mov [rsp+38h],eax
constexpr int kLocalPlayerEntity = 10000;
void (*g_cutscene_fn)(int map, int point) = nullptr;

// The request itself (0xD75190, eax = player entity, stdcall(cutscene, method, map, point, 0, 0)) first looks the
// arrival point up (0xD6C490: eax = point, edi = position out, stdcall(rotation out) -> al): a point of a map whose
// data is not loaded is not found, and then neither the cutscene nor the warp happens. The crow's arrival map is
// loaded next to the Undead Asylum only while the player stands on the Asylum's two floors that connect to it
// (m18_01 ConnectCollision h0054B1 / h0099B1 -> m10_02: the roof and the demon's arena). The guest stood there,
// so its game found the point; the host, a few steps back, did not, three tests running (2026-10-13). The
// synced event reached the host's game at the same moment as the guest's own (event sync, 0xBC4000).
// When the lookup fails for such a cutscene of our own player, the map is loaded the way a connecting floor
// loads it (WorldBlockRes +0x61, see below) and the request is made again once its point is there. The crow's
// flight (the event's first cutscene, 40 s) is still playing then, so the arrival cutscene follows it as in the
// game that set it off, and its end moves us into the map in place (0xEE21F0 -> 0xDE36E0) with the event's
// following instructions (the crow: respawn at Firelink's bonfire). If the map cannot be loaded the session
// takes us there with a loading screen once our cutscene is over (take_failed_cutscene).
// Remastered: the request is 0x48B7B0(Lua events, cutscene, method, int* map, point, 0, 0, player) and its lookup
// 0x3CF3D0(rcx FieldArea, edx point) returns the point's region (its position at +0x10), 0 when not found.
constexpr uintptr_t kPointLookupSite = 0x48B8A2;  // PTDE 0xD751D2: call 0xD6C490 in 0xD75190
constexpr uintptr_t kPointLookup = 0x3CF3D0;      // PTDE 0xD6C490
constexpr uintptr_t kCutsceneRequest = 0x48B7B0;  // PTDE 0xD75190
struct CutCheck {
    bool active = false;
    bool retry = false;  // our own request, made again once the map was loaded
    int map = -1;
    int point = -1;
    int cutscene = -1;
    int method = 0;
} g_cut_check;
struct CutFailed {
    bool pending = false;
    int map = -1;
    int point = -1;
} g_cut_failed;

// Maps load in blocks (one per map: m10_02 is area 10 block 2). FieldArea ([0x1378520], which the point lookup
// needs too) +4 = WorldRes: +0x10 the block infos (0x3C each, map id at +4), +0x7E0 the number of blocks, +0x7E4
// their WorldBlockRes (0x170 each, same order), +0x7E8 the map we are in, +0x7F0 the in-place switch target.
// Every frame WorldRes's update (0xDD9E30) marks the wanted blocks (+0x62: ours, the previous one while we are
// near it, the switch target, and the blocks whose +0x61 is set, which it clears again); 0xDDB350 adds the blocks
// a connecting floor under the player names (their group masks) and the block loads (+0x68: 0 none .. 7 in use;
// 0xDDE930), its area first. A block wanted by nobody is unloaded two frames later.
// Remastered (WorldRes update 0x3E0850): FieldArea +0x10 = WorldRes; +0x20 the block infos (0x70 each, map id at +8,
// read by 0xD7630), +0xE68 the count, +0xE70 the WorldBlockRes (0x270 each), +0xE78 our map, +0xE80 the switch
// target; WorldBlockRes +0x71 want once, +0x72 wanted, +0x78 the state (7 in use).
constexpr uintptr_t kFieldAreaVar = 0x1C7A058;  // PTDE 0x01378520
constexpr uintptr_t kFaWorldRes = 0x10;         // PTDE 0x4
constexpr uintptr_t kWrBlockInfos = 0x20;       // PTDE 0x10
constexpr uintptr_t kBlockInfoSize = 0x70;      // PTDE 0x3C
constexpr uintptr_t kBlockInfoMap = 0x8;        // PTDE 0x4
constexpr uintptr_t kWrBlockCount = 0xE68;      // PTDE 0x7E0
constexpr uintptr_t kWrBlockRes = 0xE70;        // PTDE 0x7E4
constexpr uintptr_t kWrCurrentMap = 0xE78;      // PTDE 0x7E8
constexpr uintptr_t kBlockResSize = 0x270;      // PTDE 0x170
constexpr uintptr_t kBrWantOnce = 0x71;         // PTDE 0x61
constexpr uintptr_t kBrState = 0x78;            // PTDE 0x68
constexpr uint32_t kBlockInUse = 7;

constexpr uintptr_t kFieldAreaVtable = 0x13387C8;  // PTDE 0x011910DC: set by its constructor (0x3CB3F0), which also
                                                   // fills kFieldAreaVar
uintptr_t world_res() {
    uintptr_t fa = 0, vt = 0, wr = 0;
    if (!read_ptr(va(kFieldAreaVar), &fa) || !fa || !read_ptr(fa, &vt) || vt != va(kFieldAreaVtable) ||
        !read_ptr(fa + kFaWorldRes, &wr)) {
        return 0;
    }
    return wr;
}

int world_map_now() {
    uint32_t map = 0;
    const uintptr_t wr = world_res();
    if (!wr || !read32(wr + kWrCurrentMap, &map)) return -1;
    return static_cast<int>(map);
}

// The index of `map`'s block, -1 when this world has none.
int map_block(uintptr_t wr, int map) {
    uint32_t n = 0;
    uintptr_t infos = 0;
    if (!wr || !read32(wr + kWrBlockCount, &n) || n == 0 || n > 64 || !read_ptr(wr + kWrBlockInfos, &infos) || !infos) {
        return -1;
    }
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t id = 0;
        if (read32(infos + i * kBlockInfoSize + kBlockInfoMap, &id) && static_cast<int>(id) == map) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

uintptr_t block_res(uintptr_t wr, int index) {
    uintptr_t res = 0;
    if (!wr || index < 0 || !read_ptr(wr + kWrBlockRes, &res) || !res) return 0;
    return res + static_cast<uintptr_t>(index) * kBlockResSize;
}

// Asks for the block this frame, as a connecting floor would.
void want_block(uintptr_t wr, int index) {
    const uintptr_t res = block_res(wr, index);
    if (!res) return;
    const uint8_t one = 1;
    write(res + kBrWantOnce, &one, 1);
}

int block_state(uintptr_t wr, int index) {
    uint32_t state = 0;
    const uintptr_t res = block_res(wr, index);
    if (!res || !read32(res + kBrState, &state)) return -1;
    return static_cast<int>(state);
}

// The floor a character stands on (chr+0x29C, a HitIns) if its block is loaded and in use, else 0 with the reason. The
// pointer outlives its block's unload (world.cpp's param row guard met one after a map change), so the block is
// checked every time.
// Remastered: the floor is chr+0x370 (set by 0x326B50) and a HitIns's block the signed byte at +0x1B (PTDE +0xF).
constexpr uintptr_t kChrFloor = 0x370;            // PTDE 0x29C
constexpr uintptr_t kHitBlock = 0x1B;             // PTDE 0xF
constexpr uintptr_t kHitInsVtable = 0x133C058;    // PTDE 0x01192494
uintptr_t loaded_floor(uintptr_t chr, const char** why) {
    uintptr_t hit = 0, vt = 0;
    uint32_t n = 0;
    uint8_t block = 0xFF;
    const uintptr_t wr = world_res();
    if (!read_ptr(chr + kChrFloor, &hit) || !hit) {
        *why = "no floor under them";
    } else if (!read_ptr(hit, &vt) || vt != va(kHitInsVtable) || !read8(hit + kHitBlock, &block)) {
        *why = "their floor is not a collision";
    } else if (!wr || !read32(wr + kWrBlockCount, &n) || static_cast<int8_t>(block) < 0 ||
               static_cast<uint32_t>(static_cast<int8_t>(block)) >= n) {
        *why = "their floor's block is unknown";
    } else if (block_state(wr, static_cast<int8_t>(block)) != static_cast<int>(kBlockInUse)) {
        *why = "their floor's block is not loaded here";
    } else {
        return hit;
    }
    return 0;
}

// The ground under a character, as its physics last found it: [[chr+0x28]+0x1C] (the character's physics control)
// +0x1C8, with its kind at +0x1B8 (0xEBD260 sets both from a ground contact; 0xEC3970 clears them). The character's
// update (0xE80A00) asks that object every frame (0xE68510: its vtable +8, then its material through the handle at
// +8). The game never clears the pointer when the collision is unloaded: its own characters are never where the map
// is not loaded. A co-op player's copy is: it stays in our game while we walk on and its block unloads, its physics
// finds no ground there, and the pointer it keeps is a destroyed HitIns whose vtable is the base class's, with the
// runtime's "pure virtual function call" in that slot (R6025; 2026-11-13, an invader who followed two players out of
// Blighttown: the copy of one of them, 6 s after its block went). Before that call: a HitIns of a block that is not
// in use here, an object whose slot is the pure call, or one that cannot be read, is forgotten as 0xEC3970 forgets
// it. The physics sets it again on the next ground contact.
// Remastered: [[chr+0x68]+0x28] +0x1E8, kind +0x1D8 (cleared by 0x2BAF10); the ask is 0x32FD30(rcx chr), called from
// the character's update (ChrIns vtable slot 19, 0x31FCA0), and it calls the object's vtable +0x10.
constexpr uintptr_t kGroundAskCall = 0x31FD18;  // PTDE 0xE80A75: call 0xE68510, edi = the character (here rcx)
constexpr uintptr_t kGroundAsk = 0x32FD30;      // PTDE 0xE68510
constexpr uintptr_t kPureCall = 0x10E595A;      // PTDE 0x00ABD262
constexpr uintptr_t kChrCtrl = 0x68, kCtrlPhysics = 0x28;              // PTDE 0x28 / 0x1C
constexpr uintptr_t kCtrlGround = 0x1E8, kCtrlGroundKind = 0x1D8;      // PTDE 0x1C8 / 0x1B8
constexpr uintptr_t kGroundAskSlot = 0x10;                             // PTDE 8 (the vtable's second function)
// The character's floor (kChrFloor, chr+0x370, set by 0x326B50) is the same map hit. A copy that keeps it after its
// ground is forgotten here gives a destroyed object to every reader of the floor: PlayerIns::update's param row
// (world.cpp param_row) read it 77 ms after "it was destroyed" (2026-12-02 cross-play, a PTDE guest's copy of the
// Remastered host: a handled fault). So the floor is forgotten with the ground (0, no floor until the next one, as
// param_row leaves another player's), and param_row skips it with no read. Our own floor is left, as param_row
// leaves it (PTDE the same).
volatile long g_ground_forgotten = 0;
using ChrAskFn = uintptr_t (*)(uintptr_t chr, uintptr_t rdx, uintptr_t r8, uintptr_t r9);
ChrAskFn g_ground_ask = nullptr;

// Every ground object's vtable is in the game's image. A destroyed one's first word can be anything else: 0 once its
// memory was cleared (a Remastered host, 2026-12-02 cross-play test 10: the vtable read as 0, and reading its slot
// faulted at 0x10). Such a word is not read as a vtable: the object was destroyed.
bool in_game_image(uintptr_t p) {
    static const uintptr_t size = [] {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image());
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(image() + dos->e_lfanew);
        return static_cast<uintptr_t>(nt->OptionalHeader.SizeOfImage);
    }();
    return p >= image() && p - image() < size;
}

void ground_guard(uintptr_t chr) {
    uintptr_t mods = 0, ctrl = 0, obj = 0, vt = 0, fn = 0;
    uint32_t n = 0;
    if (!read_ptr(chr + kChrCtrl, &mods) || !mods || !read_ptr(mods + kCtrlPhysics, &ctrl) || !ctrl ||
        !read_ptr(ctrl + kCtrlGround, &obj) || !obj) {
        return;
    }
    const char* why = nullptr;
    uint8_t block = 0xFF;
    if (!read_ptr(obj, &vt)) {
        why = "it cannot be read";
    } else if (vt == va(kHitInsVtable)) {
        const uintptr_t wr = world_res();
        if (!read8(obj + kHitBlock, &block) || !wr || !read32(wr + kWrBlockCount, &n) ||
            static_cast<int8_t>(block) < 0 || static_cast<uint32_t>(static_cast<int8_t>(block)) >= n ||
            block_state(wr, static_cast<int8_t>(block)) != static_cast<int>(kBlockInUse)) {
            why = "its block is not loaded here";
        }
    } else if (!in_game_image(vt) || !read_ptr(vt + kGroundAskSlot, &fn) || fn == va(kPureCall)) {
        why = "it was destroyed";
    }
    if (!why) return;
    const uintptr_t none = 0;
    const int32_t no_kind = -1;
    write(ctrl + kCtrlGround, &none, sizeof(none));
    write(ctrl + kCtrlGroundKind, &no_kind, sizeof(no_kind));
    uintptr_t floor = 0;
    if (chr != game::player() && read_ptr(chr + kChrFloor, &floor) && floor == obj) {
        write(chr + kChrFloor, &none, sizeof(none));
    }
    if (InterlockedIncrement(&g_ground_forgotten) <= 20) {
        LOG_INFO("[coop] Character %llX: the ground its physics last stood on (%llX, block %d) is forgotten: %s", hx(chr),
                 hx(obj), static_cast<int>(static_cast<int8_t>(block)), why);
    }
}

// PTDE's naked hk_ground_ask kept every register; on x64 the call's arguments are all the ask takes (rcx), and the
// other three argument registers are passed on as they came.
uintptr_t hk_ground_ask(uintptr_t chr, uintptr_t rdx, uintptr_t r8, uintptr_t r9) {
    ground_guard(chr);
    return g_ground_ask(chr, rdx, r8, r9);
}

bool install_ground_guard() {
    uintptr_t old = 0;
    if (!redirect_call(kGroundAskCall, kGroundAsk, reinterpret_cast<const void*>(&hk_ground_ask), &old)) return false;
    g_ground_ask = reinterpret_cast<ChrAskFn>(old);
    return true;
}

// Health our character loses to its lasting effects (poison, toxic, bleeding out, lava, a curse's drain): the
// SpEffects' change every tick (0xE72E20, eax = the character) sets the health through this one call of 0xE688E0
// (stdcall(chr, hp)). The points it takes from the local player are added up, so a reader can tell them from a hit
// (the Death Knell closes on a hit, and closed on every poison tick).
// Remastered: the tick is 0x32F480 (inside ChrIns vtable slot 28, 0x321410; Arxan splits its body, the call's bytes
// are checked), SetHP 0x322910(rcx chr, edx hp).
constexpr uintptr_t kTickHpCall = 0x32F58F;  // PTDE 0xE72EF4: call 0xE688E0
constexpr uintptr_t kTickSetHp = 0x322910;   // PTDE 0xE688E0
volatile long g_tick_loss = 0;
using TickSetHpFn = uintptr_t (*)(uintptr_t chr, int hp, uintptr_t r8, uintptr_t r9);
TickSetHpFn g_set_hp_fn = nullptr;

void note_tick_hp(uintptr_t chr, int hp) {
    if (!chr || chr != game::player()) return;
    int32_t have = 0;
    if (!read(chr + kChrHp, &have)) return;
    if (hp < 0) hp = 0;
    if (hp >= have) return;
    if (InterlockedExchangeAdd(&g_tick_loss, have - hp) == 0) {
        LOG_INFO("[coop] Our health lost to a lasting effect's tick is counted from here on (first: %d points)", have - hp);
    }
}

uintptr_t hk_tick_hp(uintptr_t chr, int hp, uintptr_t r8, uintptr_t r9) {
    note_tick_hp(chr, hp);
    return g_set_hp_fn(chr, hp, r8, r9);
}

bool install_tick_loss() {
    uintptr_t old = 0;
    if (!redirect_call(kTickHpCall, kTickSetHp, reinterpret_cast<const void*>(&hk_tick_hp), &old)) return false;
    g_set_hp_fn = reinterpret_cast<TickSetHpFn>(old);
    return true;
}

// The floor under a character, found as the game finds the local player's when it has none (0xDE8280): a shape cast
// in the physics world ([0x137D5DC]+0x14, filter 0x28) from 0.5 m above its physics position straight down for 0.5 m
// into an hkpAllCdPointCollector, the contacts sorted (0x7E0FA0), and the first whose body's owner belongs to a
// HitIns. Another player's character in a block our game loaded for the spectating view never touched that block's
// collision and so never had a floor there (2026-11-04: their map loaded in 0.3 s, and "no floor under them" all
// along): the view finds it this way (1.5.0).
// Remastered (the finder 0x3CEC40): the world is [0x1C74870]+0x28; the cast 0x2B1490(world, collector, filter, &start,
// &dir, float length) -> al; the collector's contacts are read with the game's own accessors, as the finder reads them
// (0x2B1600 the count, 0x2B1610 a contact's body, 0x2B1840 the body's owner: +8 word 0 and +0x10 the HitIns); the
// start is the character's position (0x321B70) + 0.5 m. The collector is freed inline there (0x3CEDE7): its buffer goes
// back to the allocator 0x8E00E0 when it grew out of the eight inline contacts.
constexpr uintptr_t kPhysWorldVar = 0x1C74870;        // PTDE 0x0137D5DC
constexpr uintptr_t kPhysWorld = 0x28;                // PTDE 0x14
constexpr uintptr_t kShapeCast = 0x2B1490;            // PTDE 0x00ECC030
constexpr uintptr_t kCollectorSort = 0x879890;        // PTDE 0x007E0FA0
constexpr uintptr_t kCollectorCount = 0x2B1600;       // PTDE: the collector's +0x14 read in place
constexpr uintptr_t kCollectorBody = 0x2B1610;        // PTDE: hkpRootCdPoint +0x20..+0x28 read in place
constexpr uintptr_t kBodyOwner = 0x2B1840;            // PTDE: the collidable's +0x10 / +0x18 read in place
constexpr uintptr_t kHeapAllocator = 0x8E00E0;        // PTDE 0x00456AA0 (the free, inlined here)
constexpr uintptr_t kAllCdPointCollectorVt = 0x12F4580;  // PTDE 0x01126630
constexpr uintptr_t kChrPosition = 0x321B70;          // (chr, float* out) -> out; PTDE read [[chr+0x28]+0x1C]+0x10
constexpr uintptr_t kSetFloorFn = 0x326B50;           // PTDE 0x00E6E580: (rcx chr, rdx floor)

struct alignas(16) CastCollector {
    uintptr_t vt;
    float early_out;
    uint32_t pad;
    uintptr_t data;      // the contacts (0x40 each)
    int32_t size;
    uint32_t cap;        // 0x80000008: eight inline, not to be freed
    uint8_t inline_hits[8 * 0x40];
};
static_assert(sizeof(CastCollector) == 0x220, "hkpAllCdPointCollector as 0x3CEC40 lays it out");
alignas(16) CastCollector g_cast;
alignas(16) float g_cast_start[4];
alignas(16) float g_cast_dir[4] = {0.0f, -1.0f, 0.0f, 0.0f};

using ShapeCastFn = bool (*)(uintptr_t world, CastCollector* coll, int filter, const float* start, const float* dir,
                             float length);
using CollectorFn = uintptr_t (*)(CastCollector* coll);
using CollectorBodyFn = uintptr_t (*)(uintptr_t world, CastCollector* coll, int i, const float* start, const float* dir,
                                      void*, void*, void*, void*);
using BodyOwnerFn = uintptr_t (*)(uintptr_t body);
using AllocatorFn = uintptr_t (*)();
using AllocatorFreeFn = void (*)(uintptr_t alloc, uintptr_t buf, uint32_t bytes);
using ChrPositionFn = float* (*)(uintptr_t chr, float* out);

uintptr_t cast_hit_floor(uintptr_t world, int i) {
    const uintptr_t body = reinterpret_cast<CollectorBodyFn>(va(kCollectorBody))(world, &g_cast, i, g_cast_start,
                                                                                    g_cast_dir, nullptr, nullptr,
                                                                                    nullptr, nullptr);
    if (!body) return 0;
    const uintptr_t ud = reinterpret_cast<BodyOwnerFn>(va(kBodyOwner))(body);
    uint16_t kind = 0xFFFF;
    uintptr_t hit = 0;
    if (!ud || !read(ud + 8, &kind) || kind != 0 || !read_ptr(ud + 0x10, &hit)) return 0;
    return hit;
}

// The cast from g_cast_start (0.5 m above the point already): the floor it finds, 0 none.
uintptr_t floor_cast_from_start() {
    uintptr_t pw = 0, world = 0;
    if (!read_ptr(va(kPhysWorldVar), &pw) || !pw || !read_ptr(pw + kPhysWorld, &world) || !world) return 0;
    uintptr_t found = 0;
    __try {
        std::memset(&g_cast, 0, sizeof(g_cast));
        g_cast.vt = va(kAllCdPointCollectorVt);
        g_cast.early_out = 3.402823e38f;
        g_cast.data = reinterpret_cast<uintptr_t>(g_cast.inline_hits);
        g_cast.cap = 0x80000008;
        if (reinterpret_cast<ShapeCastFn>(va(kShapeCast))(world, &g_cast, 0x28, g_cast_start, g_cast_dir, 0.5f)) {
            reinterpret_cast<CollectorFn>(va(kCollectorSort))(&g_cast);
            const int n = static_cast<int>(reinterpret_cast<CollectorFn>(va(kCollectorCount))(&g_cast));
            for (int i = 0; i < n && i < 64 && !found; ++i) found = cast_hit_floor(world, i);
        }
        // The free, as 0x3CEDE7 does it: a buffer the collector grew into goes back to the allocator.
        g_cast.vt = va(kAllCdPointCollectorVt);
        const uintptr_t alloc = reinterpret_cast<AllocatorFn>(va(kHeapAllocator))();
        g_cast.size = 0;
        if (static_cast<int32_t>(g_cast.cap) >= 0 && alloc) {
            uintptr_t avt = 0, free_fn = 0;
            if (read_ptr(alloc, &avt) && read_ptr(avt + 0x20, &free_fn) && free_fn) {
                reinterpret_cast<AllocatorFreeFn>(free_fn)(alloc, g_cast.data, (g_cast.cap & 0x3FFFFFFF) << 6);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return found;
}

// From a character's physics position (its fourth word as the game's own cast takes it).
uintptr_t floor_cast(uintptr_t chr) {
    alignas(16) float pos[4] = {};
    __try {
        const float* p = reinterpret_cast<ChrPositionFn>(va(kChrPosition))(chr, pos);
        std::memcpy(g_cast_start, p, 16);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    g_cast_start[1] += 0.5f;
    return floor_cast_from_start();
}

// Every block's collisions (HitIns, 0x84 bytes each, built in place by 0xDD64F0 from the map file's collision parts in
// their order): the collision manager [0x137D6B8] +0x24 holds one 0x68-byte entry per block, in WorldRes's order (the
// draw and streaming masks are written to it by block index, 0xDE2C60 and 0xDE7C30), with the count at +0x3C and the
// collisions at +0x40 (0xDD2EE0, 0xDD3EB0). The HitIns are there for as long as their block is in use, whether or
// not their shapes are in the physics world (+0x50/+0x68), and their +0xF is that block.
// Remastered (WorldHitManImp, vtable 0x133CDC0): [0x1C7A0B0] +0x30 the entries (0x98 each; +0x28 is a count, the
// game's own loop at 0x3CC240 reads [man+0x30] and steps 0x98), count +0x48, collisions
// +0x50; HitIns are 0xC8 bytes, their block at +0x1B.
constexpr uintptr_t kHitManVar = 0x1C7A0B0;  // PTDE 0x0137D6B8
constexpr uintptr_t kHitManBlocks = 0x30;    // PTDE 0x24
constexpr uintptr_t kHitBlockSize = 0x98;    // PTDE 0x68
constexpr uintptr_t kHitBlockCount = 0x48;   // PTDE 0x3C
constexpr uintptr_t kHitBlockArray = 0x50;   // PTDE 0x40
constexpr uintptr_t kHitInsSize = 0xC8;      // PTDE 0x84

// The block's collisions (array, count), false when the block is not in use here.
bool block_hits(int block, uintptr_t* array, uint32_t* count) {
    const uintptr_t wr = world_res();
    uint32_t n = 0;
    uintptr_t man = 0, blocks = 0;
    if (block < 0 || !wr || !read32(wr + kWrBlockCount, &n) || static_cast<uint32_t>(block) >= n ||
        block_state(wr, block) != static_cast<int>(kBlockInUse) || !read_ptr(va(kHitManVar), &man) || !man ||
        !read_ptr(man + kHitManBlocks, &blocks) || !blocks) {
        return false;
    }
    const uintptr_t entry = blocks + static_cast<uintptr_t>(block) * kHitBlockSize;
    return read32(entry + kHitBlockCount, count) && read_ptr(entry + kHitBlockArray, array) && *array &&
           *count > 0 && *count < 100000;
}

// A collision (HitIns) of a block in use here, else why not.
const char* floor_in_use(uintptr_t hit) {
    uintptr_t vt = 0;
    uint32_t n = 0;
    uint8_t block = 0xFF;
    const uintptr_t wr = world_res();
    if (!read_ptr(hit, &vt) || vt != va(kHitInsVtable) || !read8(hit + kHitBlock, &block)) return "it is no collision";
    if (!wr || !read32(wr + kWrBlockCount, &n) || static_cast<int8_t>(block) < 0 ||
        static_cast<uint32_t>(static_cast<int8_t>(block)) >= n ||
        block_state(wr, static_cast<int8_t>(block)) != static_cast<int>(kBlockInUse)) {
        return "its block is not in use here";
    }
    return nullptr;
}

// 0xD6C490 as the request calls it. Remastered: 0x3CF3D0(FieldArea, point) -> the point's region, 0 none.
using PointLookupFn = uintptr_t (*)(uintptr_t fa, int point, uintptr_t r8, uintptr_t r9);
uintptr_t g_point_lookup = 0;  // the original's address (redirect_call's old target; the function itself before that)
bool point_found(int point) {
    uintptr_t fa = 0, region = 0;
    if (!read_ptr(va(kFieldAreaVar), &fa) || !fa) return false;
    __try {
        region = reinterpret_cast<PointLookupFn>(g_point_lookup ? g_point_lookup : va(kPointLookup))(fa, point, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        region = 0;
    }
    return region != 0;
}

// 0xD75190 for our own player (the event's Play Cutscene and Warp Player). Remastered: 0x48B7B0(Lua events,
// cutscene, method, &map, point, 0, 0, player).
using CutsceneRequestFn = void (*)(uintptr_t lua, int cutscene, int method, const int* map, int point, int, int,
                                   int player);
void request_cutscene(int cutscene, int method, int map, int point) {
    uintptr_t lua = 0;
    if (!read_ptr(va(game::kLuaEventsVar), &lua) || !lua) {
        LOG_ERROR("[coop] The cutscene request for map %08X failed (no event system)", map);
        return;
    }
    __try {
        reinterpret_cast<CutsceneRequestFn>(va(kCutsceneRequest))(lua, cutscene, method, &map, point, 0, 0,
                                                                  kLocalPlayerEntity);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG_ERROR("[coop] The cutscene request for map %08X failed", map);
    }
}

// The cutscene manager ([0x1378490]) keeps up to four cutscenes from +0x28, 0x18 bytes each (0xEE1950): the first
// word is the task while one is queued or playing.
// Remastered: [0x1C71970] +0x40, 0x28 bytes each (filled by 0x28DE50), the task a pointer.
constexpr uintptr_t kCutsceneManVar = 0x1C71970;  // PTDE 0x01378490
constexpr uintptr_t kCutsceneSlots = 0x40;        // PTDE 0x28
constexpr uintptr_t kCutsceneSlotSize = 0x28;     // PTDE 0x18
bool cutscenes_idle() {
    uintptr_t man = 0;
    if (!read_ptr(va(kCutsceneManVar), &man) || !man) return true;
    for (int i = 0; i < 4; ++i) {
        uintptr_t task = 0;
        if (!read_ptr(man + kCutsceneSlots + i * kCutsceneSlotSize, &task) || task) return false;
    }
    return true;
}

// A cutscene of ours whose map is being loaded.
struct CutWait {
    bool active = false;
    bool issued = false;  // the request was made again with the map there
    int cutscene = -1;
    int method = 0;
    int map = -1;
    int point = -1;
    int block = -1;
    double since = 0;
    double issued_at = 0;
    double idle_since = 0;
    int last_state = -2;
} g_cut_wait;

// The block is asked for right before each WorldRes update (0xDD9E30: eax = WorldRes, stdcall(float dt)), from
// its two callers, the field update 0xDE85D0 and the map load's 0xDE8970: a block that misses one update while it
// loads goes back to "not loaded" (0xDDE930 states 1, 2 and 6), and the co-op tick runs with Steam's callbacks,
// not with the game's frames.
// Remastered: 0x3E0850(rcx WorldRes, xmm1 dt), called from the field update 0x3CBB50 and the map load 0x3CBAE0.
constexpr uintptr_t kWorldResUpdate = 0x3E0850;                                // PTDE 0x00DD9E30
constexpr uintptr_t kWorldResUpdateSites[2] = {0x3CBC40, 0x3CBB04};            // PTDE 0x00DE86C3, 0x00DE89A6
using WorldResUpdateFn = uintptr_t (*)(uintptr_t wr, float dt);
WorldResUpdateFn g_world_res_update = nullptr;

// The spectating view's block (view_map): the block a followed teammate stands in, wanted on every update while the
// view asks for it, as a floor under them that connects to it would (1.5.0). `ours` when it was not in use when the
// view first asked: it is loaded for the view alone (the Death Knell then goes there by a load, not by a warp).
// g_view_loaded remembers every block the view loaded for itself until the block is let go or we stand in it: a
// teammate on a map boundary reported the Undead Burg for a moment and Firelink again, the view asked anew for
// Firelink, found it "in use" (its own doing) and took it for ours; the Death Knell then warped onto a floor there
// whose collision was not loaded, and the player fell 53 m to their death (2026-11-04, 21:00:44).
// A block's bit is set from the view's first ask until the block has left "in use" (seen in use, then not), and
// also kept while the view still wants it before it arrives; it goes when our own floor is in that block, or when the
// session ends. It is kept every frame with WorldRes's update (Grok e33ae84d: it was dropped in the same call that set
// it, as a block being loaded is not in use yet, so no block the view loaded counted as the view's).
uint64_t g_view_loaded = 0;   // bit per block index
uint64_t g_view_arrived = 0;  // of those, the blocks seen in use since
void view_loaded_tick(uintptr_t wr);
struct ViewWant {
    int map = -1;
    int block = -1;
    bool ours = false;
    double since = 0;
    double asked = 0;  // the view's last call (it lets go after kViewWantLapse without one)
    int last_state = -2;
} g_view_want;
constexpr double kViewWantLapse = 1.0;

void before_world_res_update(uintptr_t wr) {
    if (g_cut_wait.active && g_cut_wait.block >= 0) want_block(wr, g_cut_wait.block);
    if (g_view_want.block >= 0) {
        if (seconds() - g_view_want.asked > kViewWantLapse) {
            g_view_want = ViewWant{};
        } else {
            want_block(wr, g_view_want.block);
        }
    }
    view_loaded_tick(wr);
}

uintptr_t hk_world_res_update(uintptr_t wr, float dt) {
    before_world_res_update(wr);
    return g_world_res_update(wr, dt);
}

void give_up_cutscene(const char* why) {
    LOG_INFO("[coop] Our cutscene into map %08X cannot take us (%s): the session takes us there instead", g_cut_wait.map,
             why);
    g_cut_failed.pending = true;
    g_cut_failed.map = g_cut_wait.map;
    g_cut_failed.point = g_cut_wait.point;
    g_cut_wait.active = false;
}

void start_cut_wait(int map, int point, int cutscene, int method) {
    const uintptr_t wr = world_res();
    const int block = map_block(wr, map);
    g_cut_wait = CutWait{};
    g_cut_wait.active = true;
    g_cut_wait.cutscene = cutscene;
    g_cut_wait.method = method;
    g_cut_wait.map = map;
    g_cut_wait.point = point;
    g_cut_wait.block = block;
    g_cut_wait.since = seconds();
    if (block < 0) {
        give_up_cutscene("its map is not one this world can load from here");
        return;
    }
    LOG_INFO("[coop] The cutscene's arrival point %d is not loaded in our game: loading map %08X (block %d, state %d) "
             "to play our cutscene %d there", point, map, block, block_state(wr, block), cutscene);
}

// Per frame, game thread.
void cut_wait_tick() {
    if (!g_cut_wait.active) return;
    if (!g_state.active || g_state.invader || !game::in_game() || game::loading()) {
        LOG_INFO("[coop] Waiting for map %08X stopped (the session or the map changed)", g_cut_wait.map);
        g_cut_wait.active = false;
        return;
    }
    const double now = seconds();
    const uintptr_t wr = world_res();
    uint32_t current = 0;
    if (wr && read32(wr + kWrCurrentMap, &current) && static_cast<int>(current) == g_cut_wait.map) {
        LOG_INFO("[coop] Our cutscene took us into map %08X (%.1f s after it started)", g_cut_wait.map,
                 now - g_cut_wait.since);
        g_cut_wait.active = false;
        return;
    }
    const uintptr_t me = game::player();
    int32_t hp = 0;
    if (!me || !read(me + kChrHp, &hp) || hp <= 0) {
        LOG_INFO("[coop] Waiting for map %08X stopped: we died", g_cut_wait.map);
        g_cut_wait.active = false;
        return;
    }
    const int block = map_block(wr, g_cut_wait.map);
    if (block < 0) {
        give_up_cutscene("its map left this world's list");
        return;
    }
    g_cut_wait.block = block;
    want_block(wr, block);
    const int state = block_state(wr, block);
    if (state != g_cut_wait.last_state) {
        LOG_INFO("[coop] Map %08X: block state %d (%.1f s)", g_cut_wait.map, state, now - g_cut_wait.since);
        g_cut_wait.last_state = state;
    }
    if (!g_cut_wait.issued) {
        if (state == static_cast<int>(kBlockInUse) && point_found(g_cut_wait.point)) {
            g_cut_check = CutCheck{true, true, g_cut_wait.map, g_cut_wait.point, g_cut_wait.cutscene, g_cut_wait.method};
            request_cutscene(g_cut_wait.cutscene, g_cut_wait.method, g_cut_wait.map, g_cut_wait.point);
            g_cut_check.active = false;
            g_cut_wait.issued = true;
            g_cut_wait.issued_at = now;
        } else if (now - g_cut_wait.since > 90.0) {
            give_up_cutscene("its map did not load in 90 s");
        }
        return;
    }
    // Issued: the map stays wanted until the cutscene's end moves us there.
    if (!cutscenes_idle()) {
        g_cut_wait.idle_since = 0;
        return;
    }
    if (g_cut_wait.idle_since == 0) g_cut_wait.idle_since = now;
    if (now - g_cut_wait.issued_at > 2.0 && now - g_cut_wait.idle_since > 3.0) {
        give_up_cutscene("the cutscene ended without moving us");
    }
}

void note_point_lookup(int point, int ok) {
    if (!g_cut_check.active) return;
    g_cut_check.active = false;
    if (point != g_cut_check.point) return;
    if (g_cut_check.retry) {
        LOG_INFO("[coop] Map %08X is loaded now (%.1f s): our cutscene %d into it %s", g_cut_check.map,
                 seconds() - g_cut_wait.since, g_cut_check.cutscene, ok ? "is on" : "still found no arrival point");
        if (!ok) give_up_cutscene("its arrival point is missing");
        return;
    }
    if (ok) {
        LOG_INFO("[coop] The cutscene's arrival point %d is loaded here: the game takes us to map %08X", point,
                 g_cut_check.map);
        return;
    }
    start_cut_wait(g_cut_check.map, point, g_cut_check.cutscene, g_cut_check.method);
}

// PTDE: eax = point, edi = position out, [esp+4] = rotation out; ret 4, al = found. Remastered: (rcx FieldArea,
// edx point) -> the region, 0 none; the request reads the position from it.
uintptr_t hk_point_lookup(uintptr_t fa, int point, uintptr_t r8, uintptr_t r9) {
    const uintptr_t region = reinterpret_cast<PointLookupFn>(g_point_lookup)(fa, point, r8, r9);
    note_point_lookup(point, region != 0 ? 1 : 0);
    return region;
}

int cut_warp_target(int entity, int area, int block, int point, int method, int cutscene) {
    if (!seamless_rules()) return entity;
    const int dest = (area << 24) | (block << 16);
    const int here = here_map();
    if (here == -1 || (static_cast<uint32_t>(here) & 0xFFFF0000u) == static_cast<uint32_t>(dest)) return entity;
    if (entity < kLocalPlayerEntity || entity > kLocalPlayerEntity + 10) {
        LOG_INFO("[coop] Cutscene into map %08X for entity %d is left to the game", dest, entity);
        return entity;
    }
    if (entity == kLocalPlayerEntity) {
        LOG_INFO("[coop] Cutscene %d takes us to map %08X (point %d): the others follow once we are there", cutscene,
                 dest, point);
    } else {
        LOG_INFO("[coop] Cutscene %d into map %08X set off by another player (entity %d): it takes us along", cutscene,
                 dest, entity);
    }
    if (g_cut_wait.active && g_cut_wait.map == dest) {
        // The same cutscene again (an event instance per player): the one we wait with stays.
        return kLocalPlayerEntity;
    }
    g_cut_check = CutCheck{true, false, dest, point, cutscene, method};  // its point lookup comes next
    if (g_cutscene_fn) g_cutscene_fn(dest, point);
    return kLocalPlayerEntity;
}

// PTDE: eax = the instruction's player entity, edx = its point entity, edi = the cutscene, ebp = the playback method;
// the area and block bytes at the caller's [esp+0Eh] / [esp+0Fh]. Remastered: rax = the resolved entity, esi the point,
// r14d the cutscene, ebp the method, bl the area, dil the block; eax goes on to the request as its player.
void hk_cut_warp(Regs& r) {
    const int entity = static_cast<int>(static_cast<uint32_t>(r.rax));
    const int to = cut_warp_target(entity, static_cast<int>(r.rbx & 0xFF), static_cast<int>(r.rdi & 0xFF),
                                   static_cast<int>(static_cast<uint32_t>(r.rsi)), static_cast<int>(static_cast<uint32_t>(r.rbp)),
                                   static_cast<int>(static_cast<uint32_t>(r.r14)));
    if (to != entity) r.rax = static_cast<uint32_t>(to);
}

bool install_cut_warp() {
    static const uint8_t k[6] = {0x33, 0xC9, 0x89, 0x44, 0x24, 0x38};
    return mid_hook(kCutWarpSite, k, sizeof(k), &hk_cut_warp);
}

// ---------------------------------------------------------------- Black Separation Crystal
// Using it (goods 103) puts SpEffect 7 on the player; the player's update (0xE512A0) sees the effect's separation
// flag and, for the local player, either runs the Lua OnLeaveMagic (a summoned player goes home: 0xE5136A, eax =
// Lua event system) or opens the host's "send phantoms home" menu (0xE51371, 0xC2B4D0: MenuMan+0xBC = 1 when
// white phantoms are present, else 5). Neither fits a seamless session: guests keep their own body (the menu finds
// no phantom) and the Lua leave is skipped by the session guard, which left a box on screen. In a seamless
// session the crystal is the session's own leave instead: a guest or an invader goes home, the host closes their
// world. But with a white NPC phantom summoned (whoever summoned it) the host's crystal is the game's own menu
// again: it lists the loaded white phantoms of the party (0xC3F0B0: up to two, character type 1, so never a co-op
// guest), and "send home" is 0xEA2E90 (the notice, the party leave, packet 49 to every other game). A guest's
// crystal never manages them. Outside a session (the Lautrec invasion in Anor Londo too) the crystal is the game's.
// Remastered: the two calls sit next to each other in the player's update (Arxan-split; the bytes of both calls are
// checked): 0x486230(rcx Lua events) and the menu's 0x71C720 (an Arxan jump into 0x6EF560; its arguments are passed
// on as they came).
constexpr uintptr_t kSepGuestSite = 0x361B5B;  // PTDE 0x00E5136A
constexpr uintptr_t kSepGuestOrig = 0x486230;  // PTDE 0x00D78290: (Lua event system) calls OnLeaveMagic
constexpr uintptr_t kSepHostSite = 0x361B62;   // PTDE 0x00E51371
constexpr uintptr_t kSepHostOrig = 0x71C720;   // PTDE 0x00C2B4D0
void (*g_separation_fn)(bool host) = nullptr;
using PassFn = uintptr_t (*)(uintptr_t rcx, uintptr_t rdx, uintptr_t r8, uintptr_t r9);
PassFn g_sep_guest_orig = nullptr;
PassFn g_sep_host_orig = nullptr;

bool separation_handled(bool host) {
    if (!seamless_rules() || !g_separation_fn) return false;
    if (host ? !g_state.host : !g_state.guest) return false;
    if (host && g_state.invader_present) return false;  // the game's own rules while an invader is here
    if (host && summons::white_summoned()) {
        LOG_INFO("[coop] Black Separation Crystal: the game's own phantom menu (an NPC phantom is summoned)");
        return false;
    }
    LOG_INFO("[coop] Black Separation Crystal: %s", host ? "the host closes the world" : "a guest goes home");
    g_separation_fn(host);
    return true;
}

uintptr_t hk_separation_guest(uintptr_t rcx, uintptr_t rdx, uintptr_t r8, uintptr_t r9) {
    if (separation_handled(false)) return 0;
    return g_sep_guest_orig(rcx, rdx, r8, r9);
}

uintptr_t hk_separation_host(uintptr_t rcx, uintptr_t rdx, uintptr_t r8, uintptr_t r9) {
    if (separation_handled(true)) return 0;
    return g_sep_host_orig(rcx, rdx, r8, r9);
}

// ---------------------------------------------------------------- per-player treasure
// A guest pickup ORs the item's event-flag bit in the item manager (0xDC76F0) and never calls the flag setter,
// so the host is not told. Treasure flags are group 5, which the visited world's store does not have: the bit
// went nowhere and the item was back on the next load. hk_flag_store now keeps a co-op guest's group 5 in their
// own world, which makes the bookkeeping below a second line of defence. Doors use the same object-flag class
// as chests, so this does not hook those getters: only item-list flags are treated as treasure.
//
// A flag seen on an item is remembered. While the guest's own-world copy of it is on, get_flag reports it on
// (events leave the treasure alone) and the spawned item is disabled locally. The host's copy is untouched.
// Remastered (MapItemManImpl, vtable 0x133EA10): an item is its own list node, +0 the next, +0x20 its handle (PTDE
// +0x10), +0x28 its event flag (PTDE +0x18); the lists are 0x10 apart. The remove sets the flag through the flag setter
// (0x4F5780) and calls Lua besides.
constexpr uintptr_t kItemManVar = 0x1C7A0C8;  // PTDE 0x0137D6BC
constexpr uintptr_t kItemLookup = 0x3F8600;   // PTDE 0x00DC4AE0: (manager, handle) -> item
constexpr uintptr_t kItemEnable = 0x3FB510;   // PTDE 0x00DC6490: (manager, handle, enable)
constexpr uintptr_t kItemRemove = 0x3FDB30;   // PTDE 0x00DC76F0: (manager, handle, setFlag)
constexpr uintptr_t kGetFlag = 0x4F23D0;      // PTDE 0x00D38C40: (EventFlagMan, id, 0) -> al
constexpr uintptr_t kItemLists[] = {0x20, 0x30, 0x40, 0x50};  // PTDE 0x1C, 0x24, 0x2C, 0x34
constexpr uintptr_t kItemHandle = 0x20;       // PTDE 0x10
constexpr uintptr_t kItemFlag = 0x28;         // PTDE 0x18
// The bonfire talk (t<map>0<nn>.esd) builds its menu with AddTalkListData(row, text, flag): a row is only added
// when its flag is on. Level Up, Kindle and Reverse Hollowing need 11810000 (the Undead Asylum left behind),
// Reinforce Weapon / Armor and Repair need 250 / 251 / 252, Attune Magic 719 and the Bottomless Box 258; Kindle
// past the second level asks f15(257) (Rite of Kindling). They belong to the character: a guest's active store
// is the host's world, which never has the guest's progress, so those rows were missing or followed the host.
// Read by the talk scripts (and only there, so the world's own events in the host's world keep the host's
// state), a guest gets their own world's value of these. The two talk reads of the flag getter:
// Remastered: both go through the getter's wrapper 0x4F57A0 (it loads the EventFlagMan and jumps into 0x4F23D0), so the
// return address at the getter is still the talk site's. AddTalkListData reads a second flag in Remastered (0x4DC4BD: a
// pseudo-flag 69696969 that stands for 11810000); it is a row's flag too (D61).
constexpr uintptr_t kRetTalkRow = 0x4DC4DF;    // PTDE 0x00FCF7D6: AddTalkListData (talk command 1:19), row flag
constexpr uintptr_t kRetTalkRow2 = 0x4DC4C2;   // Remastered only: AddTalkListData's other read (D61)
constexpr uintptr_t kRetTalkFlag = 0x4D9159;   // PTDE 0x00D4966C: GetEventFlag (talk function 15)
// The shop's read of a row's stock (0x6D2E90 through the wrapper 0x4F57A0: shop_flag), the only one. PTDE 0x00C51A51.
constexpr uintptr_t kRetShopStock = 0x6D2EEC;
constexpr int kCharacterFlags[] = {11810000, 250, 251, 252, 257, 258, 719};

bool character_flag(int id) {
    for (int f : kCharacterFlags) {
        if (f == id) return true;
    }
    return false;
}

using GetFlagFn = uintptr_t (*)(uintptr_t efm, int id, uintptr_t r8);
using ItemRemoveFn = uintptr_t (*)(uintptr_t manager, uint32_t handle, uintptr_t set_flag, uintptr_t r9);
GetFlagFn g_getflag_orig = nullptr;
ItemRemoveFn g_remove_orig = nullptr;
std::set<int> g_item_flags;
std::set<int> g_owned_flags;  // own-world bit is on; cached so get_flag does not re-enter every check
std::set<uint32_t> g_hidden_items;

}  // namespace

void detail::clear_guest_item_handles() { g_hidden_items.clear(); }

namespace {

using ItemLookupFn = uintptr_t (*)(uintptr_t manager, uint32_t handle);
using ItemEnableFn = void (*)(uintptr_t manager, uint32_t handle, bool enable);

uintptr_t lookup_item(uintptr_t manager, uint32_t handle) {
    if (!manager || !handle) return 0;
    uintptr_t item = 0;
    __try {
        item = reinterpret_cast<ItemLookupFn>(va(kItemLookup))(manager, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return item;
}

bool disable_item(uintptr_t manager, uint32_t handle) {
    __try {
        reinterpret_cast<ItemEnableFn>(va(kItemEnable))(manager, handle, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// This thread is reading its own world's flags (own_flag).
bool in_own_flag() { return g_own_read_thread == static_cast<LONG>(GetCurrentThreadId()); }

// Own-world bit, through the get_flag trampoline. game::flag() would re-enter the hook. False when it could
// not be read. The store is taken for this thread only (hk_flag_store): switching the active store (+0x10C), as
// this did until 2.0.1, turned every other thread's flag read or write in that moment to our own world, and the talk
// scripts read talk_flag()s in every frame. A thread that comes while another one reads waits for it (one getter
// call): giving up, as until 2.0.1, answered with the host's world's bit instead, and a treasure the guest had
// taken at home could come back for the loading thread's check.
bool own_flag(int id, bool* out) {
    const uintptr_t efm = game::event_flag_man();
    if (!efm || !g_getflag_orig || id < 0 || in_own_flag()) return false;
    const LONG me = static_cast<LONG>(GetCurrentThreadId());
    for (int spins = 0; InterlockedCompareExchange(&g_own_read_thread, me, 0) != 0; ++spins) {
        if (spins < 64) {
            YieldProcessor();
        } else {
            SwitchToThread();  // the reader was preempted
        }
    }
    uint8_t on = 0;
    bool read = true;
    __try {
        on = static_cast<uint8_t>(g_getflag_orig(efm, id, 0));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        read = false;
    }
    InterlockedExchange(&g_own_read_thread, 0);
    if (read) *out = on != 0;
    return read;
}

bool own_flag_on(int id) {
    bool on = false;
    return own_flag(id, &on) && on;
}

bool guest_owns_flag(int id) {
    if (id < 0 || in_own_flag()) return false;
    if (g_owned_flags.count(id)) return true;
    if (!g_item_flags.count(id) || !own_flag_on(id)) return false;
    g_owned_flags.insert(id);
    return true;
}

// The getter's answer: 0 the game's own (active store), 1 on, 2 off. The bonfire menu's warp rows for every
// player (travel_closed); for a co-op guest also the warp list, which offers the bonfires of the host's world (a
// guest's own rests there are not places the host's game travels to), and the guest's own flags below.
int guest_flag_answer(uintptr_t ret, int id) {
    const bool talk_row = ret == va(kRetTalkRow) || ret == va(kRetTalkRow2);
    const bool talk_read = talk_row || ret == va(kRetTalkFlag);
    if (talk_row && (id == kFlagLordvessel || id == kFlagWarpSpot) && travel_closed(id)) return 2;
    if (!g_state.guest || g_state.invader) return 0;
    if ((ret == va(kRetWarpList) || ret == va(kRetWarpCount)) && g_host_world_known && seamless_rules()) {
        const int i = warp_index_of_flag(id);
        if (i >= 0) return (g_host_warps >> i) & 1 ? 1 : 2;
    }
    if (talk_read && character_flag(id) && seamless_rules()) {
        bool on = false;
        if (!own_flag(id, &on)) return 0;
        static std::set<int> reported;
        if (reported.insert(id * 2 + (on ? 1 : 0)).second && reported.size() <= 40) {
            LOG_INFO("[coop] Bonfire menu: flag %d is %s in our own world (%s)", id, on ? "on" : "off",
                     talk_row ? "menu row" : "talk check");
        }
        return on ? 1 : 2;
    }
    // The talk scripts' own flags (talk_flag): the guest's own world's, as its conversation flags.
    if (talk_read && talk_flag(id) && seamless_rules()) {
        bool on = false;
        if (!own_flag(id, &on)) return 0;
        static std::set<int> reported;
        if (reported.size() < 40 && reported.insert(id * 2 + (on ? 1 : 0)).second) {
            LOG_INFO("[coop] Talk: flag %d is %s in our own world (an NPC's memory of our talks; our copy of the "
                     "host's world has it %s)", id, on ? "on" : "off", game::flag(id) ? "on" : "off");
        }
        return on ? 1 : 2;
    }
    // The shops' limited stock (shop_flag): what the guest bought, in its own world.
    if (ret == va(kRetShopStock) && shop_flag(id) && seamless_rules()) {
        bool on = false;
        if (!own_flag(id, &on)) return 0;
        static std::set<int> reported;
        if (reported.size() < 40 && reported.insert(id * 2 + (on ? 1 : 0)).second) {
            LOG_INFO("[coop] Shop: stock flag %d is %s in our own world (our copy of the host's world has it %s)", id,
                     on ? "on" : "off", game::flag(id) ? "on" : "off");
        }
        return on ? 1 : 2;
    }
    return guest_owns_flag(id) ? 1 : 0;
}

// PTDE's naked hk_get_flag read the caller's return address from the stack; the detour here is the getter itself,
// entered by a jump, so _ReturnAddress() is the caller's.
uintptr_t hk_get_flag(uintptr_t efm, int id, uintptr_t r8) {
    const int answer = guest_flag_answer(reinterpret_cast<uintptr_t>(_ReturnAddress()), id);
    if (answer == 1) return 1;
    if (answer == 2) return 0;
    return g_getflag_orig(efm, id, r8);
}

void remember_item_flag(int id) {
    if (id < 0) return;
    g_item_flags.insert(id);
}

void note_guest_pickup(uintptr_t manager, uint32_t handle) {
    if (!g_state.guest || g_state.invader) return;
    const uintptr_t item = lookup_item(manager, handle);
    if (!item) return;
    uint32_t flag = 0;
    if (!read32(item + kItemFlag, &flag) || (flag & 0x80000000u)) return;
    const int id = static_cast<int>(flag);
    remember_item_flag(id);
    ++g_flag_quiet;
    game::set_own_world_flag(id, true);
    --g_flag_quiet;
    g_owned_flags.insert(id);
    static int lines = 0;
    if (++lines <= 40) {
        LOG_INFO("[coop] Guest took item flag %d; it stays taken for them, the host keeps theirs", id);
    }
}

uintptr_t hk_item_remove(uintptr_t manager, uint32_t handle, uintptr_t set_flag, uintptr_t r9) {
    note_guest_pickup(manager, handle);
    return g_remove_orig(manager, handle, set_flag, r9);
}

void hide_owned_items() {
    if (!g_state.guest || g_state.invader || game::loading() || !g_getflag_orig) return;
    uintptr_t manager = 0;
    if (!read_ptr(va(kItemManVar), &manager) || !manager) return;
    for (uintptr_t off : kItemLists) {
        uintptr_t node = 0;
        if (!read_ptr(manager + off, &node)) continue;
        for (int guard = 0; node && guard < 4096; ++guard) {
            uintptr_t next = 0;
            uint32_t handle = 0, flag = 0;
            if (!read_ptr(node, &next)) break;
            read32(node + kItemHandle, &handle);
            read32(node + kItemFlag, &flag);
            node = next;
            if (!handle || (flag & 0x80000000u)) continue;
            const int id = static_cast<int>(flag);
            remember_item_flag(id);
            if (!guest_owns_flag(id) || !g_hidden_items.insert(handle).second) continue;
            if (!disable_item(manager, handle)) {
                g_hidden_items.erase(handle);
                continue;
            }
            static int lines = 0;
            if (++lines <= 40) LOG_INFO("[coop] Item flag %d is already the guest's; hidden here", id);
        }
    }
}

void note_hosted_session() {
    if (game::session_state() == 0) {
        g_seamless_hosted = false;
        return;
    }
    if (g_state.host && !g_state.invader && game::own_world() && game::session_state() == 3) g_seamless_hosted = true;
}

// ---------------------------------------------------------------- the host's world, every map of it
// A summoned player is given the host's flags once, on joining (0xD30A20 -> 0xD37F30): the general block and
// the join map's own blocks (groups 1 and 6 of that map). A phantom never leaves that map. A co-op guest does:
// walking on, riding a cutscene (the Asylum's crow to Firelink Shrine) or following a bonfire warp, they met the
// other maps' blocks of the visited world's store as the game had left them: empty, or from an earlier session
// in someone else's world. When a guest arrives the host sends groups 1 and 6 of every map and the guest's
// visited-world store takes them over; later changes come as flags. Group 0 stays the game's own (its 6000-8999
// blocks are the guest's own world's, see personal_flag), and groups 5 and 7 are each player's own.
// Remastered (the store builder 0x4F3440, the lookup 0x4F39A0): EventFlagMan +0x28 the own world's store, +0x120 the
// visited one; a store's group g at +g*0x18 = {areas, count (dword at +8), bytes}; an area is 0xA8 bytes, ten
// sub-blocks of 0x10 = {block, size} and the total; blocks of 0x80 bytes, bits in the same order.
constexpr int kSnapGroups[] = {1, 6};
constexpr uintptr_t kStoreOwn = 0x28;       // PTDE 0x14
constexpr uintptr_t kStoreVisited = 0x120;  // PTDE 0x90
constexpr uintptr_t kStoreGroup = 0x18;     // PTDE 0xC
constexpr uintptr_t kGroupCount = 0x8;      // PTDE 0x4
constexpr uintptr_t kAreaStride = 0xA8;     // PTDE 0x54
constexpr uintptr_t kSubBlockSize = 0x10;   // PTDE 8
constexpr uintptr_t kSubBlockBytes = 0x8;   // PTDE 4: the sub-block's size field
constexpr int kSubBlocks = 10;
constexpr uint32_t kBlockBytes = 0x80;
constexpr size_t kSnapEntry = 3 + kBlockBytes;  // group, area, sub-block, bits

// Guarded copies (the functions that hold containers cannot use __try themselves).
bool copy_from_game(void* dst, uintptr_t src, size_t n) {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool copy_to_game(uintptr_t dst, const void* src, size_t n) {
    __try {
        if (src) {
            std::memcpy(reinterpret_cast<void*>(dst), src, n);
        } else {
            std::memset(reinterpret_cast<void*>(dst), 0, n);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// Calls fn(group, area, sub-block, block address) for every block of the snapshot groups in a store.
template <typename F>
bool each_flag_block(uintptr_t store, F&& fn) {
    for (int g : kSnapGroups) {
        uintptr_t areas = 0;
        uint32_t count = 0;
        if (!read_ptr(store + g * kStoreGroup, &areas) || !read32(store + g * kStoreGroup + kGroupCount, &count) ||
            !areas || count > 64) {
            return false;
        }
        for (uint32_t a = 0; a < count; ++a) {
            for (int sb = 0; sb < kSubBlocks; ++sb) {
                uintptr_t block = 0;
                uint32_t size = 0;
                const uintptr_t at = areas + a * kAreaStride + sb * kSubBlockSize;
                if (!read_ptr(at, &block) || !read32(at + kSubBlockBytes, &size)) return false;
                if (block && size == kBlockBytes) fn(g, static_cast<int>(a), sb, block);
            }
        }
    }
    return true;
}

}  // namespace

// A load at home starts each map's temporary flags (xxxx5000-xxxx5999: timers, who stands where, which runs of the
// map's events are done) over. A guest's death reload stays in the host's world (the visited store at +0x90) and left
// them as they were, so the map's events started from the old fight's state (docs: "World events"). The visited
// store's temporary blocks (group 1, sub-block 5 of every map) are cleared there, as the host's own reload clears them
// at home. The flag sharing does not see this (each game's own state).
int detail::clear_visited_temporary_flags() {
    const uintptr_t efm = game::event_flag_man();
    if (!efm) return 0;
    const uintptr_t store = efm + kStoreVisited;
    constexpr int kGroup = 1, kTemporary = 5;
    uintptr_t areas = 0;
    uint32_t count = 0;
    if (!read_ptr(store + kGroup * kStoreGroup, &areas) ||
        !read32(store + kGroup * kStoreGroup + kGroupCount, &count) || !areas || count > 64) {
        return 0;
    }
    int cleared = 0;
    for (uint32_t a = 0; a < count; ++a) {
        uintptr_t block = 0;
        uint32_t size = 0;
        const uintptr_t at = areas + a * kAreaStride + kTemporary * kSubBlockSize;
        if (!read_ptr(at, &block) || !read32(at + kSubBlockBytes, &size) || !block || size != kBlockBytes) continue;
        if (copy_to_game(block, nullptr, kBlockBytes)) ++cleared;
    }
    return cleared;
}

namespace {

// Every WorldRes update (and on each of the view's asks): the block the view wants for itself is marked; a marked
// block stays so until it has been in use and is not any more, or the view stops waiting for one that never came, or
// our own floor is in it (we came there ourselves: it is ours).
void view_loaded_tick(uintptr_t wr) {
    if (!wr) return;
    const int want = g_view_want.ours ? g_view_want.block : -1;
    if (want >= 0 && want < 64) g_view_loaded |= 1ull << want;
    if (!g_view_loaded) return;
    int own = -1;
    const uintptr_t me = game::player();
    uintptr_t hit = 0;
    uint8_t block = 0xFF;
    if (me && !game::loading() && read_ptr(me + kChrFloor, &hit) && hit && read8(hit + kHitBlock, &block)) {
        own = static_cast<int8_t>(block);
    }
    for (int b = 0; b < 64; ++b) {
        const uint64_t bit = 1ull << b;
        if (!(g_view_loaded & bit)) continue;
        const bool in_use = block_state(wr, b) == static_cast<int>(kBlockInUse);
        if (in_use) g_view_arrived |= bit;
        bool drop = false;
        if (b == own) {
            drop = true;  // we came there ourselves: it is ours now
            if (b == want) g_view_want.ours = false;
        } else if (!in_use) {
            drop = (g_view_arrived & bit) != 0 || b != want;  // it left in use, or the view no longer waits for it
        }
        if (drop) {
            g_view_loaded &= ~bit;
            g_view_arrived &= ~bit;
        }
    }
}

}  // namespace

bool prepare_warp_kick(bool dead) { return kick_prepare(dead); }

// FieldArea's update (0xDE85D0) takes the floor at +0x30 (ours: 0xEE28B4 reads the local player's chr+0x29C), or
// for one update the one at +0x34, and from it every block's draw and display group masks (0xDE2C60: map pieces,
// objects, characters), the area's light and the connected blocks to load. The map we are in (+0x7E8) follows
// +0x30 only.
// Remastered (the field update 0x3CBB50): +0x68 the floor, +0x70 the one for one update (cleared after it).
constexpr uintptr_t kFaFloorOnce = 0x70;  // PTDE 0x34
// What is drawn is only what is there: the streaming update before it (0xDE7C30, every frame from the in-game step,
// 0xEFE089) builds every block's other mask (+0x1C of the map pieces' 0x137D5F4 blocks, the characters', objects',
// collisions', WorldBlockRes+0x20) from the floor at +0x3C, which the step sets to the local player's chr+0x29C each
// frame (0xEFE07B), and up to eight more at +0x44..+0x60 (0xDE2AE0 each, for a floor with +0x78 bit 2), which it
// clears after (0xDE8201). A map piece goes into the scene only while its draw groups meet that mask (0xE9CB80: +0x3D
// 2 loads and adds it, 0 takes it out), whatever the draw mask says. The view drew from the teammate's floor but kept
// only what our own floor streams: large parts of the world around them were missing, the same block included
// (2026-11-04: "entire, large parts of the world geometry won't display"). The cutscenes show their far collision the
// same way (0xD00210: their collisions into these slots, theirs at +0x34). Our own floor at +0x3C stays: the
// collision we stand on keeps loading as it does.
// Remastered (the streaming update's mask loop, 0x3CC2F0..0x3CC366, and its clearing at 0x3CC4CA): our floor at
// +0x80, the eight more at +0x90..+0xC8 (8 bytes each), each through 0x3CC5B0 (PTDE 0xDE2AE0), which tests the
// HitIns's +0xB0 bit 2.
constexpr uintptr_t kFaStreamExtra = 0x90;  // PTDE 0x44
constexpr int kFaStreamExtraSlots = 8;
constexpr uintptr_t kHitStreams = 0xB0;     // PTDE 0x78 (bit 2)
void view_loaded_clear() {
    g_view_loaded = 0;
    g_view_arrived = 0;
    g_view_want.ours = false;
}

int view_map(int map) {
    const int area_block = map < 0 ? -1 : static_cast<int>(static_cast<uint32_t>(map) & 0xFFFF0000u);
    if (area_block < 0) {
        if (g_view_want.block >= 0) {
            LOG_INFO("[coop] Spectating: map %08X no longer kept loaded for the view (%.1f s)",
                     static_cast<uint32_t>(g_view_want.map), seconds() - g_view_want.since);
        }
        g_view_want = ViewWant{};
        return -1;
    }
    const uintptr_t wr = world_res();
    if (g_view_want.map != area_block) {
        const int block = map_block(wr, area_block);
        g_view_want = ViewWant{};
        g_view_want.map = area_block;
        g_view_want.block = block;
        g_view_want.since = seconds();
        const int state = block_state(wr, block);
        g_view_want.ours = block >= 0 && (state != static_cast<int>(kBlockInUse) ||
                                          (block < 64 && ((g_view_loaded >> block) & 1) != 0));
        if (g_view_want.ours && block < 64) g_view_loaded |= 1ull << block;
        g_view_want.last_state = state;
        if (block < 0) {
            LOG_INFO("[coop] Spectating: map %08X is not one this world can load", static_cast<uint32_t>(area_block));
        } else {
            LOG_INFO("[coop] Spectating: map %08X kept loaded for the view (block %d, state %d%s)",
                     static_cast<uint32_t>(area_block), block, state, g_view_want.ours ? ", loading it" : ", in use");
        }
    }
    g_view_want.asked = seconds();
    view_loaded_tick(wr);
    if (g_view_want.block < 0) return -1;
    const int state = block_state(wr, g_view_want.block);
    if (state != g_view_want.last_state) {
        LOG_INFO("[coop] Spectating: map %08X block state %d (%.1f s)", static_cast<uint32_t>(g_view_want.map), state,
                 seconds() - g_view_want.since);
        g_view_want.last_state = state;
    }
    return state;
}

uintptr_t floor_at(const float* pos) {
    // The fourth word as our own character's physics position has it (the game's cast copies it).
    float w = 1.0f;
    const uintptr_t me = game::player();
    if (me) {
        alignas(16) float have[4] = {};
        __try {
            const float* p = reinterpret_cast<ChrPositionFn>(va(kChrPosition))(me, have);
            w = p[3];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_cast_start[0] = pos[0];
    g_cast_start[1] = pos[1] + 0.5f;
    g_cast_start[2] = pos[2];
    g_cast_start[3] = w;
    const uintptr_t hit = floor_cast_from_start();
    if (!hit || floor_in_use(hit)) return 0;
    return hit;
}

namespace {

using SetFloorFn = void (*)(uintptr_t chr, uintptr_t floor);
bool set_floor(uintptr_t chr, uintptr_t floor) {
    __try {
        reinterpret_cast<SetFloorFn>(va(kSetFloorFn))(chr, floor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

}  // namespace

const char* find_floor(uintptr_t chr, bool* changed) {
    *changed = false;
    const uintptr_t hit = floor_cast(chr);
    uintptr_t have = 0;
    if (!hit) return "nothing under them";
    if (floor_in_use(hit)) return "the collision under them is not of a block in use";
    if (read_ptr(chr + kChrFloor, &have) && have == hit) return nullptr;
    if (!set_floor(chr, hit)) return "their floor could not be set";
    *changed = true;
    return nullptr;
}

long tick_loss() { return g_tick_loss; }

void clear_floor(uintptr_t chr) { set_floor(chr, 0); }

// A lasting effect at a point, made as the bloodstain's marker is (0xDB6010: 0xD34C20(handle, 0x60, transform), cdecl)
// and held by its handle (0x18 bytes, vtable 0x11E69E0: +4 the effect manager, +8 the effect, +0xC/+0x10 the links of
// the effect's list of handles (its +0x64 -> +0x10 the head), +0x14 the effect that follows it). 0x547820 (esi = the
// handle) ends the effect, and does nothing when it is gone already (0x9727F0: its +0x68 bit 30 off); but when the
// ended effect hands over to one that follows it (its +0x8C, the fading out), the handle is linked into THAT one's
// list. Only the handle's destructor (0x547410 -> 0x547570, ecx = the handle) takes it out of a list; 0xD34C20 does not
// (it fills the handle from nothing). Ending a sign and making it again in the same handle linked one node into two
// lists, and both games hung for good the moment a moved sign was drawn again (2026-11-04, the second White Sign
// Soapstone use: "Summon sign of ours drawn" and no frame after). effect_end now takes the handle out as the destructor
// does, and effect_at does so first for a handle still in use. The transform is the bloodstain's: the point, four
// words not read, and the identity quaternion. The summon signs' own effect (0xDB1B8A) is id 100, white; 118 the
// Warrior of Sunlight's gold.
// Remastered (D62: the game's own handle functions): the handle is 0x30 bytes (rules::kEffectHandleBytes; vtable
// 0x1517E20: +8 the manager, +0x10 the effect, +0x28 the one that follows), its constructor 0xFDC4B0 and the
// destructor's body 0xFDC4E0, which takes it out of the lists of both. The effect lives while its +0x60 bit 30 is on,
// and keeps its handles' list at +0x58. Remastered's EffectAt (0x4FB730(handle, id, transform)) also starts with the
// constructor on the handle, filling it from nothing as PTDE's did: a handle still linked must still be taken out
// first, now by the game's destructor body and constructor rather than by hand (the links to an effect that is gone
// are forgotten first, as in PTDE: its list is not the handle's any more).
constexpr uintptr_t kEffectAt = 0x4FB730;         // PTDE 0x00D34C20
constexpr uintptr_t kEffectEnd = 0xFDC930;        // PTDE 0x00547820
constexpr uintptr_t kEffectUnlink = 0xFDC4E0;     // PTDE 0x00547570
constexpr uintptr_t kEffectHandleCtor = 0xFDC4B0;  // PTDE: none (the handle was emptied by hand)
constexpr uintptr_t kEffectHandleVt = 0x1517E20;  // PTDE 0x011E69E0
constexpr uintptr_t kHandleEffect = 0x10;         // PTDE 8
constexpr uintptr_t kHandleFollow = 0x28;         // PTDE 0x14
constexpr uintptr_t kEffectState = 0x60;          // PTDE 0x68
constexpr uint32_t kEffectAlive = 0x40000000;
static_assert(kEffectHandleBytes == 0x30, "Remastered's effect handle (0xFDC4B0 fills 0x30 bytes)");

namespace {

using HandleFn = void (*)(uint8_t* handle);
using EffectAtFn = void (*)(uint8_t* handle, int id, const void* xform);

// The effect a handle points to still lives (as 0x9727F0 asks).
bool effect_alive(uintptr_t effect) {
    uint32_t state = 0;
    return effect && read32(effect + kEffectState, &state) && (state & kEffectAlive) != 0;
}

// The handle out of whichever list holds it (the destructor's body), then emptied (the constructor). A link to an
// effect that is gone is only forgotten: its list is not the handle's any more.
void effect_release(uint8_t* handle) {
    const uintptr_t h = reinterpret_cast<uintptr_t>(handle);
    uintptr_t vt = 0, effect = 0, next = 0;
    if (!read_ptr(h, &vt) || vt != va(kEffectHandleVt)) return;
    read_ptr(h + kHandleEffect, &effect);
    read_ptr(h + kHandleFollow, &next);
    const uintptr_t none = 0;
    if (effect && !effect_alive(effect)) write(h + kHandleEffect, &none, sizeof(none));
    if (next && !effect_alive(next)) write(h + kHandleFollow, &none, sizeof(none));
    __try {
        reinterpret_cast<HandleFn>(va(kEffectUnlink))(handle);
        reinterpret_cast<HandleFn>(va(kEffectHandleCtor))(handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
struct alignas(16) EffectXform {
    float pos[4];
    float unused[4];
    float rot[4];
};
alignas(16) EffectXform g_fx_xform;

}  // namespace

bool effect_at(uint8_t* handle, int id, const float* p) {
    effect_release(handle);  // a handle still linked somewhere is taken out first (0x4FB730 would not)
    g_fx_xform = EffectXform{{p[0], p[1], p[2], 0.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    uintptr_t effect = 0;
    __try {
        reinterpret_cast<EffectAtFn>(va(kEffectAt))(handle, id, &g_fx_xform);
        effect = *reinterpret_cast<uintptr_t*>(handle + kHandleEffect);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return effect != 0;
}

void effect_end(uint8_t* handle) {
    uintptr_t vt = 0;
    if (!read_ptr(reinterpret_cast<uintptr_t>(handle), &vt) || vt != va(kEffectHandleVt)) return;
    __try {
        reinterpret_cast<HandleFn>(va(kEffectEnd))(handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    effect_release(handle);  // out of the list of the effect it handed over to
}

bool map_in_use(int map) {
    const uintptr_t wr = world_res();
    const int block = map_block(wr, static_cast<int>(static_cast<uint32_t>(map) & 0xFFFF0000u));
    return block >= 0 && block_state(wr, block) == static_cast<int>(kBlockInUse);
}

int map_index(int map) { return map_block(world_res(), static_cast<int>(static_cast<uint32_t>(map) & 0xFFFF0000u)); }

uint32_t block_map_id(int index) {
    const uintptr_t wr = world_res();
    uint32_t n = 0, id = 0;
    uintptr_t infos = 0;
    if (index < 0 || !wr || !read32(wr + kWrBlockCount, &n) || n > 64 || static_cast<uint32_t>(index) >= n ||
        !read_ptr(wr + kWrBlockInfos, &infos) || !infos ||
        !read32(infos + static_cast<uintptr_t>(index) * kBlockInfoSize + kBlockInfoMap, &id)) {
        return 0;
    }
    return id;
}

bool view_only_floor(uintptr_t chr) {
    uintptr_t hit = 0;
    return read_ptr(chr + kChrFloor, &hit) && view_only_hit(hit);
}

bool view_only_hit(uintptr_t hit) {
    uint8_t block = 0xFF;
    if (!hit || !read8(hit + kHitBlock, &block)) return false;
    const int b = static_cast<int8_t>(block);
    if (b < 0) return false;
    if (g_view_want.ours && b == g_view_want.block) return true;
    return b < 64 && ((g_view_loaded >> b) & 1) != 0;
}

// The game's own test of a floor to stand on after a load (0xDE3000): its collision in the physics world (+0x50 state
// 6), and its high one too unless it has none (+0x78 bit 3, else +0x68 state 6). A block in use can hold collisions
// that are not loaded (0xDD2EE0 loads them by the groups streamed from our floor): a character put there falls.
bool floor_id(uintptr_t hit, int* map, int* index) {
    uintptr_t vt = 0, array = 0, infos = 0;
    uint32_t count = 0, id = 0;
    uint8_t b = 0xFF;
    if (!hit || !read_ptr(hit, &vt) || vt != va(kHitInsVtable) || !read8(hit + kHitBlock, &b)) return false;
    const int block = static_cast<int8_t>(b);
    if (!block_hits(block, &array, &count) || hit < array || (hit - array) % kHitInsSize != 0 ||
        (hit - array) / kHitInsSize >= count) {
        return false;
    }
    const uintptr_t wr = world_res();
    if (!read_ptr(wr + kWrBlockInfos, &infos) || !infos ||
        !read32(infos + static_cast<uintptr_t>(block) * kBlockInfoSize + kBlockInfoMap, &id)) {
        return false;
    }
    *map = static_cast<int>(id);
    *index = static_cast<int>((hit - array) / kHitInsSize);
    return true;
}

uintptr_t floor_by_id(int map, int index) {
    if (map == -1 || index < 0) return 0;
    const int block = map_block(world_res(), static_cast<int>(static_cast<uint32_t>(map) & 0xFFFF0000u));
    uintptr_t array = 0, vt = 0;
    uint32_t count = 0;
    uint8_t b = 0xFF;
    if (!block_hits(block, &array, &count) || static_cast<uint32_t>(index) >= count) return 0;
    const uintptr_t hit = array + static_cast<uintptr_t>(index) * kHitInsSize;
    if (!read_ptr(hit, &vt) || vt != va(kHitInsVtable) || !read8(hit + kHitBlock, &b) || static_cast<int8_t>(b) != block) {
        return 0;
    }
    return hit;
}

const char* give_floor(uintptr_t chr, uintptr_t hit, bool* changed) {
    *changed = false;
    uintptr_t have = 0;
    if (!chr || !hit) return "no floor";
    if (const char* why = floor_in_use(hit)) return why;
    if (read_ptr(chr + kChrFloor, &have) && have == hit) return nullptr;
    if (!set_floor(chr, hit)) return "their floor could not be set";
    *changed = read_ptr(chr + kChrFloor, &have) && have == hit;
    return *changed ? nullptr : "the game kept their floor";
}

// Remastered: the HitIns's physics states as the game's own test reads them (0x3CC871 and 0x3CD05A, the twins of
// 0xDE3000's): +0x70 == 6, and +0xB0 bit 3 or +0x98 == 6.
constexpr uintptr_t kHitState = 0x70;      // PTDE 0x50
constexpr uintptr_t kHitStateHigh = 0x98;  // PTDE 0x68
bool floor_ready(uintptr_t hit) {
    uintptr_t vt = 0;
    uint8_t lo = 0, hi = 0, flags = 0;
    if (!hit || !read_ptr(hit, &vt) || vt != va(kHitInsVtable) || !read8(hit + kHitState, &lo) ||
        !read8(hit + kHitStateHigh, &hi) || !read8(hit + kHitStreams, &flags)) {
        return false;
    }
    return lo == 6 && ((flags & 8) != 0 || hi == 6);
}

namespace {

// A floor known to be a collision of a block in use here.
const char* draw_from_loaded(uintptr_t hit, bool stream, bool* streamed) {
    uintptr_t fa = 0;
    if (!read_ptr(va(kFieldAreaVar), &fa) || !fa) return "no field";
    if (!write(fa + kFaFloorOnce, &hit, sizeof(hit))) return "the field could not be written";
    // The streaming mask too, in the first free slot (as 0xDE1DF0 adds one: none twice).
    for (int i = 0; stream && i < kFaStreamExtraSlots; ++i) {
        const uintptr_t slot = fa + kFaStreamExtra + static_cast<uintptr_t>(i) * 8;
        uintptr_t have = 0;
        if (!read_ptr(slot, &have) || have == hit) break;
        if (have == 0) {
            write(slot, &hit, sizeof(hit));
            break;
        }
    }
    uint8_t bits = 0;
    if (streamed) *streamed = stream && read8(hit + kHitStreams, &bits) && (bits & 4) != 0;
    return nullptr;
}

}  // namespace

const char* draw_from(uintptr_t chr, bool stream, bool* streamed) {
    const char* why = nullptr;
    const uintptr_t hit = loaded_floor(chr, &why);
    if (streamed) *streamed = false;
    if (!hit) return why;
    return draw_from_loaded(hit, stream, streamed);
}

const char* draw_from_hit(uintptr_t hit, bool stream, bool* streamed) {
    if (streamed) *streamed = false;
    int map = -1, index = -1;
    if (!floor_id(hit, &map, &index)) return "the floor is no collision of a block in use here";
    return draw_from_loaded(hit, stream, streamed);
}

void arm_reset_reload() {
    if (!seamless_rules() || !g_state.guest || g_state.invader) return;
    g_death_respawn = true;
    g_reset_reload = true;
}

void arm_trip_reload() {
    if (!seamless_rules() || !g_state.guest || g_state.invader) return;
    g_trip_reload = true;
}

int awake_boss() {
    for (int entity : g_awake_bosses) {
        const uintptr_t chr = chr_by_entity(entity);
        int32_t hp = 0;
        if (chr && read(chr + kChrHp, &hp) && hp > 0) return entity;
    }
    return 0;
}

State& state() { return g_state; }

bool disasters_active() {
    for (int id : kDisasterFlags) {
        if (game::flag(id)) return true;
    }
    return false;
}

namespace {

// The map (area << 24 | block << 16) a disaster flag (1AABxxxx) belongs to.
int disaster_map(int id) { return ((id / 100000) % 100) << 24 | ((id / 10000) % 10) << 16; }

}  // namespace

// 735 makes the current map's end event kill its phantoms. That event also sets flag 5001, and the game then shows
// its own notice "Disasters are gone after the defeat of the Gravelord Servant" (text 141210, 0xD78E93), so 735 is
// set only when this map's phantoms are out: its disaster flag was on, or the caller knows the map was cursed
// (a guest, whose copy of the flags may already have been cleared by the host's).
int end_disasters(bool cursed_here) {
    const int map = static_cast<int>(static_cast<uint32_t>(here_map()) & 0xFFFF0000u);
    int cleared = 0;
    bool here = cursed_here;
    for (int id : kDisasterFlags) {
        if (game::flag(id)) {
            ++cleared;
            here = here || disaster_map(id) == map;
        }
        game::set_flag(id, false);
    }
    bool end_map = false;
    for (int m : kDisasterEndMaps) end_map = end_map || m == map;
    const bool end_now = end_map && here;
    if (end_now) game::set_flag(kDisasterEnd, true);
    LOG_INFO("[coop] Disasters ended: %d map(s) had one; this map (%08X) %s", cleared, static_cast<unsigned>(map),
             end_now ? "ends its own at once (flag 735)" : end_map ? "had none" : "has no disaster to end at once");
    return cleared;
}

void set_flag_listener(void (*fn)(int id, bool on)) { g_flag_listener = fn; }

void hold_event_runs(bool on) { g_hold_runs = on ? 1 : 0; }

uint32_t take_held_runs() {
    const uint32_t n = g_held_runs;
    g_held_runs = 0;
    return n;
}
void set_cutscene_listener(void (*fn)(int map, int point)) { g_cutscene_fn = fn; }
bool take_failed_cutscene(int* map, int* point) {
    if (!g_cut_failed.pending) return false;
    g_cut_failed.pending = false;
    *map = g_cut_failed.map;
    *point = g_cut_failed.point;
    return true;
}
bool cutscene_loading() { return g_cut_wait.active; }
int world_map() { return world_map_now(); }
bool cutscene_playing() { return !cutscenes_idle(); }
void note_world_reset() { g_world_reset_at = GetTickCount64(); }

void set_bonfire_warp_listener(void (*fn)(int)) { g_bonfire_warp_fn = fn; }
void set_separation_listener(void (*fn)(bool host)) { g_separation_fn = fn; }
void set_bonfire_lit_listener(void (*fn)(int)) { g_bonfire_lit_fn = fn; }
void set_bonfire_kindle_listener(void (*fn)(int)) { g_bonfire_kindle_fn = fn; }

bool own_lordvessel() { return game::flag(kFlagLordvessel); }

uint32_t own_warps() {
    const WarpEntry* list = warp_list();
    uint32_t bits = 0;
    for (int i = 0; list && i < kWarpEntries; ++i) {
        if (game::flag(list[i].flag)) bits |= 1u << i;
    }
    return bits;
}

bool warp_destination(int bonfire) {
    const WarpEntry* list = warp_list();
    for (int i = 0; list && bonfire >= 0 && i < kWarpEntries; ++i) {
        if (list[i].bonfire == bonfire + 980) return game::flag(list[i].flag);
    }
    return false;
}

void set_host_world(bool known, bool lordvessel, uint32_t warps) {
    g_host_world_known = known;
    g_host_lordvessel = lordvessel;
    g_host_warps = warps;
}

void remote_bonfire_warp(int bonfire) {
    if (!g_bonfire_warp_orig || bonfire < 0) return;
    g_remote_call = true;
    world::bypass_limbo(true);
    g_bonfire_warp_orig(bonfire);
    world::bypass_limbo(false);
    g_remote_call = false;
}

void remote_bonfire_lit(int bonfire) {
    if (!g_bonfire_lit_orig || bonfire < 0) return;
    // An invader lights nothing in the world it invades, and takes nothing of its lights home (Grok f9f7497c).
    if (g_state.invader) return;
    world::note_lit_here(bonfire);
    if (world::bonfire_lit(bonfire)) {
        LOG_INFO("[coop] Bonfire %d: another player lit it, and it is lit here already (not lit again)", bonfire);
        return;
    }
    g_remote_call = true;
    g_bonfire_lit_orig(bonfire);
    g_remote_call = false;
}

void apply_remote_flag(int id, bool on) {
    if (!shared_flag(id)) return;
    if (game::flag(id) != on) note_flag_change(id);
    if (g_contested.count(id)) return;
    g_applying_remote = true;
    game::set_flag(id, on);
    g_applying_remote = false;
}

std::vector<uint8_t> world_flag_snapshot() {
    const uintptr_t efm = game::event_flag_man();
    if (!efm) return {};
    std::vector<uint8_t> out(2, 0);
    uint16_t n = 0;
    bool read_all = true;
    const bool ok = each_flag_block(efm + kStoreOwn, [&](int g, int a, int sb, uintptr_t block) {
        uint8_t bits[kBlockBytes];
        if (!copy_from_game(bits, block, kBlockBytes)) {
            read_all = false;
            return;
        }
        bool any = false;
        for (uint8_t b : bits) any |= b != 0;
        if (!any) return;
        const size_t at = out.size();
        out.resize(at + kSnapEntry);
        out[at] = static_cast<uint8_t>(g);
        out[at + 1] = static_cast<uint8_t>(a);
        out[at + 2] = static_cast<uint8_t>(sb);
        std::memcpy(&out[at + 3], bits, kBlockBytes);
        ++n;
    });
    if (!ok || !read_all) return {};
    std::memcpy(out.data(), &n, 2);
    return out;
}

int apply_world_flag_snapshot(const uint8_t* data, size_t size) {
    const uintptr_t efm = game::event_flag_man();
    uint16_t n = 0;
    if (!efm || !data || size < 2) return -1;
    std::memcpy(&n, data, 2);
    if (size < 2 + static_cast<size_t>(n) * kSnapEntry) return -1;
    // Where each block of the visited world's store is.
    std::map<uint32_t, uintptr_t> blocks;  // group << 16 | area << 8 | sub-block -> address
    if (!each_flag_block(efm + kStoreVisited, [&](int g, int a, int sb, uintptr_t block) {
            blocks[static_cast<uint32_t>(g << 16 | a << 8 | sb)] = block;
        })) {
        return -1;
    }
    for (uint16_t i = 0; i < n; ++i) {
        const uint8_t* e = data + 2 + static_cast<size_t>(i) * kSnapEntry;
        if (!blocks.count(static_cast<uint32_t>(e[0] << 16 | e[1] << 8 | e[2]))) return -1;
    }
    // The host's empty blocks are empty here too.
    for (const auto& [key, block] : blocks) {
        if (!copy_to_game(block, nullptr, kBlockBytes)) return -1;
    }
    for (uint16_t i = 0; i < n; ++i) {
        const uint8_t* e = data + 2 + static_cast<size_t>(i) * kSnapEntry;
        if (!copy_to_game(blocks[static_cast<uint32_t>(e[0] << 16 | e[1] << 8 | e[2])], e + 3, kBlockBytes)) return -1;
    }
    return n;
}

// ---------------------------------------------------------------- the host's world state (flags 0-1999)
// The flags below 10000 belong to no map (group 0, area 0, a block of 1000 per sub-block): the bosses killed (2-16),
// the bells rung (812, 813), the state of every NPC (1000-1999). A summoned player is given the host's sub-blocks 0,
// 1 and 5 by the game's join copy (0xD30A20 -> 0xD37F30), but a co-op guest of ours could keep the ones its visited-
// world store held already (its own progress, or a world it had been in before). Its game ran the host's world's
// events on that progress,
// and the game's event sync took the runs into the host's world (hk_event_sync): Darksim arrived at Firelink Shrine
// with both bells rung and the gargoyles dead in his copy, and the host's Lautrec went from his cell (1570) to Firelink
// (1577) and on to "gone to Anor Londo" (1578), the state in which he has killed the Firekeeper; another NPC (6060)
// moved on with them (2026-10-25, 11:18:08). The host sends its sub-blocks 0 and 1 to a co-op guest with the welcome
// and again on arrival, and the guest's visited store takes them, all but the flags that belong to the player
// (personal_flag), which come from the guest's own world.
// (D57: flag 4047 is in sub-block 4 of this block, so it is in no snapshot.)
constexpr int kGlobalSubBlocks[] = {0, 1};
constexpr size_t kGlobalEntry = 1 + kBlockBytes;  // sub-block, bits

namespace {

// Sub-block `sb` of the general block in a store (kStoreOwn or kStoreVisited), 0 if unreadable.
uintptr_t general_block(uintptr_t efm, uintptr_t store, int sb) {
    uintptr_t areas = 0, block = 0;
    uint32_t size = 0;
    if (!read_ptr(efm + store, &areas) || !areas || !read_ptr(areas + sb * kSubBlockSize, &block) ||
        !read32(areas + sb * kSubBlockSize + kSubBlockBytes, &size) || size != kBlockBytes) {
        return 0;
    }
    return block;
}

}  // namespace

std::vector<uint8_t> world_global_snapshot() {
    const uintptr_t efm = game::event_flag_man();
    if (!efm) return {};
    std::vector<uint8_t> out(1, 0);
    for (int sb : kGlobalSubBlocks) {
        const uintptr_t block = general_block(efm, kStoreOwn, sb);
        uint8_t bits[kBlockBytes];
        if (!block || !copy_from_game(bits, block, kBlockBytes)) return {};
        out.push_back(static_cast<uint8_t>(sb));
        out.insert(out.end(), bits, bits + kBlockBytes);
        ++out[0];
    }
    return out;
}

int apply_world_globals(const uint8_t* data, size_t size, std::string* changes) {
    const uintptr_t efm = game::event_flag_man();
    if (!efm || !data || size < 1 || size < 1 + data[0] * kGlobalEntry) return -1;
    int changed = 0;
    for (int i = 0; i < data[0]; ++i) {
        const uint8_t* e = data + 1 + i * kGlobalEntry;
        const int sb = e[0];
        if (std::find(std::begin(kGlobalSubBlocks), std::end(kGlobalSubBlocks), sb) == std::end(kGlobalSubBlocks)) {
            continue;
        }
        const uintptr_t visited = general_block(efm, kStoreVisited, sb), own = general_block(efm, kStoreOwn, sb);
        uint32_t want[kBlockBytes / 4], mine[kBlockBytes / 4], was[kBlockBytes / 4];
        if (!visited || !own || visited == own || !copy_from_game(mine, own, kBlockBytes) ||
            !copy_from_game(was, visited, kBlockBytes)) {
            return -1;
        }
        std::memcpy(want, e + 1, kBlockBytes);
        for (int idx = 0; idx < 1000; ++idx) {
            const uint32_t mask = 1u << (31 - (idx & 31));  // the getter's bit (0xD38C40; Remastered 0x4F23D0)
            uint32_t& w = want[idx >> 5];
            if (personal_flag(sb * 1000 + idx)) w = (w & ~mask) | (mine[idx >> 5] & mask);
            if ((w & mask) != (was[idx >> 5] & mask)) {
                if (++changed <= 24 && changes) {
                    *changes += (changes->empty() ? "" : " ") + std::to_string(sb * 1000 + idx) +
                                ((w & mask) ? "+" : "-");
                }
            }
        }
        if (!copy_to_game(visited, want, kBlockBytes)) return -1;
    }
    return changed;
}

// ---------------------------------------------------------------- who moves an enemy
// In the game's co-op every game bids for the enemies around (WorldChrMan's update 0xE40A20 -> 0xE6D250,
// stdcall(chr) ret 4: the authority level chr+0x204, plus 256 per step of the enemy's engagement (chr+0xF4), plus
// up to 255 for being near the local player: (1 - distance / 64) x 255). The session host's game hands each enemy
// to the highest bid (0xE57850 -> 0xE558F0) and tells the others (a guest takes its share at 0xE57850). A game
// runs an enemy's own AI (ComManipulator, chr+0x410) only if the enemy was handed to it (WorldChrMan+0x2B4 entry
// >= 0, read by 0xE3E250 from 0xE5A940) or has SetNoNetSync (chr+0x428); otherwise it follows the network
// (NetAIManipulator, chr+0x414). The engagement steps outweigh the distance, so a game far away can win: after the
// guest rested at the Undead Burg bridge bonfire, the host's game at Firelink won the Hellkite (the event
// "Set Network Update Authority" gives both games 4095), and the guest's dragon followed the host's copy, which
// had landed with no floor loaded so far from the host and fell through the bridge (2026-10-13). A game whose
// player is beyond the 64 m of the distance term bids the least (kBidFar) while another player stands nearer the enemy:
// the nearer player's game wins whenever it bids at all. Until 1.4.0 it did not bid then, which left an enemy with
// no game when the nearer player's game had no bid of its own for it: the Hellkite that flies over the Undead Burg's
// first bridge (1010302) waits out of sight, 83 to 102 m from a player in Firelink Shrine and 93 m from one on the
// bridge; with the Firelink player a metre nearer, the bridge player's game gave up its bid, Firelink's had none (the
// dragon was not active there), and nobody flew it (2026-10-29).
// Remastered: the bid is 0x330E70(rcx chr) -> eax (the same terms: authority chr+0x2AC, engagement chr+0x164, reach 64,
// cap 0x7FFF), called from WorldChrMan's update at 0x36F546 (its host 0x36F2E0 is Arxan-split; the call's bytes are
// checked). The character's controllers: current chr+0x70, own AI chr+0x570, network AI chr+0x578, SetNoNetSync
// chr+0x59C (likely); its net handle chr+0xDC; ChrCtrl chr+0x68, its AI bit at +0x100.
constexpr uintptr_t kNetPrioritySite = 0x36F546;  // PTDE 0x00E40C26
constexpr uintptr_t kNetPriority = 0x330E70;      // PTDE 0x00E6D250
constexpr float kBidReach = 64.0f;
constexpr uintptr_t kChrHandle = 0x8;          // PTDE 0x4
constexpr uintptr_t kChrManip = 0x70;          // PTDE 0x2C
constexpr uintptr_t kChrOwnAi = 0x570;         // PTDE 0x410
constexpr uintptr_t kChrNetAi = 0x578;         // PTDE 0x414
constexpr uintptr_t kChrNoNetSync = 0x59C;     // PTDE 0x428 (likely)
constexpr uintptr_t kChrMaxHp = 0x3EC;         // PTDE 0x2D8
constexpr uintptr_t kCtrlAi = 0x100;           // PTDE ChrCtrl+0xC0
std::vector<PeerSpot> g_peer_spots;

namespace {

using BidFn = uintptr_t (*)(uintptr_t chr, uintptr_t rdx, uintptr_t r8, uintptr_t r9);
BidFn g_net_priority_orig = nullptr;

float dist3(const game::Vec3& a, const game::Vec3& b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// The world's events switch an enemy's AI on and off in each game by that game's own player (Set Character AI State,
// ChrCtrl+0xC0 bit 0), so the copies can differ. A game whose copy has its AI off bids low (kBidAiOff) while another
// player is near enough to take the enemy, so it goes to a game where its AI runs; a player who fell counts too
// (their game still runs the enemy while they spectate). It still bids: a boss whose copies all sleep (the Asylum
// Demon on its perch, AI off in every game) must still be moved by some game. With no bid at all it was nobody's
// until the session host next handed enemies out, up to 2.5 s into its scripted leap, whose move only the game
// that moves it plays; the rest of the leap then started from the perch and ended on it (2026-10-18).
bool ai_off_here(uintptr_t chr) {
    uintptr_t ctrl = 0;
    uint8_t ai = 1;
    return read_ptr(chr + kChrCtrl, &ctrl) && ctrl && read8(ctrl + kCtrlAi, &ai) && !(ai & 1);
}

// A player who fell is no one for an enemy to fight, but the bid's nearness term counts from their body: a guest
// who fell in the Taurus Demon's arena outbid the host fighting it 9 m away, and the demon walked back to the body
// until the host came closer (2026-10-18). While a standing player is near the enemy, a fallen player's game bids
// low (kBidFallen): a standing player's game wins, unless its copy sleeps (kBidAiOff), when the fallen player's game,
// whose copy runs, keeps the enemy.
// The low bids, lowest first: a game whose player is beyond the distance term's 64 m while another player is nearer
// (kBidFar), one whose copy sleeps while another player is near (kBidAiOff, kBidAiOffKeep for the game that moves it
// now), one whose player fell while a standing player is near (kBidFallen). Each replaces a bid the game made itself
// (0xE6D250 says nothing at all for an enemy that game does not update), so none of them adds an enemy to the bidding;
// they only order the games that already bid: a nearer standing player's game always wins, and the enemy is never left
// with no game.
// An enemy no game updates (its rate below -1: out of every player's reach) gets no bid from any game (0xE6D250 returns
// 0 for it, 0xE40A20 adds none) and so belongs to no game: each shows it as moved by another game, and it stands where
// it was until a player's game updates it again and takes it at the session host's next hand-out. That is the game's
// own rule, and a solo game does the same in effect (its own enemy, not updated while out of its player's reach).
// 2026-10-18: a boss stood still about 80 s after the guest fell beside it while the host walked back from far away;
// the fallen guest's game, which updates the world around the teammate its camera follows (SpectateStreaming), does not
// update it either. A boss the fall would leave in mid-air keeps its fight's game (kHeldBosses).
// When the copies sleep in both games, both bid the same, and the enemy went back and forth between them at every
// hand-out: the Asylum Demon on its perch and the Stray Demon below changed hands every 1 to 5 s for the whole session
// (2026-11-02, two players in the Asylum). The game that moves it keeps it on a tie.
// Below them all, an invader's game (kBidInvader): in vanilla the world's enemies take no notice of an invader (its team,
// 16, is hostile to players only), and the co-op players fight them in their own games. An invader's game kept the game's
// own bid (invaders keep the game's rules, seamless_rules), whose engagement steps outweigh nearness, so it won enemies
// far from the invader: the Deck invading on 2026-11-07 moved enemies 109 m away around Syfur, which the Death Knell's
// view had woken in its game, they changed hands six times in 30 s, and on the invader's screen they attacked Syfur, who
// stood idle at full health in their own game ("invincible"). Now any co-op player's game that bids for an enemy moves
// it; the invader's moves only an enemy no co-op game bids for (one only it has awake), which then has someone. The
// co-op games' rules count an invader as no player: not a nearer player (kBidFar), nor one near a sleeping copy
// (kBidAiOff) or a fallen player's enemy (kBidFallen).
constexpr uint32_t kBidInvader = 1;
constexpr uint32_t kBidFar = 2;
constexpr uint32_t kBidAiOff = 3;
constexpr uint32_t kBidAiOffKeep = 4;
constexpr uint32_t kBidFallen = 5;
constexpr uint32_t kBidCap = 0x7FFF;  // the game's own cap (0xE6D250; Remastered 0x330E70)

// The character whose event animation is being watched (note_event_anim) and this game's last bid for it.
uintptr_t g_watch_chr = 0;
uint32_t g_watch_bid = 0;
double g_watch_bid_at = -100;

int attack_hold(uintptr_t chr);
bool moved_here(uintptr_t chr);
int lead_mode(uint32_t handle);
const char* mover(uintptr_t chr);

// A boss's entry event gives it the forced authority (Set Network Update Authority, 2004[28], Forced = 4095) in the
// host's game only: "SKIP IF Multiplayer State Client" skips that line in a guest's (the Taurus Demon's 11015383, and
// the Hellkites, Moonlight Butterfly, Sanctuary Guardian, Artorias, Manus, Pinwheel and others), so in the game's co-op
// the host's game moves those bosses the whole fight. There the host's game was the only one running the events that
// drive them; with guests running the world's events (hk_multiplay_test answers "host" in every game) each game whose
// player entered the fight gives the boss 4095 itself, and those games bid by nearness, as for every other boss. That
// is kept: the bids stay as every player's game makes them. A guest's game bidding without it (tried in 1.4.0) gave
// the boss to the host's game whenever the host was in the fight, however far back, and took it back from a guest
// fighting alone when the host walked in. The one change of hands in the 2026-10-29 Taurus fight (19:54:28) came two
// seconds after its last move ended (the attack lock), so it broke nothing off.
// The hand-out is every second since 1.4.0 (netrate.cpp, set_handout): an enemy far from the game that moves it gets to
// the near player's game at once. Between two players both near it, whose bids differ only by a few metres, it could
// then change hands every second too, and each change starts the enemy's AI over in another game (it stops, re-plans,
// turns, may take another target). So once an enemy comes to our game it stays at least kChangeHold, the pace of the
// game's own 3 s hand-out: our game bids the cap meanwhile, as for an attack. Not while our player is beyond the
// distance term's 64 m, has fallen, or our copy sleeps: then we are the wrong game anyway and it goes at once. The bids
// themselves are left as the game makes them (no bonus for the game that moves it: that changed who fought whom,
// afc7f76); only how soon after a change it may change again. An enemy we already have after a load is not held.
constexpr double kChangeHold = 3.0;
struct Gain {
    bool own = false;
    double at = -100;  // when it last came to us
};
std::unordered_map<uintptr_t, Gain> g_gains;

// The hold's bid: under an attack's (kBidCap), and the later the gain the higher. A game's bid reaches the host up to
// a second late (the report), so the game that has just lost an enemy could still be bidding its own hold when the
// host next handed it out: two holds at the cap tied, and the enemy went back and forth every second (the Asylum Demon
// before its fight and the hollows around it, every 1 to 5 s, at times every second for 10 s: 2026-11-02 evening). The
// newer gain now outbids the older one, so the game that has it keeps it.
uint32_t change_hold(uintptr_t chr, const game::Vec3& at, const game::Vec3& me) {
    const bool own = moved_here(chr);
    if (g_gains.size() > 4096) g_gains.clear();
    auto it = g_gains.find(chr);
    if (it == g_gains.end()) {
        g_gains.emplace(chr, Gain{own, -100});
        return 0;
    }
    Gain& g = it->second;
    if (own && !g.own) g.at = seconds();
    g.own = own;
    const double held = seconds() - g.at;
    if (!own || held >= kChangeHold) return 0;
    if (world::local_dead() || ai_off_here(chr) || dist3(me, at) > kBidReach) return 0;
    return kBidCap - 1 - static_cast<uint32_t>(held / kChangeHold * 255.0);
}

// A boss that keeps a state of its own between moves stays with the game that moves it through its fight (2.8.0).
// The Moonlight Butterfly flies between waypoints along the bridge: event 11205120 (one slot per point) gives it the
// next one (2004[41], points 1202180 and on) when it is inside that point's air region (1202220 and on) with SpEffect
// 10, and its flight 3020 ends there. A flight that starts outside every region gets no waypoint and never ends: it
// flies straight on along its heading, down and out of the arena (measured 2026-11-29, the same path at 30 and 200
// FPS). In the 2026-11-29 session it changed hands three times in 15 s around a landing (18:10:17 to 18:10:31), the
// last game's AI took off from where the others had left it and hovered to (197.0, 13.1, 66.6), 12 m past the last
// region, and its next flight was that endless one (13 m to -40 m high, 90 m off). In the game's own co-op the host's
// game moves these bosses the whole fight. Here the game that moves one keeps it while its player stands within the
// bid's reach and its copy's AI is on, and also while that player has fallen and their death waits for the fight
// (spectate::holding: their game still runs the world, the camera on a teammate, and the boss fights the teammates'
// characters there as the host's game fights a phantom's in the game's own co-op); the user asked for the fall to be
// covered too (2026-11-29), as it is the likeliest moment for a change of hands. It changes hands only when that game
// stops running the world (its reload once the fight is decided, a team wipe, leaving), its standing player goes far,
// or the AI sleeps there, and goes to the nearest player then as before.
bool chr_dead(uintptr_t chr);
constexpr int kHeldBosses[] = {1200801};
std::set<uintptr_t> g_held_boss_chrs;  // their characters here (boss_handover_tick)

// Our HP reaches 0 (world::local_dead) about 3 s before the death event starts the death wait (spectate::holding): in
// that gap the hold had let go, the hand-out (every second) gave the butterfly to the teammate mid-flight, and the
// wait that followed could not take it back (Grok review 43c336cd). The fall keeps it from its first moment, for
// kFallGrace s if no death wait follows (a team wipe's reload hands it over anyway).
constexpr double kFallGrace = 8.0;

bool boss_fight_hold(uintptr_t chr, const game::Vec3& at, const game::Vec3& me) {
    static double fell_at = -1;
    const bool fallen = world::local_dead();
    if (!fallen) {
        fell_at = -1;
    } else if (fell_at < 0) {
        fell_at = seconds();
    }
    if (!g_held_boss_chrs.count(chr) || !moved_here(chr) || chr_dead(chr) || ai_off_here(chr)) return false;
    // Fallen: kept while our death waits (our body may lie anywhere, below the bridge too), and from the fall until
    // that wait begins.
    if (fallen ? !spectate::holding() && seconds() - fell_at > kFallGrace : dist3(me, at) > kBidReach) return false;
    static std::set<uintptr_t> logged, logged_fallen;
    if (fallen) {
        if (logged_fallen.size() < 20 && logged_fallen.insert(chr).second) {
            LOG_INFO("[coop] Boss %llX: our player fell; this game keeps moving it while our death waits for the fight",
                     hx(chr));
        }
    } else if (logged.size() < 20 && logged.insert(chr).second) {
        LOG_INFO("[coop] Boss %llX: this game moves it in its fight and keeps it while our player stands within %.0f m "
                 "(%.0f m now)", hx(chr), kBidReach, dist3(me, at));
    }
    return true;
}

uint32_t net_priority(uintptr_t chr) {
    const uint32_t bid = static_cast<uint32_t>(g_net_priority_orig(chr, 0, 0, 0));
    // A held boss stays with its game first of all: a game whose player is dead makes no bid of its own, and with that
    // player's body far below the boss counted as one shown here only for the teammate; when the holder fell, the
    // boss went to no game at all (2026-11-29 test: both games had the Moonlight Butterfly as the other's from 3 s
    // after the fall, frozen in mid-air for a minute), and in the next try it went to the teammate's game 78 s on.
    // The fallen holder's game runs the world around that teammate while its death waits (SpectateStreaming).
    if (!g_state.invader && seamless_rules() && !g_peer_spots.empty() && g_held_boss_chrs.count(chr)) {
        game::Vec3 at{}, me{};
        if (game::chr_position(chr, &at)) {
            game::position(&me, nullptr);
            if (boss_fight_hold(chr, at, me)) return kBidCap - 1;
        }
    }
    // An enemy shown here only for another player near it (EnemiesNearOtherPlayers), or updated here only for the Death
    // Knell's view of a teammate (spectate::view_pinned): never ours to run. The view's fixed rate bids 6 x 256 against
    // a normal step's 4 x 256, and kept it when we stood within reach or the teammate was in another area, so the
    // hand-out could give the kneeling game the enemies around the teammate it watches (Grok review, 2026-11-26). The
    // body pins around our own standing character keep their bid.
    if (bid && (farenemies::shown_only(chr) || spectate::view_pinned(chr))) return 0;
    if (bid && g_state.active && g_state.invader && !g_state.leaving) {
        static bool told = false;
        if (!told) {
            told = true;
            LOG_INFO("[coop] Invading: our game bids the least for every enemy; the co-op players' games move them");
        }
        return kBidInvader;
    }
    uint32_t handle = 0;
    if (seamless_rules() && read32(chr + kChrNetHandle, &handle)) {
        const int lead = lead_mode(handle);
        if (lead >= 0) return lead == 1 ? kBidCap : 0;
    }
    if (!bid || !seamless_rules() || g_peer_spots.empty()) return bid;
    if (const int hold = attack_hold(chr)) return hold == 1 ? kBidCap : 0;
    game::Vec3 at{}, me{};
    if (!game::chr_position(chr, &at) || !game::position(&me, nullptr)) return bid;
    // Positions compare only within an area (the map id's top byte: the Undead Burg, Firelink Shrine and the Depths are
    // one); a player in another area (the Undead Asylum) stands in other coordinates and is near nothing here.
    const int area = (here_map() >> 24) & 0xFF;
    auto elsewhere = [area](const PeerSpot& p) { return p.map == -1 || ((p.map >> 24) & 0xFF) != area; };
    if (const uint32_t hold = change_hold(chr, at, me)) return hold;
    if (world::local_dead()) {
        for (const PeerSpot& p : g_peer_spots) {
            if (p.dead || p.invader || elsewhere(p) ||
                dist3(game::Vec3{p.pos[0], p.pos[1], p.pos[2]}, at) > kBidReach) {
                continue;
            }
            static std::set<uintptr_t> logged;
            if (logged.size() < 30 && logged.insert(chr).second) {
                LOG_INFO("[coop] Enemy %llX at (%.1f, %.1f, %.1f): we fell; a low bid from here while a standing "
                         "player is near it", hx(chr), at.x, at.y, at.z);
            }
            return kBidFallen;
        }
    }
    if (ai_off_here(chr)) {
        for (const PeerSpot& p : g_peer_spots) {
            if (p.invader || elsewhere(p) || dist3(game::Vec3{p.pos[0], p.pos[1], p.pos[2]}, at) > kBidReach) continue;
            static std::set<uintptr_t> logged;
            if (logged.size() < 30 && logged.insert(chr).second) {
                LOG_INFO("[coop] Enemy %llX at (%.1f, %.1f, %.1f): its AI is off in this game; the lowest bid from here "
                         "while another player is near it", hx(chr), at.x, at.y, at.z);
            }
            // The bid's high word (0xE56270 packs bid << 16 | index); the highest wins.
            return moved_here(chr) ? kBidAiOffKeep : kBidAiOff;
        }
    }
    const float mine = dist3(me, at);
    if (mine <= kBidReach) return bid;
    for (const PeerSpot& p : g_peer_spots) {
        if (p.dead || p.invader || elsewhere(p)) continue;
        const float theirs = dist3(game::Vec3{p.pos[0], p.pos[1], p.pos[2]}, at);
        if (theirs < mine) {
            static std::set<uintptr_t> logged;
            if (logged.size() < 30 && logged.insert(chr).second) {
                LOG_INFO("[coop] Enemy %llX at (%.1f, %.1f, %.1f): the lowest bid from here (we are %.0f m away, a player "
                         "in map %08X is %.0f m away)",
                         hx(chr), at.x, at.y, at.z, mine, p.map, theirs);
            }
            return kBidFar;
        }
    }
    return bid;
}

void note_sleeper_bid(uintptr_t chr, uint32_t bid);

uintptr_t hk_net_priority(uintptr_t chr, uintptr_t, uintptr_t, uintptr_t) {
    const uint32_t bid = net_priority(chr);
    if (chr == g_watch_chr) {
        g_watch_bid = bid;
        g_watch_bid_at = seconds();
    }
    note_sleeper_bid(chr, bid);
    return bid;
}

// Which game moves the Hellkite (1010300), with where it is: logged when that changes and every 60 s while it
// exists here, for the 2026-10-13 report (the dragon fell through the bridge after a rest). Every 10 s until 1.3.0
// filled a fifth of the 2026-10-25 host log with the same line.
constexpr int kWatchedEnemies[] = {1010300};

void track_watched_enemies() {
    static double last = 0;
    static int lines = 0;
    const double t = seconds();
    if (t - last < 0.5 || lines > 200 || !g_state.active || game::loading()) return;
    last = t;
    static std::map<int, std::pair<int, double>> seen;  // entity -> (control, last line)
    for (int entity : kWatchedEnemies) {
        const uintptr_t chr = chr_by_entity(entity);
        uintptr_t current = 0, own_ai = 0, net_ai = 0;
        uint32_t no_sync = 0;
        game::Vec3 at{}, me{};
        if (!chr || !read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrOwnAi, &own_ai) ||
            !read_ptr(chr + kChrNetAi, &net_ai) || !game::chr_position(chr, &at)) {
            continue;
        }
        const int control = current == own_ai ? 1 : current == net_ai ? 2 : 0;
        auto& s = seen[entity];
        if (control == s.first && t - s.second < 60.0) continue;
        s = {control, t};
        game::position(&me, nullptr);
        read32(chr + kChrNoNetSync, &no_sync);  // SetNoNetSync (low byte)
        ++lines;
        LOG_INFO("[coop] Enemy %d: moved by %s, at (%.1f, %.1f, %.1f), %.0f m from us%s", entity,
                 control == 1 ? "this game (own AI)" : control == 2 ? "another game (network)" : "neither (?)", at.x,
                 at.y, at.z, dist3(me, at), (no_sync & 0xFF) ? ", no net sync" : "");
    }
}

// ---------------------------------------------------------------- enemies an event keeps asleep
// An ambush is a map event that switches an enemy's AI off at load and on again when its condition passes: the Undead
// Burg's hollow behind the crates (11015110: 1010102, attack 3000 once the player is within 5 m, then AI on). In the
// 2026-11-01 test it never jumped in any game, host or guest, alone or not: it stood a few seconds and then fought as a
// plain hollow, and no game logged its event's animation or its AI being switched on. So for each enemy whose AI an
// event switched off here: once we come within kSleeperNear, where that event stands (its line, the player its
// conditions test: 10000 ours, 10001 on another player's), the distance as its test takes it (EcTestDistance 0xBB6740 ->
// 0xD71480: four components, w included), our bid and who moves it; then any change of mover or AI while we are near.
// Remastered: an event instance's +0x20 is its run word's pointer, +0x30 its id (PTDE +0x28), +0x58 its player (PTDE
// +0x44; map-rules.md).
constexpr uintptr_t kEventPc = 0x20;      // PTDE 0x20
constexpr float kSleeperNear = 8.0f;
struct Sleeper {
    uintptr_t chr = 0;
    uintptr_t ev = 0;  // the event instance that switched it off (alive while it runs; read guarded)
    int event = 0;
    double since = 0;
    bool told = false;
    int mover = -1;  // 1 this game, 2 another, 0 neither
    bool ai = false;
    uint32_t bid = 0;
    double bid_at = -100;
};
std::map<int, Sleeper> g_sleepers;  // entity -> sleeper
int g_sleeper_lines = 0;

// The position a distance test reads (chr+0x28 -> +0x1C -> +0x10: x, y, z, w). Remastered: the character's position
// getter (0x321B70, from its physics), all four words.
bool test_position(uintptr_t chr, float out[4]) {
    if (!chr) return false;
    alignas(16) float pos[4] = {};
    __try {
        const float* p = reinterpret_cast<ChrPositionFn>(va(kChrPosition))(chr, pos);
        for (int i = 0; i < 4; ++i) out[i] = p[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

int mover_kind(uintptr_t chr) {
    uintptr_t current = 0, own_ai = 0, net_ai = 0;
    if (!read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrOwnAi, &own_ai) ||
        !read_ptr(chr + kChrNetAi, &net_ai)) {
        return 0;
    }
    return current == own_ai ? 1 : current == net_ai ? 2 : 0;
}

void note_sleeper(int entity, uintptr_t chr, int state) {
    if (!state) {
        if (!g_cur_event || g_sleepers.size() >= 64) return;
        uint32_t id = 0;
        read32(g_cur_event + kEventId, &id);
        Sleeper s;
        s.chr = chr;
        s.ev = g_cur_event;
        s.event = static_cast<int>(id);
        s.since = seconds();
        g_sleepers[entity] = s;
        return;
    }
    const auto it = g_sleepers.find(entity);
    if (it == g_sleepers.end()) return;
    if (it->second.told && ++g_sleeper_lines <= 120) {
        LOG_INFO("[coop] Enemy %d: its AI is on again after %.1f s asleep", entity, seconds() - it->second.since);
    }
    g_sleepers.erase(it);
}

void note_sleeper_bid(uintptr_t chr, uint32_t bid) {
    if (g_sleepers.empty()) return;
    for (auto& [entity, s] : g_sleepers) {
        if (s.chr != chr) continue;
        s.bid = bid;
        s.bid_at = seconds();
        return;
    }
}

// The ambush of the 2026-11-01 report, looked at 3 s after every load: whether its event is already done here (its own
// flag, 11015110, a temporary one: a load at home clears it, but a guest takes the host's temporary flags with the
// host's map flags on arrival, and an event that finds it on ends at once with the crates broken and the hollow awake),
// and the hollow's AI.
struct Ambush {
    int event;
    int enemy;
};
constexpr Ambush kWatchedAmbushes[] = {{11015110, 1010102}};

void look_at_ambushes(const char* when) {
    static int lines = 0;
    for (const Ambush& a : kWatchedAmbushes) {
        const uintptr_t chr = chr_by_entity(a.enemy);
        if (!chr || lines >= 40) continue;
        ++lines;
        const int mover = mover_kind(chr);
        LOG_INFO("[coop] Ambush %d, %s: its event's flag is %s here; enemy %d's AI %s, moved by %s", a.event, when,
                 game::flag(a.event) ? "on (done: no ambush on this load)" : "off", a.enemy,
                 ai_off_here(chr) ? "off (waiting)" : "on", mover == 1 ? "this game" : mover == 2 ? "another game" : "neither");
    }
}

void track_sleepers() {
    static double last = 0;
    static bool was_loading = false;
    static double loaded_at = 0;
    const double t = seconds();
    // A load frees the characters and the events; the new map's events switch theirs off during or right after it.
    const bool loading = game::loading();
    if (loading && !was_loading) g_sleepers.clear();
    if (!loading && was_loading) {
        loaded_at = t;
        if (g_state.active) look_at_ambushes("as the load ended");
    }
    was_loading = loading;
    if (!loading && loaded_at > 0 && t - loaded_at >= 3.0) {
        loaded_at = 0;
        if (g_state.active) look_at_ambushes("3 s after the load");
    }
    if (loading || t - last < 0.5 || g_sleepers.empty() || !g_state.active) return;
    last = t;
    float me[4] = {};
    if (!test_position(game::player(), me)) return;
    for (auto it = g_sleepers.begin(); it != g_sleepers.end();) {
        Sleeper& s = it->second;
        if (chr_by_entity(it->first) != s.chr) {
            it = g_sleepers.erase(it);
            continue;
        }
        float at[4] = {};
        if (!test_position(s.chr, at)) {
            ++it;
            continue;
        }
        const float dx = me[0] - at[0], dy = me[1] - at[1], dz = me[2] - at[2], dw = me[3] - at[3];
        const float d3 = std::sqrt(dx * dx + dy * dy + dz * dz), d4 = std::sqrt(dx * dx + dy * dy + dz * dz + dw * dw);
        const int mover = mover_kind(s.chr);
        const bool ai = !ai_off_here(s.chr);
        char bid[24] = "none lately";
        if (t - s.bid_at <= 1.0) sprintf_s(bid, "%u", s.bid);
        if (d3 <= kSleeperNear && !s.told) {
            s.told = true;
            uintptr_t pc = 0;
            uint32_t player = 0;
            uint16_t line = 0xFFFF;
            if (read_ptr(s.ev + kEventPc, &pc) && pc >= 0x10000) {
                uint32_t v = 0;
                if (read32(pc, &v)) line = static_cast<uint16_t>(v & 0xFFFF);
            }
            read32(s.ev + kEventPlayer, &player);
            if (++g_sleeper_lines <= 120) {
                LOG_INFO("[coop] Enemy %d, asleep %.0f s (its AI switched off by event %d): we are %.1f m from it (%.2f as "
                         "the event's test counts, w %.2f / %.2f); the event is at line %d, testing player %d; AI here %s, "
                         "moved by %s, our bid %s", it->first, t - s.since, s.event, d3, d4, me[3], at[3],
                         line == 0xFFFF ? -1 : static_cast<int>(line), static_cast<int>(player), ai ? "on" : "off",
                         mover == 1 ? "this game" : mover == 2 ? "another game" : "neither", bid);
            }
        } else if (s.told && d3 <= 3 * kSleeperNear && (mover != s.mover || ai != s.ai) && ++g_sleeper_lines <= 120) {
            LOG_INFO("[coop] Enemy %d (asleep by event %d): now moved by %s, AI here %s; we are %.1f m from it, our bid %s",
                     it->first, s.event, mover == 1 ? "this game" : mover == 2 ? "another game" : "neither",
                     ai ? "on" : "off", d3, bid);
        }
        s.mover = mover;
        s.ai = ai;
        ++it;
    }
}

}  // namespace

// The boss fight's characters (the boss gauges: handles at MenuMan+0xF64 / +0xF78, -1 none): which game moves them,
// whether their AI is on in this game (Set Character AI State: ChrCtrl+0xC0 bit 0, 0xD6C3F0) and what this game bids,
// for the 2026-10-17 report. After a team wipe the guest walked into the Asylum Demon's hall first, and the demon
// then fought only while the host stood close to it and paused when the host walked away. Logged when that changes
// and every 10 s during the fight. The bosses an event woke in this game are followed too, gauge or not: a player
// waiting outside the fight has no gauge, but their game still runs the boss.
// Remastered: MenuMan's gauges at +0x1050 (two of 0x14: the name, then the handle at +4; 0x71CE40), so the handles at
// +0x1054 / +0x1068.
constexpr uintptr_t kMenuManVar = 0x1C88D98;   // PTDE 0x013786D0
constexpr uintptr_t kGaugeHandle1 = 0x1054;    // PTDE 0xF64
constexpr uintptr_t kGaugeHandle2 = 0x1068;    // PTDE 0xF78

// A character by its handle (ChrIns+4). The map's characters are in WorldChrMan's tables by the handle's index and
// slot; the players' (0x10044000 and on: ours, then the others') in its player list.
// Remastered (0x371460): the handle is ChrIns+8; the players WorldChrMan +0x38 count, +0x40 entries (0x38 each, the
// character first); the tables at +0x440 + index * 8, each {count, entries (+8), 0x38 each with the character first}.
uintptr_t chr_of_handle(uint32_t handle) {
    uintptr_t wcm = 0, table = 0, entries = 0, chr = 0;
    uint32_t count = 0;
    if (handle == 0xFFFFFFFF || !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm) return 0;
    // The players: WorldChrMan +0x38 count, +0x40 their entries (0x38 each, the character first; ours is entry 0).
    uint32_t players = 0;
    uintptr_t arr = 0;
    if (read32(wcm + 0x38, &players) && read_ptr(wcm + 0x40, &arr) && arr) {
        for (uint32_t i = 0; i < players && i < 8; ++i) {
            uintptr_t p = 0;
            uint32_t h = 0;
            if (read_ptr(arr + i * 0x38, &p) && p && read32(p + kChrHandle, &h) && h == handle) return p;
        }
    }
    const uint32_t index = (handle >> 14) & 0x3F, slot = handle & 0x3FFF;
    // The game's own bound on the table (0x371460, 0x3714B0): index < [[WorldChrMan+0x10]+0x18] + 2. A stale or
    // foreign handle past it has no character here (it used to read past the tables).
    uintptr_t sets = 0;
    uint32_t set_count = 0;
    if (!read_ptr(wcm + 0x10, &sets) || !sets || !read32(sets + 0x18, &set_count) ||
        static_cast<int32_t>(index) >= static_cast<int32_t>(set_count) + 2) {
        return 0;
    }
    if (!read_ptr(wcm + 0x440 + index * 8, &table) || !table || !read32(table, &count) || slot >= count ||
        !read_ptr(table + 8, &entries) || !read_ptr(entries + slot * 0x38, &chr)) {
        return 0;
    }
    return chr;
}
namespace {

void track_boss_control() {
    static double last = 0;
    static int lines = 0;
    const double t = seconds();
    if (t - last < 0.5 || lines > 300 || !g_state.active || game::loading()) return;
    last = t;
    static std::map<uintptr_t, std::pair<int, double>> seen;  // character -> (state, last line)
    // The characters: (character, entity or 0, gauge handle or -1).
    struct Followed {
        uintptr_t chr;
        int entity;
        uint32_t gauge;
    };
    std::vector<Followed> bosses;
    uintptr_t mm = 0;
    if (read_ptr(va(kMenuManVar), &mm) && mm) {
        for (uintptr_t off : {kGaugeHandle1, kGaugeHandle2}) {
            uint32_t h = 0xFFFFFFFF;
            if (!read32(mm + off, &h) || h == 0xFFFFFFFF) continue;
            if (const uintptr_t chr = chr_of_handle(h)) bosses.push_back({chr, 0, h});
        }
    }
    for (int entity : g_awake_bosses) {
        const uintptr_t chr = chr_by_entity(entity);
        if (!chr) continue;
        bool known = false;
        for (auto& b : bosses) {
            if (b.chr != chr) continue;
            b.entity = entity;
            known = true;
        }
        if (!known) bosses.push_back({chr, entity, 0xFFFFFFFF});
    }
    for (const Followed& b : bosses) {
        const uintptr_t chr = b.chr;
        uintptr_t current = 0, own_ai = 0, net_ai = 0, ctrl = 0;
        uint32_t engage = 0, authority = 0;
        uint8_t ai = 0;
        game::Vec3 at{}, me{};
        if (!read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrOwnAi, &own_ai) ||
            !read_ptr(chr + kChrNetAi, &net_ai) || !read_ptr(chr + kChrCtrl, &ctrl) || !read8(ctrl + kCtrlAi, &ai) ||
            !game::chr_position(chr, &at)) {
            continue;
        }
        read32(chr + 0x164, &engage);     // PTDE 0xF4
        read32(chr + 0x2AC, &authority);  // PTDE 0x204
        const int control = current == own_ai ? 1 : current == net_ai ? 2 : 0;
        const int state = control * 2 + (ai & 1);
        auto& s = seen[chr];
        if (state == s.first && t - s.second < 10.0) continue;
        s = {state, t};
        game::position(&me, nullptr);
        ++lines;
        char name[48];
        if (b.entity) {
            sprintf_s(name, "%d%s", b.entity, b.gauge == 0xFFFFFFFF ? " (no gauge here)" : "");
        } else {
            sprintf_s(name, "%08X", b.gauge);
        }
        // The speed above which its copy jumps to an update instead of moving there (netrate.cpp; diagnostic). PTDE
        // reads the NetAIManipulator's +0x80; its Remastered twin is not mapped (netrate's), so none is printed.
        LOG_INFO("[coop] Boss %s: moved by %s, its AI %s in this game (engagement %u, authority %u), at (%.1f, %.1f, "
                 "%.1f), %.0f m from us",
                 name, control == 1 ? "this game (own AI)" : control == 2 ? "another game (network)" : "neither (?)",
                 (ai & 1) ? "on" : "off", engage, authority, at.x, at.y, at.z, dist3(me, at));
    }
}

}  // namespace

// Set Character AI State (0xD6C3F0: eax = entity, stdcall(state); from EMEVD 2004[01] at 0xBC299A and from Lua at
// 0xD5FDA4) on a boss (team 7): logged with the event that ran it and whether another player's game started that
// run (event sync), to see which run decides a boss's AI in each game (diagnostic).
// Which bosses' fights began in this game (awake_boss): a boss fight's events wake the boss when the fight begins
// (all but four of the bosses below: 1410802, 1510801, 1510811 and 1600800 are never switched on) and put it to
// sleep when it starts over. A run another game started can stop short of the switch in ours: a "wait for the
// animation to end" (the Taurus Demon's leap, 11015382) does not end on a copy the network moves, so a player far
// from the fight never got there and kept its fight going through a rest (2026-10-18). So the fight also counts as
// begun at an event animation on the boss (every one in the maps' events belongs to a fight), at our own boss gauge,
// and at a teammate's report of their gauge's boss.
// Remastered: 0x480CB0(rcx Lua events, edx entity, r8b state), called by EMEVD 2004[01] (0x7CE8B2) and Lua's
// EnableLogic (0x4ABD70).
constexpr uintptr_t kSetAiState = 0x480CB0;  // PTDE 0x00D6C3F0
constexpr uint32_t kBossTeam = 7;            // chr+0xD8 of a boss (PTDE chr+0x74)
using SetAiFn = uintptr_t (*)(uintptr_t lua, int entity, uintptr_t state, uintptr_t r9);
SetAiFn g_set_ai_orig = nullptr;
// The bosses with a health bar: the entities of every "Display Boss Health Bar" (2003[11]) in the maps' events,
// the DLC's included.
constexpr int kGaugeBosses[] = {1000800, 1010700, 1010750, 1010800, 1010801, 1100160, 1200800, 1200801,
                                1210401, 1210800, 1210820, 1210840, 1300800, 1310800, 1400800, 1410400,
                                1410600, 1410700, 1410802, 1500800, 1510650, 1510800, 1510801, 1510810,
                                1510811, 1600800, 1600810, 1700700, 1700800, 1800800, 1810800, 1810810};

bool detail::gauge_boss(int entity) {
    return std::find(std::begin(kGaugeBosses), std::end(kGaugeBosses), entity) != std::end(kGaugeBosses);
}

namespace {

void mark_awake(int entity, const char* why) {
    if (!gauge_boss(entity) || !g_awake_bosses.insert(entity).second) return;
    LOG_INFO("[coop] Boss %d: its fight began in this game (%s)", entity, why);
}

// A rest rebuilds characters, so a remembered answer is checked again before it is used.
int gauge_boss_of(uintptr_t chr) {
    if (!chr) return 0;
    const auto it = g_boss_of_chr.find(chr);
    if (it != g_boss_of_chr.end() && chr_by_entity(it->second) == chr) return it->second;
    for (int e : kGaugeBosses) {
        if (chr_by_entity(e) != chr) continue;
        g_boss_of_chr[chr] = e;
        return e;
    }
    return 0;
}

bool chr_dead(uintptr_t chr) {
    int32_t hp = 1;
    return chr && read(chr + kChrHp, &hp) && hp <= 0;
}

// The boss of our first boss gauge (0 none), checked twice a second. A gauge whose boss is dead is no fight: a player
// far from the Bell Gargoyles' fight had the second gargoyle's entry run end after the fight, and its game showed that
// dead gargoyle's empty gauge when they walked up; their report told every game a boss fight was on (2026-10-25,
// 11:41). The game takes a gauge down itself when its fight is won; one whose bosses have all been dead for 10 s is
// taken down here (MenuMan +0xF60, two slots of 0x14: as the game's own clearing, 0xC2A460).
// Remastered: the slots at +0x1050 (the clearing is inlined).
constexpr uintptr_t kGaugeSlots = 0x1050;  // PTDE 0xF60
int g_own_gauge_boss = 0;
double g_dead_gauge_since = 0;

void own_gauge_tick() {
    static double last = 0;
    const double t = seconds();
    if (t - last < 0.5) return;
    last = t;
    g_own_gauge_boss = 0;
    uintptr_t mm = 0;
    if (game::loading() || !read_ptr(va(kMenuManVar), &mm) || !mm) {
        g_dead_gauge_since = 0;
        return;
    }
    int shown = 0, dead = 0;
    for (uintptr_t off : {kGaugeHandle1, kGaugeHandle2}) {
        uint32_t h = 0xFFFFFFFF;
        if (!read32(mm + off, &h) || h == 0xFFFFFFFF) continue;
        ++shown;
        const uintptr_t chr = chr_of_handle(h);
        const int entity = gauge_boss_of(chr);
        if (chr_dead(chr)) {
            ++dead;
            continue;
        }
        if (!entity) continue;
        if (!g_own_gauge_boss) g_own_gauge_boss = entity;
        mark_awake(entity, "our boss gauge");
    }
    if (!shown || dead < shown) {
        g_dead_gauge_since = 0;
        return;
    }
    if (g_dead_gauge_since == 0) g_dead_gauge_since = t;
    if (t - g_dead_gauge_since < 10.0) return;
    g_dead_gauge_since = 0;
    for (uintptr_t slot = 0; slot < 2; ++slot) {
        const uintptr_t s = mm + kGaugeSlots + slot * 0x14;
        const int32_t none = -1, zero = 0;
        const uint8_t off = 0;
        write(s, &none, 4);
        write(s + 4, &none, 4);
        write(s + 8, &zero, 4);
        write(s + 0xC, &zero, 4);
        write(s + 0x10, &off, 1);
    }
    LOG_INFO("[coop] Boss gauge taken down: its boss has been dead for 10 s (the fight's own end did not come here)");
}

}  // namespace

int own_gauge_boss() { return g_own_gauge_boss; }

bool gauge_boss_dead(uint32_t handle) { return chr_dead(chr_of_handle(handle)); }

namespace {

// Diagnostic for the 2026-10-25 report (Solaire, summoned by the host, swung at a guest who came near him, neither
// hurting the other): while an NPC is in the party, each entry's character type (+0x70) and team (+0x74, the relation
// table's row; 0xE68C80 may answer otherwise) whenever they change.
// Remastered: the party's entries at +0x1C (six of 0x14: handle, type; PTDE four at +0x18); type +0xD4, team +0xD8.
constexpr uintptr_t kPartyEntries = 0x1C;  // PTDE 0x18
constexpr uintptr_t kChrType = 0xD4;       // PTDE 0x70
void party_team_tick() {
    static double last = 0;
    static std::string logged;
    static int lines = 0;
    const double t = seconds();
    if (t - last < 1.0 || lines >= 40) return;
    last = t;
    const uintptr_t gm = game::game_man();
    uintptr_t party = 0;
    if (!g_state.active || game::loading() || !gm || !read_ptr(gm + game::kGmParty, &party) || party < 0x10000) return;
    std::string line;
    bool npc = false;
    for (uint32_t i = 0; i < static_cast<uint32_t>(partylist::entries()); ++i) {
        uint32_t handle = 0xFFFFFFFF, type = 0, chr_type = 0, team = 0;
        if (!read32(party + kPartyEntries + i * 0x14, &handle) || handle == 0xFFFFFFFF) continue;
        read32(party + kPartyEntries + i * 0x14 + 4, &type);
        const uintptr_t chr = chr_of_handle(handle);
        if (chr) {
            read32(chr + kChrType, &chr_type);
            read32(chr + kChrTeam, &team);
        }
        npc |= type == 2;
        char e[64];
        std::snprintf(e, sizeof(e), "%s[%u] %s chr type %u team %u", line.empty() ? "" : ", ", i,
                      chr == game::player() ? "us" : type == 2 ? "NPC" : "player", chr_type, team);
        line += e;
    }
    if (!npc || line == logged) return;
    logged = line;
    ++lines;
    LOG_INFO("[coop] Party teams: %s", line.c_str());
}

int action_of(uintptr_t chr);
int entity_of_chr(uintptr_t chr) {
    uint32_t e = 0;
    return chr && read32(chr + kChrEntity, &e) ? static_cast<int>(e) : 0;
}

// How a lizard went from standing to disabled. Its own burrowing sets the disable bit without the game's disable call
// (0xE69A40: edi = character, stdcall(disabled)); the world's events that keep a lizard gone use that call (tested
// 2026-11-29: the Undead Burg lizard, killed in the host's world, by 11015130 and 11010710 at a load), and so does our
// hide_lizard. The burrowing action read at ctrl+0x350 told them apart until a character is made again (a rest's, or
// ours below): its new controller keeps the animation elsewhere, and that field stood at a stale value ("animation
// 500" through a burrowing), so the escapes of every lizard a rest had made again went unseen. An escape now is a
// disable that came without that call.
// Remastered: 0x325B20(rcx chr, dl disabled), the same toggle of [chr+0x18]+0x20 bit 0.
constexpr uintptr_t kSetDisabledFn = 0x325B20;  // PTDE 0x00E69A40
using SetDisabledDetourFn = uintptr_t (*)(uintptr_t chr, uintptr_t disabled, uintptr_t r8, uintptr_t r9);
SetDisabledDetourFn g_set_disabled_orig = nullptr;
std::map<uintptr_t, double> g_lizard_called_off;  // lizard character -> when the game's disable call last hid it

void note_disable(uintptr_t chr, uint32_t disabled, uintptr_t ret);

// PTDE's naked hook passed edi, the argument and the return address on; here the detour has them as arguments.
uintptr_t hk_set_disabled(uintptr_t chr, uintptr_t disabled, uintptr_t r8, uintptr_t r9) {
    note_disable(chr, static_cast<uint32_t>(disabled & 0xFF), reinterpret_cast<uintptr_t>(_ReturnAddress()));
    return g_set_disabled_orig(chr, disabled, r8, r9);
}

// Every crystal lizard (model c3300) in the game's maps, where the map places it (MSB).
struct Lizard {
    int entity;
    float x, y, z;
};
constexpr Lizard kCrystalLizards[] = {
    {1010400, 59.19f, 17.21f, -123.3f},    {1200400, 162.0f, -35.44f, -58.5f},     {1210200, 847.6f, -354.05f, 726.2f},
    {1210201, 891.61f, -311.96f, 790.96f}, {1210202, 950.26f, -370.19f, 956.52f},  {1210203, 890.93f, -454.13f, 911.8f},
    {1210204, 954.42f, -305.21f, 802.61f}, {1300500, 31.14f, -122.0f, 286.34f},    {1300501, 30.55f, -121.67f, 288.79f},
    {1310400, 34.0f, -234.4f, -23.0f},     {1320201, -334.36f, -262.44f, 137.57f}, {1320202, -329.86f, -262.36f, 138.06f},
    {1320203, -327.92f, -262.13f, 140.62f}, {1320204, -340.89f, -261.5f, 143.02f}, {1320205, -321.71f, -251.64f, 131.3f},
    {1320206, -317.32f, -261.49f, 109.75f}, {1320207, -331.01f, -292.18f, 125.13f}, {1320208, -328.31f, -292.34f, 124.13f},
    {1320209, -350.39f, -249.65f, 110.11f}, {1320210, -336.12f, -244.76f, 126.7f}, {1410110, 285.15f, -360.18f, 196.15f},
    {1700450, 300.58f, 372.82f, 509.6f},   {1700451, 231.88f, 160.49f, 725.59f},  {1700452, 230.77f, 160.12f, 727.89f},
    {1700453, 231.2f, 160.27f, 726.67f}};
// NpcThinkParam 330000 and 330001 (every lizard's): eye_dist 30 all around (eye_angY 180), ear_dist 10.
constexpr float kLizardSight = 30.0f;
constexpr double kLizardReturnQuiet = 15.0;  // after a return, older lists that still name it are not taken
std::set<int> g_escaped_lizards;             // the session's
std::map<int, uintptr_t> g_lizards_standing;  // entity -> our character, seen alive and enabled since our last load
std::map<int, double> g_lizard_returned;      // entity -> when the host's word brought it back
std::vector<int> g_lizards_to_make;           // to be made again on the next frame

const Lizard* crystal_lizard(int entity) {
    for (const Lizard& l : kCrystalLizards) {
        if (l.entity == entity) return &l;
    }
    return nullptr;
}

void note_disable(uintptr_t chr, uint32_t disabled, uintptr_t ret) {
    if (!(disabled & 0xFF) || !chr) return;
    const int e = entity_of_chr(chr);
    if (!crystal_lizard(e)) return;
    int32_t hp = 0;
    if (!read(chr + kChrHp, &hp) || hp <= 0) return;
    if (g_lizard_called_off.size() > 64) g_lizard_called_off.clear();
    g_lizard_called_off[chr] = seconds();
    uint32_t ev = 0;
    if (g_cur_event) read32(g_cur_event + kEventId, &ev);
    static int lines = 0;
    if (++lines <= 20) {
        LOG_INFO("[coop] Crystal lizard %d disabled by the game's call (%s %d, caller %llX): no escape", e,
                 g_cur_event ? "event" : "no map event", static_cast<int>(ev), hx(ret));
    }
}

// The game's disable ([[chr+0xC]+0x14] bit 0: the escape's, the event command's and 0xE69A40's). Remastered:
// [chr+0x18]+0x20 bit 0.
constexpr uintptr_t kChrSub = 0x18;          // PTDE 0xC
constexpr uintptr_t kSubDisabled = 0x20;     // PTDE 0x14
bool chr_disabled(uintptr_t chr) {
    uintptr_t sub = 0;
    uint8_t flags = 0;
    return read_ptr(chr + kChrSub, &sub) && sub && read8(sub + kSubDisabled, &flags) && (flags & 1);
}

// Set Character AI State (0xD6C3F0: eax = entity, stdcall(on)), past our hook (no "switched" lines for it).
// Remastered: 0x480CB0's rcx (the Lua events) is not read (it takes WorldChrMan itself), so none is passed.
void set_ai_state(int entity, int on) {
    const SetAiFn fn = g_set_ai_orig ? g_set_ai_orig : reinterpret_cast<SetAiFn>(va(kSetAiState));
    __try {
        fn(0, entity, static_cast<uintptr_t>(on & 0xFF), 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// A standing copy of an escaped lizard, gone as the escape leaves it: disabled, and its AI off. The escape's own
// lizard keeps its AI but stands held in its burrowing; a copy we hide stands in the open, and its AI walked it
// with no collision: one fell to its death in a test (2026-11-29, Darkroot Basin), and the world's event gave its
// drop as for a kill.
void hide_lizard(uintptr_t chr, int entity) {
    disable_chr(chr);
    set_ai_state(entity, 0);
}

// A rest makes the world's enemies again (WorldChrMan's world reset, +0x2CC: 0xE43F70 for each map block, which calls
// 0xE64070), each from the map like a load, but not one whose slot is busy ([chr+0xC]+8 non-zero): an escaped lizard's
// is 2 from its burrowing on, so a rest leaves it gone (tested). The same steps for one character, the reset's order:
// 0xDC7990 on its attachment (the [0x137D6BC]+0x34 list entry whose +0x1C is chr+4), 0xE63980 (edi = the block's list:
// out of its slot, the slot cleared, its disable too), 0xE662B0 (ecx = the slot, edx = block +0x10, edi = block +0x18:
// the character made again from the map's part), 0xE65E60 (eax = the slot, ecx = block +0x18: set up), then its vt+0x3C
// and vt+0x33C as 0xE43F70 does after. Block records: WorldChrMan +0x20, +0x1C of them, 0x98 bytes each: +4 the block,
// +0x3C {count, slots of 0x20: the character first}, +0x6C. The new character, 0 when it could not be made.
// Remastered (the world reset 0x370820 -> 0x36AB40 for each record -> 0x33F2D0 for each character, all in the clear):
// records WorldChrMan +0x28 count / +0x30, 0xE8 each: +8 the block, +0x48 {count, +8 slots of 0x38: the character
// first}, +0xA0; block +0x20 (PTDE +0x10), +0x28 (+0x18), +0x58 (+0x2C), +0x60 the active byte (+0x34). The steps:
// 0x3FB2A0(ItemMan, handle, 0) releases the attachment (the record loop does it so, 0x36ABCB: it finds the entry
// itself), 0x33F580(list, chr) takes it out of its slot, 0x33AFA0(factory, chr, slot, block +0x20, block +0x28, index)
// makes it, 0x33B5B0(factory, made, block +0x20, block +0x28, index) sets it up, then vt+0x78(made, 0x15E6B0's,
// block +0x58) and vt+0x688(made, record +0xA0) as 0x36AB40 does after. The factory is a stack object that holds only
// ChrInsFactory's vtable: 0x33F2D0 has an Arxan stub (0x33AAD0, its clear code in the runtime image) write that vtable
// into a stack slot and pass the slot; we build the same object. The make and set-up are Arxan stubs whose bodies are
// obfuscated in its own section, so their arguments are read from 0x33F2D0's calls (0x33F3A8, 0x33F3DB): runtime check.
// The reset also sets bit 3 of the new character's +0x526 (PTDE +0x3C6, at 0xE64181) after the set-up; PTDE's steps
// leave it as they found it, and so do these.
constexpr uintptr_t kItemManVarForAttach = 0x1C7A0C8;  // PTDE 0x0137D6BC (the attachment list's owner)
constexpr uintptr_t kChrAttachRelease = 0x3FB2A0;      // PTDE 0x00DC7990 (here: by handle)
constexpr uintptr_t kChrOutOfSlot = 0x33F580;          // PTDE 0x00E63980
constexpr uintptr_t kChrMake = 0x33AFA0;               // PTDE 0x00E662B0
constexpr uintptr_t kChrSetUp = 0x33B5B0;              // PTDE 0x00E65E60
constexpr uintptr_t kChrMakeArgs = 0x15E6B0;           // PTDE 0x013783C0 ([p+8] -> [p] -> +0x28); here its getter
constexpr uintptr_t kChrInsFactoryVt = 0x1321060;      // RTTI .?AVChrInsFactory@NS_FRPG@@
constexpr uintptr_t kWcmRecCount = 0x28, kWcmRecs = 0x30, kRecSize = 0xE8;  // PTDE 0x1C / 0x20 / 0x98
constexpr uintptr_t kRecBlock = 8, kRecList = 0x48, kRecA0 = 0xA0;           // PTDE 4 / 0x3C / 0x6C
constexpr uintptr_t kBlockB20 = 0x20, kBlockSpawn = 0x28, kBlockB58 = 0x58, kBlockActive = 0x60;
constexpr uintptr_t kSlotSize = 0x38;  // PTDE 0x20

using AttachReleaseFn = void (*)(uintptr_t item_man, uint32_t handle, uint32_t zero);
using OutOfSlotFn = void (*)(uintptr_t list, uintptr_t chr);
using ChrMakeFn = uintptr_t (*)(uintptr_t* factory, uintptr_t chr, uintptr_t slot, uint32_t b20, uintptr_t spawn,
                                uint32_t index);
using ChrSetUpFn = void (*)(uintptr_t* factory, uintptr_t made, uint32_t b20, uintptr_t spawn, uint32_t index);
using GetPtrFn = uintptr_t (*)();

uintptr_t make_again(uintptr_t chr, uintptr_t rec, uintptr_t list, uintptr_t slot, uint32_t index, uintptr_t block) {
    uintptr_t spawn = 0, b58 = 0, ra0 = 0, item_man = 0, made = 0;
    uint32_t b20 = 0, handle = 0;
    if (!read_ptr(block + kBlockSpawn, &spawn) || !spawn || !read32(block + kBlockB20, &b20)) return 0;
    read(block + kBlockB58, &b58, 4);
    read_ptr(rec + kRecA0, &ra0);
    __try {
        if (read_ptr(va(kItemManVarForAttach), &item_man) && item_man && read32(chr + kChrHandle, &handle)) {
            reinterpret_cast<AttachReleaseFn>(va(kChrAttachRelease))(item_man, handle, 0);
        }
        reinterpret_cast<OutOfSlotFn>(va(kChrOutOfSlot))(list, chr);
        uintptr_t factory = va(kChrInsFactoryVt);
        made = reinterpret_cast<ChrMakeFn>(va(kChrMake))(&factory, chr, slot, b20, spawn, index);
        if (!made) return 0;
        factory = va(kChrInsFactoryVt);
        reinterpret_cast<ChrSetUpFn>(va(kChrSetUp))(&factory, made, b20, spawn, index);
        const uintptr_t a1 = reinterpret_cast<GetPtrFn>(va(kChrMakeArgs))();
        uintptr_t vt = 0, f78 = 0, f688 = 0;
        if (read_ptr(made, &vt) && vt && read_ptr(vt + 0x78, &f78) && read_ptr(vt + 0x688, &f688)) {  // PTDE 0x3C / 0x33C
            reinterpret_cast<void (*)(uintptr_t, uintptr_t, uint32_t)>(f78)(made, a1, static_cast<uint32_t>(b58));
            reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(f688)(made, ra0);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return made;
}

uintptr_t make_chr_again(uintptr_t chr) {
    uintptr_t wcm = 0, recs = 0;
    uint32_t n = 0;
    if (!chr || !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm || !read32(wcm + kWcmRecCount, &n) ||
        !read_ptr(wcm + kWcmRecs, &recs) || !recs || n > 64) {
        return 0;
    }
    for (uint32_t b = 0; b < n; ++b) {
        const uintptr_t rec = recs + b * kRecSize;
        uint32_t count = 0;
        uintptr_t slots = 0, block = 0;
        uint8_t active = 0;
        if (!read32(rec + kRecList, &count) || !read_ptr(rec + kRecList + 8, &slots) || !slots ||
            !read_ptr(rec + kRecBlock, &block) || !block || count > 4096) {
            continue;
        }
        for (uint32_t i = 0; i < count; ++i) {
            uintptr_t c = 0;
            if (!read_ptr(slots + i * kSlotSize, &c) || c != chr) continue;
            if (!read8(block + kBlockActive, &active) || !active) return 0;
            return make_again(chr, rec, rec + kRecList, slots + i * kSlotSize, i, block);
        }
    }
    return 0;
}

}  // namespace

void clear_escaped_lizards(const char* why) {
    g_lizards_standing.clear();
    g_lizards_to_make.clear();
    if (g_escaped_lizards.empty()) return;
    LOG_INFO("[coop] Crystal lizards: %u escaped one(s) forgotten (%s)", static_cast<unsigned>(g_escaped_lizards.size()),
             why);
    g_escaped_lizards.clear();
}

namespace {

void make_returned_lizards() {
    for (int e : g_lizards_to_make) {
        const uintptr_t chr = chr_by_entity(e);
        if (!chr || chr_dead(chr) || !chr_disabled(chr)) continue;  // not loaded here, or it stands already
        const uintptr_t made = make_chr_again(chr);
        game::Vec3 at{};
        if (made) game::chr_position(made, &at);
        LOG_INFO("[coop] Crystal lizard %d is back here: %s (at (%.1f, %.1f, %.1f), %s)", e,
                 made ? "made again from the map, as a rest makes the world's enemies" : "COULD NOT be made again",
                 at.x, at.y, at.z, made && !chr_disabled(made) ? "standing" : "still gone");
    }
    g_lizards_to_make.clear();
}

}  // namespace

bool lizards_tick(bool in_session) {
    if (!in_session) {
        clear_escaped_lizards("no session");
        return false;
    }
    if (game::loading() || !game::player()) {
        g_lizards_standing.clear();
        return false;
    }
    if (!g_lizards_to_make.empty()) make_returned_lizards();
    static double last = 0;
    const double t = seconds();
    if (t - last < 0.25) return false;
    last = t;
    bool grew = false;
    for (const Lizard& l : kCrystalLizards) {
        const int e = l.entity;
        const uintptr_t chr = chr_by_entity(e);
        if (!chr || chr_dead(chr)) {
            g_lizards_standing.erase(e);
            continue;
        }
        const auto seen = g_lizards_standing.find(e);
        if (!chr_disabled(chr)) {
            if (g_escaped_lizards.count(e)) {
                hide_lizard(chr, e);
                LOG_INFO("[coop] Crystal lizard %d stood here after it escaped in the session: hidden as its escape does "
                         "(its AI off)", e);
                g_lizards_standing.erase(e);
            } else {
                g_lizards_standing[e] = chr;
            }
            continue;
        }
        // Gone from standing to disabled while alive, the same character, and not by the game's disable call: it
        // burrowed here. A lizard the world's event disables at its spot after a load (one killed in the host's world,
        // whose copy a guest's load made whole for a moment) is no escape: the first test counted the Undead Burg's.
        if (seen != g_lizards_standing.end()) {
            const auto call = g_lizard_called_off.find(chr);
            const bool called = call != g_lizard_called_off.end() && seconds() - call->second < 2.0;
            if (seen->second == chr && !called && g_escaped_lizards.insert(e).second) {
                game::Vec3 at{};
                game::chr_position(chr, &at);
                LOG_INFO("[coop] Crystal lizard %d escaped here at (%.1f, %.1f, %.1f) (action %d, moved by %s): the "
                         "other games are told", e, at.x, at.y, at.z, action_of(chr), mover(chr));
                grew = true;
            }
            g_lizards_standing.erase(seen);
        }
    }
    return grew;
}

std::vector<int> escaped_lizards() { return std::vector<int>(g_escaped_lizards.begin(), g_escaped_lizards.end()); }

void note_escaped_lizards(const int32_t* entities, size_t count, const char* from) {
    const double t = seconds();
    for (size_t k = 0; k < count; ++k) {
        const int e = entities[k];
        if (!crystal_lizard(e) || g_escaped_lizards.count(e)) continue;
        const auto r = g_lizard_returned.find(e);
        if (r != g_lizard_returned.end() && t - r->second < kLizardReturnQuiet) continue;  // a list from before it
        g_escaped_lizards.insert(e);
        LOG_INFO("[coop] Crystal lizard %d escaped in %s's game: gone here too", e, from);
    }
}

std::vector<int> lizards_free_to_return(int* kept) {
    std::vector<int> out;
    if (kept) *kept = 0;
    // The standing players: ours, and the others as their games report them (invaders too: a lizard sees anyone).
    struct Seer {
        game::Vec3 at;
        int area;
    };
    std::vector<Seer> seers;
    game::Vec3 me{};
    if (!world::local_dead() && !game::loading() && game::position(&me, nullptr)) {
        seers.push_back({me, static_cast<int>((here_map() >> 24) & 0xFF)});
    }
    for (const PeerSpot& p : g_peer_spots) {
        if (p.dead || p.map == -1) continue;
        seers.push_back({game::Vec3{p.pos[0], p.pos[1], p.pos[2]}, (p.map >> 24) & 0xFF});
    }
    for (int e : g_escaped_lizards) {
        const Lizard* l = crystal_lizard(e);
        if (!l) continue;
        const int area = (e / 100000) % 100;
        const game::Vec3 spot{l->x, l->y, l->z};
        float nearest = -1;
        for (const Seer& s : seers) {
            if (s.area != area) continue;
            const float d = dist3(s.at, spot);
            if (nearest < 0 || d < nearest) nearest = d;
        }
        if (nearest >= 0 && nearest <= kLizardSight) {
            if (kept) ++*kept;
            LOG_INFO("[coop] Crystal lizard %d stays gone: a player is %.0f m from its spot (it sees %.0f m)", e, nearest,
                     kLizardSight);
            continue;
        }
        out.push_back(e);
    }
    return out;
}

void test_remake(int entity) {
    const uintptr_t chr = chr_by_entity(entity);
    const uintptr_t made = make_chr_again(chr);
    game::Vec3 at{};
    if (made) game::chr_position(made, &at);
    LOG_INFO("[diag] remake %d: chr %llX -> %llX at (%.1f, %.1f, %.1f), %s", entity, hx(chr), hx(made), at.x, at.y, at.z,
             made ? (chr_disabled(made) ? "disabled" : "standing") : "not made");
}

void lizards_return(const int32_t* entities, size_t count, const char* why) {
    const double t = seconds();
    for (size_t k = 0; k < count; ++k) {
        const int e = entities[k];
        if (!crystal_lizard(e)) continue;
        g_lizard_returned[e] = t;
        g_lizards_standing.erase(e);
        if (g_escaped_lizards.erase(e)) LOG_INFO("[coop] Crystal lizard %d comes back (%s)", e, why);
        if (std::find(g_lizards_to_make.begin(), g_lizards_to_make.end(), e) == g_lizards_to_make.end()) {
            g_lizards_to_make.push_back(e);
        }
    }
}

void note_teammate_boss(int entity) {
    const uintptr_t chr = gauge_boss(entity) ? chr_by_entity(entity) : 0;
    if (chr && !chr_dead(chr)) mark_awake(entity, "a teammate's boss gauge");
}

int host_hp_report(uintptr_t chr) { return chr ? host_reported_hp(chr) : -1; }

void gauge_boss_chrs(std::vector<uintptr_t>* out) {
    for (int e : kGaugeBosses) {
        if (const uintptr_t chr = chr_by_entity(e)) out->push_back(chr);
    }
}

namespace {

// A boss with no one to fight while its fight goes on. After the host fell to the Bell Gargoyles, the guest's game took
// the second gargoyle, which walked back toward its perch past the guest and fought only once the guest hit it
// (2026-10-25, 11:38-11:40). From 1.3.0 to 1.4.0 every boss this game took from another game was turned on our player
// at once (at most every 10 s): bosses that changed hands every 3 to 9 s turned and jerked in fights that had nothing
// wrong with them, onto our player instead of the target their AI had chosen. Now the AI keeps its own target. Only a
// boss this game moves that has had no target for kNoTargetGrace is turned, while its AI is on, no event animation
// plays on it, no attack, and our player stands within kNoTargetReach of it: no target is the AI's target -1 (0xCE3710,
// thiscall(chr), what the events' "Character Target State" test reads: an entity id, see chr_of_target) or a character
// that is dead or gone. It is turned on our player with the event scripts' ForceChangeTarget (0xD61E00:
// stdcall(entity, target), the target 10000 = the local player; ret 8), at most once every kNoTargetRetry per boss.
// Remastered: ForceChangeTarget 0x486F60(rcx Lua events, edx entity, r8d target) (rcx is not read: it takes
// WorldChrMan itself); the target 0x5CB810(rcx chr).
constexpr uintptr_t kForceChangeTarget = 0x486F60;  // PTDE 0x00D61E00
constexpr uintptr_t kTargetOf = 0x5CB810;           // PTDE 0x00CE3710
constexpr double kNoTargetGrace = 4.0;
constexpr double kNoTargetRetry = 15.0;
constexpr float kNoTargetReach = 40.0f;
struct NoTarget {
    double since = -1;  // when it was first seen with no target (-1: it has one)
    double turned = -100;
};
std::map<uintptr_t, NoTarget> g_no_target;  // chr -> its target watch

bool force_change_target(int entity, int target) {
    __try {
        return static_cast<uint8_t>(reinterpret_cast<uintptr_t (*)(uintptr_t, int, int)>(va(kForceChangeTarget))(
                   0, entity, target)) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The AI's target, as a handle (-1 none, or the AI could not be read).
uint32_t target_of(uintptr_t chr) {
    __try {
        return static_cast<uint32_t>(reinterpret_cast<uintptr_t (*)(uintptr_t)>(va(kTargetOf))(chr));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0xFFFFFFFF;
    }
}

// The character an AI's target names. 0xCE3710 gives the target's event entity id, not a handle: the target accessor's
// vtable +0x50 (0xCB6780) asks the character's vtable +0x254, ChrIns+0x208, and PlayerIns says 10000 for the local
// player (0x470E10), as the events' entity ids do. Until the 2026-11-02 evening test it was looked up as a handle,
// which found no one for any target at all: the no-target nudge took every boss fighting a player for one fighting
// no one and turned it onto the player of the game that moved it, every 15 s and in the middle of an attack too (the
// Asylum Demon switching between the two players mid-swing and missing both).
// Remastered: the players WorldChrMan +0x38 count / +0x40 entries of 0x38 (PTDE +0x24 / +0x28, 0x20), the entity id
// ChrIns+0x2B0.
uintptr_t chr_of_target(uint32_t id) {
    if (id == 0xFFFFFFFF || id == 0) return 0;
    if (id == 10000) return game::player();
    uintptr_t wcm = 0, arr = 0;
    uint32_t players = 0;
    if (read_ptr(va(game::kWorldChrManVar), &wcm) && wcm && read32(wcm + 0x38, &players) && read_ptr(wcm + 0x40, &arr) &&
        arr) {
        for (uint32_t i = 1; i < players && i < 8; ++i) {
            uintptr_t p = 0;
            uint32_t e = 0;
            if (read_ptr(arr + i * 0x38, &p) && p && read32(p + kChrEntity, &e) && e == id) return p;
        }
    }
    return chr_by_entity(static_cast<int>(id));
}

// The animation a character plays now, by id: ActionCtrl+0x60 (ActionCtrl = ChrCtrl+0x2C; game::chr_action). It was read
// as ChrCtrl+0x350, the same field only in a character as a load makes it: one a rest makes again has its ActionCtrl
// elsewhere, and +0x350 read stale memory for the rest of its life (2026-11-29). Found in the 2026-10-29 test 4 by a scan of the Asylum Demon for values in its attack range: both took 3000,
// 3007, 3010, 3004, 3002, 3008, 3005, 3006 in turn through the fight and left that range between attacks, in the
// game that moved the demon and in the other game's copy alike. ActionCtrl+0x4F8 and +0x518 took each attack first
// (the AI's request; +0x518 kept the last attack), so +0x60 is the one playing. [ChrCtrl+0x214], which the enemy
// network sample (0xE45340) sends when set, held -1 all fight; the layer-0 clip index (game::anim_state) stayed 0
// and showed only scripted animations.
int action_of(uintptr_t chr) { return game::chr_action(chr); }

// The animation a layer of the character plays, as the game's animation controller says (ChrCtrl+0x2C, 0xE2C030: edi =
// layer, stdcall(controller)); the FPS Unlock's `anim` reads the player's so. -1 none or unreadable.
// Remastered: game::anim_state makes the same call (0x3853C0 on ChrCtrl+0x48), so it is used here.
int anim_layer(uintptr_t chr, int layer) { return chr ? static_cast<int>(game::anim_state(chr, layer)) : -1; }

// Attacks and grabs: 3000-4999 in every boss's animation list (the Asylum Demon's TAE: 3000-3023 and 3500).
bool attack_action(int id) { return id >= 3000 && id < 5000; }

// When an enemy changes hands, the game that takes it decides its next move at once: the move under way stops part
// way and another begins, in every game, as the new game moves both copies. Players saw the Asylum Demon break off
// attacks in all three 2026-10-29 tests, in the wind-up mostly, but once in mid-air in its jumping slam: a second
// after it landed from its perch, when the guest under it outbid the host whose game had run the leap, and in fights
// in which it changed hands every 3 to 9 s (the session host hands enemies out every 3 s; with neither game's copy
// more engaged, the bids differ only by nearness). The user's rule: bids, targets and turning stay as the game has
// them; an attack animation the moving game's AI began plays to its natural end before the enemy changes hands. Each
// animation counts alone: a chain of attacks is a chain of animations, each of which plays out. So while an enemy's
// animation is an attack, the game that moves it bids the cap (0x7FFF; 0xE56270 packs bid << 16) and every other
// game, whose copy plays the same attack from the network, bids nothing: a bid sent before the attack began still
// loses. This comes before every other rule (a player who fell, a copy far away): a fallen player's game finishes
// the swing. One animation holds the enemy at most kAttackHold, against a value that never changes: the same attack
// played again reads as one, and the 2026-10-29 cap of 8 s let the Asylum Demon change hands 5.7 s into its second
// jumping slam in a row (3008 twice, 12.6 s; attacks there ran 0.6 to 6.9 s, three 3005s in a row 12 s). An enemy
// whose AI is off attacks nothing.
constexpr double kAttackHold = 20.0;
constexpr double kAttackQuiet = 1.0;  // another game's attack holds while its updates for the copy come this often
// A thrower's throws one after another read as one long attack (the Undead Burg's c2540 firebomb hollows, 3008): a far
// player's game kept such an enemy through 20 s of throws, while it threw at nobody in reach and the near player's game
// bid nothing (user 2026-11-22, the Death Knell test: one of three throwers stayed with the teammate who had walked off).
// Past kAttackHoldYield, the hold lets go while the game that moves the enemy has its player more than kHoldFar from it
// and another standing player is kHoldNearer nearer: then the bids decide (the nearer game wins). Only for a regular
// enemy (team 6) that has stayed within kHoldStill of where the attack began: the player walked off from an enemy
// attacking in place (the throwers moved at most 1.6 m through their throws). Never for a boss (a gauge boss, team 7)
// nor the Hellkite: a boss repeating one attack reads as one too (the Asylum Demon's jumping slam twice, 12.6 s, three
// 3005s in a row, 12 s), and a slam that lands it by another player would otherwise change hands in mid-air, the very
// break-off the 20 s hold is there for (user 2026-11-22: bosses chain long attacks; none may reset on the players).
// Up close (players within kHoldFar) the hold stays as it was; single attacks ran 0.6 to 6.9 s.
constexpr double kAttackHoldYield = 8.0;
constexpr float kHoldFar = 15.0f;
constexpr float kHoldNearer = 5.0f;
constexpr float kHoldStill = 3.0f;
constexpr uint32_t kRegularEnemyTeam = 6;  // chr+0xD8 (PTDE chr+0x74)

// Whether the hold on this enemy's long attack gives way (above): `ours`, our game moves it (another player clearly
// nearer and ours far), else another game does (we are clearly nearer than every other player, the one moving it too).
// `began`: where the enemy was when the attack began.
bool hold_gives_way(uintptr_t chr, bool ours, const game::Vec3& began) {
    game::Vec3 at{}, me{};
    if (world::local_dead() || !game::chr_position(chr, &at) || !game::position(&me, nullptr)) return false;
    uint32_t team = 0, entity = 0;
    if (!read32(chr + kChrTeam, &team) || team != kRegularEnemyTeam || gauge_boss_of(chr) ||
        (read32(chr + kChrEntity, &entity) && std::find(std::begin(kWatchedEnemies), std::end(kWatchedEnemies),
                                                        static_cast<int>(entity)) != std::end(kWatchedEnemies))) {
        return false;
    }
    if (dist3(at, began) > kHoldStill) return false;
    const int area = (here_map() >> 24) & 0xFF;
    const float mine = dist3(me, at);
    float other = 1e9f;
    for (const PeerSpot& p : g_peer_spots) {
        if (p.dead || p.invader || p.map == -1 || ((p.map >> 24) & 0xFF) != area) continue;
        const float d = dist3(game::Vec3{p.pos[0], p.pos[1], p.pos[2]}, at);
        if (d < other) other = d;
    }
    if (other >= 1e8f) return false;
    return ours ? (mine > kHoldFar && other + kHoldNearer < mine) : (other > kHoldFar && mine + kHoldNearer < other);
}
struct AttackHold {
    int action = 0;
    double since = 0;
    bool told = false;
    game::Vec3 began{};  // where the enemy was when the attack began
};
std::map<uintptr_t, AttackHold> g_attack_holds;  // enemies in an attack

bool moved_here(uintptr_t chr) {
    uintptr_t current = 0, own_ai = 0;
    return read_ptr(chr + kChrManip, &current) && read_ptr(chr + kChrOwnAi, &own_ai) && current && current == own_ai;
}

// 0 no hold, 1 this game moves the enemy through its attack, 2 another game does.
int attack_hold(uintptr_t chr) {
    const int action = action_of(chr);
    auto it = g_attack_holds.find(chr);
    if (!attack_action(action)) {
        if (it != g_attack_holds.end()) g_attack_holds.erase(it);
        return 0;
    }
    const double t = seconds();
    if (it == g_attack_holds.end() || it->second.action != action) {
        game::Vec3 began{};
        game::chr_position(chr, &began);
        g_attack_holds[chr] = AttackHold{action, t, false, began};
    } else if (t - it->second.since > kAttackHold) {
        if (!it->second.told) {
            it->second.told = true;
            static int lines = 0;
            if (++lines <= 20) {
                // The 2026-11-01 report of an enemy that would not die (two 20 s holds of attack 3040 at Firelink):
                // who it is and what state it is in.
                uint32_t entity = 0, hp = 0, max_hp = 0, f1fc = 0, rate = 0;
                read32(chr + kChrEntity, &entity);
                read32(chr + kChrHp, &hp);
                read32(chr + kChrMaxHp, &max_hp);
                read32(chr + 0x2A4, &f1fc);  // PTDE 0x1FC
                read32(chr + 0x164, &rate);  // PTDE 0xF4
                LOG_INFO("[coop] Enemy %llX (entity %d): attack %d has gone on for %.0f s; it can change hands again "
                         "(HP %d/%d, host's report %d, moved by %s, AI %s, flags 2A4 %08X, rate %d)", hx(chr),
                         static_cast<int>(entity), action, kAttackHold, static_cast<int>(hp), static_cast<int>(max_hp),
                         g_state.guest ? host_reported_hp(chr) : -2, mover(chr), ai_off_here(chr) ? "off" : "on", f1fc,
                         static_cast<int>(rate));
            }
        }
        return 0;
    }
    const bool ours = moved_here(chr);
    const auto held_it = g_attack_holds.find(chr);  // `it` is end() when the hold was just made
    const double held = held_it != g_attack_holds.end() ? t - held_it->second.since : 0.0;
    if (held > kAttackHoldYield && hold_gives_way(chr, ours, held_it->second.began)) {
        static std::set<uintptr_t> logged;
        if (logged.size() < 40 && logged.insert(chr).second) {
            LOG_INFO("[coop] Enemy %llX: attack %d for %.0f s, moved by %s, with a player clearly nearer than the one it "
                     "is for: it may change hands", hx(chr), action, held, ours ? "this game" : "another game");
        }
        return 0;
    }
    if (ours) return 1;
    // Another game's attack holds the enemy only while that game is heard from. A copy that gets no more updates
    // stands in the last attack it was sent, and every game whose copy stood so bid nothing for 20 s: after 6700k's
    // character was taken out of three games (2026-10-31), the Asylum Demon stood in its attack 3012 there for 22 s
    // while 6700k's game, which no longer reached them, fought on with it, until the hold ran out and another game
    // took it as well.
    uintptr_t net_ai = 0;
    if (read_ptr(chr + kChrNetAi, &net_ai) && net_ai && netrate::since_update(net_ai) > kAttackQuiet) return 0;
    return 2;
}

std::string anim_probe(uintptr_t chr) { return "animation " + std::to_string(action_of(chr)); }

// Each awake boss's animations as they change, for the log: how long the last one played, which game moves it, and
// whether an attack holds it.
struct BossAnim {
    int action = -2;
    double since = 0;
};
std::map<uintptr_t, BossAnim> g_boss_anims;

void anim_timeline_tick() {
    static int lines = 0;
    if (game::loading()) {
        g_boss_anims.clear();
        g_attack_holds.clear();
    }
    if (!g_state.active || game::loading() || lines >= 800) return;
    const double t = seconds();
    for (int e : g_awake_bosses) {
        const uintptr_t chr = chr_by_entity(e);
        if (!chr) continue;
        BossAnim& b = g_boss_anims[chr];
        const int action = action_of(chr);
        if (action == b.action) continue;
        uintptr_t current = 0, own_ai = 0, net_ai = 0;
        read_ptr(chr + kChrManip, &current);
        read_ptr(chr + kChrOwnAi, &own_ai);
        read_ptr(chr + kChrNetAi, &net_ai);
        const char* by = current && current == own_ai ? "this game" : current && current == net_ai ? "another game" : "?";
        ++lines;
        if (b.action == -2) {
            LOG_INFO("[coop] Boss %d: animation %d, moved by %s", e, action, by);
        } else {
            const int hold = attack_hold(chr);
            LOG_INFO("[coop] Boss %d: animation %d -> %d after %.2f s, moved by %s%s", e, b.action, action, t - b.since,
                     by, hold == 1 ? " (an attack: kept here until it ends)" : hold == 2 ? " (an attack: no bid here)" : "");
        }
        b.action = action;
        b.since = t;
    }
}

// How the copy of a boss another game moves takes its updates (netrate.cpp): every second with a jump in it (the copy
// went to an update at once instead of moving there: a slide on screen), else every 10 s while the boss is awake.
// For the 2026-10-29 report of the Taurus Demon sliding down the bridge at sixty a second.
void boss_copy_tick() {
    static double last = 0;
    static int lines = 0;
    static std::map<uintptr_t, double> quiet;  // chr -> when its last line without a jump went
    const double t = seconds();
    if (t - last < 1.0 || lines > 400 || !seamless_rules() || game::loading()) return;
    last = t;
    for (int e : kGaugeBosses) {
        if (!g_awake_bosses.count(e)) continue;
        const uintptr_t chr = chr_by_entity(e);
        uintptr_t current = 0, net_ai = 0;
        if (!chr || !read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrNetAi, &net_ai) || !current ||
            current != net_ai) {
            continue;
        }
        netrate::CopyStats st;
        if (!netrate::copy_stats(net_ai, &st)) continue;
        // The counts are since they were last read: the first reading after a while (the boss woke, or another game
        // moved it again) held them all ("7140 updates in the last second", 2026-10-31) and is dropped.
        static std::map<uintptr_t, double> read_at;  // the copy's manipulator -> when its counts were last read
        double& r = read_at[net_ai];
        const bool recent = t - r <= 2.0;
        r = t;
        if (!recent || st.updates == 0) continue;
        double& q = quiet[chr];
        // (Stalls: an update that came after the copy had covered the one before, so it stood until it came; a second
        // with three or more is logged as one with a jump is, to see whether enemies want the players' late tail.)
        const bool notable = st.jumps > 0 || st.stalls >= 3;
        if (!notable && t - q < 10.0) continue;
        if (!notable) q = t;
        ++lines;
        LOG_INFO("[coop] Boss %d's copy: %d update(s), %d jump(s) and %d stall(s) in the last second (longest gap %d "
                 "ms), smoothing %d ms (jitter %d ms, gap %d ms), speed %.1f m/s, animation %d", e, st.updates, st.jumps,
                 st.stalls, st.max_gap_ms, st.smoothing_ms, st.jitter_ms, st.gap_ms, st.speed, action_of(chr));
    }
}

// ---------------------------------------------------------------- enemies the session host no longer hands us
// A guest's game moves the enemies of the last list the session host sent it (0xE57850: packet 0x15 from the host,
// taken at 0xE57C3F, where 0xE553F0 clears the own table, WorldChrMan+0x2B4, and the listed handles are set). The
// host sends each member's game its list every 3 s, but only for a member whose character is in the host's world
// (0xE3D930 finds none, and that member's bids go unread). A game the host stops listing keeps its last list for good:
// on 2026-10-31 6700k's game moved the Asylum Demon for five minutes after the host took 6700k's character out (a
// wrong match, update_remote_players), while the host gave the demon to three other games in turn, and the deck, whose
// copy took both games' updates, saw it jump between two places and two attacks every frame. A game whose last list
// is more than kListStale old gives up an enemy of its list as soon as another game sends that enemy's position: the
// receiver (0xE556F0) marks the entry (bit 0 of its flags byte, which only the network's copy takes, 0xE55360), and
// the other game has been handed it since. An enemy no other game moves stays ours (the host may be loading).
// Where the players are does not matter: the host's game only compares the bids the games send it (every 5 s,
// 0xE57DD0, packet 0x14; 0xE558F0/0x46FF00 settle each enemy two lists share) and needs neither the enemy nor its map
// (net handles name the same enemy in every game: the world's 17 blocks have fixed places), so two guests in the
// Catacombs get their lists every 3 s while the host is in the Depths (0xE3D930 finds a member's character in any
// map: remote players are in no map block; PlayerIns vt+0x9C is `mov al,1`). While the host's game sends no lists
// (its load) every game keeps its last one, and those never share an enemy, so nothing is given up then. An enemy a
// scripted move's lead holds (lead_mode) is left alone: the ownership test answers for it either way.
// Remastered: the receiver (0x351800) has the reset inlined; a mid-hook at the start of its loop (0x351C9B) notes the
// time and the reset runs as it was. The own table is WorldChrMan+0x528: +8 its page count, +0x10 the pages (8 bytes
// each); a page +8 its characters ({count, +8 entries of 0x38}), +0x10 its count, +0x18 the own table (shorts), +0x38
// the flags (bytes), as the ownership test reads it (0x371860 -> 0x3517D0 -> 0x350AD0).
constexpr uintptr_t kListTakenSite = 0x351C9B;  // PTDE 0x00E57C3F (the call of kOwnTableReset 0x00E553F0)
constexpr uintptr_t kWcmOwnTable = 0x528;       // PTDE 0x2B4
constexpr double kListStale = 5.0;
double g_list_at = 0;  // when our last list came (seconds())

// PTDE's naked hk_list_taken called this and went on to the reset.
void note_list_taken(Regs&) { g_list_at = seconds(); }

// Our enemies (own table entry >= 0, and this game moves the character: an event animation's lead can say otherwise)
// with another game's position on them since the last look: the mark is cleared while our list is fresh, the enemy
// given up while it is stale. Returns how many were given up, the first one's net handle in `first`. A page is a map
// block's: +4 its characters ({count, entries of 0x20}), +8 its count, +0xC the own table (shorts), +0x1C the flags.
// (Remastered: the layout above.)
int scan_own_enemies(uintptr_t table, bool stale, uint32_t* first) {
    int dropped = 0;
    __try {
        const uint32_t pages = *ptr<uint32_t>(table + 8);
        for (uint32_t i = 0; i < pages && i < 0x20; ++i) {
            const uintptr_t page = *ptr<uintptr_t>(table + 0x10 + i * 8);
            if (!page) continue;
            const uint32_t n = *ptr<uint32_t>(page + 0x10);
            const uintptr_t own = *ptr<uintptr_t>(page + 0x18);
            const uintptr_t flags = *ptr<uintptr_t>(page + 0x38), chrs = *ptr<uintptr_t>(page + 8);
            if (!own || !flags || !chrs || n > 0x800) continue;
            const uint32_t chr_count = *ptr<uint32_t>(chrs);
            const uintptr_t chr_entries = *ptr<uintptr_t>(chrs + 8);
            for (uint32_t k = 0; k < n; ++k) {
                int16_t* o = ptr<int16_t>(own + k * 2);
                uint8_t* f = ptr<uint8_t>(flags + k);
                if (*o < 0 || !(*f & 1) || k >= chr_count || !chr_entries || lead_mode(i << 11 | k) >= 0) continue;
                const uintptr_t chr = *ptr<uintptr_t>(chr_entries + k * 0x38);
                if (!chr || !moved_here(chr)) continue;
                if (!stale) {
                    *f &= 0xFE;
                    continue;
                }
                *o = -1;  // the network's from now on: the position waiting in the entry is taken at once
                if (!dropped++ && first) *first = i << 11 | k;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return dropped;
}

void stale_list_tick() {
    static double last = 0;
    const double t = seconds();
    if (t - last < 0.25) return;
    last = t;
    uintptr_t wcm = 0, table = 0;
    if (!seamless_rules() || game::loading() || game::session_state() != 6 ||
        !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm || !read_ptr(wcm + kWcmOwnTable, &table) || !table) {
        g_list_at = t;  // the wait starts again in the next world or session
        return;
    }
    uint32_t first = 0;
    const double age = t - g_list_at;
    const int dropped = scan_own_enemies(table, age > kListStale, &first);
    static int lines = 0;
    if (dropped && ++lines <= 30) {
        const uintptr_t chr = chr_by_net_handle(first);
        const int boss = gauge_boss_of(chr);
        LOG_INFO("[coop] The session host has handed us no enemies for %.0f s, and another game moves %d of ours "
                 "(first %08X%s%s): they follow that game now", age, dropped, first, boss ? ", boss " : "",
                 boss ? std::to_string(boss).c_str() : "");
    }
}

// ---------------------------------------------------------------- another player's update with no health
// Another player's character takes its health from each of their updates (NetworkManipulator 0xE1F950: the sample's
// word +0x14, SetHP 0xE688E0). One that brings it from above 0 to 0 runs the character's death here (0x1FF bit 5,
// 0xE80790), and its party list entry goes to dying (0xEA2FD0: state 3 -> 4). The next update's health does not undo
// that: the character stays dead in this game, unseen, while its player plays on. On 2026-10-31 the deck saw it
// happen to three living players in its first three minutes of a five-player session (their health 594 again half a
// second later, their entries left dying); no other game did, and where those updates came from is not known yet.
// Every player's game says when they fall (kDied, then its status): an update with no health for a player whose game
// says they live is held back, their health kept, for kZeroHpHold at most (an old game, or its word lost), and logged
// with the update's bytes. A player matched to no character, and an invader's game, keep the game's own way.
// Remastered: the test follows the manipulator's SetHP call (0x3955BD: 0x322910(rsi, r14d)): rsi = the character,
// rdi = its NetworkManipulator, ebx = the health before the update, r14d the update's (a word); the death is the call
// of 0x32CA20 at 0x3955CB, the sample [manipulator+0x270].
constexpr uintptr_t kRemoteHpTest = 0x3955C2;   // PTDE 0x00E1F9E9: test ebx,ebx ; jle kept ; test r14d,r14d ; jne kept
constexpr uintptr_t kRemoteHpKept = 0x3955D3;   // PTDE 0x00E1FA19
constexpr uintptr_t kRemoteHpDeath = 0x3955CB;  // PTDE 0x00E1F9F4
constexpr uintptr_t kManipSample = 0x270;       // PTDE 0x254
constexpr double kZeroHpHold = 1.5;

// `chr` the character, `manip` its NetworkManipulator, `old_hp` its health before this update. True: the death goes.
bool remote_hp_zero(uintptr_t chr, uintptr_t manip, int old_hp) {
    if (!seamless_rules()) return true;
    std::string name;
    if (session::remote_player_down(chr, &name) != 0) return true;
    struct Hold {
        double first = 0;
        double last = -100;
        bool told = false;
    };
    static std::map<uintptr_t, Hold> holds;
    const double t = seconds();
    Hold& h = holds[chr];
    if (t - h.last > 1.0) h = Hold{t, t, false};
    h.last = t;
    static int lines = 0;
    if (t - h.first > kZeroHpHold) {
        if (++lines <= 40) {
            LOG_INFO("[coop] %s's character %llX: updates with no health for %.1f s, and their game has not said they "
                     "fell: the death goes ahead", name.c_str(), hx(chr), kZeroHpHold);
        }
        return true;
    }
    if (!h.told) {
        h.told = true;
        if (++lines <= 40) {
            char bytes[3 * 0x28 + 1] = "";
            uintptr_t sample = 0;
            if (read_ptr(manip + kManipSample, &sample) && sample) {
                for (uint32_t i = 0; i < 0x28; ++i) {
                    uint8_t b = 0;
                    if (!read8(sample + i, &b)) break;
                    std::snprintf(bytes + i * 3, 4, "%02X ", b);
                }
            }
            LOG_INFO("[coop] %s's character %llX: an update with no health while their game says they live: held "
                     "back, their health %d kept (the update: %s)", name.c_str(), hx(chr), old_hp, bytes);
        }
    }
    return false;
}

// At the test: ebx = the health before the update, r14d the update's. Held back, the health goes back to ebx and the
// code goes on as for an update with health. Any other update runs the game's own test (rip left alone).
void hk_remote_hp(Regs& r) {
    const int old_hp = static_cast<int>(static_cast<uint32_t>(r.rbx));
    const int new_hp = static_cast<int>(static_cast<uint32_t>(r.r14));
    if (old_hp <= 0 || new_hp > 0) return;
    if (remote_hp_zero(r.rsi, r.rdi, old_hp)) {
        jump_rva(r, kRemoteHpDeath);
        return;
    }
    const int32_t keep = old_hp;
    write(r.rsi + kChrHp, &keep, sizeof(keep));
    jump_rva(r, kRemoteHpKept);
}

bool install_remote_hp() {
    static const uint8_t k[9] = {0x85, 0xDB, 0x7E, 0x0D, 0x45, 0x85, 0xF6, 0x75, 0x08};
    return mid_hook(kRemoteHpTest, k, sizeof(k), &hk_remote_hp);
}

// The character's event animation request: [chr+0x10]+4 in PTDE (0xE6CEC0); Remastered [chr+0x20]+4, as the game's own
// "animation over" check reads it (0x32C470, called from 0x480A50, which the animation waits ask).
constexpr uintptr_t kChrAnimRequest = 0x20;  // PTDE 0x10
constexpr uintptr_t kRequestAnim = 4;        // PTDE 4

void boss_target_tick() {
    static double last = 0;
    const double t = seconds();
    if (t - last < 0.25) return;
    last = t;
    const uintptr_t me = game::player();
    game::Vec3 mine{};
    if (!seamless_rules() || game::loading() || !me || world::local_dead() || !game::position(&mine, nullptr)) {
        g_no_target.clear();
        return;
    }
    for (int e : g_awake_bosses) {
        const uintptr_t chr = chr_by_entity(e);
        if (!chr) continue;
        NoTarget& w = g_no_target[chr];
        game::Vec3 at{};
        uintptr_t request = 0;
        uint32_t anim = 0xFFFFFFFF;
        if (read_ptr(chr + kChrAnimRequest, &request) && request >= 0x10000) read32(request + kRequestAnim, &anim);
        if (!moved_here(chr) || chr_dead(chr) || ai_off_here(chr) || anim != 0xFFFFFFFF ||
            !game::chr_position(chr, &at) || dist3(mine, at) > kNoTargetReach) {
            w.since = -1;
            continue;
        }
        const uint32_t target = target_of(chr);
        const uintptr_t target_chr = chr_of_target(target);
        // Not in the middle of an attack either: the AI turns to its target at the start of the next one.
        if ((target_chr && !chr_dead(target_chr)) || attack_action(action_of(chr))) {
            w.since = -1;
            continue;
        }
        if (w.since < 0) {
            w.since = t;
            continue;
        }
        if (t - w.since < kNoTargetGrace || t - w.turned < kNoTargetRetry) continue;
        w.turned = t;
        w.since = -1;
        const bool turned = force_change_target(e, 10000);
        LOG_INFO("[coop] Boss %d: no target for %.0f s here (%s) with our player %.0f m away: turned on our player%s; %s",
                 e, kNoTargetGrace, target == 0xFFFFFFFF ? "none" : target_chr ? "it fell" : "gone",
                 dist3(mine, at), turned ? "" : " (refused)", anim_probe(chr).c_str());
    }
}

// Which game moves each boss, for the log: when another game takes one this game moved.
std::map<uintptr_t, int> g_boss_moved_by;  // chr -> who moves it (1 us, 2 network)

}  // namespace

// Remastered: the flags ChrIns+0x2A4 (PTDE +0x1FC), the disable [chr+0x18]+0x20 (PTDE [+0xC]+0x14), the AI bit
// [ChrCtrl+0x68]+0x100 (PTDE [+0x28]+0xC0), the net handle +0xDC (PTDE +0x78).
void log_chr_state(int entity) {
    const uintptr_t chr = chr_by_entity(entity);
    if (!chr) {
        LOG_INFO("[diag] chrstate %d: no character", entity);
        return;
    }
    uint32_t hp = 0, max_hp = 0, f2a4 = 0, sub20 = 0, net = 0;
    uintptr_t sub = 0, ctrl = 0;
    uint8_t ai = 0;
    read32(chr + kChrHp, &hp);
    read32(chr + kChrMaxHp, &max_hp);
    read32(chr + 0x2A4, &f2a4);  // PTDE 0x1FC
    const bool has_sub = read_ptr(chr + kChrSub, &sub) && sub && read32(sub + kSubDisabled, &sub20);
    if (read_ptr(chr + kChrCtrl, &ctrl) && ctrl) read8(ctrl + kCtrlAi, &ai);
    read32(chr + kChrNetHandle, &net);
    game::Vec3 at{};
    game::chr_position(chr, &at);
    LOG_INFO("[diag] chrstate %d: chr %llX at (%.1f, %.1f, %.1f), HP %d/%d, disabled %s ([+0x18]+0x20 %08X), flags 2A4 "
             "%08X, AI bit %u, moved by %s, net %u; %s, layers %d / %d, ctrl %llX", entity, hx(chr), at.x, at.y, at.z,
             static_cast<int>(hp), static_cast<int>(max_hp), has_sub ? ((sub20 & 1) ? "yes" : "no") : "?", sub20, f2a4,
             ai & 1, mover(chr), net, anim_probe(chr).c_str(), anim_layer(chr, 0), anim_layer(chr, 1), hx(ctrl));
}

// ---------------------------------------------------------------- our hits on enemies (RemoteControl `hitlog`)
// As on PTDE (0xE805C0, EnemyIns vt+0x22C): the hit handler (vt+0x460, 0x327C10; PTDE vt+0x228) passes every hit to
// vt+0x468 (0x3283D0, its entry an Arxan stub; traced with arxtrace.py), which applies it to this game's copy
// (0x328950, PTDE 0xE7FC80) unless one of its gates stops it, in PTDE's order: bit 15 of the action controller's
// word ([[chr+0x68]+0x48]+0xA4; PTDE [[+0x28]+0x2C]+0x84) sends the hit to the throw node's counter (0x323070, PTDE
// 0xE80360); bit 14 lets only a hit of kind 2 (hit+0xB5, PTDE +0xB1) land; and while the throw node (chr+0x448, PTDE
// +0x330) is in state 1, 3 or 5 (+0x20, PTDE +0x10) with its area on (+0x50, PTDE +0x40), the character must stand
// within 5 cm of the node's anchor (+0x30, PTDE +0x20; 0x3AC7A0, PTDE 0xE06D40). Remastered also notes the last
// player who hit the character (+0x320) after the hit. `hitlog on` swaps the slot for a wrapper that logs each of our
// player's hits on an enemy (the same line as PTDE's); `hitlog off` puts the game's pointer back.
namespace {
constexpr uintptr_t kHitApplySlot = 0x1322E68 + 0x468;  // EnemyIns vt+0x468; PTDE 0x0118979C + 0x22C
constexpr uintptr_t kHitApply = 0x3283D0;               // (chr, attacker, hit, flag byte); PTDE 0x00E805C0
constexpr uintptr_t kHitAreaTest = 0x3AC7A0;            // (throw node) -> 1 inside its area; PTDE 0x00E06D40
constexpr int kHitLogLines = 400;
constexpr double kHitLater = 0.5;

volatile LONG g_hit_log = 0;
bool g_hit_swapped = false;
volatile LONG g_hit_lines = 0;

struct HitLater {
    uintptr_t chr = 0;
    uint32_t entity = 0;
    int after = 0;
    double at = 0;
};
std::vector<HitLater> g_hit_later;  // main thread only

bool hit_area_test(uintptr_t node) {
    __try {
        return reinterpret_cast<bool (*)(uintptr_t)>(va(kHitAreaTest))(node);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

using HitApplyFn = void (*)(uintptr_t chr, uintptr_t attacker, uintptr_t hit, uintptr_t flag);

void hk_hit_apply(uintptr_t chr, uintptr_t attacker, uintptr_t hit, uintptr_t flag) {
    const auto apply = reinterpret_cast<HitApplyFn>(va(kHitApply));
    if (!g_hit_log || !attacker || attacker != game::player() || g_hit_lines >= kHitLogLines) {
        apply(chr, attacker, hit, flag);
        return;
    }
    uintptr_t ctrl = 0, action = 0, node = 0;
    uint32_t bits = 0, before = 0, entity = 0;
    uint8_t kind = 0, state = 0, area = 0;
    const bool have_bits = read_ptr(chr + kChrCtrl, &ctrl) && ctrl && read_ptr(ctrl + 0x48, &action) && action &&
                           read32(action + 0xA4, &bits);
    read8(hit + 0xB5, &kind);
    read32(chr + kChrHp, &before);
    read32(chr + kChrEntity, &entity);
    float from_anchor = -1.0f;
    if (read_ptr(chr + 0x448, &node) && node) {
        read8(node + 0x20, &state);
        read8(node + 0x50, &area);
        float f[3] = {};
        game::Vec3 at{};
        if (read(node + 0x30, f, sizeof(f)) && game::chr_position(chr, &at)) {
            const float dx = at.x - f[0], dy = at.y - f[1], dz = at.z - f[2];
            from_anchor = std::sqrt(dx * dx + dy * dy + dz * dz);
        }
    }
    const char* gate = "applied";
    if (!have_bits) {
        gate = "? (no action controller)";
    } else if ((bits >> 15) & 1) {
        gate = static_cast<uint8_t>(flag) ? "action bit 15 with the flag: nothing" :
                                            "action bit 15: to the throw node's counter, not the health";
    } else if ((bits >> 14) & 1) {
        gate = kind == 2 ? "applied (action bit 14, a kind 2 hit)" : "STOPPED by action bit 14 (only kind 2 lands)";
    } else if (node && (state == 1 || state == 3 || state == 5)) {
        gate = hit_area_test(node) ? "applied (inside the throw node's area)" : "STOPPED by the throw node's area test";
    }
    apply(chr, attacker, hit, flag);
    uint32_t after = 0;
    read32(chr + kChrHp, &after);
    InterlockedIncrement(&g_hit_lines);
    LOG_INFO("[coop] hitlog: our hit on %llX (entity %d, moved by %s): %s; HP %d -> %d; action word %08X (bit 14 %u, "
             "bit 15 %u), hit kind %u, flag %u; throw node %llX state %u, area %u, %.2f m from its anchor",
             hx(chr), static_cast<int>(entity), mover(chr), gate, static_cast<int>(before), static_cast<int>(after),
             bits, (bits >> 14) & 1, (bits >> 15) & 1, kind, static_cast<uint8_t>(flag), hx(node), state, area,
             from_anchor);
    if (GetCurrentThreadId() == g_main_thread && g_hit_later.size() < 64) {
        g_hit_later.push_back({chr, entity, static_cast<int>(after), seconds() + kHitLater});
    }
}

// The health of the enemies we hit, 0.5 s later: a number that went back up was set again after the hit.
void hit_log_tick() {
    if (g_hit_later.empty()) return;
    if (game::loading() || !g_hit_log) {
        g_hit_later.clear();
        return;
    }
    const double t = seconds();
    for (auto it = g_hit_later.begin(); it != g_hit_later.end();) {
        if (t < it->at) {
            ++it;
            continue;
        }
        uint32_t hp = 0, entity = 0;
        if (read32(it->chr + kChrEntity, &entity) && entity == it->entity && read32(it->chr + kChrHp, &hp)) {
            LOG_INFO("[coop] hitlog: %llX (entity %d) %.1f s later: HP %d (%d after the hit; the host's report %d)",
                     hx(it->chr), static_cast<int>(entity), kHitLater, static_cast<int>(hp), it->after,
                     host_reported_hp(it->chr));
        }
        it = g_hit_later.erase(it);
    }
}
}  // namespace

const char* hit_log(bool on) {
    if (on) {
        if (!g_hit_swapped) {
            if (!swap_pointer(kHitApplySlot, kHitApply, reinterpret_cast<void*>(&hk_hit_apply))) {
                LOG_ERROR("[coop] hitlog: EnemyIns vt+0x468 does not hold %llX; not on", hx(va(kHitApply)));
                return "not on: the slot does not hold the game's function";
            }
            g_hit_swapped = true;
        }
        InterlockedExchange(&g_hit_lines, 0);
        InterlockedExchange(&g_hit_log, 1);
        LOG_INFO("[coop] hitlog on: each of our player's hits on an enemy is logged (at most %d lines)", kHitLogLines);
        return "on";
    }
    InterlockedExchange(&g_hit_log, 0);
    if (g_hit_swapped && swap_pointer_abs(va(kHitApplySlot), reinterpret_cast<uintptr_t>(&hk_hit_apply),
                                          reinterpret_cast<void*>(va(kHitApply)))) {
        g_hit_swapped = false;
    }
    LOG_INFO("[coop] hitlog off%s", g_hit_swapped ? " (the slot could not be put back; the wrapper only passes on)" : "");
    return g_hit_swapped ? "off (the slot could not be put back)" : "off";
}

namespace {

void boss_handover_tick() {
    static double last = 0;
    const double t = seconds();
    if (t - last < 0.25) return;
    last = t;
    if (!seamless_rules() || game::loading()) {
        g_boss_moved_by.clear();
        g_held_boss_chrs.clear();
        return;
    }
    g_held_boss_chrs.clear();
    for (int e : kHeldBosses) {
        if (const uintptr_t c = chr_by_entity(e)) g_held_boss_chrs.insert(c);
    }
    for (int e : kGaugeBosses) {
        const uintptr_t chr = chr_by_entity(e);
        uintptr_t current = 0, own_ai = 0, net_ai = 0;
        if (!chr || !read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrOwnAi, &own_ai) ||
            !read_ptr(chr + kChrNetAi, &net_ai)) {
            continue;
        }
        const int by = current == own_ai ? 1 : current == net_ai ? 2 : 0;
        int& was = g_boss_moved_by[chr];
        static int lines = 0;
        if (was == 1 && by == 2 && ++lines <= 120) {
            LOG_INFO("[coop] Boss %d: another game moves it now; %s", e, anim_probe(chr).c_str());
        } else if (was == 2 && by == 1 && ++lines <= 120) {
            const uint32_t target = target_of(chr);
            const uintptr_t target_chr = chr_of_target(target);
            LOG_INFO("[coop] Boss %d: this game moves it now (another game did); its target here: %s; %s", e,
                     target == 0xFFFFFFFF                 ? "none"
                     : !target_chr                        ? "no one we know"
                     : target_chr == game::player()       ? "our player"
                     : is_remote_player(target_chr)       ? "another player"
                                                          : "another character",
                     anim_probe(chr).c_str());
        }
        was = by;
    }
}

// An event waiting for an animation to end (Force Animation Playback with ShouldWaitForCompletion, 2003[18], and the
// wait at 0xBC2D2B): 0xBB9A20, cdecl(entity, animation), makes the wait, a condition object (0x24 bytes, vtable
// 0x11DD04C: +0x1C entity, +0x20 animation), and the caller hands it to the event (0x528B60, eax), which adds it to
// the event's condition group (+0x30) and updates it every frame (vtable +4, thiscall(dt, event)); the group's test
// (0xBBDA00) reads bit 0 of +8, which the update sets once 0xD71970 says the animation is over. The end never comes on
// a copy another game moves (its event animation stays held: the Hellkite's 7017 for the whole 8 s watch,
// 2026-10-25): the Bell Gargoyles' 11015396 brings the second gargoyle in with its animation 7001 and only then takes
// its invincibility off and shows its gauge. In the game of a player far from the fight it waited there the whole
// fight, so the gargoyle could not die in that game and its reward (11010750, lot 53500100) never came; when the player
// walked up after the fight it went on and showed the dead gargoyle's gauge (2026-10-25). The Taurus Demon's leap
// waited 81 s the same way (2026-10-18).
// In a session every such wait on a character gets a copy of the class's vtable with our update: the game's own
// first, and when it says the animation is over in the game that moves the character, that game tells the others
// (kAnimDone). In a game whose copy another game moves, the wait is over once that word comes, or after kAnimWaitCap
// with none (an older player, or a game that does not run the event): what the event does next (an AI switched on, a
// flag set, a character taken away) happens about when it does in the game that plays the animation. Ending such a
// wait at once was not enough (no object at all crashed at 0x528B6F: Sen's Fortress 11505051, animation 9001 on
// 1500101; ended at once, the rest of the event ran ahead of the animation, 2026-10-25).
// The game's own check can also say "over" before the animation has begun in the game that moves the character:
// 0xE6CEC0 counts the request at [chr+0x10]+4 only while the enemy is engaged (chr+0xF4) or its state ([chr+0xC]+8)
// is not 2, and the slots (+0xFC/+0x104) come with the character's next update. The Asylum Demon's drop (11810310,
// animation 9060 off its perch) ended at once in the host's game, which moved the demon, and on its word in the guest's
// (2026-10-26, both "after 0.0 s"; the Taurus Demon's 9061 and the second gargoyle's 7001 did the same on 10-25). The
// event then took off SpEffect 4160 at the start of the 28 m drop instead of at its end: state 47, which makes fall
// damage nothing (0xE7FFDC, x 0.0), and the guest's copy landed 5 % down. So in the game that moves the character the
// wait is over only once the request is no longer that animation (it goes back to -1 at the end), up to kAnimHoldCap.
// Remastered: the maker is 0x7D8CD0(entity, animation, a mode byte, a timeout), called at four places: 2003[01]/[44]
// (0x7D0A4A), 2003[18] (0x7D0F5E), the Remastered-only 2003[46] with a timeout (0x7D10A5) and 2004[14] after
// TurnCharactor (0x7CED67, animation -1 as at PTDE's 0xBC2D2B); every one gets our update (D60). The object (vtable
// 0x13FB6F8, EcTestAnimPlaying, its object locator at vt-8; 0x40 bytes): +0x10 bit 0 over, +0x2C the entity, +0x30 the
// animation; its update (slot 1, 0x7D8F90) takes (rcx the wait, xmm1 dt, r8 the event) and sets or clears the bit
// every frame by its mode (+0x28) and its timer (+0x34).
constexpr uintptr_t kAnimWait = 0x7D8CD0;                                         // PTDE 0x00BB9A20
constexpr uintptr_t kAnimWaitSites[] = {0x7D0A4A, 0x7D0F5E, 0x7D10A5, 0x7CED67};  // PTDE 0x00BC1CAD, 0x00BC2D2B
constexpr uintptr_t kAnimWaitVtable = 0x13FB6F8;  // PTDE 0x011DD04C: 4 methods: destructor, update, 2 more
constexpr uintptr_t kAnimWaitUpdate = 0x7D8F90;   // PTDE 0x00BB9900: the class's update (vtable +8; PTDE +4)
constexpr uintptr_t kWaitOver = 0x10;             // PTDE +8
constexpr uintptr_t kWaitEntity = 0x2C;           // PTDE +0x1C
constexpr uintptr_t kWaitAnim = 0x30;             // PTDE +0x20
constexpr double kAnimWaitCap = 10.0;   // no word from the game that moves the character: the wait ends anyway
constexpr double kAnimDoneEarly = 3.0;  // that game's word may come this long before our wait began (its run went first)
constexpr double kAnimHoldCap = 30.0;   // the longest our check holds a wait the game's own check called over
using AnimWaitFn = uintptr_t (*)(int entity, int anim, uint8_t mode, float timeout);
AnimWaitFn g_anim_wait = nullptr;
uintptr_t g_follow_vtable[5] = {};  // [0] the class's object locator (vtable - 8), then its 4 methods
void (*g_anim_done_fn)(int entity, int anim) = nullptr;

struct AnimWait {
    int entity = 0, anim = 0, event = 0;
    double started = 0;
    bool reported = false;  // we moved the character and told the others it was over
    bool done = false;      // over here on the other game's word or the time limit
    bool held = false;      // the game's check called it over while the animation was still requested
};
std::map<uintptr_t, AnimWait> g_anim_waits;  // the wait objects with our update
std::map<std::pair<int, int>, std::vector<double>> g_anim_done_heard;  // (entity, animation) -> when its end was told

bool moved_elsewhere(uintptr_t chr) {
    if (!chr || chr == game::player()) return false;
    if (is_remote_player(chr)) return true;
    uintptr_t current = 0, net_ai = 0;
    uint32_t handle = 0;
    // A scripted move's lead counts from its first frame: the controller follows on the next character update.
    if (read32(chr + kChrNetHandle, &handle)) {
        const int lead = lead_mode(handle);
        if (lead >= 0) return lead == 0;
    }
    return read_ptr(chr + kChrManip, &current) && read_ptr(chr + kChrNetAi, &net_ai) && current && current == net_ai;
}

// The character's event animation request ([chr+0x10]+4; Remastered [chr+0x20]+4) is this animation.
bool requesting_anim(uintptr_t chr, int anim) {
    uintptr_t request = 0;
    uint32_t id = 0;
    return chr && read_ptr(chr + kChrAnimRequest, &request) && request >= 0x10000 &&
           read32(request + kRequestAnim, &id) && static_cast<int>(id) == anim;
}

// Another game said this animation ended there, lately enough for a wait that began at `since`: the word is used up.
bool take_anim_done(int entity, int anim, double since) {
    const auto it = g_anim_done_heard.find({entity, anim});
    if (it == g_anim_done_heard.end()) return false;
    auto& times = it->second;
    times.erase(std::remove_if(times.begin(), times.end(), [&](double t) { return t < since - kAnimDoneEarly; }),
                times.end());
    if (times.empty()) {
        g_anim_done_heard.erase(it);
        return false;
    }
    times.erase(times.begin());
    return true;
}

// PTDE: __fastcall(wait, edx, dt, event), void. Remastered: (rcx wait, xmm1 dt, r8 event); the game's rax is passed
// back as it came.
uintptr_t follow_wait_update(uintptr_t wait, float dt, uintptr_t ev, uintptr_t r9) {
    const uintptr_t ret =
        reinterpret_cast<uintptr_t (*)(uintptr_t, float, uintptr_t, uintptr_t)>(va(kAnimWaitUpdate))(wait, dt, ev, r9);
    uint32_t entity = 0, anim = 0;
    uint8_t bits = 0;
    if (!read32(wait + kWaitEntity, &entity) || !read32(wait + kWaitAnim, &anim) || !read8(wait + kWaitOver, &bits)) {
        return ret;
    }
    AnimWait& w = g_anim_waits[wait];
    if (w.started == 0 || w.entity != static_cast<int>(entity) || w.anim != static_cast<int>(anim)) {
        w = AnimWait{};
        w.entity = static_cast<int>(entity);
        w.anim = static_cast<int>(anim);
        w.started = seconds();
    }
    if (w.done) {
        *ptr<uint8_t>(wait + kWaitOver) |= 1;
        return ret;
    }
    if (!seamless_rules()) return ret;
    const uintptr_t chr = chr_by_entity(w.entity);
    const bool elsewhere = moved_elsewhere(chr);
    static int lines = 0;
    if (bits & 1) {
        // Called over while the animation is still requested in the game that moves the character: not yet.
        if (!w.reported && chr && !elsewhere && seconds() - w.started < kAnimHoldCap && requesting_anim(chr, w.anim)) {
            *ptr<uint8_t>(wait + kWaitOver) &= 0xFE;
            if (!w.held && ++lines <= 60) {
                LOG_INFO("[coop] Event %d: animation %d on %d called over by the game before it began here; held until "
                         "it ends", w.event, w.anim, w.entity);
            }
            w.held = true;
            return ret;
        }
        // Over by the game's own check, in the game that moves the character: the others hear it.
        if (!w.reported && chr && !elsewhere && g_anim_done_fn) {
            w.reported = true;
            g_anim_done_fn(w.entity, w.anim);
            if (++lines <= 60) {
                LOG_INFO("[coop] Event %d: animation %d on %d ended here after %.1f s; the others were told", w.event,
                         w.anim, w.entity, seconds() - w.started);
            }
        }
        // On a copy another game moves the game's own check can call it over at once, as it does in the game that
        // moves it (0xE6CEC0, above): the event then went on at the start of the move, and the Hellkite's flight
        // over the Undead Burg's bridge (11010790) switched its dragon off again in this game while the other game
        // flew it (no log line at all, 2026-10-29). Such a wait, too, ends on that game's word or the time limit.
        // Another player's character is theirs to end (below).
        if (!(chr && elsewhere && g_world_events && seamless_rules() && !is_remote_player(chr))) return ret;
        *ptr<uint8_t>(wait + kWaitOver) &= 0xFE;
        if (!w.held && ++lines <= 60) {
            LOG_INFO("[coop] Event %d: animation %d on %d called over here, but another game moves it: held for its "
                     "word", w.event, w.anim, w.entity);
        }
        w.held = true;
    }
    if (!elsewhere || !g_world_events) return ret;
    const double waited = seconds() - w.started;
    // Another player's character: their own game waits on it as its player (entity 10000), so no word of theirs can
    // match ours; the wait ends at once, the animation playing on their screen.
    const bool player = is_remote_player(chr);
    const bool told = !player && take_anim_done(w.entity, w.anim, w.started);
    if (!player && !told && waited < kAnimWaitCap) return ret;
    w.done = true;
    *ptr<uint8_t>(wait + kWaitOver) |= 1;
    if (++lines <= 60) {
        LOG_INFO("[coop] Event %d: animation %d on %d %s after %.1f s; ours goes on", w.event, w.anim, w.entity,
                 player ? "is another player's" : told ? "ended in the game that moves it"
                                                   : "had no word from the game that moves it",
                 waited);
    }
    return ret;
}

// The game's wait object with our update, for as long as it lives; false if it is not the object expected.
bool follow_wait(uintptr_t wait, int entity, int anim) {
    uintptr_t vt = 0;
    if (!wait || !read_ptr(wait, &vt) || vt != va(kAnimWaitVtable)) return false;
    if (!g_follow_vtable[2]) {
        for (int i = 0; i < 5; ++i) {
            if (!read_ptr(va(kAnimWaitVtable) - 8 + i * 8, &g_follow_vtable[i])) return false;
        }
        g_follow_vtable[2] = reinterpret_cast<uintptr_t>(&follow_wait_update);
    }
    // The objects are freed with their event without our hearing of it: old entries go (a wait lasts seconds).
    if (g_anim_waits.size() > 128) {
        const double t = seconds();
        for (auto it = g_anim_waits.begin(); it != g_anim_waits.end();) {
            it = t - it->second.started > 600.0 ? g_anim_waits.erase(it) : std::next(it);
        }
    }
    AnimWait w;
    w.entity = entity;
    w.anim = anim;
    w.started = seconds();
    uint32_t id = 0;
    if (g_cur_event) read32(g_cur_event + kEventId, &id);
    w.event = static_cast<int>(id);
    g_anim_waits[wait] = w;
    const uintptr_t vtable = reinterpret_cast<uintptr_t>(&g_follow_vtable[1]);
    return write(wait, &vtable, sizeof(vtable));
}

uintptr_t hk_anim_wait(int entity, int anim, uint8_t mode, float timeout) {
    const uintptr_t wait = g_anim_wait(entity, anim, mode, timeout);
    const uintptr_t chr = seamless_rules() ? chr_by_entity(entity) : 0;
    if (chr && chr != game::player() && !follow_wait(wait, entity, anim)) {
        static int lines = 0;
        if (++lines <= 10) LOG_INFO("[coop] The wait for animation %d on %d was not as expected; left as it is", anim, entity);
    }
    return wait;
}

// ---------------------------------------------------------------- who moves a character through an event animation
// A scripted move (Force Animation Playback, 2003[18]: a flight, a leap, a landing) moves the character by its
// animation's root motion, and only the game that moves the character plays that motion; the copies elsewhere follow
// its positions. Which game moves an enemy is the session host's hand-out (every 3 s, by bids), so at the start of a
// scripted move it may be no game at all: the Hellkite's flight over the Undead Burg's first bridge (11010790,
// animation 7012 on 1010302) is a second dragon parked out of sight, 92 m from the host at Firelink and 93 m from the
// guest who walked into its trigger, so neither game bid for it (each saw the other nearer), it stayed nobody's, and
// in both games it hung at its start point until the event took it away again: no flight for either player
// (2026-10-29, new characters). A hand-out in the middle of such a move plays only its end, from where the copy
// stood (the Asylum Demon's leap, 2026-10-18).
// So the game whose own run of the event starts the animation (its player met the event's condition; a run another
// player's game started and the event sync passed on is not its own) moves the character from that frame until the
// animation's request ([chr+0x10]+4) ends, up to kLeadCap: the ownership test 0xE3E250 (fastcall(WorldChrMan,
// net handle), the per-handle table at WorldChrMan+0x2B4 that the hand-out fills; the character's controller is
// picked from it every frame, 0xE5A940 via EnemyIns vt+0x64 from the character loop 0xE41680, and the position
// sender 0xE56BC0 asks it too) answers "ours" for it, and it bids the most (kBidCap), so the hand-out gives it to
// this game as well. It tells the others (kEventLead); their test answers "not ours" and they bid nothing until it
// says the animation is over, so no second game plays the move. Two games that start the same move on their own
// settle it by Steam id (the lower leads).
// Remastered: the test is 0x371860(rcx WorldChrMan, edx net handle) -> al (the table WorldChrMan+0x528), the net
// handle ChrIns+0xDC, the request [chr+0x20]+4.
constexpr double kLeadCap = 30.0;    // the longest a lead lasts (a request that never clears)
constexpr double kLeadGrace = 0.5;   // the request may come a frame or two after the call
constexpr uintptr_t kOwnTest = 0x371860;  // PTDE 0x00E3E250
constexpr int kMaxLeads = 8;

struct EventLead {
    uint32_t handle = 0;  // the character's net handle (chr+0xDC: block << 11 | place), the same in every game
    int entity = -1;      // its entity id, when this game knows it (log)
    int anim = 0;
    double since = 0;
    uint64_t leader = 0;  // the game that moves it (Steam id; ours when mine)
    bool mine = false;
    bool seen = false;    // the request was seen in our game (mine)
};
std::vector<EventLead> g_leads;
// The ownership test reads these (it can run on the loading thread): handles and 1 ours / 0 another game's.
volatile LONG g_lead_n = 0;
uint32_t g_lead_handles[kMaxLeads] = {};
int32_t g_lead_modes[kMaxLeads] = {};
using OwnTestFn = uintptr_t (*)(uintptr_t wcm, uint32_t handle);
OwnTestFn g_own_test_orig = nullptr;
void (*g_lead_fn)(uint32_t handle, int entity, int anim, bool start) = nullptr;
uint64_t g_lead_self = 0;

void publish_leads() {
    InterlockedExchange(&g_lead_n, 0);
    int n = 0;
    for (const EventLead& l : g_leads) {
        if (n >= kMaxLeads) break;
        g_lead_handles[n] = l.handle;
        g_lead_modes[n] = l.mine ? 1 : 0;
        ++n;
    }
    InterlockedExchange(&g_lead_n, n);
}

int lead_mode(uint32_t handle) {
    const LONG n = g_lead_n;
    for (LONG i = 0; i < n && i < kMaxLeads; ++i) {
        if (g_lead_handles[i] == handle) return g_lead_modes[i];
    }
    return -1;
}

// PTDE's naked hook kept the registers and answered from own_test_lead. Remastered: the first instruction (mov rcx,
// [rcx+528h]) is moved to the trampoline; callers read al only, as in PTDE.
uintptr_t hk_own_test(uintptr_t wcm, uint32_t handle) {
    if (g_lead_n != 0) {
        const int lead = lead_mode(handle);
        if (lead >= 0) return static_cast<uintptr_t>(lead);
    }
    return g_own_test_orig(wcm, handle);
}

}  // namespace

// The character of a net handle in our game (as the game's damage packets find it, 0xE413B0), 0 if none.
// Remastered: 0x371B50 finds it: the block's table WorldChrMan+0x440 + block*8 (PTDE +0x240 + block*4): {count, +8
// entries of 0x38}, the character first in its entry.
uintptr_t chr_by_net_handle(uint32_t handle) {
    uintptr_t wcm = 0, set = 0, entries = 0, chr = 0;
    uint32_t n = 0, own = 0;
    const uint32_t block = (handle >> 11) & 0x1F, at = handle & 0x7FF;
    if (static_cast<int>(handle) < 0 || block > 0x1C || !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm ||
        !read_ptr(wcm + 0x440 + block * 8, &set) || !set || !read32(set, &n) || at >= n ||
        !read_ptr(set + 8, &entries) || !entries || !read_ptr(entries + at * 0x38, &chr) || !chr ||
        !read32(chr + kChrNetHandle, &own) || own != handle) {
        return 0;
    }
    return chr;
}

namespace {

EventLead* find_lead(uint32_t handle) {
    for (EventLead& l : g_leads) {
        if (l.handle == handle) return &l;
    }
    return nullptr;
}

int g_lead_lines = 0;

void end_lead(uint32_t handle, const char* why) {
    for (auto it = g_leads.begin(); it != g_leads.end(); ++it) {
        if (it->handle != handle) continue;
        const EventLead l = *it;
        g_leads.erase(it);
        publish_leads();
        if (l.mine && g_lead_fn) g_lead_fn(l.handle, l.entity, l.anim, false);
        if (++g_lead_lines <= 120) {
            LOG_INFO("[coop] Animation %d on %d (%08X): %s moves it no longer (%s, %.1f s)", l.anim, l.entity,
                     l.handle, l.mine ? "this game" : "the other game", why, seconds() - l.since);
        }
        return;
    }
}

// An event of ours forces an animation on a character other than a player's.
void lead_event_anim(uintptr_t chr, int anim, bool loop, bool remote_run, int event) {
    if (!seamless_rules() || !g_world_events || loop || remote_run || game::loading()) return;
    if (chr == game::player() || is_remote_player(chr)) return;
    // Not the host's people (team 8 Ally, 9 Hostile Ally): their state is the host's game's to keep.
    uint32_t team = 0;
    if (read32(chr + kChrTeam, &team) && (team == 8 || team == 9)) return;
    uint32_t handle = 0;
    if (!read32(chr + kChrNetHandle, &handle) || static_cast<int>(handle) < 0 || chr_by_net_handle(handle) != chr) return;
    if (!g_lead_self) g_lead_self = steam::self();
    EventLead* l = find_lead(handle);
    if (l && !l->mine) {
        if (++g_lead_lines <= 120) {
            LOG_INFO("[coop] Event %d: animation %d on %08X; the game that began it first moves it", event, anim, handle);
        }
        return;
    }
    if (!l) {
        if (g_leads.size() >= kMaxLeads) return;
        g_leads.push_back(EventLead{});
        l = &g_leads.back();
    }
    l->handle = handle;
    l->entity = -1;
    for (int e : kWatchedEnemies) {
        if (chr_by_entity(e) == chr) l->entity = e;
    }
    if (l->entity < 0) {
        if (const int boss = gauge_boss_of(chr)) l->entity = boss;
    }
    l->anim = anim;
    l->since = seconds();
    l->leader = g_lead_self;
    l->mine = true;
    l->seen = false;
    publish_leads();
    if (g_lead_fn) g_lead_fn(handle, l->entity, anim, true);
    if (++g_lead_lines <= 120) {
        LOG_INFO("[coop] Event %d: animation %d on %d (%08X) began here: this game moves it until it ends (%s)", event,
                 anim, l->entity, handle, mover(chr));
    }
}

void lead_tick() {
    if (g_leads.empty()) return;
    if (!seamless_rules() || game::loading()) {
        while (!g_leads.empty()) end_lead(g_leads.front().handle, !seamless_rules() ? "session over" : "a load");
        return;
    }
    const double t = seconds();
    for (size_t i = 0; i < g_leads.size();) {
        EventLead& l = g_leads[i];
        const double age = t - l.since;
        const char* why = nullptr;
        if (age > kLeadCap) {
            why = "time limit";
        } else if (!l.mine) {
            const auto& peers = session::peers();
            if (std::none_of(peers.begin(), peers.end(), [&](const session::PeerInfo& p) { return p.id == l.leader; })) {
                why = "its player left";
            }
        } else {
            const uintptr_t chr = chr_by_net_handle(l.handle);
            if (!chr) {
                why = "the character is gone here";
            } else if (requesting_anim(chr, l.anim)) {
                l.seen = true;
            } else if (l.seen || age > kLeadGrace) {
                why = "the animation is over";
            }
        }
        if (why) {
            end_lead(l.handle, why);
            continue;
        }
        ++i;
    }
}

}  // namespace

void set_event_lead_listener(void (*fn)(uint32_t handle, int entity, int anim, bool start)) { g_lead_fn = fn; }

void remote_event_lead(uint32_t handle, int entity, int anim, bool start, uint64_t leader) {
    if (!seamless_rules() || static_cast<int>(handle) < 0) return;
    if (!g_lead_self) g_lead_self = steam::self();
    EventLead* l = find_lead(handle);
    if (!start) {
        if (l && !l->mine && l->leader == leader) end_lead(handle, "its game said so");
        return;
    }
    if (l && l->mine) {
        if (g_lead_self < leader) return;  // ours stands; that game hears ours and follows
        if (++g_lead_lines <= 120) {
            LOG_INFO("[coop] Animation %d on %d (%08X) began in another game too: that game moves it", anim, entity,
                     handle);
        }
        g_leads.erase(g_leads.begin() + (l - g_leads.data()));
        l = nullptr;
    }
    if (!l) {
        if (g_leads.size() >= kMaxLeads) return;
        g_leads.push_back(EventLead{});
        l = &g_leads.back();
    }
    l->handle = handle;
    l->entity = entity;
    l->anim = anim;
    l->since = seconds();
    l->leader = leader;
    l->mine = false;
    publish_leads();
    if (++g_lead_lines <= 120) {
        const uintptr_t chr = chr_by_net_handle(handle);
        LOG_INFO("[coop] Animation %d on %d (%08X) began in another player's game: that game moves it until it ends "
                 "(%s here)", anim, entity, handle, chr ? mover(chr) : "not loaded");
    }
}

namespace {

bool install_own_test() {
    // mov rcx,[rcx+528h] (PTDE: push esi ; mov esi,[ecx+2B4h])
    static const uint8_t k[7] = {0x48, 0x8B, 0x89, 0x28, 0x05, 0x00, 0x00};
    g_own_test_orig = reinterpret_cast<OwnTestFn>(detour(kOwnTest, k, sizeof(k), reinterpret_cast<void*>(&hk_own_test)));
    return g_own_test_orig != nullptr;
}

void note_ai_state(int entity, int state) {
    if (gauge_boss(entity)) {
        if (state) {
            g_awake_bosses.insert(entity);  // the AI line below says so
        } else {
            g_awake_bosses.erase(entity);
        }
    }
    if (!g_state.active) return;
    static int lines = 0;
    const uintptr_t chr = chr_by_entity(entity);
    uint32_t team = 0;
    if (!chr || !read32(chr + kChrTeam, &team)) return;
    if (team != kBossTeam) {
        note_sleeper(entity, chr, state);
        // Other enemies an event wakes (the Undead Burg's ambushes: a hollow behind crates that jumps at the player
        // within 5 m, 11015110; one that drops in, 11015111), for the 2026-11-01 report of one that seemed to wake as
        // a plain enemy: which run woke it and which game moves it then. The switches off (every load) are not logged.
        static int woken = 0;
        if (!state || woken >= 60) return;
        ++woken;
        uint32_t id = 0, by = 0;
        if (g_cur_event) {
            read32(g_cur_event + kEventId, &id);
            read32(g_cur_event + kEventPlayer, &by);
        }
        game::Vec3 at{}, me{};
        const bool where = game::chr_position(chr, &at) && game::position(&me, nullptr);
        LOG_INFO("[coop] Enemy %d: AI switched on by %s %d%s; moved by %s, %.0f m from us", entity,
                 g_cur_event ? "event" : "Lua", static_cast<int>(id),
                 remote_run_player(static_cast<int>(by)) ? " (a run another player's game started)" : "",
                 mover(chr), where ? dist3(me, at) : -1.0f);
        return;
    }
    if (lines >= 80) return;
    uint32_t id = 0, slot = 0, by = 0;
    if (g_cur_event) {
        read32(g_cur_event + kEventId, &id);
        read32(g_cur_event + kEventSlot, &slot);
        read32(g_cur_event + kEventPlayer, &by);
    }
    ++lines;
    LOG_INFO("[coop] Boss %d: AI switched %s by %s %d (slot %d)%s; it was %s here", entity, state ? "on" : "off",
             g_cur_event ? "event" : "Lua", static_cast<int>(id), static_cast<int16_t>(slot & 0xFFFF),
             remote_run_player(static_cast<int>(by)) ? ", a run another player's game started" : "",
             ai_off_here(chr) ? "off" : "on");
}

// PTDE's naked hk_set_ai passed eax (entity) and [esp+4] (state) on. Remastered: (rcx Lua events, edx entity, r8b
// state).
uintptr_t hk_set_ai(uintptr_t lua, int entity, uintptr_t state, uintptr_t r9) {
    note_ai_state(entity, static_cast<int>(state & 0xFF));
    return g_set_ai_orig(lua, entity, state, r9);
}

// Event animations forced on a boss or a watched enemy (EMEVD 2003[18] -> 0xD719C0 -> the ChrIns event animation
// 0xE69590, which motion.cpp's hook passes on): the event that ran it here and whether another player's game started
// that run, then four times a second for 8 s which game moves the character, where it is, whether the animation
// still plays in this game (the request at [chr+0x10]+4; Remastered [chr+0x20]+4) and what this game bids for it
// (diagnostic: a scripted leap or flight that goes astray in co-op, docs "World events").
constexpr double kAnimWatchTime = 8.0;
int g_watch_entity = 0;
int g_watch_anim = 0;
double g_watch_from = 0;
double g_watch_next = 0;
int g_anim_lines = 0;

const char* mover(uintptr_t chr) {
    uintptr_t current = 0, own_ai = 0, net_ai = 0;
    if (!read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrOwnAi, &own_ai) ||
        !read_ptr(chr + kChrNetAi, &net_ai)) {
        return "?";
    }
    return current == own_ai ? "this game (own AI)" : current == net_ai ? "another game (network)" : "neither (?)";
}

void anim_watch_tick() {
    if (!g_watch_chr) return;
    const double t = seconds();
    if (t - g_watch_from > kAnimWatchTime || game::loading() || g_anim_lines >= 600 ||
        chr_by_entity(g_watch_entity) != g_watch_chr) {
        g_watch_chr = 0;
        return;
    }
    if (t < g_watch_next) return;
    g_watch_next = t + 0.25;
    uintptr_t request = 0;
    int32_t playing = -1;
    game::Vec3 at{};
    if (!game::chr_position(g_watch_chr, &at)) return;
    if (read_ptr(g_watch_chr + kChrAnimRequest, &request) && request) read(request + kRequestAnim, &playing);
    char bid[24] = "none lately";
    if (t - g_watch_bid_at <= 0.5) sprintf_s(bid, "%u", g_watch_bid);
    ++g_anim_lines;
    LOG_INFO("[coop] Event animation %d on %d, +%.2f s: moved by %s, event animation %d here, AI %s, at (%.1f, %.1f, "
             "%.1f), our bid %s",
             g_watch_anim, g_watch_entity, t - g_watch_from, mover(g_watch_chr), playing,
             ai_off_here(g_watch_chr) ? "off" : "on", at.x, at.y, at.z, bid);
}

}  // namespace

void note_event_anim(uintptr_t chr, int anim, bool loop) {
    if (!g_state.active || GetCurrentThreadId() != g_main_thread || !chr || chr == game::player()) return;
    if (g_cur_event) {
        uint32_t id = 0, by = 0;
        read32(g_cur_event + kEventId, &id);
        read32(g_cur_event + kEventPlayer, &by);
        lead_event_anim(chr, anim, loop, remote_run_player(static_cast<int>(by)), static_cast<int>(id));
    }
    if (g_cur_event) {
        uint32_t team = 0;
        if (read32(chr + kChrTeam, &team) && team == kBossTeam) {
            if (const int boss = gauge_boss_of(chr)) mark_awake(boss, "an event animation on it");
        }
    }
    if (g_anim_lines >= 600) return;
    uint32_t id = 0, slot = 0, by = 0;
    if (g_cur_event) {
        read32(g_cur_event + kEventId, &id);
        read32(g_cur_event + kEventSlot, &slot);
        read32(g_cur_event + kEventPlayer, &by);
    }
    const bool remote_run = remote_run_player(static_cast<int>(by));
    // Another animation on the character being watched (from an event, the network or the engine) is logged too.
    if (chr == g_watch_chr && seconds() - g_watch_from <= kAnimWatchTime) {
        ++g_anim_lines;
        LOG_INFO("[coop] Event animation %d on %d, +%.2f s: animation %d starts here (%s %d%s)", g_watch_anim,
                 g_watch_entity, seconds() - g_watch_from, anim, g_cur_event ? "event" : "not an event",
                 static_cast<int>(id), remote_run ? ", a run another player's game started" : "");
        return;
    }
    if (!g_cur_event) return;
    int entity = 0;
    for (int e : kWatchedEnemies) {
        if (chr_by_entity(e) == chr) entity = e;
    }
    uint32_t team = 0;
    if (!entity && read32(chr + kChrTeam, &team) && team == kBossTeam) {
        for (int e : kGaugeBosses) {
            if (chr_by_entity(e) != chr) continue;
            entity = e;
            break;
        }
    }
    if (!entity) return;
    g_watch_chr = chr;
    g_watch_entity = entity;
    g_watch_anim = anim;
    g_watch_from = seconds();
    g_watch_next = 0;
    g_watch_bid_at = -100;
    ++g_anim_lines;
    LOG_INFO("[coop] Event animation %d on %d by event %d (slot %d)%s", anim, entity, static_cast<int>(id),
             static_cast<int16_t>(slot & 0xFFFF), remote_run ? ", a run another player's game started" : "");
    anim_watch_tick();
}

namespace {

// ---------------------------------------------------------------- Remastered's Multiplayer Count condition (D59)
// Remastered only: its events have a condition PTDE's lack, "IF Multiplayer Count" (3[24]; EcTestMultiCount, vtable
// 0x12ADE38, its update slot 1 0xC7C70: +0x28 the comparison, 0 == 1 != 2 > 3 < 4 >= 5 <=, +0x29 the count; the result
// bit 0 of +0x10). The game's update counts the players of a vanilla session (0 offline). In PTDE the four events both
// games have (Solaire's and Lautrec's signs, 11005030, 11005033, 11015100, 11015103: "count <= 2") have no such
// condition, and the twelve Remastered-only "count >= 3" events are Remastered's own scaling of bosses by the number
// of players, which PTC's scaling replaces (D45). So every use is answered with the count of a game alone, 1 (D59):
// the four take PTDE's path and the twelve never fire.
constexpr uintptr_t kMultiCountVtable = 0x12ADE38;
constexpr uintptr_t kMultiCountUpdate = 0xC7C70;  // vtable slot 1
constexpr unsigned kMultiCountAnswer = 1;

// (rcx the condition, xmm1 dt, r8 the event), as the game's update.
uintptr_t multi_count_update(uintptr_t test, float, uintptr_t, uintptr_t) {
    uint8_t cmp = 0, count = 0, bits = 0;
    if (!read8(test + 0x28, &cmp) || !read8(test + 0x29, &count) || !read8(test + 0x10, &bits)) return 0;
    bool yes = true;  // the game's own answer to a comparison it does not know
    switch (cmp) {
        case 0: yes = kMultiCountAnswer == count; break;
        case 1: yes = kMultiCountAnswer != count; break;
        case 2: yes = kMultiCountAnswer > count; break;
        case 3: yes = kMultiCountAnswer < count; break;
        case 4: yes = kMultiCountAnswer >= count; break;
        case 5: yes = kMultiCountAnswer <= count; break;
        default: break;
    }
    bits = static_cast<uint8_t>((bits & 0xFE) | (yes ? 1 : 0));
    write(test + 0x10, &bits, sizeof(bits));
    return 0;
}

}  // namespace

// Remastered: the first part's hooks are installed by install_first_half() (above), in PTDE's order among
// themselves; the rest follow them in PTDE's order. A redirected call's original is known (its expected target), so
// it is set before the redirect: the game's thread may call the hook at once.
int install() {
    int failed = 0;
    {
        // mov [rsp+8],rbx ; mov [rsp+10h],rbp (PTDE: push ebp ; mov ebp,esp ; and esp,-16)
        static const uint8_t k[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
        g_set_ai_orig = reinterpret_cast<SetAiFn>(detour(kSetAiState, k, sizeof(k), reinterpret_cast<void*>(&hk_set_ai)));
        if (!g_set_ai_orig) LOG_ERROR("[coop] Boss AI diagnostic: Set Character AI State does not match this build");
    }
    {
        // mov [rsp+8],rbx ; push rdi ; sub rsp,20h (PTDE: mov eax,[edi+0Ch] ; mov cl,[eax+14h])
        static const uint8_t k[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
        g_set_disabled_orig = reinterpret_cast<SetDisabledDetourFn>(
            detour(kSetDisabledFn, k, sizeof(k), reinterpret_cast<void*>(&hk_set_disabled)));
        if (!g_set_disabled_orig) LOG_ERROR("[coop] Crystal lizards: the game's disable does not match this build");
    }
    failed += install_first_half();
    failed += install_one("unloaded ground forgotten (a far player's copy)", install_ground_guard());
    failed += install_one("health lost to lasting effects counted (Death Knell)", install_tick_loss());
    {
        // push rbx ; sub rsp,20h ; cmp byte ptr [rcx+224h],0 (PTDE: push ebx ; xor bl,bl ; push esi ; mov esi,[esp+0Ch])
        static const uint8_t k[13] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x80, 0xB9, 0x24, 0x02, 0x00, 0x00, 0x00};
        g_getflag_orig = reinterpret_cast<GetFlagFn>(detour(kGetFlag, k, sizeof(k), reinterpret_cast<void*>(&hk_get_flag)));
        failed += install_one("guest item flags", g_getflag_orig != nullptr);
    }
    {
        // mov [rsp+8],rbx ; mov [rsp+18h],rsi (PTDE: mov eax,[esp+8] ; mov ecx,[esp+4])
        static const uint8_t k[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x18};
        g_remove_orig =
            reinterpret_cast<ItemRemoveFn>(detour(kItemRemove, k, sizeof(k), reinterpret_cast<void*>(&hk_item_remove)));
        failed += install_one("guest item pickup", g_remove_orig != nullptr);
    }
    failed += install_one("cutscenes into another map take every player", install_cut_warp());
    g_point_lookup = va(kPointLookup);
    failed += install_one("cutscene arrival point lookup",
                          redirect_call(kPointLookupSite, kPointLookup, reinterpret_cast<const void*>(&hk_point_lookup)));
    g_world_res_update = reinterpret_cast<WorldResUpdateFn>(va(kWorldResUpdate));
    for (uintptr_t site : kWorldResUpdateSites) {
        failed += install_one("a cutscene's map is loaded for it",
                              redirect_call(site, kWorldResUpdate, reinterpret_cast<const void*>(&hk_world_res_update)));
    }
    g_anim_wait = reinterpret_cast<AnimWaitFn>(va(kAnimWait));
    for (uintptr_t site : kAnimWaitSites) {
        failed += install_one("animation waits on copies another game moves",
                              redirect_call(site, kAnimWait, reinterpret_cast<const void*>(&hk_anim_wait)));
    }
    g_net_priority_orig = reinterpret_cast<BidFn>(va(kNetPriority));
    failed += install_one("enemies moved by a game whose player is near",
                          redirect_call(kNetPrioritySite, kNetPriority, reinterpret_cast<const void*>(&hk_net_priority)));
    {
        // movsxd rdi,dword ptr [rsi+0F8h]: the start of the inlined reset's loop (PTDE: the call of the reset)
        static const uint8_t k[7] = {0x48, 0x63, 0xBE, 0xF8, 0x00, 0x00, 0x00};
        failed += install_one("enemies the session host no longer hands us",
                              mid_hook(kListTakenSite, k, sizeof(k), &note_list_taken));
    }
    failed += install_one("a living player's update with no health", install_remote_hp());
    failed += install_one("event animations moved by the game that began them", install_own_test());
    g_sep_guest_orig = reinterpret_cast<PassFn>(va(kSepGuestOrig));
    failed += install_one("Black Separation Crystal (guest)",
                          redirect_call(kSepGuestSite, kSepGuestOrig, reinterpret_cast<const void*>(&hk_separation_guest)));
    g_sep_host_orig = reinterpret_cast<PassFn>(va(kSepHostOrig));
    failed += install_one("Black Separation Crystal (host)",
                          redirect_call(kSepHostSite, kSepHostOrig, reinterpret_cast<const void*>(&hk_separation_host)));
    failed += install_one("Multiplayer Count answered as a game alone (D59)",
                          swap_pointer(kMultiCountVtable + 8, kMultiCountUpdate,
                                       reinterpret_cast<const void*>(&multi_count_update)));
    return failed;
}

void set_guest_world_events(bool on) { g_world_events = on; }

void set_anim_done_listener(void (*fn)(int entity, int anim)) { g_anim_done_fn = fn; }

void remote_anim_done(int entity, int anim) {
    auto& times = g_anim_done_heard[{entity, anim}];
    const double t = seconds();
    times.erase(std::remove_if(times.begin(), times.end(), [&](double at) { return t - at > 15.0; }), times.end());
    if (times.size() < 8) times.push_back(t);
}

void track_safe_position() {
    const double t = seconds();
    if (t - g_last_spot < 0.25) return;
    g_last_spot = t;
    const uintptr_t me = game::player();
    int32_t hp = 0;
    game::Vec3 pos{};
    if (!me || game::loading() || !read(me + kChrHp, &hp) || hp <= 0 || !game::position(&pos, nullptr)) {
        return;
    }
    // Not while falling: a stain in the air or at the bottom of a pit cannot be reached.
    static game::Vec3 last{};
    static double last_t = 0;
    const double dt = t - last_t;
    const bool falling = last_t > 0 && dt < 1.0 && (last.y - pos.y) / dt > 4.0;
    last = pos;
    last_t = t;
    if (falling) return;
    g_spots[g_spot_next] = SafeSpot{t, pos, game::map_id()};
    g_spot_next = (g_spot_next + 1) % 32;
    if (g_spot_count < 32) ++g_spot_count;
}

namespace {

// What happens to our bloodstain, for the report of 2026-10-13 ("the bloodstain, at least for the guest, is not
// working properly"; both of the guest's stains had been written where the game puts them). Logged when it
// changes: where we died; the record (GameDataMan+0x18 exists, [+0x1C]: +0 position, +0x34 humanity, +0x38
// souls, +0x3C map), which the game takes from where our replay record starts, up to about 9 s before the death
// (28 samples of 1/3 s); its marker (BloodStainMan = [LuaEvents+0xC]: +0x60 position object, +0x68 effect),
// which every load puts back (0xEE2E90 -> 0xDB6010); standing within the 1.2 m the game offers it from; taking it.
// Remastered: GameDataMan+0x38 says whether the record exists (a byte), +0x40 is the record (the same fields);
// BloodStainMan = [LuaEvents]+0x18: +0x68 the position object (its position first, as in PTDE), +0x78 the effect, as
// the marker function 0x4108B0 makes them.
constexpr uintptr_t kGdmStainExists = 0x38;  // PTDE 0x18 (the low byte of a word)
constexpr uintptr_t kGdmStainRecord = 0x40;  // PTDE 0x1C
constexpr uintptr_t kLuaStainMan = 0x18;     // PTDE 0xC
constexpr uintptr_t kStainPosObj = 0x68;     // PTDE 0x60
constexpr uintptr_t kStainEffect = 0x78;     // PTDE 0x68
constexpr float kStainReach = 1.2f;  // FrpgEventConditionSelfBlood (0xD5B330): radius DAT_01160784

bool read_vec(uintptr_t addr, game::Vec3* out) {
    float v[3] = {};
    if (!read(addr, v, sizeof(v))) return false;
    std::memcpy(out, v, sizeof(v));
    return true;
}

float distance(const game::Vec3& a, const game::Vec3& b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void track_bloodstain() {
    static double last = 0;
    static int lines = 0;
    const double t = seconds();
    if (t - last < 0.25 || lines > 150 || !game::in_game()) return;
    last = t;
    auto log_line = [&](const char* fmt, auto... args) {
        ++lines;
        LOG_INFO(fmt, args...);
    };
    const uintptr_t me = game::player();
    game::Vec3 here{};
    const bool placed = me && !game::loading() && game::position(&here, nullptr);
    // Our death.
    static bool dead = false;
    static game::Vec3 died_at{};
    static bool died_known = false;
    // Death flag 4000 as last seen while we still lived (-1 unknown). OnEvent_4000 sets it on the first frame
    // of every death and runs every frame while HP is 0, so a sample taken at the death finds it on even when the
    // death goes ahead (2026-10-18: every death said it would not start). Only a flag already on while we lived
    // keeps the death script from starting.
    static int latch_alive = -1;
    int32_t hp = 1;
    if (placed && read(me + kChrHp, &hp)) {
        if (hp <= 0 && !dead) {
            dead = true;
            died_at = here;
            died_known = true;
            log_line("[coop] We died at (%.1f, %.1f, %.1f) map %08X%s", here.x, here.y, here.z,
                     static_cast<uint32_t>(game::map_id()),
                     latch_alive == 1 ? " (death flag 4000 was on while we still lived: this death will not start)"
                                     : "");
            latch_alive = -1;
        } else if (hp > 0) {
            dead = false;
            latch_alive = game::flag(kDeathLatch) ? 1 : 0;
        }
    } else {
        latch_alive = -1;
    }
    // The record.
    const uintptr_t gdm = game::game_data_man();
    uintptr_t rec = 0;
    uint8_t flags = 0;
    uint32_t map = 0, souls = 0, humanity = 0;
    game::Vec3 at{};
    if (!gdm || !read8(gdm + kGdmStainExists, &flags) || !read_ptr(gdm + kGdmStainRecord, &rec) || !rec ||
        !read_vec(rec, &at) || !read32(rec + 0x3C, &map) || !read32(rec + 0x38, &souls) ||
        !read32(rec + 0x34, &humanity)) {
        return;
    }
    // A record with no souls (-1, after a pick-up or before the first death) shows no marker.
    const bool exists = flags != 0 && static_cast<int>(souls) >= 0;
    static bool seen_exists = false;
    static game::Vec3 seen_at{};
    static uint32_t seen_map = 0;
    static int seen_souls = 0;
    static bool seen_once = false;
    static bool standing = false;
    const int player_souls = game::souls();
    static int souls_at_stain = -1;
    if (!seen_once || exists != seen_exists || (exists && (distance(at, seen_at) > 0.05f || map != seen_map ||
                                                           static_cast<int>(souls) != seen_souls))) {
        if (exists) {
            char from_death[64] = "";
            if (died_known) std::snprintf(from_death, sizeof(from_death), ", %.1f m from where we died", distance(at, died_at));
            log_line("[coop] Bloodstain: at (%.1f, %.1f, %.1f) map %08X with %d souls and %d humanity%s", at.x, at.y,
                     at.z, map, static_cast<int>(souls), static_cast<int>(humanity), from_death);
        } else if (seen_once && seen_exists) {
            if (standing && souls_at_stain >= 0) {
                log_line("[coop] Bloodstain taken: souls %d -> %d", souls_at_stain, player_souls);
            } else {
                log_line("[coop] Bloodstain: gone (we were not standing at it)");
            }
        } else if (!seen_once) {
            log_line("[coop] Bloodstain: none");
        }
        seen_exists = exists;
        seen_at = at;
        seen_map = map;
        seen_souls = static_cast<int>(souls);
        seen_once = true;
        died_known = died_known && exists;
    }
    if (!placed) return;
    // The marker, once the map is in.
    uintptr_t lua = 0, man = 0, pos_obj = 0, effect = 0;
    read_ptr(va(game::kLuaEventsVar), &lua);
    if (lua) read_ptr(lua + kLuaStainMan, &man);
    if (man) {
        read_ptr(man + kStainPosObj, &pos_obj);
        read_ptr(man + kStainEffect, &effect);
    }
    const int marker = (man ? 1 : 0) + (pos_obj ? 2 : 0) + (effect ? 4 : 0);
    static int seen_marker = -1;
    static game::Vec3 seen_marker_at{};
    game::Vec3 marker_at{};
    const bool marker_placed = pos_obj && read_vec(pos_obj, &marker_at);
    if (marker != seen_marker || (marker_placed && distance(marker_at, seen_marker_at) > 0.05f)) {
        if (marker_placed) {
            log_line("[coop] Bloodstain marker at (%.1f, %.1f, %.1f), effect %s; we are %.1f m from it", marker_at.x,
                     marker_at.y, marker_at.z, effect ? "on" : "off", distance(marker_at, here));
        } else {
            log_line("[coop] Bloodstain marker: none (manager %s, record %s)", man ? "present" : "missing",
                     exists ? "exists" : "empty");
        }
        seen_marker = marker;
        seen_marker_at = marker_at;
    }
    // Standing at it.
    if (exists && marker_placed) {
        const float d = distance(marker_at, here);
        if (d <= kStainReach && !standing) {
            standing = true;
            souls_at_stain = player_souls;
            log_line("[coop] At our bloodstain (%.1f m; the game offers it within %.1f m)", d, kStainReach);
        } else if (d > kStainReach + 1.0f && standing) {
            standing = false;
            log_line("[coop] Left our bloodstain without taking it (%.1f m)", d);
        }
    } else if (!exists) {
        standing = false;
    }
}

}  // namespace

// The record above is the one the game pays from when the stain is taken (FrpgEventConditionSelfBlood, the event's
// pick-up), so halving it there halves what the stain gives back.
bool halve_bloodstain(int* souls_was, int* humanity_was, int* souls_now, int* humanity_now) {
    const uintptr_t gdm = game::game_data_man();
    uintptr_t rec = 0;
    uint8_t flags = 0;
    int32_t s = 0, h = 0;
    if (!gdm || !read8(gdm + kGdmStainExists, &flags) || !read_ptr(gdm + kGdmStainRecord, &rec) || !rec ||
        !read(rec + 0x38, &s) || !read(rec + 0x34, &h)) {
        return false;
    }
    if (flags == 0 || s < 0 || (s <= 0 && h <= 0)) return false;  // none, or nothing in it
    const int32_t s2 = s / 2, h2 = h > 0 ? h / 2 : 0;
    if (!write(rec + 0x38, &s2, sizeof(s2)) || !write(rec + 0x34, &h2, sizeof(h2))) return false;
    if (souls_was) *souls_was = s;
    if (humanity_was) *humanity_was = h;
    if (souls_now) *souls_now = s2;
    if (humanity_now) *humanity_now = h2;
    return true;
}

namespace {

// A guest keeps the chr type they joined with (own_chr_type): every arrival in the host's world puts it back
// (hk_arrival) and the way home restores it. Reverse Hollowing at a bonfire in the host's world makes a hollow
// guest human (8 -> 0) while they stand there; without this, their next death, the next bonfire warp
// they followed and the trip home made them hollow again, after the humanity was paid.
void track_own_chr_type() {
    if (!g_state.active || !g_state.guest || g_state.invader || g_state.leaving || g_state.own_chr_type != 8) return;
    if (game::loading() || game::own_world()) return;
    const uintptr_t me = game::player();
    int32_t hp = 0;
    if (!me || !read(me + kChrHp, &hp) || hp <= 0) return;
    if (game::chr_type() != 0) return;
    g_state.own_chr_type = 0;
    LOG_INFO("[coop] Reverse Hollowing in the host's world: we stay human from now on (was hollow on joining)");
}

}  // namespace

bool set_player_chr_type(int chr_type) {
    const uintptr_t pgd = game::player_game_data();
    if (!pgd || !game::player()) return false;
    __try {
        set_chr_type(pgd, chr_type);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void set_remote_players(const std::vector<RemotePlayer>& players) { g_remote = players; }

uint32_t driven_lift_map() { return kDrivenLiftMap; }

void set_looks(const std::vector<ChrLook>& looks) { set_looks_impl(looks); }
uint8_t chr_look(uintptr_t chr) { return look_of(chr); }

namespace {

// ---------------------------------------------------------------- map objects on a loop, in step in every game
// Anor Londo's two lifts by the first bonfire (objects 1511401 and 1511402, m15_01) loop their animation 0 for good:
// the map's load starts it (event 0: 2003[18] [1511401, 0, 1], with flag 12 on), so each game's cages run from that
// game's own load, and stand at other heights in another game. The user's Deck invaded a world there (2026-11-27):
// riding a cage down in its own game, it floated and flew about in the host's game, whose cage was elsewhere. The
// game that leads in a map (session.cpp loop_phase_tick: the host there, else a co-op player, else an invader) sends
// its cages' time every 2 s, and the other games set theirs to it.
// The object's animations: obj+0x9C -> {count, slots of 0x60}; a slot's +4 is its animation control (the game's
// subclass of hkaDefaultAnimationControl, vtable 0x1195A0C, whose update, slot 3, is Havok's 0x7C27F0): +8 the local
// time (it gains dt x speed (+0x40) each frame and wraps at the duration), +0xC its weight, +0x28 the binding ->
// +0xC the animation -> +0xC its duration (10.0 s for these cages, read 2026-11-27).
// Remastered: ObjIns+0xC8 -> {count, +8 the slots, 0x78 each} (the object's maker 0x2F9E30 stores it, with
// ObjTaeAnimEvent's constructor 0x300C70); a slot's +8 is its control (vtable 0x13460D0, whose update, slot 3 at
// +0x18, is Havok's 0x84C1A0): +0x10 the local time, +0x14 its weight, +0x5C its speed, +0x38 the binding (bit 0 of the
// pointer is a mark, cleared) -> +0x18 the animation -> +0x14 its duration. The object of an entity comes from
// obj_by_entity (above).
struct LoopObject {
    int entity;
    uint32_t map;  // the map id's high 16 bits
};
constexpr LoopObject kLoopObjects[] = {{1511401, 0x0F010000}, {1511402, 0x0F010000}};
constexpr uintptr_t kHavokControlUpdate = 0x84C1A0;  // PTDE 0x007C27F0
constexpr uintptr_t kObjAnims = 0xC8;               // PTDE 0x9C
constexpr uintptr_t kObjAnimSlots = 8;              // PTDE 4
constexpr uintptr_t kObjAnimSlotBytes = 0x78;       // PTDE 0x60
constexpr uintptr_t kSlotControl = 8;               // PTDE 4
constexpr uintptr_t kControlUpdate = 0x18;          // PTDE 0xC (vtable slot 3)
constexpr uintptr_t kControlTime = 0x10;            // PTDE 8
constexpr uintptr_t kControlWeight = 0x14;          // PTDE 0xC
constexpr uintptr_t kControlSpeed = 0x5C;           // PTDE 0x40
constexpr uintptr_t kControlBinding = 0x38;         // PTDE 0x28
constexpr uintptr_t kBindingAnim = 0x18;            // PTDE 0xC
constexpr uintptr_t kAnimDuration = 0x14;           // PTDE 0xC
int g_loop_lines = 0;

float read_float(uintptr_t at, bool* ok) {
    float f = 0;
    *ok = read(at, &f);
    return f;
}

// The control playing the object's loop (the heaviest that runs Havok's update), 0 none.
uintptr_t loop_control(uintptr_t obj, float* duration) {
    uintptr_t ctrl = 0, slots = 0;
    uint32_t count = 0;
    if (!obj || !read_ptr(obj + kObjAnims, &ctrl) || !ctrl || !read32(ctrl, &count) ||
        !read_ptr(ctrl + kObjAnimSlots, &slots) || !slots || count == 0 || count > 16) {
        return 0;
    }
    uintptr_t best = 0;
    float best_weight = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uintptr_t c = 0, vt = 0, update = 0, binding = 0, anim = 0;
        if (!read_ptr(slots + i * kObjAnimSlotBytes + kSlotControl, &c) || !c || !read_ptr(c, &vt) ||
            !read_ptr(vt + kControlUpdate, &update) || update != va(kHavokControlUpdate) ||
            !read_ptr(c + kControlBinding, &binding) || !(binding &= ~static_cast<uintptr_t>(1)) ||
            !read_ptr(binding + kBindingAnim, &anim) || !anim) {
            continue;
        }
        bool ok1 = false, ok2 = false, ok3 = false;
        const float weight = read_float(c + kControlWeight, &ok1);
        const float dur = read_float(anim + kAnimDuration, &ok2);
        const float speed = read_float(c + kControlSpeed, &ok3);
        if (!ok1 || !ok2 || !ok3 || !(dur > 0.05f) || !(speed > 0) || !(weight > best_weight)) continue;
        best = c;
        best_weight = weight;
        *duration = dur;
    }
    return best;
}

}  // namespace

std::vector<LoopPhase> loop_phases(uint32_t map) {
    std::vector<LoopPhase> out;
    for (const LoopObject& l : kLoopObjects) {
        if (l.map != map) continue;
        float dur = 0;
        const uintptr_t c = loop_control(obj_by_entity(l.entity), &dur);
        bool ok = false;
        const float t = c ? read_float(c + kControlTime, &ok) : 0;
        if (c && ok && t >= 0 && t <= dur + 0.01f) out.push_back({l.entity, t, dur});
    }
    return out;
}

bool loop_map(uint32_t map) {
    for (const LoopObject& l : kLoopObjects) {
        if (l.map == map) return true;
    }
    return false;
}

void set_loop_phase(int entity, float time, float duration, const char* from) {
    float dur = 0;
    const uintptr_t c = loop_control(obj_by_entity(entity), &dur);
    if (!c || std::fabs(dur - duration) > 0.01f || !(duration > 0.05f)) return;
    bool ok = false;
    const float ours = read_float(c + kControlTime, &ok);
    if (!ok) return;
    float want = std::fmod(time, duration);
    if (want < 0) want += duration;
    float off = std::fabs(want - ours);
    off = (std::min)(off, duration - off);  // around the loop
    if (off < 0.1f) return;
    if (!write(c + kControlTime, &want, sizeof(want))) return;
    if (++g_loop_lines <= 40) {
        LOG_INFO("[coop] Looping object %d: in step with %s's (%.2f s of its %.1f s loop; ours was at %.2f, %.2f s off)",
                 entity, from, want, duration, ours, off);
    }
}

const InvaderLift* invader_lifts(size_t* n) {
    *n = sizeof(kInvaderLifts) / sizeof(kInvaderLifts[0]);
    return kInvaderLifts;
}

void set_lever_listener(void (*fn)(int objact)) { g_lever_listener = fn; }

void invader_pulled_lever(int objact) {
    for (const InvaderLever& lv : kInvaderLevers) {
        if (lv.objact != objact) continue;
        if (!g_invader_lift_ours.count(lv.event)) {
            LOG_INFO("[coop] Lift %d: an invader pulled its lever %d; another co-op game calls it for them", lv.event,
                     objact);
            return;
        }
        g_lever_pending[objact] = seconds();
        return;
    }
}

void set_invader_lift_caller(int event, bool ours) {
    if (ours == (g_invader_lift_ours.count(event) != 0)) return;
    if (ours) {
        g_invader_lift_ours.insert(event);
    } else {
        g_invader_lift_ours.erase(event);
    }
    LOG_INFO("[coop] Lift %d: %s", event,
             ours ? "our game calls it for the invaders (the co-op player nearest the head of the session in its maps)"
                  : "our game no longer calls it for the invaders");
}

void set_lift_driver(bool someone, bool ours, uintptr_t chr, const std::string& who) {
    if (!someone) ours = false;
    static std::string last_who;
    if (someone != g_lift_someone || ours != g_lift_ours || (someone && !ours && who != last_who)) {
        if (!someone) {
            LOG_INFO("[coop] The Demon Ruins lift: no player in its map");
        } else if (ours) {
            LOG_INFO("[coop] The Demon Ruins lift moves for our game now: it answers every player in its map");
        } else {
            LOG_INFO("[coop] The Demon Ruins lift moves for %s's game now: ours takes its runs", who.c_str());
        }
    }
    last_who = someone && !ours ? who : std::string();
    g_lift_someone = someone;
    g_lift_ours = ours;
    g_lift_driver_chr = someone && !ours ? chr : 0;
    if (!someone || ours) g_lift_held = {};
}
void set_peer_spots(const std::vector<PeerSpot>& spots) { g_peer_spots = spots; }
uint32_t bid_for(uintptr_t chr) { return chr ? net_priority(chr) : 0; }
bool enemy_ai_off(uintptr_t chr) { return chr && ai_off_here(chr); }

namespace {

// Solaire's sign before the Bell Gargoyles (m10_01 event 11015100) is placed once a load, for a human player (and a
// host, which every game is here), while the Gargoyles live (flag 3), his summon character (6540) is loaded and none
// of his states 1004 (hostile), 1005 (dead), 1006, 1010 and 1011 is on in the world's flags. It needs no talk with
// him. On 2026-11-02 two human guests stood at that fog and no game placed the sign (the sign filter never saw it),
// and the log had none of those flags. Logged once a load, 5 s into that map, in a session.
// (Remastered's event also tests Multiplayer Count, answered as a game alone: D59.)
void npc_sign_watch() {
    static double in_map_since = 0;
    static bool told = false;
    const bool there = g_state.active && !game::loading() && game::player() &&
                       (static_cast<uint32_t>(game::map_id()) & 0xFFFF0000) == 0x0A010000;
    if (!there) {
        in_map_since = 0;
        if (game::loading()) told = false;
        return;
    }
    const double t = GetTickCount64() / 1000.0;
    if (in_map_since == 0) in_map_since = t;
    if (told || t - in_map_since < 5.0) return;
    told = true;
    LOG_INFO("[coop] Solaire's sign at the Bell Gargoyles (event 11015100): Gargoyles %s, his summon %s, his states "
             "1004 %d 1005 %d 1006 %d 1010 %d 1011 %d (any on: no sign), our character type %d (0 human)",
             game::flag(3) ? "dead (no sign)" : "alive", chr_by_entity(6540) ? "loaded" : "not loaded (no sign)",
             game::flag(1004) ? 1 : 0, game::flag(1005) ? 1 : 0, game::flag(1006) ? 1 : 0, game::flag(1010) ? 1 : 0,
             game::flag(1011) ? 1 : 0, game::chr_type());
}

// Lautrec's sign before the Gaping Dragon (m10_00 event 11005033) needs a human player (and a host, which every game
// is here), the Gaping Dragon alive (flag 2), his offer of help at Firelink (11020607, from his talk there), his state
// 1572 (at Firelink, freed by a player) or 1573 (away from it), not 1574 (hostile), and his summon character (6591)
// loaded. A player's report (2.7.x, 2026-11-30): the host found the sign and the guest did not. Logged once a load,
// 5 s into the Depths, in a session. (Remastered: Multiplayer Count too, D59.)
void lautrec_sign_watch() {
    static double in_map_since = 0;
    static bool told = false;
    const bool there = g_state.active && !game::loading() && game::player() &&
                       (static_cast<uint32_t>(game::map_id()) & 0xFFFF0000) == 0x0A000000;
    if (!there) {
        in_map_since = 0;
        if (game::loading()) told = false;
        return;
    }
    const double t = GetTickCount64() / 1000.0;
    if (in_map_since == 0) in_map_since = t;
    if (told || t - in_map_since < 5.0) return;
    told = true;
    LOG_INFO("[coop] Lautrec's sign at the Gaping Dragon (event 11005033): the dragon %s, his offer at Firelink "
             "(11020607) %d, his states 1572 %d 1573 %d (one needed) 1574 %d (on: no sign), his summon %s, our character "
             "type %d (0 human)", game::flag(2) ? "dead (no sign)" : "alive", game::flag(11020607) ? 1 : 0,
             game::flag(1572) ? 1 : 0, game::flag(1573) ? 1 : 0, game::flag(1574) ? 1 : 0,
             chr_by_entity(6591) ? "loaded" : "not loaded (no sign)", game::chr_type());
}

// Lautrec's presence at Firelink follows the state the games share, in every game of a session (kLautrecRoll): there
// while 1572 (freed by a player) or 1577 (freed himself) is on, away while 1573 is. His other states (his cell, hostile,
// dead, gone to Anor Londo) are left to the world's events. A difference that lasts 3 s (a load's own events have run
// by then) is put right here.
void lautrec_tick() {
    static double differs_since = 0;
    static int lines = 0;
    const bool there = g_state.active && !g_state.invader && !g_state.leaving && !game::loading() && game::player() &&
                       (static_cast<uint32_t>(game::map_id()) & 0xFFFF0000) == 0x0A020000;
    const uintptr_t chr = there ? chr_by_entity(6301) : 0;
    int want = -1;  // 1 there, 0 away, -1 not ours to say
    if (chr) {
        if (game::flag(1573)) {
            want = 0;
        } else if (game::flag(1572) || game::flag(1577)) {
            want = 1;
        }
    }
    if (want < 0 || chr_disabled(chr) == (want == 0)) {
        differs_since = 0;
        return;
    }
    const double t = GetTickCount64() / 1000.0;
    if (differs_since == 0) {
        differs_since = t;
        return;
    }
    if (t - differs_since < 3.0) return;
    differs_since = 0;
    set_chr_disabled(chr, want ? 0 : 1);
    if (++lines <= 20) {
        LOG_INFO("[coop] Lautrec at Firelink: %s here, as the world's state says (1572 %d 1573 %d 1577 %d)",
                 want ? "back" : "away", game::flag(1572) ? 1 : 0, game::flag(1573) ? 1 : 0, game::flag(1577) ? 1 : 0);
    }
}

}  // namespace

void tick() {
    beaten_boss_tick();
    g_main_thread = GetCurrentThreadId();
    static bool was_loading = false;
    const bool loading_now = game::loading();
    if (loading_now && !was_loading) g_load_began_at = GetTickCount64();
    was_loading = loading_now;
    npc_sign_watch();
    lautrec_sign_watch();
    lautrec_tick();
    // A co-op guest's loot and items follow the host's (single player) rules for as long as it is a guest, also
    // while it leaves (the area unload on the way home must clean up the same way the items were made).
    g_strict = (g_state.active && g_state.guest && !g_state.invader) ? 0 : 1;
    world_resetting();
    cut_wait_tick();
    npc_death_tick();
    if (game::loading() && !g_host_killed.empty()) g_host_killed.clear();
    if (game::loading() && !g_gains.empty()) g_gains.clear();  // a load frees the characters
    if (game::loading() && !g_mirroring_events.empty()) g_mirroring_events.clear();
    if (game::loading() && !g_taken_runs.empty()) g_taken_runs.clear();
    if (game::loading() && g_lift_held.at) g_lift_held = {};  // the lift's copy is made again after a load
    // The same for the events whose NPC step did not line up: a load frees them, and a later run at the same address
    // would be taken for one (its end not marked done at home; Grok d6d05cb9). Nor are they kept past the session.
    if ((game::loading() || !g_state.guest) && !g_unaligned_events.empty()) g_unaligned_events.clear();
    if (!g_state.active && !g_flag_churn.empty()) {
        g_flag_churn.clear();
        g_contested.clear();
    }
    if (g_npc_people != g_npc_people_logged && !game::loading()) {
        LOG_INFO("[coop] %u NPC(s) in the host's world are people, not wandering ghosts",
                 g_npc_people - g_npc_people_logged);
        g_npc_people_logged = g_npc_people;
    }
    apply_teams();
    note_hosted_session();
    if (!g_state.guest) {
        g_item_flags.clear();
        g_owned_flags.clear();
        g_hidden_items.clear();
    } else {
        hide_owned_items();
        if (g_state.active && !g_state.invader) track_safe_position();
        track_own_chr_type();
    }
    track_bloodstain();
    if (local_alive()) g_stain_this_death = false;
    track_watched_enemies();
    track_sleepers();
    track_boss_control();
    own_gauge_tick();
    boss_handover_tick();
    boss_target_tick();
    boss_copy_tick();
    stale_list_tick();
    anim_timeline_tick();
    party_team_tick();
    anim_watch_tick();
    hit_log_tick();
    lead_tick();
    invader_walls_tick();
    if (!seamless_rules()) return;
    if (g_state.host && !g_state.closing && game::session_state() == 3) game::keep_room_open();
}

void place_next_load_at(int map, float x, float y, float z, float angle) { arm_knell_place(map, x, y, z, angle); }

int placements() { return static_cast<int>(g_placements); }

void place_next_load_home(int map, float x, float y, float z, float angle) {
    arm_knell_place(map, x, y, z, angle);
    g_knell_what = "The way home";
    g_invader_knell_load = false;  // the way out of the invasion, not a load that stays in it
}

void arm_join_bonfire(int bonfire) { g_join_bonfire = bonfire; }

}  // namespace coop::rules
