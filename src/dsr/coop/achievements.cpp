// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
// DARK SOULS: REMASTERED's Steam achievements while the game runs as Spacewar (app 480). Remastered port of
// src/coop/achievements.cpp (D25: PTDE's design).
//
// Prepare to Co-op runs the game as Spacewar (steam.cpp), so Steam answers the game's achievement calls with
// Spacewar's achievements and none of Remastered's unlock. The game unlocks by name (ISteamUserStats011, names
// ACHIEVEMENT_FRPG_ACHIEVEMENTS_00.._40 built at 0x1824B0; PTDE ACH_00..ACH_40 in the table 0x12DFFD0), but unlike
// PTDE's it first builds a list from Steam's own when the stats arrive (UserStatsReceived, 0x183060): GetNumAchievements
// (slot 14) and GetAchievementName (slot 15), each one's GetAchievement (slot 6); it unlocks (0x182DC0: SetAchievement,
// slot 7, and StoreStats, slot 10) only names in that list, not achieved there yet. Under Spacewar the list is
// Spacewar's, so the game would never call SetAchievement at all. Its own rule for _00 (all achievements) counts the
// list: 40 achieved unlocks it (0x183060, and 0x1832B0 on each UserAchievementStored); PTDE asked GetAchievement for
// ACH_01..ACH_40 after each unlock and counted a failed one as unlocked (0xF7FDC3). PTDE's ClearAchievement (debug
// reset 0xF7FBC0) has no Remastered twin.
//
// A helper process (PTC-Achievements.exe next to this DLL, src/helper/ptc_achievements.cpp built for x64) runs as
// Remastered (SteamAppId 570940), as Steam Achievement Manager does. The game's stats object (the one in its
// CSteamAPIContext; PTDE: steam_api's SteamUserStats()) gets a copy of its vtable where the list is ours (41 names),
// SetAchievement and StoreStats are also sent to the helper (as lines on its standard input), and GetAchievement
// answers from Remastered's own state (the helper's lines on its standard output). _00 is never taken from the game:
// the helper unlocks it itself once Steam says _01.._40 are all unlocked. With the list ours, the game's own unlock
// path runs unchanged.
#include "achievements.h"

#include "achievements_ipc.h"
#include "hook.h"
#include "log.h"
#include "steam.h"
#include "steam_abi.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace coop::achievements {
namespace {

constexpr int kSlots = 48;  // the interface has 43; the copy only needs to cover every slot the game calls

// The game's CSteamAPIContext: SteamInternal_ContextInit on its data at 0x1A25020 (as 0x183060 does), the stats object
// at +0x28 (PTDE: steam_api.dll's SteamUserStats()).
constexpr uintptr_t kSteamContext = 0x1A25020;
constexpr size_t kContextUserStats = 0x28;

// The API names the game's list gets from us.
char g_names[kCount][kNameSize];

void make_names() {
    for (int i = 0; i < kCount; ++i) achievement_name(g_names[i], kNameSize, i);
}

// The achievement's number for a name ACHIEVEMENT_FRPG_ACHIEVEMENTS_00.._40, else -1 (PTDE ACH_00..ACH_40).
int index_of(const char* name) {
    static const char kPrefix[] = "ACHIEVEMENT_FRPG_ACHIEVEMENTS_";
    constexpr size_t kLen = sizeof(kPrefix) - 1;
    if (!name || std::strncmp(name, kPrefix, kLen) != 0) return -1;
    const char* d = name + kLen;
    if (d[0] < '0' || d[0] > '9' || d[1] < '0' || d[1] > '9' || d[2] != '\0') return -1;
    const int i = (d[0] - '0') * 10 + (d[1] - '0');
    return i < kCount ? i : -1;
}

int count_bits(uint64_t m) {
    int n = 0;
    for (; m; m &= m - 1) ++n;
    return n;
}

// ---------------------------------------------------------------- the game's side
bool g_started = false;
HANDLE g_to_helper = nullptr;    // the helper's standard input (ours to write)
HANDLE g_from_helper = nullptr;  // the helper's standard output (ours to read)
HANDLE g_helper = nullptr;
std::mutex g_write_lock;
bool g_write_failed = false;
std::atomic<bool> g_ready{false};
std::atomic<uint64_t> g_mask{0};  // Remastered's unlocked achievements, bit = number
std::atomic<bool> g_request{false};  // ask Steam for the stats again (the game thread's tick does)
void* g_stats = nullptr;  // the game's stats object, once hooked

void* g_real_vt[kSlots] = {};
void* g_vt[kSlots] = {};

void send(const char* line) {
    std::lock_guard<std::mutex> lock(g_write_lock);
    if (!g_to_helper || g_write_failed) return;
    DWORD n = 0;
    if (!WriteFile(g_to_helper, line, static_cast<DWORD>(std::strlen(line)), &n, nullptr)) {
        g_write_failed = true;
        LOG_INFO("[coop] Achievements: the helper is gone (%lu); the game's unlocks stay with Spacewar", GetLastError());
    }
}

// Remastered: the game builds its list from these two (PTDE's game had its own table).
uint32_t hk_num(void* self) { return kCount; }

const char* hk_name(void* self, uint32_t i) {
    if (i < static_cast<uint32_t>(kCount)) return g_names[i];
    return reinterpret_cast<NameFn>(g_real_vt[kGetAchievementName])(self, i);
}

bool hk_get(void* self, const char* name, bool* achieved) {
    const int i = index_of(name);
    if (i >= 0 && g_ready.load()) {
        if (achieved) *achieved = ((g_mask.load() >> i) & 1) != 0;
        return true;
    }
    return reinterpret_cast<GetFn>(g_real_vt[kGetAchievement])(self, name, achieved);
}

bool hk_set(void* self, const char* name) {
    const int i = index_of(name);
    if (i >= 1) {
        const bool had = ((g_mask.load() >> i) & 1) != 0;
        LOG_INFO("[coop] Achievements: the game unlocks %s%s", name,
                 had ? " (Remastered has it already)" : g_ready.load() ? ": passed to Steam's DARK SOULS: REMASTERED"
                                                                        : ": passed on (the helper is not ready yet)");
        char line[32];
        std::snprintf(line, sizeof(line), "set %d\n", i);
        send(line);
    } else if (i == 0) {
        LOG_INFO("[coop] Achievements: the game claims %s (all achievements); Steam's own state decides it", name);
    }
    reinterpret_cast<SetFn>(g_real_vt[kSetAchievement])(self, name);
    return true;
}

bool hk_store(void* self) {
    send("store\n");
    return reinterpret_cast<StoreFn>(g_real_vt[kStoreStats])(self);
}

// The stats object the game uses, from its own context (null before Steam is up).
void* game_stats() {
    HMODULE api = GetModuleHandleW(kSteamApiDll);
    auto init = api ? reinterpret_cast<void* (*)(void*)>(GetProcAddress(api, "SteamInternal_ContextInit")) : nullptr;
    if (!init) return nullptr;
    const uintptr_t data = va(kSteamContext);
    uintptr_t ctx = 0, stats = 0;
    __try {
        ctx = reinterpret_cast<uintptr_t>(init(reinterpret_cast<void*>(data)));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    // The context sits in the data block, after its init function and counter.
    if (ctx < data || ctx >= data + 0x100 || !read_ptr(ctx + kContextUserStats, &stats)) return nullptr;
    return reinterpret_cast<void*>(stats);
}

// The game's stats object gets our vtable.
bool hook_stats() {
    void* stats = game_stats();
    if (!stats) return false;
    make_names();
    __try {
        void** vt = *reinterpret_cast<void***>(stats);
        if (vt == g_vt) return true;
        for (int i = 0; i < kSlots; ++i) g_real_vt[i] = g_vt[i] = vt[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    g_vt[kGetAchievement] = reinterpret_cast<void*>(&hk_get);
    g_vt[kSetAchievement] = reinterpret_cast<void*>(&hk_set);
    g_vt[kStoreStats] = reinterpret_cast<void*>(&hk_store);
    g_vt[kGetNumAchievements] = reinterpret_cast<void*>(&hk_num);
    g_vt[kGetAchievementName] = reinterpret_cast<void*>(&hk_name);
    InterlockedExchangePointer(reinterpret_cast<void* volatile*>(stats), reinterpret_cast<void*>(g_vt));
    g_stats = stats;
    return true;
}

// Remastered: the game builds its list when the stats arrive, which may have been before the vtable was ours, and
// learns which are achieved only then. Once the helper is ready, Steam is asked again (RequestCurrentStats, as the game
// asks it), and the game's UserStatsReceived handler lists ours with Remastered's state. It adds to its list rather
// than replacing it; a name is looked up by its first entry, so an earlier one of ours (achieved or not) still
// decides, and the helper skips an achievement Remastered has already.
void request_stats() {
    if (!g_stats) return;
    bool ok = false;
    __try {
        ok = reinterpret_cast<RequestFn>(g_real_vt[kRequestCurrentStats])(g_stats);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    LOG_INFO("[coop] Achievements: the game's achievement list asked for again%s", ok ? "" : " (Steam refused)");
}

DWORD WINAPI read_helper(void*) {
    std::string buf;
    char chunk[512];
    DWORD n = 0;
    while (ReadFile(g_from_helper, chunk, sizeof(chunk), &n, nullptr) && n) {
        buf.append(chunk, n);
        size_t eol;
        while ((eol = buf.find('\n')) != std::string::npos) {
            const std::string line = buf.substr(0, eol);
            buf.erase(0, eol + 1);
            if (line.compare(0, 6, "ready ") == 0 || line.compare(0, 6, "state ") == 0) {
                const uint64_t m = std::strtoull(line.c_str() + 6, nullptr, 16);
                const bool first = !g_ready.exchange(true);
                const uint64_t before = g_mask.exchange(m);
                if (first) {
                    LOG_INFO("[coop] Achievements: Steam's DARK SOULS: REMASTERED is ready (%d of %d unlocked); the "
                             "game's unlocks go there (SteamAchievements)", count_bits(m), kCount);
                    g_request = true;
                } else if (m != before) {
                    LOG_INFO("[coop] Achievements: Remastered now has %d of %d unlocked", count_bits(m), kCount);
                }
            } else if (line.compare(0, 4, "log ") == 0) {
                LOG_INFO("[coop] Achievements: %s", line.c_str() + 4);
            } else if (line.compare(0, 5, "fail ") == 0) {
                LOG_INFO("[coop] Achievements: the helper could not run as DARK SOULS: REMASTERED (%s); the game's "
                         "unlocks stay with Spacewar", line.c_str() + 5);
            }
        }
    }
    LOG_INFO("[coop] Achievements: the helper ended");
    g_ready = false;
    return 0;
}

// The environment with SteamAppId and SteamGameId set to Remastered (ours says Spacewar).
std::wstring helper_environment() {
    std::wstring env;
    if (wchar_t* block = GetEnvironmentStringsW()) {
        for (const wchar_t* p = block; *p; p += wcslen(p) + 1) {
            if (_wcsnicmp(p, L"SteamAppId=", 11) == 0 || _wcsnicmp(p, L"SteamGameId=", 12) == 0) continue;
            env.append(p);
            env.push_back(L'\0');
        }
        FreeEnvironmentStringsW(block);
    }
    env.append(L"SteamAppId=");
    env.append(kAppIdText);
    env.push_back(L'\0');
    env.append(L"SteamGameId=");
    env.append(kAppIdText);
    env.push_back(L'\0');
    env.push_back(L'\0');
    return env;
}

bool start_helper() {
    wchar_t dll[MAX_PATH] = {};
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&start_helper), &self) ||
        !GetModuleFileNameW(self, dll, MAX_PATH)) {
        return false;
    }
    // The helper is a file of its own next to this DLL (the release zip and the update scripts put it there).
    std::wstring exe(dll);
    const size_t slash = exe.find_last_of(L"\\/");
    exe = (slash == std::wstring::npos ? std::wstring() : exe.substr(0, slash + 1)) + kHelperExe;
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        LOG_INFO("[coop] Achievements: PTC-Achievements.exe is not next to dinput8.dll; Remastered's achievements stay "
                 "off (the game's unlocks stay with Spacewar)");
        return false;
    }
    std::wstring cmd = L"\"" + exe + L"\" " + std::to_wstring(GetCurrentProcessId());

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE in_read = nullptr, in_write = nullptr, out_read = nullptr, out_write = nullptr;
    if (!CreatePipe(&in_read, &in_write, &sa, 1 << 16)) return false;
    if (!CreatePipe(&out_read, &out_write, &sa, 1 << 16)) {
        CloseHandle(in_read);
        CloseHandle(in_write);
        return false;
    }
    SetHandleInformation(in_write, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);

    // Only the helper's two pipe ends are passed to it.
    HANDLE inherit[2] = {in_read, out_write};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::string attr_buf(size, '\0');
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(&attr_buf[0]);
    const bool have_list = InitializeProcThreadAttributeList(attrs, 1, 0, &size) &&
                           UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit,
                                                     sizeof(inherit), nullptr, nullptr);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = in_read;
    si.StartupInfo.hStdOutput = out_write;
    si.StartupInfo.hStdError = out_write;
    if (have_list) si.lpAttributeList = attrs;
    std::wstring env = helper_environment();
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT |
                                       (have_list ? EXTENDED_STARTUPINFO_PRESENT : 0),
                                   &env[0], nullptr, &si.StartupInfo, &pi);
    if (have_list) DeleteProcThreadAttributeList(attrs);
    CloseHandle(in_read);
    CloseHandle(out_write);
    if (!ok) {
        LOG_INFO("[coop] Achievements: the helper did not start (%lu)", GetLastError());
        CloseHandle(in_write);
        CloseHandle(out_read);
        return false;
    }
    CloseHandle(pi.hThread);
    g_helper = pi.hProcess;
    g_to_helper = in_write;
    g_from_helper = out_read;
    if (HANDLE t = CreateThread(nullptr, 0, read_helper, nullptr, 0, nullptr)) CloseHandle(t);
    LOG_INFO("[coop] Achievements: helper %lu started as DARK SOULS: REMASTERED (app %u) for the game's achievements",
             pi.dwProcessId, kDarkSouls);
    return true;
}

// ---------------------------------------------------------------- world events witnessed in a co-op session
// The map scripts award these with EMEVD 2003[28] (the award call at 0x7D148B in bank 2003's handler 0x7D0970 ->
// 0x1985D0; PTDE handler 0xBC21BF -> 0xF7F790) to the player whose game runs the event: the one who rang a bell (the
// lever is theirs), and for a boss whoever's game saw it die (a co-op guest's events run as the host's: rules.cpp
// hk_multiplay_test). A player elsewhere in the session got neither, though the event itself goes home with them
// (world::goes_home_witnessed). The user's rule (2026-11-26): everyone in a co-op session when it happens gets the
// achievement, wherever they stand. The flag is the award event's own: it comes on as the event ends, and rules.cpp
// share_event_end sends it to the others. Invaders keep the vanilla rule (session.cpp). Not here: Reach Anor Londo
// (33, 11500210), as every player takes the carry themselves; Reach Lordran (28) and the endings (1, 2), each player's
// own. The flags and numbers are the same on Remastered (same event scripts; number n is achievement n in both).
struct Witnessed {
    int flag;
    int achievement;
    const char* what;
};
constexpr Witnessed kWitnessed[] = {
    {11010700, 29, "the Undead Parish's bell rung"},  // m10_01
    {11400200, 30, "Quelaag's Domain's bell rung"},   // m14_00
    {11310001, 35, "Gravelord Nito defeated"},        // m13_01
    {11410001, 36, "the Bed of Chaos defeated"},      // m14_01
    {11600001, 37, "the Four Kings defeated"},        // m16_00
    {11700001, 38, "Seath the Scaleless defeated"},   // m17_00
    {11510900, 39, "Dark Sun Gwyndolin defeated"},    // m15_01
    {11100000, 40, "Crossbreed Priscilla defeated"},  // m11_00
};
// The trophy holder as the 2003[28] handler reads it (+8: the trophy manager; PTDE 0x0137CE14, +4).
constexpr uintptr_t kTrophyHolder = 0x1C6A970;
// (holder, number): queues the unlock (its worker thread 0x198E70 runs the unlock 0x182DC0). PTDE 0x00F7F790
// fastcall(ecx = number; stack: trophy manager), ret 4. Remastered reads the manager from the holder itself.
constexpr uintptr_t kAward = 0x1985D0;
using AwardFn = void (*)(uintptr_t, int);

const Witnessed* find_witnessed(int flag) {
    for (const Witnessed& w : kWitnessed) {
        if (w.flag == flag) return &w;
    }
    return nullptr;
}

bool call_award(int achievement, uintptr_t holder) {
    __try {
        reinterpret_cast<AwardFn>(va(kAward))(holder, achievement);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

bool witnessed_award(int flag) { return find_witnessed(flag) != nullptr; }

void witnessed(int flag, const char* from) {
    const Witnessed* w = find_witnessed(flag);
    if (!w) return;
    // mov rcx,[rcx+8] ; test rcx,rcx ; jnz (PTDE: push -1 ; push 0x10528E4)
    static const uint8_t kStart[9] = {0x48, 0x8B, 0x49, 0x08, 0x48, 0x85, 0xC9, 0x0F, 0x85};
    uintptr_t holder = 0, man = 0;
    if (!bytes_match(kAward, kStart, sizeof(kStart)) || !read_ptr(va(kTrophyHolder), &holder) || !holder ||
        !read_ptr(holder + 8, &man) || !man) {
        LOG_INFO("[coop] Achievements: %s in our session (word from %s), but the game's achievement award was not "
                 "found; not given", w->what, from);
        return;
    }
    const bool ok = call_award(w->achievement, holder);
    LOG_INFO("[coop] Achievements: %s in our session (word from %s): achievement %02d for us too%s", w->what, from,
             w->achievement, ok ? "" : " (the game's award call failed)");
}

void test(const char* line, char* reply, size_t size) {
    char what[8] = "";
    int i = -1;
    sscanf_s(line, "%*s %7s %d", what, static_cast<unsigned>(sizeof(what)), &i);
    if (std::strcmp(what, "witness") == 0) {
        if (!witnessed_award(i)) {
            std::snprintf(reply, size, "ach witness %d: not an award event's flag", i);
            return;
        }
        witnessed(i, "a test");
        std::snprintf(reply, size, "ach witness %d: done (see the log)", i);
        return;
    }
    void* stats = game_stats();
    if (!stats || i < 0 || i >= kCount) {
        std::snprintf(reply, size, "ach: usage ach get|set 0-40 (stats %p)", stats);
        return;
    }
    char name[kNameSize];
    achievement_name(name, sizeof(name), i);
    void** vt = *reinterpret_cast<void***>(stats);
    if (std::strcmp(what, "get") == 0) {
        bool on = false;
        const bool ok = reinterpret_cast<GetFn>(vt[kGetAchievement])(stats, name, &on);
        std::snprintf(reply, size, "ach get %s: %s %d (hooked %d, ready %d)", name, ok ? "ok" : "failed", on ? 1 : 0,
                      vt == g_vt ? 1 : 0, g_ready.load() ? 1 : 0);
    } else if (std::strcmp(what, "set") == 0) {
        if (!g_ready.load() || !((g_mask.load() >> i) & 1)) {
            std::snprintf(reply, size, "ach set %s: refused (only one Remastered already has)", name);
            return;
        }
        reinterpret_cast<SetFn>(vt[kSetAchievement])(stats, name);
        reinterpret_cast<StoreFn>(vt[kStoreStats])(stats);
        std::snprintf(reply, size, "ach set %s: sent (hooked %d)", name, vt == g_vt ? 1 : 0);
    }
}

void tick(bool enabled) {
    if (g_request.exchange(false)) request_stats();
    if (g_started || !enabled || !steam::ready()) return;
    g_started = true;
    if (steam::app_id() == kDarkSouls || steam::app_id() == 0) return;  // the game's own achievements work as they are
    if (!hook_stats()) {
        LOG_INFO("[coop] Achievements: the game's Steam stats object was not found; its unlocks stay with Spacewar");
        return;
    }
    start_helper();
}

}  // namespace coop::achievements
