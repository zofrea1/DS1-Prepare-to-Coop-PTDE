// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): steam.h's functions until src/dsr/coop/steam.cpp is ported. build_dsr.bat compiles this file only
// while src/dsr/coop/steam.cpp does not exist; the porting agent adds that file and deletes this one.
// Unlike the other stubs, three parts are real here, because the foundation needs them: the Steam app id
// (SteamAppId/SteamGameId), the per-frame tick (the game's SteamAPI_RunCallbacks import, as PTDE's steam.cpp hooks it)
// and the "Steam ready" line with the app id Steam reports. The real port keeps them:
//   - Remastered imports SteamAPI_RunCallbacks from steam_api64.dll; its import slot is RVA 0x2018994 and the game
//     calls it once a frame (call [rip+...] at 0x15D159). PTDE: patch_import on steam_api.dll's slot.
//   - Remastered's steam_api64.dll is a newer SDK (SteamClient017, SteamUser019, SteamUtils009) than PTDE's
//     steam_api.dll: no SteamUtils()/SteamUser() accessors are imported by the game (it uses
//     SteamInternal_ContextInit/SteamInternal_CreateInterface); this stub reaches them through the flat API exports.
//   - The game does not import SteamAPI_RestartAppIfNecessary, so app 480 needs no restart hook.
#include "../steam.h"

#include "../hook.h"
#include "log.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cwchar>

namespace {

void stub_note() {
    static std::atomic<int> said{0};
    if (said.exchange(1) == 0) LOG_INFO("[coop] steam: not ported to Remastered yet (stub: app id, tick, ready only)");
}

constexpr uintptr_t kRunCallbacksSlot = 0x2018994;  // DarkSoulsRemastered.exe's import of SteamAPI_RunCallbacks
using VoidFn = void(__cdecl*)();
VoidFn g_run_callbacks = nullptr;
void (*g_tick)() = nullptr;
uint32_t g_app_id = 0;
uint32_t g_app_id_seen = 0;
uint64_t g_self = 0;
bool g_ready = false;
bool g_in_tick = false;

void __cdecl hk_run_callbacks() {
    g_run_callbacks();
    if (!g_ready) coop::steam::ready();
    if (g_in_tick) return;
    g_in_tick = true;
    if (g_tick) g_tick();
    g_in_tick = false;
}

}  // namespace

namespace coop::steam {

bool install_early(uint32_t app_id, void (*tick)(), const std::string& game_tag, bool game_net_log) {
    stub_note();
    g_app_id = app_id;
    g_tick = tick;
    const HMODULE api = GetModuleHandleW(L"steam_api64.dll");
    if (!api) return false;
    if (app_id) {
        wchar_t id[16];
        _snwprintf_s(id, _TRUNCATE, L"%u", app_id);
        SetEnvironmentVariableW(L"SteamAppId", id);
        SetEnvironmentVariableW(L"SteamGameId", id);
    }
    const auto real = reinterpret_cast<uintptr_t>(GetProcAddress(api, "SteamAPI_RunCallbacks"));
    uintptr_t old = 0;
    if (!real || !coop::swap_pointer_abs(coop::image() + kRunCallbacksSlot, real,
                                         reinterpret_cast<const void*>(&hk_run_callbacks), &old)) {
        return false;
    }
    g_run_callbacks = reinterpret_cast<VoidFn>(old);
    return true;
}
void set_link_unmodded(bool on, int (*links)()) {}
bool link_unmodded() { return {}; }
void set_flooding_games(const std::vector<std::string>& low_halves) {}
bool ready() {
    if (g_ready) return true;
    const HMODULE api = GetModuleHandleW(L"steam_api64.dll");
    if (!api) return false;
    using ClientFn = void*(__cdecl*)();
    using HandleFn = int(__cdecl*)();
    using GetUtilsFn = void*(__cdecl*)(void*, int, const char*);
    using GetUserFn = void*(__cdecl*)(void*, int, int, const char*);
    using AppIdFn = uint32_t(__cdecl*)(void*);
    using SteamIdFn = uint64_t(__cdecl*)(void*);
    const auto client_fn = reinterpret_cast<ClientFn>(GetProcAddress(api, "SteamClient"));
    const auto pipe_fn = reinterpret_cast<HandleFn>(GetProcAddress(api, "SteamAPI_GetHSteamPipe"));
    const auto user_fn = reinterpret_cast<HandleFn>(GetProcAddress(api, "SteamAPI_GetHSteamUser"));
    const auto utils_fn = reinterpret_cast<GetUtilsFn>(GetProcAddress(api, "SteamAPI_ISteamClient_GetISteamUtils"));
    const auto iuser_fn = reinterpret_cast<GetUserFn>(GetProcAddress(api, "SteamAPI_ISteamClient_GetISteamUser"));
    const auto app_fn = reinterpret_cast<AppIdFn>(GetProcAddress(api, "SteamAPI_ISteamUtils_GetAppID"));
    const auto id_fn = reinterpret_cast<SteamIdFn>(GetProcAddress(api, "SteamAPI_ISteamUser_GetSteamID"));
    if (!client_fn || !pipe_fn || !user_fn || !utils_fn || !app_fn) return false;
    void* client = client_fn();
    const int pipe = pipe_fn();
    if (!client || !pipe) return false;  // Steam not started yet
    void* utils = utils_fn(client, pipe, "SteamUtils009");
    if (!utils) return false;
    g_app_id_seen = app_fn(utils);
    void* user = iuser_fn ? iuser_fn(client, user_fn(), pipe, "SteamUser019") : nullptr;
    g_self = user && id_fn ? id_fn(user) : 0;
    g_ready = true;
    LOG_INFO("[coop] Steam ready: app %u, user %016llx", g_app_id_seen, static_cast<unsigned long long>(g_self));
    return true;
}
uint32_t app_id() { return g_app_id_seen ? g_app_id_seen : g_app_id; }
uint64_t self() { return g_self; }
std::string persona(uint64_t id) { return {}; }
uint32_t server_time() { return {}; }
void create_lobby(int max_members, LobbyResult done) {}
void find_lobbies_except(const std::vector<std::pair<std::string, std::string>>& equal, const std::vector<std::pair<std::string, std::string>>& not_equal, int max_results, std::function<void(std::vector<uint64_t>)> done) {}
void find_lobbies(const std::vector<std::pair<std::string, std::string>>& equal, int max_results, std::function<void(std::vector<uint64_t>)> done) {}
void join_lobby(uint64_t lobby, LobbyResult done) {}
void leave_lobby(uint64_t lobby) {}
bool set_lobby_data(uint64_t lobby, const char* key, const char* value) { return {}; }
std::string lobby_data(uint64_t lobby, const char* key) { return {}; }
std::vector<std::pair<std::string, std::string>> lobby_all_data(uint64_t lobby) { return {}; }
void set_lobby_joinable(uint64_t lobby, bool joinable) {}
uint64_t lobby_owner(uint64_t lobby) { return {}; }
std::vector<uint64_t> lobby_members(uint64_t lobby) { return {}; }
bool in_lobby(uint64_t lobby) { return {}; }
bool online() { return {}; }
int reconnects() { return {}; }
void on_lobby_member(std::function<void(uint64_t lobby, uint64_t user, bool entered)> fn) {}
bool send(uint64_t to, const void* data, uint32_t size, bool reliable) { return {}; }
void poll(const std::function<void(uint64_t from, const uint8_t* data, uint32_t size)>& fn) {}
void accept(uint64_t peer) {}
void set_accept_check(std::function<bool(uint64_t peer)> fn) {}
void close(uint64_t peer) {}
void on_p2p_failed(std::function<void(uint64_t peer, int error)> fn) {}
}  // namespace coop::steam
