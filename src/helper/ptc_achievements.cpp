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
    using InitFn = bool(__cdecl*)();
    using VoidFn = void(__cdecl*)();
    using GetIfaceFn = void*(__cdecl*)();
    auto init = reinterpret_cast<InitFn>(GetProcAddress(api, "SteamAPI_Init"));
    auto run_callbacks = reinterpret_cast<VoidFn>(GetProcAddress(api, "SteamAPI_RunCallbacks"));
    auto shutdown = reinterpret_cast<VoidFn>(GetProcAddress(api, "SteamAPI_Shutdown"));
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
    auto get = reinterpret_cast<GetFn>(vt[kGetAchievement]);
    auto set = reinterpret_cast<SetFn>(vt[kSetAchievement]);
    auto store = reinterpret_cast<StoreFn>(vt[kStoreStats]);
    request(stats);
    bool b = false;
    bool have = false;
    for (int i = 0; i < 300 && !have; ++i) {
        run_callbacks();
        have = get(stats, "ACH_01", &b);
        if (!have) Sleep(100);
    }
    if (!have) {
        say("fail Steam did not send Dark Souls' achievements in 30 s");
        if (shutdown) shutdown();
        return 1;
    }
    auto mask = [&]() {
        uint64_t m = 0;
        char name[8];
        for (int i = 0; i < kCount; ++i) {
            std::snprintf(name, sizeof(name), "ACH_%02d", i);
            bool on = false;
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
            set(stats, "ACH_00");
            say("log every achievement is unlocked: ACH_00 too");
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
                char name[8];
                std::snprintf(name, sizeof(name), "ACH_%02d", i);
                bool on = false;
                if (get(stats, name, &on) && on) continue;
                const bool ok = set(stats, name);
                say("log %s unlocked on Steam's Dark Souls%s", name, ok ? "" : " (Steam refused it)");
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
