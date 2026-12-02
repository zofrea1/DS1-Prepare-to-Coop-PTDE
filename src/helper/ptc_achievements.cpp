// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
// PTC-Achievements.exe: Dark Souls' Steam achievements for a game that runs as Spacewar (src/coop/achievements.cpp).
//
// The game's xinput1_3.dll starts this next to it with the game's process id; it runs as Dark Souls (SteamAppId
// 211420), as Steam Achievement Manager does, through the game folder's own steam_api.dll, and takes the game's
// unlocks as lines on its standard input (achievements_ipc.h). Up to 2.7.1 this was the DLL itself under rundll32
// (an export, PtcAchievements); Windows Defender's machine learning took that for malware (Trojan:Win32/Bearfoos.A!ml,
// 2026-11-27) and deleted the DLL, so the helper is a program of its own: should a scanner object to it, the game
// still runs, without Dark Souls' achievements.
//
// Remastered (D25): the same source built for x64 by build_dsr.bat with PTC_REMASTERED and src/dsr ahead of src, so
// "coop/achievements_ipc.h" is src/dsr/coop/achievements_ipc.h (app 570940, steam_api64.dll, the API names
// ACHIEVEMENT_FRPG_ACHIEVEMENTS_00.._40). Started by the game's dinput8.dll. Remastered's steam_api64.dll exports no
// SteamUserStats()/SteamUtils(): the interfaces come from SteamClient() through the flat API, in the versions the game
// asks for. Each difference is an #if below; PTDE's lines are the #else, unchanged.
#include "coop/achievements_ipc.h"
#include "coop/steam_abi.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>

namespace {

using namespace coop::achievements;

#if defined(PTC_REMASTERED)
// Achievement n's API name (static storage, one per number).
const char* name_of(int n) {
    static char names[kCount][kNameSize];
    static bool made = false;
    if (!made) {
        for (int i = 0; i < kCount; ++i) achievement_name(names[i], kNameSize, i);
        made = true;
    }
    return n >= 0 && n < kCount ? names[n] : "";
}
#endif

HANDLE g_out = nullptr;

void say(const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > static_cast<int>(sizeof(line)) - 2) n = static_cast<int>(sizeof(line)) - 2;
    line[n++] = '\n';
    DWORD w = 0;
    WriteFile(g_out, line, static_cast<DWORD>(n), &w, nullptr);
}

std::mutex g_queue_lock;
std::deque<std::string> g_queue;
std::atomic<bool> g_input_closed{false};

DWORD WINAPI read_commands(void* in) {
    std::string buf;
    char chunk[256];
    DWORD n = 0;
    while (ReadFile(static_cast<HANDLE>(in), chunk, sizeof(chunk), &n, nullptr) && n) {
        buf.append(chunk, n);
        size_t eol;
        while ((eol = buf.find('\n')) != std::string::npos) {
            std::lock_guard<std::mutex> lock(g_queue_lock);
            g_queue.push_back(buf.substr(0, eol));
            buf.erase(0, eol + 1);
        }
    }
    g_input_closed = true;
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if (!g_out || g_out == INVALID_HANDLE_VALUE || !in || in == INVALID_HANDLE_VALUE) return 1;
    const DWORD parent_pid = argc > 1 ? std::strtoul(argv[1], nullptr, 10) : 0;
    HANDLE parent = parent_pid ? OpenProcess(SYNCHRONIZE, FALSE, parent_pid) : nullptr;
    if (!parent) {
        say("fail started without the game (no game process id)");
        return 1;
    }

#if defined(PTC_REMASTERED)
    SetEnvironmentVariableW(L"SteamAppId", kAppIdText);
    SetEnvironmentVariableW(L"SteamGameId", kAppIdText);
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (wchar_t* slash = wcsrchr(path, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), kSteamApiDll);
    HMODULE api = LoadLibraryW(path);
    if (!api) {
        say("fail steam_api64.dll did not load (%lu)", GetLastError());
        return 1;
    }
#else
    SetEnvironmentVariableW(L"SteamAppId", L"211420");
    SetEnvironmentVariableW(L"SteamGameId", L"211420");
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (wchar_t* slash = wcsrchr(path, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"steam_api.dll");
    HMODULE api = LoadLibraryW(path);
    if (!api) {
        say("fail steam_api.dll did not load (%lu)", GetLastError());
        return 1;
    }
#endif
    using InitFn = bool(__cdecl*)();
    using VoidFn = void(__cdecl*)();
    using GetIfaceFn = void*(__cdecl*)();
    auto init = reinterpret_cast<InitFn>(GetProcAddress(api, "SteamAPI_Init"));
    auto run_callbacks = reinterpret_cast<VoidFn>(GetProcAddress(api, "SteamAPI_RunCallbacks"));
    auto shutdown = reinterpret_cast<VoidFn>(GetProcAddress(api, "SteamAPI_Shutdown"));
#if defined(PTC_REMASTERED)
    using ClientFn = void*(__cdecl*)();
    using HandleFn = int(__cdecl*)();
    using UserStatsFn = void*(__cdecl*)(void*, int, int, const char*);
    using UtilsFn = void*(__cdecl*)(void*, int, const char*);
    auto client_fn = reinterpret_cast<ClientFn>(GetProcAddress(api, "SteamClient"));
    auto user_fn = reinterpret_cast<HandleFn>(GetProcAddress(api, "SteamAPI_GetHSteamUser"));
    auto pipe_fn = reinterpret_cast<HandleFn>(GetProcAddress(api, "SteamAPI_GetHSteamPipe"));
    auto stats_fn = reinterpret_cast<UserStatsFn>(GetProcAddress(api, "SteamAPI_ISteamClient_GetISteamUserStats"));
    auto utils_fn = reinterpret_cast<UtilsFn>(GetProcAddress(api, "SteamAPI_ISteamClient_GetISteamUtils"));
    if (!init || !run_callbacks || !client_fn || !user_fn || !pipe_fn || !stats_fn || !utils_fn) {
        say("fail steam_api64.dll lacks the calls needed");
        return 1;
    }
    if (!init()) {
        say("fail SteamAPI_Init failed (Steam not running, or %s not owned by this account)", kGameName);
        return 1;
    }
    void* client = client_fn();
    const int pipe = pipe_fn();
    void* stats = client ? stats_fn(client, user_fn(), pipe, kUserStatsVersion) : nullptr;
    auto* utils = client ? static_cast<ISteamUtils006*>(utils_fn(client, pipe, kUtilsVersion)) : nullptr;
    const uint32_t app = utils ? utils->GetAppID() : 0;
    if (!stats || app != kDarkSouls) {
        say("fail Steam answered as app %u, not %s (%u)", app, kGameName, kDarkSouls);
        if (shutdown) shutdown();
        return 1;
    }
    void** vt = *reinterpret_cast<void***>(stats);
    auto request = reinterpret_cast<RequestFn>(vt[kRequestCurrentStats]);
#else
    auto user_stats = reinterpret_cast<GetIfaceFn>(GetProcAddress(api, "SteamUserStats"));
    auto utils_fn = reinterpret_cast<GetIfaceFn>(GetProcAddress(api, "SteamUtils"));
    if (!init || !run_callbacks || !user_stats || !utils_fn) {
        say("fail steam_api.dll lacks the calls needed");
        return 1;
    }
    if (!init()) {
        say("fail SteamAPI_Init failed (Steam not running, or Dark Souls not owned by this account)");
        return 1;
    }
    void* stats = user_stats();
    auto* utils = static_cast<ISteamUtils006*>(utils_fn());
    const uint32_t app = utils ? utils->GetAppID() : 0;
    if (!stats || app != kDarkSouls) {
        say("fail Steam answered as app %u, not Dark Souls (%u)", app, kDarkSouls);
        if (shutdown) shutdown();
        return 1;
    }
    void** vt = *reinterpret_cast<void***>(stats);
    auto request = reinterpret_cast<bool(__thiscall*)(void*)>(vt[kRequestCurrentStats]);
#endif
    auto get = reinterpret_cast<GetFn>(vt[kGetAchievement]);
    auto set = reinterpret_cast<SetFn>(vt[kSetAchievement]);
    auto store = reinterpret_cast<StoreFn>(vt[kStoreStats]);
    request(stats);
    bool b = false;
    bool have = false;
    for (int i = 0; i < 300 && !have; ++i) {
        run_callbacks();
#if defined(PTC_REMASTERED)
        have = get(stats, name_of(1), &b);
#else
        have = get(stats, "ACH_01", &b);
#endif
        if (!have) Sleep(100);
    }
    if (!have) {
#if defined(PTC_REMASTERED)
        say("fail Steam did not send %s's achievements in 30 s", kGameName);
#else
        say("fail Steam did not send Dark Souls' achievements in 30 s");
#endif
        if (shutdown) shutdown();
        return 1;
    }
    auto mask = [&]() {
        uint64_t m = 0;
#if defined(PTC_REMASTERED)
        for (int i = 0; i < kCount; ++i) {
            const char* name = name_of(i);
            bool on = false;
#else
        char name[8];
        for (int i = 0; i < kCount; ++i) {
            std::snprintf(name, sizeof(name), "ACH_%02d", i);
            bool on = false;
#endif
            if (get(stats, name, &on) && on) m |= 1ull << i;
        }
        return m;
    };
    say("ready %llx", static_cast<unsigned long long>(mask()));
    if (HANDLE t = CreateThread(nullptr, 0, read_commands, in, 0, nullptr)) CloseHandle(t);

    bool dirty = false;
    auto store_now = [&]() {
        // ACH_00 (all achievements) is Steam's own state's to decide: every other one unlocked.
        const uint64_t m = mask();
        const uint64_t others = ((1ull << kCount) - 1) & ~1ull;
        if ((m & others) == others && !(m & 1)) {
#if defined(PTC_REMASTERED)
            set(stats, name_of(0));
            say("log every achievement is unlocked: %s too", name_of(0));
#else
            set(stats, "ACH_00");
            say("log every achievement is unlocked: ACH_00 too");
#endif
        }
        store(stats);
        dirty = false;
        say("state %llx", static_cast<unsigned long long>(mask()));
    };
    for (;;) {
        run_callbacks();
        std::deque<std::string> work;
        {
            std::lock_guard<std::mutex> lock(g_queue_lock);
            work.swap(g_queue);
        }
        for (const std::string& line : work) {
            if (line.compare(0, 4, "set ") == 0) {
                const int i = std::atoi(line.c_str() + 4);
                if (i < 1 || i >= kCount) continue;
#if defined(PTC_REMASTERED)
                const char* name = name_of(i);
                bool on = false;
                if (get(stats, name, &on) && on) continue;
                const bool ok = set(stats, name);
                say("log %s unlocked on Steam's %s%s", name, kGameName, ok ? "" : " (Steam refused it)");
#else
                char name[8];
                std::snprintf(name, sizeof(name), "ACH_%02d", i);
                bool on = false;
                if (get(stats, name, &on) && on) continue;
                const bool ok = set(stats, name);
                say("log %s unlocked on Steam's Dark Souls%s", name, ok ? "" : " (Steam refused it)");
#endif
                dirty = dirty || ok;
            } else if (line == "store" && dirty) {
                store_now();
            }
        }
        if (g_input_closed || WaitForSingleObject(parent, 0) == WAIT_OBJECT_0) break;
        Sleep(100);
    }
    if (dirty) store_now();
    for (int i = 0; i < 10; ++i) {
        run_callbacks();
        Sleep(100);
    }
    if (shutdown) shutdown();
    return 0;
}
