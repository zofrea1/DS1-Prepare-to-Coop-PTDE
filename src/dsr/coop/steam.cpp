// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered port of src/coop/steam.cpp. What Remastered forces:
// - steam_api64.dll (a newer SDK: SteamClient017, SteamUser019, SteamUtils009). The game imports no interface
//   accessor (no SteamMatchmaking()/SteamNetworking()/SteamUser()); it reads its interfaces from a CSteamAPIContext
//   that SteamInternal_ContextInit returns (context data at 0x1A25020: +0x20 matchmaking, +0x40 networking). So the
//   game's objects are hooked from that import (hk_context_init), and ours come from SteamClient() through the flat
//   API exports, in the versions the game uses (the slots we call are the same as in steam_abi.h's classes).
// - The game's import slots (IAT of steam_api64.dll): SteamInternal_ContextInit 0x201896C, SteamAPI_RunCallbacks
//   0x2018994 (called once a frame at 0x15D159). PTDE: patch_import on steam_api.dll's slots.
// - No SteamAPI_RestartAppIfNecessary import: app 480 needs no restart hook. SteamAppId/SteamGameId are set before
//   the game's SteamAPI_Init (install_early runs in dearxan's callback, before the game's CRT init).
// - x64: one calling convention; the vtable hooks take `this` first (no PTDE `__fastcall` edx slot).
// - SteamPauseGuard is the co-op's own on Remastered (steamguard.h, D52), started here once Steam is ready.
// - GameNetLog: Remastered was built without the game's own network log (PTDE 0x707470; neither the function nor
//   its format strings are in the image): the key only logs that.
// - Remastered has no node network (its ghosts, messages and bloodstains came from FromSoftware's server), so the
//   game makes no lobby search of its own; the search hooks and LinkUnmoddedGames are kept for the PTDE shape and
//   act only if it ever does. The game's session lobby (SteamSessionLight's CreateLobby/JoinLobby) still goes through
//   the matchmaking hooks.
// The foundation's stub had three real parts (the app id, the per-frame tick, the "Steam ready" line); they are here.
#include "steam.h"

#include "hook.h"
#include "log.h"
#include "netlog.h"
#include "startlog.h"
#include "steamguard.h"  // SteamPauseGuard (Remastered: the co-op's own, D52)
#include "steam_abi.h"
#include "../../shared/protocol.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <atomic>
#include <set>
#include <vector>

namespace coop::steam {

void queue_accept(uint64_t peer);  // below (the network thread's queue)

namespace {

// Remastered: steam_api64.dll's flat API (SteamClient() and ISteamClient's getters) instead of PTDE's accessors.
using ClientFn = void* (*)();
using HandleFn = int (*)();
using GetInterfaceFn = void* (*)(void* client, int user, int pipe, const char* version);
using GetUtilsFn = void* (*)(void* client, int pipe, const char* version);
using RegisterCallbackFn = void (*)(CCallbackBase*, int);
using CallResultFn = void (*)(CCallbackBase*, SteamAPICall_t);
using VoidFn = void (*)();
using ContextInitFn = void* (*)(void*);

struct Api {
    HMODULE dll = nullptr;
    ClientFn client = nullptr;
    HandleFn user_handle = nullptr, pipe = nullptr;
    GetInterfaceFn matchmaking = nullptr, networking = nullptr, user = nullptr, friends = nullptr;
    GetUtilsFn utils = nullptr;
    RegisterCallbackFn register_callback = nullptr;
    CallResultFn register_result = nullptr;
    VoidFn run_callbacks = nullptr;
    ContextInitFn context_init = nullptr;
    VoidFn shutdown = nullptr;
} g_api;

// The game's import slots in DarkSoulsRemastered.exe (steam_api64.dll's IAT; RVAs).
constexpr uintptr_t kRunCallbacksSlot = 0x2018994;  // PTDE: steam_api.dll's SteamAPI_RunCallbacks import
constexpr uintptr_t kContextInitSlot = 0x201896C;   // PTDE: the SteamMatchmaking import (no twin)
constexpr uintptr_t kShutdownSlot = 0x2018964;      // SteamAPI_Shutdown (PTDE's game never calls it: no twin)
// The game's CSteamAPIContext (what SteamInternal_ContextInit returns): interface pointers by offset.
constexpr size_t kContextMatchmaking = 0x20;
constexpr size_t kContextNetworking = 0x40;

// The interfaces, in the versions the game itself asks for (steam_abi.h declares the older ones PTDE uses; every
// slot we call is at the same place in both).
ISteamMatchmaking009* g_mm = nullptr;
ISteamNetworking005* g_net = nullptr;
ISteamUser017* g_user = nullptr;        // SteamUser019
ISteamFriends014* g_friends = nullptr;  // SteamFriends015
ISteamUtils006* g_utils = nullptr;      // SteamUtils009
uint32_t g_app_id = 0;
void (*g_tick)() = nullptr;
// The co-op finished installing (activate). The import hooks go in from dearxan's callback, before the game's WinMain,
// and the co-op's own install runs later on the FPS Unlock's start-up thread, beside the game's start; it can still fail
// (the rules', world's or summons' hooks), and a co-op that is off must leave the game's Steam calls alone (RC review,
// platform #4). Until this is set they pass straight to Steam (hk_run_callbacks, hk_context_init, hk_steam_shutdown).
// The game asks its context (SteamInternal_ContextInit) at each interface use, about 75 call sites, so the first call
// after this hooks its objects as the first call ever did.
std::atomic<bool> g_active{false};
bool g_ready = false;
bool g_in_tick = false;

// The game's own lobbies (its connections to other players for ghosts, messages and bloodstains, and its signs and
// invasions, which vanillamp.cpp turns off) are limited to Prepare to Co-op players: every lobby the game tags gets
// our tag too, and every search the game makes asks for it (session::game_tag; up to 1.8.0 it was the password's).
std::string g_game_tag;
// Remastered: per thread, since the game's network layer may call Steam from a thread of its own.
thread_local bool g_bypass = false;  // our own lobby calls skip the game filter
void** g_mm_vtable_copy = nullptr;
void** g_mm_vtable_orig = nullptr;  // Steam's own (the game's object and ours share the class)
using RequestLobbyListFn = SteamAPICall_t (*)(void*);
using SetLobbyDataFn = bool (*)(void*, uint64_t, const char*, const char*);
RequestLobbyListFn g_request_orig = nullptr;
SetLobbyDataFn g_set_data_orig = nullptr;
std::set<uint64_t> g_tagged;

// ------------------------------------------------------------------ slow calls
// Every Steam call waits for the Steam client (steam.exe) to answer it. The game thread makes several a frame (the
// game's SteamAPI_RunCallbacks, our packet reads); when steam.exe is slow to answer, that frame waits: a hitch, which at
// 30 FPS fit in the frame but at 200+ FPS shows. Calls over 4 ms are logged (the first ones each, later a summary a
// minute) so a hitch in the [spike] lines can be tied to Steam.
constexpr double kSlowMs = 4.0;
constexpr int kSlowLoggedEach = 12;
SRWLOCK g_slow_lock = SRWLOCK_INIT;
LONGLONG g_qpf = 0;
struct Slow {
    int logged = 0;
    LONGLONG last = 0;           // the last slow call's end
    int window_n = 0;            // since the last summary
    double window_worst = 0.0;
    const char* window_what = "";
    LONGLONG window_start = 0;
} g_slow;

LONGLONG qpc_now() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void note_call(const char* what, LONGLONG t0) {
    const LONGLONG t1 = qpc_now();
    if (!g_qpf) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_qpf = f.QuadPart;
    }
    const double ms = 1000.0 * static_cast<double>(t1 - t0) / static_cast<double>(g_qpf);
    if (ms < kSlowMs) return;
    steamguard_note(ms, t1);
    char line[256] = "";
    AcquireSRWLockExclusive(&g_slow_lock);
    const double since = g_slow.last ? static_cast<double>(t1 - g_slow.last) / static_cast<double>(g_qpf) : 0.0;
    g_slow.last = t1;
    if (!g_slow.window_start) g_slow.window_start = t1;
    ++g_slow.window_n;
    if (ms > g_slow.window_worst) {
        g_slow.window_worst = ms;
        g_slow.window_what = what;
    }
    if (g_slow.logged < kSlowLoggedEach) {
        ++g_slow.logged;
        std::snprintf(line, sizeof(line), "[coop] Steam answered slowly: %s took %.1f ms (%.2f s after the last slow "
                      "one; thread %lu)", what, ms, since, GetCurrentThreadId());
        g_slow.window_n = 0;
        g_slow.window_worst = 0.0;
        g_slow.window_start = t1;
    } else if (static_cast<double>(t1 - g_slow.window_start) / static_cast<double>(g_qpf) >= 60.0) {
        std::snprintf(line, sizeof(line), "[coop] Steam answered slowly %d times in %.0f s (over %.0f ms; longest "
                      "%.1f ms, %s)", g_slow.window_n, static_cast<double>(t1 - g_slow.window_start) /
                      static_cast<double>(g_qpf), kSlowMs, g_slow.window_worst, g_slow.window_what);
        g_slow.window_n = 0;
        g_slow.window_worst = 0.0;
        g_slow.window_start = t1;
    }
    ReleaseSRWLockExclusive(&g_slow_lock);
    if (line[0]) LOG_INFO("%s", line);
}

class Timed {
public:
    explicit Timed(const char* what) : what_(what), t0_(qpc_now()) {}
    ~Timed() { note_call(what_, t0_); }
    Timed(const Timed&) = delete;
    Timed& operator=(const Timed&) = delete;

private:
    const char* what_;
    LONGLONG t0_;
};

// The Steam client's regular pause (SteamPauseGuard, the FPS Unlock's steamguard.h): every Steam call waits while the
// Windows Steam client pauses. Co-op's packets go through Steam on a thread of their own (net_thread below), where that
// wait holds back packets, not the game's frame; the game thread only fills and empties two queues. The Steam id and
// app id are asked once; the lobby member list keeps its last answer while Steam is in a pause.
struct NetCmd {
    enum Kind : uint8_t { kSend, kAccept, kClose } kind;
    bool reliable;
    uint64_t peer;
    std::vector<uint8_t> data;
    LONGLONG queued = 0;  // qpc
};
struct NetIn {
    uint64_t from;
    std::vector<uint8_t> data;
    LONGLONG read = 0;  // qpc
};
// For a line a minute while packets flow: queued to sent, arrived to handled (under g_net_lock).
struct NetStats {
    int sent = 0, received = 0;
    double send_sum = 0, send_max = 0, recv_sum = 0, recv_max = 0;
} g_net_stats;
SRWLOCK g_net_lock = SRWLOCK_INIT;
std::vector<NetCmd> g_net_out;  // game thread -> network thread, in order
std::vector<NetIn> g_net_in;    // network thread -> game thread
HANDLE g_net_wake = nullptr;
HANDLE g_net_thread = nullptr;
// Set when the game shuts the Steam API down (hk_steam_shutdown): the network thread stops, nothing of ours calls Steam.
std::atomic<bool> g_steam_down{false};
constexpr DWORD kNetStopMs = 2000;       // the game's shutdown waits this long at most for our threads to stop
constexpr size_t kNetQueueMax = 20000;   // commands queued for sending (a stuck Steam would otherwise grow it)
constexpr size_t kNetInHold = 4000;      // received packets waiting for the game thread: beyond this they stay in
                                         // Steam (a long load), never dropped
uint64_t g_self_id = 0;
uint32_t g_app_id_seen = 0;
std::map<uint64_t, std::vector<uint64_t>> g_members_seen;

std::function<void(uint64_t, uint64_t, bool)> g_member_fn;
std::function<void(uint64_t, int)> g_fail_fn;
std::set<uint64_t> g_accepted;
std::function<bool(uint64_t)> g_accept_check;
std::function<void(uint64_t)> g_wait_fn;
// Session requests that came before Steam's word that their player entered our lobby: accepted the moment that word
// comes (LobbyChatUpdate), not when Steam asks again 3.4 s later. A group's ask came that way to a host (DarKevin,
// 2026-11-25: 8 of 9 asks unanswered within the asker's 4 s while a lone invader's knocks, sent again, got in).
std::map<uint64_t, ULONGLONG> g_waiting_requests;

// ------------------------------------------------------------------ callbacks
template <typename T>
class Callback final : public CCallbackBase {
public:
    explicit Callback(std::function<void(const T&)> fn) : fn_(std::move(fn)) { m_iCallback = T::k_iCallback; }
    void Run(void* p) override { fn_(*static_cast<const T*>(p)); }
    void Run(void* p, bool, SteamAPICall_t) override { fn_(*static_cast<const T*>(p)); }
    int GetCallbackSizeBytes() override { return sizeof(T); }

private:
    std::function<void(const T&)> fn_;
};

// One-shot call result; deletes itself after delivering.
template <typename T>
class CallResult final : public CCallbackBase {
public:
    CallResult(std::function<void(const T*, bool)> fn) : fn_(std::move(fn)) { m_iCallback = T::k_iCallback; }
    void Run(void* p) override { finish(static_cast<const T*>(p), false); }
    void Run(void* p, bool io_failure, SteamAPICall_t) override { finish(static_cast<const T*>(p), io_failure); }
    int GetCallbackSizeBytes() override { return sizeof(T); }

private:
    void finish(const T* p, bool failed) {
        auto fn = std::move(fn_);
        delete this;
        if (fn) fn(failed ? nullptr : p, failed);
    }
    std::function<void(const T*, bool)> fn_;
};

template <typename T>
void await(SteamAPICall_t call, std::function<void(const T*, bool)> fn) {
    if (call == k_uAPICallInvalid || !g_api.register_result) {
        fn(nullptr, true);
        return;
    }
    auto* cr = new CallResult<T>(std::move(fn));
    g_api.register_result(cr, call);
}

Callback<LobbyChatUpdate_t>* g_cb_chat = nullptr;
Callback<P2PSessionRequest_t>* g_cb_p2p_request = nullptr;
Callback<P2PSessionConnectFail_t>* g_cb_p2p_fail = nullptr;
Callback<SteamServersConnected_t>* g_cb_connected = nullptr;
Callback<SteamServersDisconnected_t>* g_cb_disconnected = nullptr;
bool g_offline = false;  // Steam told us the connection to its servers is lost
int g_reconnects = 0;

void register_callbacks() {
    g_cb_disconnected = new Callback<SteamServersDisconnected_t>([](const SteamServersDisconnected_t& d) {
        if (!g_offline) LOG_INFO("[coop] Steam: the connection to Steam was lost (EResult %d)", d.m_eResult);
        g_offline = true;
    });
    g_cb_connected = new Callback<SteamServersConnected_t>([](const SteamServersConnected_t&) {
        if (!g_offline) return;
        g_offline = false;
        ++g_reconnects;
        LOG_INFO("[coop] Steam: connected again");
    });
    g_api.register_callback(g_cb_disconnected, SteamServersDisconnected_t::k_iCallback);
    g_api.register_callback(g_cb_connected, SteamServersConnected_t::k_iCallback);
    g_cb_chat = new Callback<LobbyChatUpdate_t>([](const LobbyChatUpdate_t& u) {
        // k_EChatMemberStateChangeEntered = 1; left/disconnected/kicked/banned = 2/4/8/16
        const bool entered = (u.m_rgfChatMemberStateChange & 1) != 0;
        if (g_member_fn) g_member_fn(u.m_ulSteamIDLobby, u.m_ulSteamIDUserChanged, entered);
        const uint64_t who = u.m_ulSteamIDUserChanged;
        const auto waiting = g_waiting_requests.find(who);
        if (entered && waiting != g_waiting_requests.end()) {
            const ULONGLONG waited = GetTickCount64() - waiting->second;
            g_waiting_requests.erase(waiting);
            if (waited < 30000 && !g_accepted.count(who) && g_accept_check && g_accept_check(who)) {
                g_accepted.insert(who);
                queue_accept(who);
                static int told = 0;
                if (++told <= 40) {
                    LOG_INFO("[coop] Steam: %s's session accepted as they entered our lobby (their request came %.1f s "
                             "before)", persona(who).c_str(), waited / 1000.0);
                }
            }
        }
    });
    g_cb_p2p_request = new Callback<P2PSessionRequest_t>([](const P2PSessionRequest_t& r) {
        const uint64_t peer = r.m_steamIDRemote.ConvertToUint64();
        if (!g_net) return;
        static int lines = 0;
        // A request can come before Steam's word that its player entered our lobby: a lobby member is let in now,
        // not when Steam asks again 3.4 s later.
        if (!g_accepted.count(peer) && g_accept_check && g_accept_check(peer)) {
            g_accepted.insert(peer);
            if (++lines <= 40) LOG_INFO("[coop] Steam: %s's session accepted (in our lobby)", persona(peer).c_str());
        }
        if (g_accepted.count(peer)) {
            queue_accept(peer);  // in order with our closes (the network thread)
        } else {
            if (g_waiting_requests.size() > 64) g_waiting_requests.clear();
            g_waiting_requests[peer] = GetTickCount64();
            // Once per player: a stranger's game (other players of app 480) can ask every 20 s for hours. Nothing is
            // sent to them; they are let in only if they enter our lobby within 30 s.
            static std::set<uint64_t> told;
            if (told.size() < 64 && told.insert(peer).second) {
                LOG_INFO("[coop] Steam: a session request from %s (%016llx) not accepted yet (not in our lobby; their "
                         "next ones are not logged)", persona(peer).c_str(), static_cast<unsigned long long>(peer));
            }
            if (g_wait_fn) g_wait_fn(peer);
        }
    });
    g_cb_p2p_fail = new Callback<P2PSessionConnectFail_t>([](const P2PSessionConnectFail_t& f) {
        if (g_fail_fn) g_fail_fn(f.m_steamIDRemote.ConvertToUint64(), f.m_eP2PSessionError);
    });
    g_api.register_callback(g_cb_chat, LobbyChatUpdate_t::k_iCallback);
    g_api.register_callback(g_cb_p2p_request, P2PSessionRequest_t::k_iCallback);
    g_api.register_callback(g_cb_p2p_fail, P2PSessionConnectFail_t::k_iCallback);
}

// ------------------------------------------------------------------ imports
// Remastered: the game's import slot at a known RVA (PTDE walked steam_api.dll's import table by name; the import
// table of the Arxan-wrapped exe is not walked here). The slot must hold steam_api64.dll's export of that name.
bool hook_import(uintptr_t slot_rva, const char* name, const void* hook, void** orig) {
    const auto target = g_api.dll ? reinterpret_cast<uintptr_t>(GetProcAddress(g_api.dll, name)) : 0;
    uintptr_t old = 0;
    if (!target || !coop::swap_pointer_abs(coop::image() + slot_rva, target, hook, &old)) return false;
    *orig = reinterpret_cast<void*>(old);
    return true;
}

// ------------------------------------------------------------------ the game's own lobby calls, for the log
// (GameNetLog: which searches the game makes for the players it connects to, and which lobbies it makes, joins and
// tags). The first few of each kind are logged.
bool g_net_diag = false;
using StrFilterFn = void (*)(void*, const char*, const char*, int);
using NumFilterFn = void (*)(void*, const char*, int, int);
using NearFilterFn = void (*)(void*, const char*, int);
using IntArgFn = void (*)(void*, int);
using CreateLobbyFn = SteamAPICall_t (*)(void*, int, int);
using LobbyIdFn = SteamAPICall_t (*)(void*, uint64_t);
using LeaveLobbyFn = void (*)(void*, uint64_t);
StrFilterFn g_str_filter_orig = nullptr;
NumFilterFn g_num_filter_orig = nullptr;
NearFilterFn g_near_filter_orig = nullptr;
IntArgFn g_slots_filter_orig = nullptr, g_count_filter_orig = nullptr;
CreateLobbyFn g_create_orig = nullptr;
LobbyIdFn g_join_orig = nullptr;
LeaveLobbyFn g_leave_orig = nullptr;
// The synthetic lobby (D2, session-design 13.6): a PTDE host's game lobby, which our game's session joins without
// Steam. CSteamID returns come through a hidden pointer (rdx), as the game calls them (0x10B93D0).
using LobbyCountFn = int (*)(void*, uint64_t);
using MemberByIndexFn = uint64_t* (*)(void*, uint64_t*, uint64_t, int);
using LobbyOwnerFn = uint64_t* (*)(void*, uint64_t*, uint64_t);
using GetLobbyDataFn = const char* (*)(void*, uint64_t, const char*);
using GetMemberDataFn = const char* (*)(void*, uint64_t, uint64_t, const char*);
using SetMemberDataFn = void (*)(void*, uint64_t, const char*, const char*);
LobbyCountFn g_member_count_orig = nullptr;
MemberByIndexFn g_member_by_index_orig = nullptr;
LobbyOwnerFn g_owner_orig = nullptr;
GetLobbyDataFn g_get_data_orig = nullptr;
GetMemberDataFn g_get_member_data_orig = nullptr;
SetMemberDataFn g_set_member_data_orig = nullptr;
SRWLOCK g_synth_lock = SRWLOCK_INIT;
uint64_t g_synth_lobby = 0, g_synth_owner = 0;  // under g_synth_lock
std::vector<uint64_t> g_synth_members;          // under g_synth_lock
std::atomic<bool> g_synth_join{false};

bool synthetic(uint64_t lobby) {
    if (!lobby) return false;
    AcquireSRWLockShared(&g_synth_lock);
    const bool yes = lobby == g_synth_lobby;
    ReleaseSRWLockShared(&g_synth_lock);
    return yes;
}
std::string g_search;  // the filters of the game's search being built
std::map<std::string, int> g_lobby_log_counts;

bool lobby_log_once(const std::string& kind) { return g_lobby_log_counts.size() < 200 && ++g_lobby_log_counts[kind] <= 3; }

// LinkUnmoddedGames (the user, 2026-11-26). The game builds three kinds of search for the players it links with, all
// on its own lobby keys 1000000c = I46 and 1000000d = I7 (2026-11-26 logs): an open one (max 50), one for the lobbies
// that list a player among their three neighbours (20000015/17, 18/19, 1a/1b), and one player's own lobby (its owner,
// 2000000e/f, max 1). Since 1.9.0 our tag went on every one, so our game only ever found Prepare to Co-op games and
// unmodded PTDE players on Spacewar linked with us only from their side. Now: a player's own lobby is found whatever it
// carries, and every third open search goes without our tag (ours come too), leaving out games holding many lobbies
// (one held 46 of Steam's 50 results on 2026-11-26), while the game is linked with fewer than 15.
// The neighbour searches keep the tag. Co-op and invasions do not use these links (they have their own lobbies).
bool g_link_unmodded = false;
bool g_cross_play = true;  // D72; always on since U1 (config.h kCrossPlaySetting)
int (*g_link_count)() = nullptr;
std::vector<std::string> g_flooding;  // 2000000f values
int g_open_searches = 0;
int g_untagged_searches = 0;
struct SearchShape {
    bool game_keys = false;  // 1000000c
    bool owner = false;      // 2000000e: one player's lobby
    bool neighbour = false;  // 20000015..1b
} g_shape;

void note_search_key(const char* key) {
    if (!key) return;
    if (std::strcmp(key, "1000000c") == 0) {
        g_shape.game_keys = true;
    } else if (std::strcmp(key, "2000000e") == 0) {
        g_shape.owner = true;
    } else if (std::strncmp(key, "2000001", 7) == 0) {
        g_shape.neighbour = true;
    }
}

void hk_str_filter(void* self, const char* key, const char* value, int cmp) {
    if (!g_bypass) note_search_key(key);
    if (g_net_diag && !g_bypass) {
        char b[160];
        std::snprintf(b, sizeof(b), " %s%s\"%.40s\"", key ? key : "?", cmp == 0 ? "==" : cmp == 3 ? "!=" : "~", value ? value : "");
        g_search += b;
    }
    g_str_filter_orig(self, key, value, cmp);
}
void hk_num_filter(void* self, const char* key, int value, int cmp) {
    if (g_net_diag && !g_bypass) {
        char b[96];
        std::snprintf(b, sizeof(b), " %s(cmp %d)%d", key ? key : "?", cmp, value);
        g_search += b;
    }
    g_num_filter_orig(self, key, value, cmp);
}
void hk_near_filter(void* self, const char* key, int value) {
    if (g_net_diag && !g_bypass) {
        char b[96];
        std::snprintf(b, sizeof(b), " %s near %d", key ? key : "?", value);
        g_search += b;
    }
    g_near_filter_orig(self, key, value);
}
void hk_slots_filter(void* self, int n) {
    if (g_net_diag && !g_bypass) g_search += " slots>=" + std::to_string(n);
    g_slots_filter_orig(self, n);
}
void hk_count_filter(void* self, int n) {
    if (g_net_diag && !g_bypass) g_search += " max " + std::to_string(n);
    g_count_filter_orig(self, n);
}
IntArgFn g_distance_next = nullptr;
void hk_distance_filter_log(void* self, int value) {
    if (!g_bypass) netlog::search_distance(value);
    g_distance_next(self, value);
}
SteamAPICall_t hk_create_lobby(void* self, int type, int max_members) {
    if (g_net_diag && !g_bypass && lobby_log_once("create")) {
        LOG_INFO("[coop] Game lobby: CreateLobby(type %d, max %d)", type, max_members);
    }
    return g_create_orig(self, type, max_members);
}
SteamAPICall_t hk_join_lobby(void* self, uint64_t lobby) {
    if (synthetic(lobby)) {
        // No call for Steam: 0 (k_uAPICallInvalid) leaves the game's call result unregistered (0x10B8100), and
        // session.cpp hands the game the LobbyEnter result itself (0x10B8220).
        g_synth_join.store(true);
        LOG_INFO("[coop] Game lobby: joining the PTDE host's session %016llx (synthetic)",
                 static_cast<unsigned long long>(lobby));
        return 0;
    }
    if (g_net_diag && !g_bypass && lobby_log_once("join")) {
        LOG_INFO("[coop] Game lobby: JoinLobby(%016llx)", static_cast<unsigned long long>(lobby));
    }
    return g_join_orig(self, lobby);
}
void hk_leave_lobby(void* self, uint64_t lobby) {
    if (synthetic(lobby)) return;
    if (g_net_diag && !g_bypass && lobby_log_once("leave")) {
        LOG_INFO("[coop] Game lobby: LeaveLobby(%016llx)", static_cast<unsigned long long>(lobby));
    }
    g_leave_orig(self, lobby);
}
int hk_member_count(void* self, uint64_t lobby) {
    if (!synthetic(lobby)) return g_member_count_orig(self, lobby);
    AcquireSRWLockShared(&g_synth_lock);
    const int n = static_cast<int>(g_synth_members.size());
    ReleaseSRWLockShared(&g_synth_lock);
    return n;
}
uint64_t* hk_member_by_index(void* self, uint64_t* ret, uint64_t lobby, int i) {
    if (!synthetic(lobby)) return g_member_by_index_orig(self, ret, lobby, i);
    AcquireSRWLockShared(&g_synth_lock);
    *ret = i >= 0 && i < static_cast<int>(g_synth_members.size()) ? g_synth_members[i] : 0;
    ReleaseSRWLockShared(&g_synth_lock);
    return ret;
}
uint64_t* hk_lobby_owner(void* self, uint64_t* ret, uint64_t lobby) {
    if (!synthetic(lobby)) return g_owner_orig(self, ret, lobby);
    AcquireSRWLockShared(&g_synth_lock);
    *ret = g_synth_owner;
    ReleaseSRWLockShared(&g_synth_lock);
    return ret;
}
const char* hk_get_lobby_data(void* self, uint64_t lobby, const char* key) {
    return synthetic(lobby) ? "" : g_get_data_orig(self, lobby, key);
}
const char* hk_get_member_data(void* self, uint64_t lobby, uint64_t user, const char* key) {
    return synthetic(lobby) ? "" : g_get_member_data_orig(self, lobby, user, key);
}
void hk_set_member_data(void* self, uint64_t lobby, const char* key, const char* value) {
    if (!synthetic(lobby)) g_set_member_data_orig(self, lobby, key, value);
}

// Lobby searches, one at a time (PTDE steam.cpp). Steam keeps one lobby search at a time: a RequestLobbyList made while
// another is out cancels the one out, and the cancelled one is never answered (PTDE: our tagged search never ended,
// 2026-11-26; a join's search and its second ask cancelled by the game's own searches after a load, "Failed to find
// session", 2026-12-02 20:21:52). Our searches (a join's, a group's, a covenant's, the Eye of Death's) go one at a
// time, each only while no search of the game's is out; one that a search of the game's cancels goes again after it.
// Remastered's game makes no lobby searches of its own (none of the 11 call results it registers is a lobby list; its
// matchmaking is FromSoftware's server), so here the rule keeps ours from cancelling each other; a search of the
// game's, if one came, would be waited for kGameSearchWait (PTDE also sees its answer, 0x7223C0).
struct LobbySearch {
    std::vector<std::pair<std::string, std::string>> equal, not_equal;
    int max_results = 0;
    std::vector<std::function<void(std::vector<uint64_t>)>> done;  // every caller that asked for this search
    uint32_t send = 0;  // our send whose answer is awaited (0: not out)
    ULONGLONG sent_at = 0;
};
std::deque<LobbySearch> g_searches;  // ours: the first is out or goes next
uint32_t g_search_sends = 0;
bool g_game_search_out = false;  // a search of the game's, sent and not yet answered
ULONGLONG g_game_search_at = 0;  // when it was sent
int g_searches_cancelled = 0;
int g_searches_lost = 0;
constexpr ULONGLONG kGameSearchSettle = 100;   // ms after the game's answer (PTDE)
constexpr ULONGLONG kGameSearchWait = 2000;    // a search of the game's still out after this is waited for no longer
constexpr ULONGLONG kSearchAskedAgain = 2000;  // ours out this long when its caller asks again: sent again
constexpr ULONGLONG kSearchLost = 6000;        // ours out this long: left unanswered (as a lost one was), the next goes

// The game's RequestLobbyList: ours, if out, is cancelled by it.
void note_game_search() {
    g_game_search_out = true;
    g_game_search_at = GetTickCount64();
    if (g_searches.empty() || !g_searches.front().send) return;
    g_searches.front().send = 0;
    if (++g_searches_cancelled <= 20) {
        LOG_INFO("[coop] Lobby search: the game's own search cancelled ours (Steam keeps one at a time); ours goes "
                 "again after it");
    }
}

SteamAPICall_t hk_request_lobby_list(void* self) {
    if (!g_bypass) note_game_search();
    steamguard_before_lobby_request(self);  // the distance filter the game set (SteamPauseGuard keeps it until now)
    const SearchShape shape = g_shape;
    g_shape = SearchShape{};
    if (!g_bypass && !g_game_tag.empty()) {
        auto* mm = static_cast<ISteamMatchmaking009*>(self);
        bool tag = true;
        if (g_link_unmodded && shape.game_keys && !shape.neighbour) {
            if (shape.owner) {
                tag = false;  // one player's lobby, by its owner: found whatever it carries
            } else if (++g_open_searches % 3 == 0 && (!g_link_count || g_link_count() < 15)) {
                tag = false;
                ++g_untagged_searches;
                // No "tag not equal": Steam drops a lobby without the key from a not-equal filter (0 found,
                // 2026-11-26), so our own come too.
                for (size_t i = 0; i < g_flooding.size() && i < 4; ++i) {
                    mm->AddRequestLobbyListStringFilter("2000000f", g_flooding[i].c_str(), k_ELobbyComparisonNotEqual);
                }
                if (g_untagged_searches == 1) {
                    LOG_INFO("[coop] LinkUnmoddedGames: the game's first search for unmodded PTDE games on Spacewar "
                             "(every third of its open searches; %zu game(s) holding many lobbies left out)",
                             g_flooding.size());
                }
            }
        }
        if (tag) mm->AddRequestLobbyListStringFilter("ptdesc_game", g_game_tag.c_str(), k_ELobbyComparisonEqual);
    }
    if (g_net_diag && !g_bypass) {
        if (lobby_log_once("search:" + g_search)) LOG_INFO("[coop] Game lobby search:%s", g_search.c_str());
        g_search.clear();
    }
    return g_request_orig(self);
}

bool hk_set_lobby_data(void* self, uint64_t lobby, const char* key, const char* value) {
    if (synthetic(lobby)) return true;
    if (g_net_diag && !g_bypass && lobby_log_once(std::string("data:") + (key ? key : "?"))) {
        LOG_INFO("[coop] Game lobby %016llx data %s = \"%.60s\"", static_cast<unsigned long long>(lobby),
                 key ? key : "?", value ? value : "");
    }
    const bool ok = g_set_data_orig(self, lobby, key, value);
    if (!g_bypass) netlog::lobby_data(lobby, key, value);
    if (!g_bypass && !g_game_tag.empty() && !g_tagged.count(lobby)) {
        g_tagged.insert(lobby);
        g_set_data_orig(self, lobby, "ptdesc_game", g_game_tag.c_str());
    }
    return ok;
}

// Swaps the matchmaking interface's vtable for a copy with our methods (the object is Steam's own): the password tag
// on the game's lobbies and searches, and SteamPauseGuard's distance filter (the game sets it every frame).
// Remastered: the game's object (from its context) and ours (from SteamClient()) may be two objects of the same
// class; each gets the one copy. Called from any thread (the context hook), so under a lock.
SRWLOCK g_hook_lock = SRWLOCK_INIT;
void hook_matchmaking_instance_locked(void* mm);
void hook_matchmaking_instance(void* mm) {
    if (!mm) return;
    AcquireSRWLockExclusive(&g_hook_lock);
    hook_matchmaking_instance_locked(mm);
    ReleaseSRWLockExclusive(&g_hook_lock);
}
void hook_matchmaking_instance_locked(void* mm) {
    void** vt = *static_cast<void***>(mm);
    if (vt == g_mm_vtable_copy) return;
    if (g_mm_vtable_copy) {
        if (vt == g_mm_vtable_orig) *static_cast<void***>(mm) = g_mm_vtable_copy;
        return;
    }
    constexpr int kSlots = 38;  // SteamMatchMaking009: GetFavoriteGameCount .. SetLinkedLobby
    g_mm_vtable_copy = static_cast<void**>(VirtualAlloc(nullptr, kSlots * sizeof(void*), MEM_COMMIT | MEM_RESERVE,
                                                        PAGE_READWRITE));
    if (!g_mm_vtable_copy) return;
    std::memcpy(g_mm_vtable_copy, vt, kSlots * sizeof(void*));
    g_mm_vtable_orig = vt;
    g_request_orig = reinterpret_cast<RequestLobbyListFn>(vt[4]);
    g_set_data_orig = reinterpret_cast<SetLobbyDataFn>(vt[20]);
    g_mm_vtable_copy[4] = reinterpret_cast<void*>(&hk_request_lobby_list);
    g_mm_vtable_copy[20] = reinterpret_cast<void*>(&hk_set_lobby_data);
    g_str_filter_orig = reinterpret_cast<StrFilterFn>(vt[5]);
    g_num_filter_orig = reinterpret_cast<NumFilterFn>(vt[6]);
    g_near_filter_orig = reinterpret_cast<NearFilterFn>(vt[7]);
    g_slots_filter_orig = reinterpret_cast<IntArgFn>(vt[8]);
    g_count_filter_orig = reinterpret_cast<IntArgFn>(vt[10]);
    g_create_orig = reinterpret_cast<CreateLobbyFn>(vt[13]);
    g_join_orig = reinterpret_cast<LobbyIdFn>(vt[14]);
    g_leave_orig = reinterpret_cast<LeaveLobbyFn>(vt[15]);
    g_mm_vtable_copy[5] = reinterpret_cast<void*>(&hk_str_filter);
    g_mm_vtable_copy[6] = reinterpret_cast<void*>(&hk_num_filter);
    g_mm_vtable_copy[7] = reinterpret_cast<void*>(&hk_near_filter);
    g_mm_vtable_copy[8] = reinterpret_cast<void*>(&hk_slots_filter);
    g_mm_vtable_copy[10] = reinterpret_cast<void*>(&hk_count_filter);
    g_mm_vtable_copy[13] = reinterpret_cast<void*>(&hk_create_lobby);
    g_mm_vtable_copy[14] = reinterpret_cast<void*>(&hk_join_lobby);
    g_mm_vtable_copy[15] = reinterpret_cast<void*>(&hk_leave_lobby);
    // The synthetic lobby's answers (slots 17 GetNumLobbyMembers, 18 GetLobbyMemberByIndex, 19 GetLobbyData,
    // 24 GetLobbyMemberData, 25 SetLobbyMemberData, 35 GetLobbyOwner); every other lobby goes to Steam.
    g_member_count_orig = reinterpret_cast<LobbyCountFn>(vt[17]);
    g_member_by_index_orig = reinterpret_cast<MemberByIndexFn>(vt[18]);
    g_get_data_orig = reinterpret_cast<GetLobbyDataFn>(vt[19]);
    g_get_member_data_orig = reinterpret_cast<GetMemberDataFn>(vt[24]);
    g_set_member_data_orig = reinterpret_cast<SetMemberDataFn>(vt[25]);
    g_owner_orig = reinterpret_cast<LobbyOwnerFn>(vt[35]);
    g_mm_vtable_copy[17] = reinterpret_cast<void*>(&hk_member_count);
    g_mm_vtable_copy[18] = reinterpret_cast<void*>(&hk_member_by_index);
    g_mm_vtable_copy[19] = reinterpret_cast<void*>(&hk_get_lobby_data);
    g_mm_vtable_copy[24] = reinterpret_cast<void*>(&hk_get_member_data);
    g_mm_vtable_copy[25] = reinterpret_cast<void*>(&hk_set_member_data);
    g_mm_vtable_copy[35] = reinterpret_cast<void*>(&hk_lobby_owner);
    steamguard_take_distance_filter(g_mm_vtable_copy);
    // NetworkEventLog: the distance the game's node search asks for (it sets it every frame; logged on change).
    g_distance_next = reinterpret_cast<IntArgFn>(g_mm_vtable_copy[9]);
    g_mm_vtable_copy[9] = reinterpret_cast<void*>(&hk_distance_filter_log);
    *static_cast<void***>(mm) = g_mm_vtable_copy;
    if (!g_game_tag.empty()) {
        LOG_INFO("[coop] The game's own lobbies (ghosts, messages, bloodstains) are shared by every Prepare to Co-op "
                 "player, whatever the password");
    }
}

// (PTDE hk_matchmaking: the game's SteamMatchmaking() import.) Remastered: every interface the game uses comes out of
// its CSteamAPIContext; the first time the context holds the matchmaking and networking objects they are hooked.
std::atomic<void*> g_game_mm{nullptr};
std::atomic<void*> g_game_net{nullptr};
void hook_networking_instance(void* net);  // below

void* hk_context_init(void* data) {
    void* ctx = g_api.context_init(data);
    if (!ctx || !g_active.load(std::memory_order_acquire)) return ctx;  // not installed: the game's call as it is
    void* mm = *reinterpret_cast<void**>(static_cast<uint8_t*>(ctx) + kContextMatchmaking);
    void* net = *reinterpret_cast<void**>(static_cast<uint8_t*>(ctx) + kContextNetworking);
    if (mm && g_game_mm.load(std::memory_order_relaxed) != mm) {
        g_game_mm = mm;
        hook_matchmaking_instance(mm);
    }
    if (net && g_game_net.load(std::memory_order_relaxed) != net) {
        g_game_net = net;
        hook_networking_instance(net);
    }
    return ctx;
}

struct Bypass {
    Bypass() { g_bypass = true; }
    ~Bypass() { g_bypass = false; }
};

void pump_searches();
void send_search(LobbySearch& s) {
    SteamAPICall_t call = k_uAPICallInvalid;
    const uint32_t send = ++g_search_sends;
    s.send = send;
    s.sent_at = GetTickCount64();
    {
        Bypass bypass;
        // Remastered (D3): only worlds that speak cross-play's protocol (every Remastered host, and a PTDE host that
        // takes players of the other game, ptdesc_xproto); PTDE-only lobbies share app 480 and are left out.
        g_mm->AddRequestLobbyListStringFilter(protocol::kLobbyKeyCrossProtocol,
                                              std::to_string(protocol::kProtocolCrossPlay).c_str(),
                                              k_ELobbyComparisonEqual);
        if (!g_cross_play) {  // CrossPlay off (D72): PTDE hosts' lobbies are left out too
            g_mm->AddRequestLobbyListStringFilter(protocol::kLobbyKeyEdition, protocol::kEditionRemastered,
                                                  k_ELobbyComparisonEqual);
        }
        for (const auto& kv : s.equal) {
            g_mm->AddRequestLobbyListStringFilter(kv.first.c_str(), kv.second.c_str(), k_ELobbyComparisonEqual);
        }
        for (const auto& kv : s.not_equal) {
            g_mm->AddRequestLobbyListStringFilter(kv.first.c_str(), kv.second.c_str(), k_ELobbyComparisonNotEqual);
        }
        g_mm->AddRequestLobbyListDistanceFilter(k_ELobbyDistanceFilterWorldwide);
        g_mm->AddRequestLobbyListResultCountFilter(s.max_results);
        call = g_mm->RequestLobbyList();
    }
    // `s` may be gone from here: a call Steam did not take is answered at once.
    await<LobbyMatchList_t>(call, [send](const LobbyMatchList_t* r, bool) {
        if (g_searches.empty() || g_searches.front().send != send) return;  // cancelled, or left as lost
        std::vector<uint64_t> out;
        if (r) {
            for (uint32_t i = 0; i < r->m_nLobbiesMatching; ++i) {
                out.push_back(g_mm->GetLobbyByIndex(static_cast<int>(i)).ConvertToUint64());
            }
        }
        auto done = std::move(g_searches.front().done);
        g_searches.pop_front();
        for (auto& fn : done) fn(out);
        pump_searches();
    });
}

// Every frame, and as searches are asked for and answered: the next of ours goes when none is out and the game has
// no search out.
void pump_searches() {
    while (!g_searches.empty() && g_mm) {
        const ULONGLONG t = GetTickCount64();
        LobbySearch& s = g_searches.front();
        if (s.send) {
            if (t - s.sent_at < kSearchLost) return;
            if (++g_searches_lost <= 20) {
                LOG_INFO("[coop] Lobby search: no answer from Steam in %.0f s; left unanswered, the next goes",
                         static_cast<double>(t - s.sent_at) / 1000.0);
            }
            g_searches.pop_front();
            continue;
        }
        if (t - g_game_search_at < (g_game_search_out ? kGameSearchWait : kGameSearchSettle)) return;
        send_search(s);
        return;
    }
}

// (PTDE hk_restart: Remastered does not import SteamAPI_RestartAppIfNecessary.)

void hk_run_callbacks() {
    if (!g_active.load(std::memory_order_acquire)) {  // not installed: the game's call as it is
        g_api.run_callbacks();
        return;
    }
    static int64_t last = 0;
    if (steamguard_frame_call(&last)) {  // otherwise Steam keeps the callbacks for a later frame
        Timed timed("the game's SteamAPI_RunCallbacks");
        g_api.run_callbacks();
    }
    pump_searches();
    if (!g_ready) ready();  // the foundation's stub did this here too: the first frame after SteamAPI_Init
    if (g_in_tick) return;
    g_in_tick = true;
    if (g_tick) g_tick();
    g_in_tick = false;
}

}  // namespace

namespace {

// ------------------------------------------------------------------ the game's own network log (diagnostics)
// PTDE: the game's network layer (DLNRD) writes its decisions through 0x707470 (cdecl: category, wide format,
// va_list), formatted only when a log sink ([0x136304C]) is set; GameNetLog put our log there. Remastered was built
// without that log: neither the function nor any of its format strings is in the image (map-sess.md), so the key only
// says so.
void install_game_net_log() {
    coop::startlog::info("[coop] GameNetLog: Remastered was built without the game's own network log; nothing to show");
}

// ------------------------------------------------------------------ the game's networking object (Remastered)
// The game's session frames go through our channel (D1), so the game's CloseP2PSessionWithUser (slot 4, called by
// SteamSessionMemberLight 0x10BDF40 for every member that leaves) would close our channel 9 with that player too:
// while blocked it does nothing. Its vtable copy is made before SteamPauseGuard's, which then queues into it.
constexpr int kNetSlots = 22;  // ISteamNetworking005
using NetPeerOnlyFn = bool (*)(void*, uint64_t);
void** g_net_vtable_copy = nullptr;
void** g_net_vtable_orig = nullptr;
NetPeerOnlyFn g_close_session_orig = nullptr;
std::atomic<bool> g_block_close{false};
std::atomic<int> g_blocked_closes{0};

// The game's frames through our channel (D1). The game's DLNR session (SteamSessionLight) sends with SendP2PPacket on
// channel 0 (0x10BD6D0) and reads with IsP2PPacketAvailable / ReadP2PPacket on channel 0 in its pump (slot 35
// 0x10B9F10 -> 0x10B8750). While the tunnel is on, those three calls on channel 0 go to Prepare to Co-op instead of
// Steam: a send goes to the router (session.cpp wraps it into a GameFrame message for that player), and the pump
// reads the frames session.cpp took from admitted players (game_frame_in), with their Steam ids, exactly as Steam
// would hand them over; the game's own code then dispatches them (member by Steam id, kind 0 / 1 / 3 / 2). Packets
// that still arrive from Steam on channel 0 are read and dropped, so the game's parsers only see admitted players.
// (session-design 2 and 13.4 placed this at the detours 0x10BD6D0 / 0x10B8750 and a pump wrapper; at the interface it
// needs no game code patched and covers every send and read the session makes.) Other channels pass through.
using NetSendFn = bool (*)(void*, uint64_t, const void*, uint32_t, int, int);
using NetAvailFn = bool (*)(void*, uint32_t*, int);
using NetReadFn = bool (*)(void*, void*, uint32_t, uint32_t*, uint64_t*, int);
NetSendFn g_game_send_orig = nullptr;
NetAvailFn g_game_avail_orig = nullptr;
NetReadFn g_game_read_orig = nullptr;
std::atomic<bool> g_tunnel{false};
FrameRouter g_router;  // set once, before the tunnel goes on
SRWLOCK g_frames_lock = SRWLOCK_INIT;
struct GameFrameIn {
    uint64_t from;
    std::vector<uint8_t> data;
};
std::deque<GameFrameIn> g_frames_in;
constexpr size_t kFramesInMax = 4096;
std::atomic<int> g_dropped_steam{0};
std::atomic<int> g_dropped_full{0};

bool hk_game_send(void* self, uint64_t to, const void* data, uint32_t size, int type, int channel) {
    if (channel != 0 || !g_tunnel.load()) return g_game_send_orig(self, to, data, size, type, channel);
    const bool reliable = type == k_EP2PSendReliable || type == k_EP2PSendReliableWithBuffering;
    return g_router && g_router(to, static_cast<const uint8_t*>(data), size, reliable);
}

bool hk_game_available(void* self, uint32_t* size, int channel) {
    if (channel != 0 || !g_tunnel.load()) return g_game_avail_orig(self, size, channel);
    // Whatever Steam still has on the game's channel comes from outside the tunnel: read and drop it.
    uint32_t n = 0;
    for (int guard = 0; guard < 64 && g_game_avail_orig(self, &n, 0); ++guard) {
        std::vector<uint8_t> junk(n ? n : 1);
        uint64_t from = 0;
        uint32_t got = 0;
        if (!g_game_read_orig(self, junk.data(), static_cast<uint32_t>(junk.size()), &got, &from, 0)) break;
        if (g_dropped_steam.fetch_add(1) < 10) {
            LOG_INFO("[coop] Steam: a packet from %016llx on the game's own channel dropped (the game's frames go "
                     "through ours)", static_cast<unsigned long long>(from));
        }
    }
    AcquireSRWLockShared(&g_frames_lock);
    const bool any = !g_frames_in.empty();
    if (any && size) *size = static_cast<uint32_t>(g_frames_in.front().data.size());
    ReleaseSRWLockShared(&g_frames_lock);
    return any;
}

bool hk_game_read(void* self, void* dest, uint32_t cap, uint32_t* size, uint64_t* from, int channel) {
    if (channel != 0 || !g_tunnel.load()) return g_game_read_orig(self, dest, cap, size, from, channel);
    AcquireSRWLockExclusive(&g_frames_lock);
    if (g_frames_in.empty()) {
        ReleaseSRWLockExclusive(&g_frames_lock);
        return false;
    }
    GameFrameIn f = std::move(g_frames_in.front());
    g_frames_in.pop_front();
    ReleaseSRWLockExclusive(&g_frames_lock);
    if (f.data.size() > cap) return false;  // as Steam: the caller's buffer comes from the size it was told
    std::memcpy(dest, f.data.data(), f.data.size());
    if (size) *size = static_cast<uint32_t>(f.data.size());
    if (from) *from = f.from;
    return true;
}

bool hk_close_session(void* self, uint64_t peer) {
    if (g_block_close.load()) {
        if (g_blocked_closes.fetch_add(1) < 10) {
            LOG_INFO("[coop] Steam: the game's CloseP2PSessionWithUser(%016llx) left alone (our channel stays open)",
                     static_cast<unsigned long long>(peer));
        }
        return true;
    }
    return g_close_session_orig(self, peer);
}

void hook_networking_instance(void* net) {
    if (!net) return;
    AcquireSRWLockExclusive(&g_hook_lock);
    void** vt = *static_cast<void***>(net);
    if (!g_net_vtable_copy) {
        g_net_vtable_copy = static_cast<void**>(VirtualAlloc(nullptr, kNetSlots * sizeof(void*),
                                                             MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (g_net_vtable_copy) {
            std::memcpy(g_net_vtable_copy, vt, kNetSlots * sizeof(void*));
            g_net_vtable_orig = vt;
            g_close_session_orig = reinterpret_cast<NetPeerOnlyFn>(vt[4]);
            g_net_vtable_copy[4] = reinterpret_cast<void*>(&hk_close_session);
            g_game_send_orig = reinterpret_cast<NetSendFn>(vt[0]);
            g_game_avail_orig = reinterpret_cast<NetAvailFn>(vt[1]);
            g_game_read_orig = reinterpret_cast<NetReadFn>(vt[2]);
            g_net_vtable_copy[0] = reinterpret_cast<void*>(&hk_game_send);
            g_net_vtable_copy[1] = reinterpret_cast<void*>(&hk_game_available);
            g_net_vtable_copy[2] = reinterpret_cast<void*>(&hk_game_read);
            *static_cast<void***>(net) = g_net_vtable_copy;
        }
    } else if (vt == g_net_vtable_orig) {
        *static_cast<void***>(net) = g_net_vtable_copy;
    }
    ReleaseSRWLockExclusive(&g_hook_lock);
}

}  // namespace

void set_synthetic_lobby(uint64_t lobby, uint64_t owner) {
    AcquireSRWLockExclusive(&g_synth_lock);
    const bool changed = lobby != g_synth_lobby;
    g_synth_lobby = lobby;
    g_synth_owner = lobby ? owner : 0;
    if (!lobby) g_synth_members.clear();
    ReleaseSRWLockExclusive(&g_synth_lock);
    if (changed) g_synth_join.store(false);
    if (changed && lobby) {
        LOG_INFO("[coop] Steam's matchmaking answers for the PTDE host's game lobby %016llx itself (owner %016llx)",
                 static_cast<unsigned long long>(lobby), static_cast<unsigned long long>(owner));
    }
}

void set_synthetic_members(const std::vector<uint64_t>& members) {
    AcquireSRWLockExclusive(&g_synth_lock);
    if (g_synth_lobby) g_synth_members = members;
    ReleaseSRWLockExclusive(&g_synth_lock);
}

uint64_t synthetic_lobby() {
    AcquireSRWLockShared(&g_synth_lock);
    const uint64_t lobby = g_synth_lobby;
    ReleaseSRWLockShared(&g_synth_lock);
    return lobby;
}

bool take_synthetic_join() { return g_synth_join.exchange(false); }

void tunnel_game_frames(FrameRouter router) {
    if (g_tunnel.load() || !router) return;
    g_router = std::move(router);
    g_tunnel = true;
    block_game_session_close(true);
    LOG_INFO("[coop] Steam: the game's session frames go through our channel (D1)");
}

bool game_frame_in(uint64_t from, const uint8_t* data, uint32_t size) {
    if (!g_tunnel.load() || !data || !size) return false;
    AcquireSRWLockExclusive(&g_frames_lock);
    const bool room = g_frames_in.size() < kFramesInMax;
    if (room) g_frames_in.push_back({from, std::vector<uint8_t>(data, data + size)});
    ReleaseSRWLockExclusive(&g_frames_lock);
    if (!room && g_dropped_full.fetch_add(1) < 10) LOG_ERROR("[coop] Steam: the game's frame queue is full; a frame dropped");
    return room;
}

void block_game_session_close(bool on) {
    if (g_block_close.exchange(on) != on) {
        LOG_INFO("[coop] Steam: the game's CloseP2PSessionWithUser %s", on ? "does nothing (D1)" : "works again");
    }
}

void hk_steam_shutdown();  // below

bool install_early(uint32_t app_id, void (*tick)(), const std::string& game_tag, bool game_net_log) {
    g_net_diag = game_net_log;
    if (game_net_log) install_game_net_log();
    g_app_id = app_id;
    g_game_tag = game_tag;
    g_tick = tick;
    g_api.dll = GetModuleHandleW(L"steam_api64.dll");
    if (!g_api.dll) return false;
    if (app_id) {
        wchar_t id[16];
        _snwprintf_s(id, _TRUNCATE, L"%u", app_id);
        SetEnvironmentVariableW(L"SteamAppId", id);
        SetEnvironmentVariableW(L"SteamGameId", id);
    }
    auto get = [](const char* n) { return GetProcAddress(g_api.dll, n); };
    g_api.client = reinterpret_cast<ClientFn>(get("SteamClient"));
    g_api.user_handle = reinterpret_cast<HandleFn>(get("SteamAPI_GetHSteamUser"));
    g_api.pipe = reinterpret_cast<HandleFn>(get("SteamAPI_GetHSteamPipe"));
    g_api.matchmaking = reinterpret_cast<GetInterfaceFn>(get("SteamAPI_ISteamClient_GetISteamMatchmaking"));
    g_api.networking = reinterpret_cast<GetInterfaceFn>(get("SteamAPI_ISteamClient_GetISteamNetworking"));
    g_api.user = reinterpret_cast<GetInterfaceFn>(get("SteamAPI_ISteamClient_GetISteamUser"));
    g_api.friends = reinterpret_cast<GetInterfaceFn>(get("SteamAPI_ISteamClient_GetISteamFriends"));
    g_api.utils = reinterpret_cast<GetUtilsFn>(get("SteamAPI_ISteamClient_GetISteamUtils"));
    g_api.register_callback = reinterpret_cast<RegisterCallbackFn>(get("SteamAPI_RegisterCallback"));
    g_api.register_result = reinterpret_cast<CallResultFn>(get("SteamAPI_RegisterCallResult"));
    bool ok = hook_import(kRunCallbacksSlot, "SteamAPI_RunCallbacks", reinterpret_cast<const void*>(&hk_run_callbacks),
                          reinterpret_cast<void**>(&g_api.run_callbacks));
    if (!ok) coop::startlog::error("[coop] Steam: the game's SteamAPI_RunCallbacks import: %s", coop::last_error());
    if (!hook_import(kContextInitSlot, "SteamInternal_ContextInit", reinterpret_cast<const void*>(&hk_context_init),
                     reinterpret_cast<void**>(&g_api.context_init))) {
        coop::startlog::error("[coop] Steam: the game's SteamInternal_ContextInit import: %s", coop::last_error());
        ok = false;
    }
    if (!hook_import(kShutdownSlot, "SteamAPI_Shutdown", reinterpret_cast<const void*>(&hk_steam_shutdown),
                     reinterpret_cast<void**>(&g_api.shutdown))) {
        coop::startlog::error("[coop] Steam: the game's SteamAPI_Shutdown import: %s; our network thread may still "
                              "call Steam as the game closes", coop::last_error());
    }
    return ok;
}

void activate() {
    if (!g_active.exchange(true, std::memory_order_acq_rel)) {
        LOG_INFO("[coop] Steam: the game's Steam calls now go through the co-op (until now passed straight to Steam)");
    }
}

DWORD WINAPI net_thread(void*);  // below

bool ready() {
    if (g_ready) return true;
    if (!g_api.client || !g_api.pipe || !g_api.user_handle || !g_api.matchmaking || !g_api.networking ||
        !g_api.user || !g_api.register_callback) {
        return false;
    }
    void* client = g_api.client();
    const int pipe = g_api.pipe();
    const int user = g_api.user_handle();
    if (!client || !pipe) return false;  // the game has not started the Steam API yet
    g_mm = static_cast<ISteamMatchmaking009*>(g_api.matchmaking(client, user, pipe, "SteamMatchMaking009"));
    g_net = static_cast<ISteamNetworking005*>(g_api.networking(client, user, pipe, "SteamNetworking005"));
    g_user = static_cast<ISteamUser017*>(g_api.user(client, user, pipe, "SteamUser019"));
    g_friends = g_api.friends ? static_cast<ISteamFriends014*>(g_api.friends(client, user, pipe, "SteamFriends015"))
                              : nullptr;
    g_utils = g_api.utils ? static_cast<ISteamUtils006*>(g_api.utils(client, pipe, "SteamUtils009")) : nullptr;
    if (!g_mm || !g_net || !g_user) return false;
    hook_matchmaking_instance(g_mm);
    hook_networking_instance(g_net);
    // SteamPauseGuard (PTDE: the FPS Unlock starts it with its INI key SteamPauseGuard, default true; Remastered: the
    // co-op's own, on). The game's own P2P calls (its accepts and closes; its session frames go through our channel)
    // go through the guard's queue; ours are on the network thread below and call Steam's methods directly.
    steamguard_start(true, false);
    void* game_net = g_game_net.load();
    steamguard_wrap_networking(game_net ? game_net : g_net);
    if (!g_net_wake) g_net_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_net_thread && g_net_wake) g_net_thread = CreateThread(nullptr, 0, net_thread, nullptr, 0, nullptr);
    if (!g_net_thread) {
        LOG_ERROR("[coop] Could not start the network thread");
        return false;
    }
    SetThreadPriority(g_net_thread, THREAD_PRIORITY_ABOVE_NORMAL);
    register_callbacks();
    g_ready = true;
    LOG_INFO("[coop] Steam ready: app %u, user %016llx (%s)", app_id(), static_cast<unsigned long long>(self()),
             persona(self()).c_str());
    if (!g_game_mm.load() || !g_game_net.load()) {
        LOG_INFO("[coop] Steam: the game's own interfaces are not out yet (they are hooked when it takes them)");
    }
    return true;
}

uint32_t app_id() {
    if (g_app_id_seen) return g_app_id_seen;
    Timed timed("GetAppID");
    if (!g_utils) return g_app_id;
    g_app_id_seen = g_utils->GetAppID();
    return g_app_id_seen;
}
uint32_t server_time() {
    Timed timed("GetServerRealTime");
    return g_utils ? g_utils->GetServerRealTime() : 0;
}
uint64_t self() {
    if (g_self_id) return g_self_id;
    Timed timed("GetSteamID");
    if (!g_user) return 0;
    g_self_id = g_user->GetSteamID().ConvertToUint64();
    return g_self_id;
}

std::string persona(uint64_t id) {
    Timed timed("persona name");
    if (!g_friends) return "?";
    const char* n = id == self() ? g_friends->GetPersonaName() : g_friends->GetFriendPersonaName(CSteamID(id));
    return n ? n : "?";
}

void create_lobby(int max_members, LobbyResult done) {
    Bypass bypass;
    if (!g_mm) return done(false, 0);
    await<LobbyCreated_t>(g_mm->CreateLobby(k_ELobbyTypeInvisible, max_members),
                          [done](const LobbyCreated_t* r, bool) {
                              const bool ok = r && r->m_eResult == 1 && r->m_ulSteamIDLobby;
                              if (!ok && r) LOG_ERROR("[coop] CreateLobby failed: EResult %d", r->m_eResult);
                              done(ok, ok ? r->m_ulSteamIDLobby : 0);
                          });
}

void set_link_unmodded(bool on, int (*links)()) {
    g_link_unmodded = on;
    g_link_count = links;
}

bool link_unmodded() { return g_link_unmodded; }

void set_cross_play(bool on) { g_cross_play = on; }

void set_flooding_games(const std::vector<std::string>& low_halves) { g_flooding = low_halves; }

void find_lobbies(const std::vector<std::pair<std::string, std::string>>& equal, int max_results,
                  std::function<void(std::vector<uint64_t>)> done) {
    find_lobbies_except(equal, {}, max_results, std::move(done));
}

void find_lobbies_except(const std::vector<std::pair<std::string, std::string>>& equal,
                         const std::vector<std::pair<std::string, std::string>>& not_equal, int max_results,
                         std::function<void(std::vector<uint64_t>)> done) {
    if (!g_mm) return done({});
    for (LobbySearch& s : g_searches) {
        if (s.equal != equal || s.not_equal != not_equal || s.max_results != max_results) continue;
        // The same search asked for again (a join's second ask): one answer for both; if it has been out this long
        // without one, it is sent again.
        s.done.push_back(std::move(done));
        if (s.send && GetTickCount64() - s.sent_at >= kSearchAskedAgain) s.send = 0;
        pump_searches();
        return;
    }
    LobbySearch s;
    s.equal = equal;
    s.not_equal = not_equal;
    s.max_results = max_results;
    s.done.push_back(std::move(done));
    g_searches.push_back(std::move(s));
    pump_searches();
}

void join_lobby(uint64_t lobby, LobbyResult done) {
    Bypass bypass;
    if (!g_mm) return done(false, 0);
    await<LobbyEnter_t>(g_mm->JoinLobby(CSteamID(lobby)), [done, lobby](const LobbyEnter_t* r, bool) {
        // k_EChatRoomEnterResponseSuccess = 1
        const bool ok = r && r->m_EChatRoomEnterResponse == 1;
        if (!ok && r) LOG_ERROR("[coop] JoinLobby failed: response %u", r->m_EChatRoomEnterResponse);
        done(ok, lobby);
    });
}

void leave_lobby(uint64_t lobby) {
    if (g_mm && lobby) g_mm->LeaveLobby(CSteamID(lobby));
}

bool set_lobby_data(uint64_t lobby, const char* key, const char* value) {
    Timed timed("SetLobbyData");
    Bypass bypass;
    return g_mm && lobby && g_mm->SetLobbyData(CSteamID(lobby), key, value);
}

std::string lobby_data(uint64_t lobby, const char* key) {
    Timed timed("GetLobbyData");
    if (!g_mm || !lobby) return {};
    const char* v = g_mm->GetLobbyData(CSteamID(lobby), key);
    return v ? v : "";
}

std::vector<std::pair<std::string, std::string>> lobby_all_data(uint64_t lobby) {
    std::vector<std::pair<std::string, std::string>> out;
    if (!g_mm || !lobby) return out;
    const int n = g_mm->GetLobbyDataCount(CSteamID(lobby));
    for (int i = 0; i < n && i < 64; ++i) {
        char k[256] = "", v[256] = "";
        if (g_mm->GetLobbyDataByIndex(CSteamID(lobby), i, k, sizeof(k), v, sizeof(v))) out.emplace_back(k, v);
    }
    return out;
}

void set_lobby_joinable(uint64_t lobby, bool joinable) {
    if (g_mm && lobby) g_mm->SetLobbyJoinable(CSteamID(lobby), joinable);
}

uint64_t lobby_owner(uint64_t lobby) {
    return g_mm && lobby ? g_mm->GetLobbyOwner(CSteamID(lobby)).ConvertToUint64() : 0;
}

std::vector<uint64_t> lobby_members(uint64_t lobby) {
    std::vector<uint64_t> out;
    if (!g_mm || !lobby) return out;
    if (steamguard_paused()) {
        auto it = g_members_seen.find(lobby);
        if (it != g_members_seen.end()) return it->second;
    }
    Timed timed("lobby members");
    const int n = g_mm->GetNumLobbyMembers(CSteamID(lobby));
    for (int i = 0; i < n; ++i) out.push_back(g_mm->GetLobbyMemberByIndex(CSteamID(lobby), i).ConvertToUint64());
    if (g_members_seen.size() > 64) g_members_seen.clear();
    g_members_seen[lobby] = out;
    return out;
}

bool in_lobby(uint64_t lobby) {
    const uint64_t me = self();
    for (uint64_t m : lobby_members(lobby)) {
        if (m == me) return true;
    }
    return false;
}

bool online() { return !g_offline; }
int reconnects() { return g_reconnects; }

void on_lobby_member(std::function<void(uint64_t, uint64_t, bool)> fn) { g_member_fn = std::move(fn); }
void on_p2p_failed(std::function<void(uint64_t, int)> fn) { g_fail_fn = std::move(fn); }
void set_accept_check(std::function<bool(uint64_t)> fn) { g_accept_check = std::move(fn); }
void on_request_waits(std::function<void(uint64_t)> fn) { g_wait_fn = std::move(fn); }

// Where Steam's callbacks run (the game's SteamAPI_RunCallbacks), as the requests do.
void accept_waiting() {
    static int lines = 0;
    const ULONGLONG t = GetTickCount64();
    for (auto it = g_waiting_requests.begin(); it != g_waiting_requests.end();) {
        const uint64_t peer = it->first;
        const ULONGLONG waited = t - it->second;
        if (waited >= 30000 || g_accepted.count(peer)) {
            it = g_waiting_requests.erase(it);
            continue;
        }
        if (!g_accept_check || !g_accept_check(peer)) {
            ++it;
            continue;
        }
        g_accepted.insert(peer);
        queue_accept(peer);
        it = g_waiting_requests.erase(it);
        if (++lines <= 40) {
            LOG_INFO("[coop] Steam: %s's session accepted (its request came %.1f s before)", persona(peer).c_str(),
                     waited / 1000.0);
        }
    }
}

// Sends what the game thread queued (in order, at once when woken) and reads what arrived (every 4 ms, about as
// often as the game thread did at 225 FPS). A Steam pause holds this thread, not a frame.
using NetSendFn = bool (*)(void*, uint64_t, const void*, uint32_t, int, int);
using NetPeerFn = bool (*)(void*, uint64_t);
using NetChannelFn = bool (*)(void*, uint64_t, int);

// Steam's own networking methods: the ones SteamPauseGuard keeps when it puts its queue in, else Steam's vtable (the
// object's may be our copy, whose slots 0, 3 and 5 are Steam's anyway).
void* net_method(int slot) {
    void* m = steamguard_networking_original(slot);
    if (m) return m;
    return g_net_vtable_orig ? g_net_vtable_orig[slot] : (*reinterpret_cast<void***>(g_net))[slot];
}

DWORD WINAPI net_thread(void*) {
    const auto send_p2p = reinterpret_cast<NetSendFn>(net_method(0));
    const auto accept_p2p = reinterpret_cast<NetPeerFn>(net_method(3));
    const auto close_channel = reinterpret_cast<NetChannelFn>(net_method(5));
    std::vector<NetCmd> cmds;
    std::vector<NetIn> got;
    std::vector<uint8_t> buf(64 * 1024);
    int failures = 0;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    const double ms_per_tick = 1000.0 / static_cast<double>(f.QuadPart);
    LONGLONG next_line = qpc_now() + f.QuadPart * 60;
    for (;;) {
        WaitForSingleObject(g_net_wake, 4);
        if (g_steam_down.load()) return 0;  // the game is shutting the Steam API down (hk_steam_shutdown)
        const LONGLONG now = qpc_now();
        if (now >= next_line) {
            next_line = now + f.QuadPart * 60;
            NetStats st;
            AcquireSRWLockExclusive(&g_net_lock);
            st = g_net_stats;
            g_net_stats = NetStats{};
            ReleaseSRWLockExclusive(&g_net_lock);
            if (st.sent + st.received > 0) {
                LOG_INFO("[coop] Network thread, last minute: %d packets sent (queued to sent: average %.1f ms, longest "
                         "%.1f ms), %d received (arrived to handled: average %.1f ms, longest %.1f ms)",
                         st.sent, st.sent ? st.send_sum / st.sent : 0.0, st.send_max, st.received,
                         st.received ? st.recv_sum / st.received : 0.0, st.recv_max);
            }
        }
        AcquireSRWLockExclusive(&g_net_lock);
        cmds.swap(g_net_out);
        ReleaseSRWLockExclusive(&g_net_lock);
        int sent = 0;
        double send_sum = 0, send_max = 0;
        for (const NetCmd& c : cmds) {
            if (g_steam_down.load()) break;
            const CSteamID peer(c.peer);
            if (c.kind == NetCmd::kSend) {
                if (!send_p2p(g_net, c.peer, c.data.data(), static_cast<uint32_t>(c.data.size()),
                              c.reliable ? k_EP2PSendReliable : k_EP2PSendUnreliableNoDelay, kChannel) &&
                    ++failures <= 20) {
                    LOG_ERROR("[coop] Steam did not take a packet for %016llx (%u bytes)",
                              static_cast<unsigned long long>(c.peer), static_cast<unsigned>(c.data.size()));
                }
                const double d = static_cast<double>(qpc_now() - c.queued) * ms_per_tick;
                ++sent;
                send_sum += d;
                send_max = d > send_max ? d : send_max;
            } else if (c.kind == NetCmd::kAccept) {
                accept_p2p(g_net, c.peer);
            } else {
                close_channel(g_net, c.peer, kChannel);
            }
        }
        cmds.clear();
        AcquireSRWLockShared(&g_net_lock);
        const bool room = g_net_in.size() < kNetInHold;
        ReleaseSRWLockShared(&g_net_lock);
        uint32_t size = 0;
        for (int guard = 0; room && guard < 256 && !g_steam_down.load() && g_net->IsP2PPacketAvailable(&size, kChannel);
             ++guard) {
            if (size > buf.size()) buf.resize(size);
            CSteamID from;
            uint32_t n = 0;
            if (!g_net->ReadP2PPacket(buf.data(), static_cast<uint32_t>(buf.size()), &n, &from, kChannel)) break;
            got.push_back({from.ConvertToUint64(), std::vector<uint8_t>(buf.begin(), buf.begin() + n), qpc_now()});
        }
        if (!got.empty() || sent) {
            AcquireSRWLockExclusive(&g_net_lock);
            for (NetIn& p : got) g_net_in.push_back(std::move(p));
            g_net_stats.sent += sent;
            g_net_stats.send_sum += send_sum;
            g_net_stats.send_max = send_max > g_net_stats.send_max ? send_max : g_net_stats.send_max;
            ReleaseSRWLockExclusive(&g_net_lock);
            got.clear();
        }
    }
}

// The game shuts the Steam API down once its loop has ended (0x137F4A; also 0x137E0A and the jump at 0x81180E), and
// Steam may then unload steamclient64.dll while the process still runs its exit (the CRT's exit handlers, the log
// upload). Our network thread, polling Steam every few milliseconds, then crashed inside Steam's unloaded code (dumps
// at a normal close: net_thread -> hk_game_available -> IsP2PPacketAvailable -> steamclient64 / crashhandler64, both
// PCs). So every thread of ours that calls Steam stops first: the network thread here, SteamPauseGuard's canary and
// queue (steamguard.cpp). PTDE's game never shuts its Steam API down.
void hk_steam_shutdown() {
    if (!g_active.load(std::memory_order_acquire)) {  // not installed: nothing of ours calls Steam
        if (g_api.shutdown) g_api.shutdown();
        return;
    }
    g_steam_down = true;
    bool stopped = true;
    if (g_net_thread) {
        if (g_net_wake) SetEvent(g_net_wake);
        stopped = WaitForSingleObject(g_net_thread, kNetStopMs) == WAIT_OBJECT_0;
    }
    const bool guard_stopped = steamguard_stop(kNetStopMs);
    if (stopped && guard_stopped) {
        LOG_INFO("[coop] Steam: the game shuts the Steam API down; our threads that call Steam have stopped");
    } else {
        LOG_ERROR("[coop] Steam: the game shuts the Steam API down; %s did not stop within %lu ms",
                  stopped ? "SteamPauseGuard" : "the network thread", kNetStopMs);
    }
    if (g_api.shutdown) g_api.shutdown();
}

void net_queue(NetCmd&& c) {
    c.queued = qpc_now();
    AcquireSRWLockExclusive(&g_net_lock);
    if (g_net_out.size() < kNetQueueMax) g_net_out.push_back(std::move(c));
    ReleaseSRWLockExclusive(&g_net_lock);
    if (g_net_wake) SetEvent(g_net_wake);
}

bool send(uint64_t to, const void* data, uint32_t size, bool reliable) {
    if (!g_net || !to) return false;
    g_accepted.insert(to);
    const auto* bytes = static_cast<const uint8_t*>(data);
    net_queue({NetCmd::kSend, reliable, to, std::vector<uint8_t>(bytes, bytes + size)});
    return true;
}

bool send_from_any_thread(uint64_t to, const void* data, uint32_t size, bool reliable) {
    if (!g_net || !to) return false;
    const auto* bytes = static_cast<const uint8_t*>(data);
    net_queue({NetCmd::kSend, reliable, to, std::vector<uint8_t>(bytes, bytes + size)});
    return true;
}

void poll(const std::function<void(uint64_t, const uint8_t*, uint32_t)>& fn) {
    if (!g_net) return;
    static std::vector<NetIn> got;
    AcquireSRWLockExclusive(&g_net_lock);
    got.swap(g_net_in);
    ReleaseSRWLockExclusive(&g_net_lock);
    if (got.empty()) return;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    const LONGLONG now = qpc_now();
    double sum = 0, mx = 0;
    for (const NetIn& p : got) {
        const double d = 1000.0 * static_cast<double>(now - p.read) / static_cast<double>(f.QuadPart);
        sum += d;
        mx = d > mx ? d : mx;
    }
    for (const NetIn& p : got) fn(p.from, p.data.data(), static_cast<uint32_t>(p.data.size()));
    AcquireSRWLockExclusive(&g_net_lock);
    g_net_stats.received += static_cast<int>(got.size());
    g_net_stats.recv_sum += sum;
    g_net_stats.recv_max = mx > g_net_stats.recv_max ? mx : g_net_stats.recv_max;
    ReleaseSRWLockExclusive(&g_net_lock);
    got.clear();
}

void accept(uint64_t peer) {
    if (!peer) return;
    g_accepted.insert(peer);
    if (g_net) net_queue({NetCmd::kAccept, false, peer, {}});
}

void queue_accept(uint64_t peer) {
    if (g_net && peer) net_queue({NetCmd::kAccept, false, peer, {}});
}

void close(uint64_t peer) {
    g_accepted.erase(peer);
    if (g_net && peer) net_queue({NetCmd::kClose, false, peer, {}});
}

}  // namespace coop::steam
