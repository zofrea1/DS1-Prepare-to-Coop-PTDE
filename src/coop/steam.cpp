// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "steam.h"

#include "hook.h"
#include "log.h"
#include "netlog.h"
#include "steamguard.h"  // the FPS Unlock's SteamPauseGuard
#include "steam_abi.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <vector>

namespace coop::steam {

void queue_accept(uint64_t peer);  // below (the network thread's queue)

namespace {

using Accessor = void*(__cdecl*)();
using RegisterCallbackFn = void(__cdecl*)(CCallbackBase*, int);
using CallResultFn = void(__cdecl*)(CCallbackBase*, SteamAPICall_t);
using VoidFn = void(__cdecl*)();
using RestartFn = bool(__cdecl*)(uint32_t);

struct Api {
    HMODULE dll = nullptr;
    Accessor matchmaking = nullptr, networking = nullptr, user = nullptr, friends = nullptr, utils = nullptr;
    RegisterCallbackFn register_callback = nullptr;
    CallResultFn register_result = nullptr;
    VoidFn run_callbacks = nullptr;
    RestartFn restart = nullptr;
} g_api;

ISteamMatchmaking009* g_mm = nullptr;
ISteamNetworking005* g_net = nullptr;
ISteamUser017* g_user = nullptr;
ISteamFriends014* g_friends = nullptr;
ISteamUtils006* g_utils = nullptr;
uint32_t g_app_id = 0;
void (*g_tick)() = nullptr;
bool g_ready = false;
bool g_in_tick = false;

// The game's own lobbies (its connections to other players for ghosts, messages and bloodstains, and its signs and
// invasions, which vanillamp.cpp turns off) are limited to Prepare to Co-op players: every lobby the game tags gets
// our tag too, and every search the game makes asks for it (session::game_tag; up to 1.8.0 it was the password's).
std::string g_game_tag;
bool g_bypass = false;  // our own lobby calls skip the game filter
void** g_mm_vtable_copy = nullptr;
using RequestLobbyListFn = SteamAPICall_t(__fastcall*)(void*, void*);
using SetLobbyDataFn = bool(__fastcall*)(void*, void*, uint64_t, const char*, const char*);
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
bool patch_import(const char* name, void* hook, void** orig) {
    HMODULE exe = GetModuleHandleW(nullptr);
    void* target = g_api.dll ? reinterpret_cast<void*>(GetProcAddress(g_api.dll, name)) : nullptr;
    if (!target) return false;
    auto* base = reinterpret_cast<uint8_t*>(exe);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp) {
        if (_stricmp(reinterpret_cast<const char*>(base + imp->Name), "steam_api.dll") != 0) continue;
        for (auto* slot = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk); slot->u1.Function; ++slot) {
            if (reinterpret_cast<void*>(slot->u1.Function) != target) continue;
            DWORD old = 0;
            if (!VirtualProtect(&slot->u1.Function, sizeof(slot->u1.Function), PAGE_READWRITE, &old)) return false;
            *orig = target;
            slot->u1.Function = reinterpret_cast<ULONG_PTR>(hook);
            VirtualProtect(&slot->u1.Function, sizeof(slot->u1.Function), old, &old);
            return true;
        }
    }
    return false;
}

// ------------------------------------------------------------------ the game's own lobby calls, for the log
// (GameNetLog: which searches the game makes for the players it connects to, and which lobbies it makes, joins and
// tags). The first few of each kind are logged.
bool g_net_diag = false;
using StrFilterFn = void(__fastcall*)(void*, void*, const char*, const char*, int);
using NumFilterFn = void(__fastcall*)(void*, void*, const char*, int, int);
using NearFilterFn = void(__fastcall*)(void*, void*, const char*, int);
using IntArgFn = void(__fastcall*)(void*, void*, int);
using CreateLobbyFn = SteamAPICall_t(__fastcall*)(void*, void*, int, int);
using LobbyIdFn = SteamAPICall_t(__fastcall*)(void*, void*, uint64_t);
using LeaveLobbyFn = void(__fastcall*)(void*, void*, uint64_t);
StrFilterFn g_str_filter_orig = nullptr;
NumFilterFn g_num_filter_orig = nullptr;
NearFilterFn g_near_filter_orig = nullptr;
IntArgFn g_slots_filter_orig = nullptr, g_count_filter_orig = nullptr;
CreateLobbyFn g_create_orig = nullptr;
LobbyIdFn g_join_orig = nullptr;
LeaveLobbyFn g_leave_orig = nullptr;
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

void __fastcall hk_str_filter(void* self, void*, const char* key, const char* value, int cmp) {
    if (!g_bypass) note_search_key(key);
    if (g_net_diag && !g_bypass) {
        char b[160];
        std::snprintf(b, sizeof(b), " %s%s\"%.40s\"", key ? key : "?", cmp == 0 ? "==" : cmp == 3 ? "!=" : "~", value ? value : "");
        g_search += b;
    }
    g_str_filter_orig(self, nullptr, key, value, cmp);
}
void __fastcall hk_num_filter(void* self, void*, const char* key, int value, int cmp) {
    if (g_net_diag && !g_bypass) {
        char b[96];
        std::snprintf(b, sizeof(b), " %s(cmp %d)%d", key ? key : "?", cmp, value);
        g_search += b;
    }
    g_num_filter_orig(self, nullptr, key, value, cmp);
}
void __fastcall hk_near_filter(void* self, void*, const char* key, int value) {
    if (g_net_diag && !g_bypass) {
        char b[96];
        std::snprintf(b, sizeof(b), " %s near %d", key ? key : "?", value);
        g_search += b;
    }
    g_near_filter_orig(self, nullptr, key, value);
}
void __fastcall hk_slots_filter(void* self, void*, int n) {
    if (g_net_diag && !g_bypass) g_search += " slots>=" + std::to_string(n);
    g_slots_filter_orig(self, nullptr, n);
}
void __fastcall hk_count_filter(void* self, void*, int n) {
    if (g_net_diag && !g_bypass) g_search += " max " + std::to_string(n);
    g_count_filter_orig(self, nullptr, n);
}
IntArgFn g_distance_next = nullptr;
void __fastcall hk_distance_filter_log(void* self, void*, int value) {
    if (!g_bypass) netlog::search_distance(value);
    g_distance_next(self, nullptr, value);
}
SteamAPICall_t __fastcall hk_create_lobby(void* self, void*, int type, int max_members) {
    if (g_net_diag && !g_bypass && lobby_log_once("create")) {
        LOG_INFO("[coop] Game lobby: CreateLobby(type %d, max %d)", type, max_members);
    }
    return g_create_orig(self, nullptr, type, max_members);
}
SteamAPICall_t __fastcall hk_join_lobby(void* self, void*, uint64_t lobby) {
    if (g_net_diag && !g_bypass && lobby_log_once("join")) {
        LOG_INFO("[coop] Game lobby: JoinLobby(%016llx)", static_cast<unsigned long long>(lobby));
    }
    return g_join_orig(self, nullptr, lobby);
}
void __fastcall hk_leave_lobby(void* self, void*, uint64_t lobby) {
    if (g_net_diag && !g_bypass && lobby_log_once("leave")) {
        LOG_INFO("[coop] Game lobby: LeaveLobby(%016llx)", static_cast<unsigned long long>(lobby));
    }
    g_leave_orig(self, nullptr, lobby);
}

// Lobby searches, one at a time. Steam keeps one lobby search at a time: a RequestLobbyList made while another is out
// cancels the one out, and the cancelled one is never answered (our tagged search never ended, 2026-11-26). After a
// load the game searches for players to link with, four searches in a row every second or two (0x722D10, its answer
// 0x7223C0; the Deck's log, 2026-12-02 20:47:13-19), and a join's search made nine seconds after a load went
// unanswered, its second ask too: "Failed to find session", where the next try found the world at once (2026-12-02
// 20:21:52; the Deck's first try at 20:54 never reached the host's lobby either). Our searches (a join's, a group's,
// the links', the count's, a covenant's) go one at a time, each only while no search of the game's is out; one that a
// search of the game's cancels goes again once the game has its answer. Ours no longer cancel the game's.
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
ULONGLONG g_game_search_at = 0;  // when it was sent, or answered
int g_searches_cancelled = 0;
int g_searches_lost = 0;
constexpr ULONGLONG kGameSearchSettle = 100;   // ms after the game's answer (its next search in a row comes in 20 ms)
constexpr ULONGLONG kGameSearchWait = 2000;    // a search of the game's still out after this is waited for no longer
constexpr ULONGLONG kSearchAskedAgain = 2000;  // ours out this long when its caller asks again: sent again
constexpr ULONGLONG kSearchLost = 6000;        // ours out this long: left unanswered (as a lost one was), the next goes

// The game's answer to its own search: the member function its call result runs (thiscall: the list, the failure),
// set for each search at 0x723181 (mov [esi+1Ch], 7223C0h).
constexpr uint32_t kGameListAnswer = 0x007223C0;
constexpr uint32_t kGameListAnswerSlot = 0x00723184;
using GameListAnswerFn = void(__fastcall*)(void*, void*, const LobbyMatchList_t*, bool);
GameListAnswerFn g_game_list_answer_orig = nullptr;
void __fastcall hk_game_list_answer(void* self, void* edx, const LobbyMatchList_t* r, bool failed) {
    g_game_search_out = false;
    g_game_search_at = GetTickCount64();
    g_game_list_answer_orig(self, edx, r, failed);
}

// The game's RequestLobbyList: ours, if out, is cancelled by it.
void note_game_search() {
    g_game_search_out = true;
    g_game_search_at = GetTickCount64();
    if (g_searches.empty() || !g_searches.front().send) return;
    g_searches.front().send = 0;
    if (++g_searches_cancelled <= 20) {
        LOG_INFO("[coop] Lobby search: the game's own search cancelled ours (Steam keeps one at a time); ours goes "
                 "again after the game's answer");
    }
}

SteamAPICall_t __fastcall hk_request_lobby_list(void* self, void*) {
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
    return g_request_orig(self, nullptr);
}

bool __fastcall hk_set_lobby_data(void* self, void*, uint64_t lobby, const char* key, const char* value) {
    if (g_net_diag && !g_bypass && lobby_log_once(std::string("data:") + (key ? key : "?"))) {
        LOG_INFO("[coop] Game lobby %016llx data %s = \"%.60s\"", static_cast<unsigned long long>(lobby),
                 key ? key : "?", value ? value : "");
    }
    const bool ok = g_set_data_orig(self, nullptr, lobby, key, value);
    if (!g_bypass) netlog::lobby_data(lobby, key, value);
    if (!g_bypass && !g_game_tag.empty() && !g_tagged.count(lobby)) {
        g_tagged.insert(lobby);
        g_set_data_orig(self, nullptr, lobby, "ptdesc_game", g_game_tag.c_str());
    }
    return ok;
}

// Swaps the matchmaking interface's vtable for a copy with our methods (the object is Steam's own): the password tag
// on the game's lobbies and searches, and SteamPauseGuard's distance filter (the game sets it every frame).
void hook_matchmaking_instance(void* mm) {
    if (!mm || g_mm_vtable_copy) return;
    void** vt = *static_cast<void***>(mm);
    constexpr int kSlots = 38;  // SteamMatchMaking009: GetFavoriteGameCount .. SetLinkedLobby
    g_mm_vtable_copy = static_cast<void**>(VirtualAlloc(nullptr, kSlots * sizeof(void*), MEM_COMMIT | MEM_RESERVE,
                                                        PAGE_READWRITE));
    if (!g_mm_vtable_copy) return;
    std::memcpy(g_mm_vtable_copy, vt, kSlots * sizeof(void*));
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

void* __cdecl hk_matchmaking() {
    void* mm = g_api.matchmaking();
    hook_matchmaking_instance(mm);
    return mm;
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

bool __cdecl hk_restart(uint32_t) {
    // Running as another app id: Steam must not relaunch the game as PTDE.
    return false;
}

void __cdecl hk_run_callbacks() {
    static int64_t last = 0;
    if (steamguard_frame_call(&last)) {  // otherwise Steam keeps the callbacks for a later frame
        Timed timed("the game's SteamAPI_RunCallbacks");
        g_api.run_callbacks();
    }
    pump_searches();
    if (g_in_tick) return;
    g_in_tick = true;
    if (g_tick) g_tick();
    g_in_tick = false;
}

}  // namespace

namespace {

// ------------------------------------------------------------------ the game's own network log (diagnostics)
// The game's network layer (DLNRD: lobbies, P2P, sessions) writes its decisions through 0x707470 (cdecl: category,
// wide format, va_list), which formats them only when a log sink ([0x136304C]) is set, and none is in the release
// game. With GameNetLog, while the sink is empty, the function is replaced by one that writes to our log: the first
// few of each message, then 600 lines in all.
constexpr uint32_t kGameNetLog = 0x00707470;
constexpr uint32_t kGameNetLogSink = 0x0136304C;
SRWLOCK g_netlog_lock = SRWLOCK_INIT;
std::map<const wchar_t*, int> g_netlog_counts;
int g_netlog_lines = 0;

void __cdecl hk_game_net_log(int category, const wchar_t* fmt, va_list args) {
    if (!fmt) return;
    AcquireSRWLockExclusive(&g_netlog_lock);
    const bool go = g_netlog_lines < 600 && ++g_netlog_counts[fmt] <= 6;
    if (go) ++g_netlog_lines;
    ReleaseSRWLockExclusive(&g_netlog_lock);
    if (!go) return;
    wchar_t w[512];
    __try {
        if (_vsnwprintf_s(w, _countof(w), _TRUNCATE, fmt, args) < 0) w[_countof(w) - 2] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    char u[1024];
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, u, sizeof(u), nullptr, nullptr)) return;
    LOG_INFO("[coop] game net %08X: %s", static_cast<unsigned>(category), u);
}

void install_game_net_log() {
    static const uint8_t kExpect[] = {0x6A, 0xFF, 0x68, 0x90, 0x83, 0x03, 0x01};  // push -1; push 1038390h
    auto* site = reinterpret_cast<uint8_t*>(kGameNetLog);
    if (std::memcmp(site, kExpect, sizeof(kExpect)) != 0 || *reinterpret_cast<void**>(kGameNetLogSink) != nullptr) {
        return;
    }
    DWORD old = 0;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    site[0] = 0xE9;
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&hk_game_net_log) - (kGameNetLog + 5));
    std::memcpy(site + 1, &rel, 4);
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
}

}  // namespace

bool install_early(uint32_t app_id, void (*tick)(), const std::string& game_tag, bool game_net_log) {
    g_net_diag = game_net_log;
    if (game_net_log) install_game_net_log();
    {
        uint32_t old = 0;
        if (swap_pointer(kGameListAnswerSlot, kGameListAnswer, reinterpret_cast<const void*>(&hk_game_list_answer),
                         &old)) {
            g_game_list_answer_orig = reinterpret_cast<GameListAnswerFn>(static_cast<uintptr_t>(old));
        } else {
            LOG_ERROR("[coop] Lobby search: the game's search answer (0x%08X) is not as expected; our searches wait "
                      "%.0f s after each of the game's",
                      kGameListAnswerSlot, kGameSearchWait / 1000.0);
        }
    }
    g_app_id = app_id;
    g_game_tag = game_tag;
    g_tick = tick;
    g_api.dll = GetModuleHandleA("steam_api.dll");
    if (!g_api.dll) return false;
    if (app_id) {
        wchar_t id[16];
        _snwprintf_s(id, _TRUNCATE, L"%u", app_id);
        SetEnvironmentVariableW(L"SteamAppId", id);
        SetEnvironmentVariableW(L"SteamGameId", id);
    }
    auto get = [](const char* n) { return GetProcAddress(g_api.dll, n); };
    g_api.matchmaking = reinterpret_cast<Accessor>(get("SteamMatchmaking"));
    g_api.networking = reinterpret_cast<Accessor>(get("SteamNetworking"));
    g_api.user = reinterpret_cast<Accessor>(get("SteamUser"));
    g_api.friends = reinterpret_cast<Accessor>(get("SteamFriends"));
    g_api.utils = reinterpret_cast<Accessor>(get("SteamUtils"));
    g_api.register_callback = reinterpret_cast<RegisterCallbackFn>(get("SteamAPI_RegisterCallback"));
    g_api.register_result = reinterpret_cast<CallResultFn>(get("SteamAPI_RegisterCallResult"));
    bool ok = patch_import("SteamAPI_RunCallbacks", reinterpret_cast<void*>(&hk_run_callbacks),
                           reinterpret_cast<void**>(&g_api.run_callbacks));
    {
        void* real = nullptr;
        if (patch_import("SteamMatchmaking", reinterpret_cast<void*>(&hk_matchmaking), &real)) {
            g_api.matchmaking = reinterpret_cast<Accessor>(real);
        } else {
            ok = false;
        }
    }
    if (app_id && app_id != 211420) {
        ok = patch_import("SteamAPI_RestartAppIfNecessary", reinterpret_cast<void*>(&hk_restart),
                          reinterpret_cast<void**>(&g_api.restart)) && ok;
    }
    return ok;
}

DWORD WINAPI net_thread(void*);  // below

bool ready() {
    if (g_ready) return true;
    if (!g_api.matchmaking || !g_api.networking || !g_api.user || !g_api.register_callback) return false;
    g_mm = static_cast<ISteamMatchmaking009*>(g_api.matchmaking());
    hook_matchmaking_instance(g_mm);
    g_net = static_cast<ISteamNetworking005*>(g_api.networking());
    g_user = static_cast<ISteamUser017*>(g_api.user());
    g_friends = g_api.friends ? static_cast<ISteamFriends014*>(g_api.friends()) : nullptr;
    g_utils = g_api.utils ? static_cast<ISteamUtils006*>(g_api.utils()) : nullptr;
    if (!g_mm || !g_net || !g_user) return false;
    // The game's own P2P sends (its session traffic, every frame) go through SteamPauseGuard's queue; ours are on the
    // network thread below and call Steam's methods directly.
    steamguard_wrap_networking(g_net);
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
using NetSendFn = bool(__fastcall*)(void*, void*, uint64_t, const void*, uint32_t, int, int);
using NetPeerFn = bool(__fastcall*)(void*, void*, uint64_t);
using NetChannelFn = bool(__fastcall*)(void*, void*, uint64_t, int);

// Steam's own networking methods: the ones SteamPauseGuard keeps when it puts its queue in, else the object's.
void* net_method(int slot) {
    void* m = steamguard_networking_original(slot);
    return m ? m : (*reinterpret_cast<void***>(g_net))[slot];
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
            const CSteamID peer(c.peer);
            if (c.kind == NetCmd::kSend) {
                if (!send_p2p(g_net, nullptr, c.peer, c.data.data(), static_cast<uint32_t>(c.data.size()),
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
                accept_p2p(g_net, nullptr, c.peer);
            } else {
                close_channel(g_net, nullptr, c.peer, kChannel);
            }
        }
        cmds.clear();
        AcquireSRWLockShared(&g_net_lock);
        const bool room = g_net_in.size() < kNetInHold;
        ReleaseSRWLockShared(&g_net_lock);
        uint32_t size = 0;
        for (int guard = 0; room && guard < 256 && g_net->IsP2PPacketAvailable(&size, kChannel); ++guard) {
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
