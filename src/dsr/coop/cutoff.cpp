// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "cutoff.h"

#include "hook.h"
#include "startlog.h"

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace coop::cutoff {

namespace {

const char* g_why = "";
std::atomic<int> g_lookups{0};
std::atomic<int> g_logins{0};

// ------------------------------------------------------------------ 2. name lookups
// Refused: any FromSoftware name, and the .invalid names (RFC 6761: never resolve) the login is pointed at below.
bool refused(const char* name) {
    if (!name) return false;
    char low[256];
    size_t n = 0;
    for (; name[n] && n + 1 < sizeof(low); ++n) {
        const char c = name[n];
        low[n] = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    low[n] = 0;
    if (std::strstr(low, "fromsoft")) return true;
    return n >= 8 && std::strcmp(low + n - 8, ".invalid") == 0;
}

bool refused(const wchar_t* name) {
    if (!name) return false;
    char narrow[256];
    size_t n = 0;
    for (; name[n] && n + 1 < sizeof(narrow); ++n) narrow[n] = name[n] < 0x80 ? static_cast<char>(name[n]) : '?';
    narrow[n] = 0;
    return refused(narrow);
}

void note_lookup(const char* api, const char* name) {
    const int n = ++g_lookups;
    if (n <= 200 || n % 100 == 0) {
        startlog::info("[coop] FromSoftware server cut-off: refused the name lookup of %s (%s; %d refused so far)", name,
                       api, n);
    }
}

void note_lookup(const char* api, const wchar_t* name) {
    char narrow[256];
    WideCharToMultiByte(CP_UTF8, 0, name, -1, narrow, sizeof(narrow), nullptr, nullptr);
    note_lookup(api, narrow);
}

using GetAddrInfoAFn = INT(WSAAPI*)(PCSTR, PCSTR, const ADDRINFOA*, PADDRINFOA*);
using GetAddrInfoWFn = INT(WSAAPI*)(PCWSTR, PCWSTR, const ADDRINFOW*, PADDRINFOW*);
using GetAddrInfoExAFn = INT(WSAAPI*)(PCSTR, PCSTR, DWORD, LPGUID, const ADDRINFOEXA*, PADDRINFOEXA*, timeval*,
                                      LPOVERLAPPED, LPLOOKUPSERVICE_COMPLETION_ROUTINE, LPHANDLE);
using GetAddrInfoExWFn = INT(WSAAPI*)(PCWSTR, PCWSTR, DWORD, LPGUID, const ADDRINFOEXW*, PADDRINFOEXW*, timeval*,
                                      LPOVERLAPPED, LPLOOKUPSERVICE_COMPLETION_ROUTINE, LPHANDLE);
using GetHostByNameFn = hostent*(WSAAPI*)(const char*);
GetAddrInfoAFn g_getaddrinfo = nullptr;
GetAddrInfoWFn g_getaddrinfo_w = nullptr;
GetAddrInfoExAFn g_getaddrinfo_ex_a = nullptr;
GetAddrInfoExWFn g_getaddrinfo_ex_w = nullptr;
GetHostByNameFn g_gethostbyname = nullptr;

INT WSAAPI hk_getaddrinfo(PCSTR node, PCSTR service, const ADDRINFOA* hints, PADDRINFOA* result) {
    if (refused(node)) {
        note_lookup("getaddrinfo", node);
        if (result) *result = nullptr;
        WSASetLastError(WSAHOST_NOT_FOUND);
        return WSAHOST_NOT_FOUND;
    }
    return g_getaddrinfo(node, service, hints, result);
}

INT WSAAPI hk_getaddrinfo_w(PCWSTR node, PCWSTR service, const ADDRINFOW* hints, PADDRINFOW* result) {
    if (refused(node)) {
        note_lookup("GetAddrInfoW", node);
        if (result) *result = nullptr;
        WSASetLastError(WSAHOST_NOT_FOUND);
        return WSAHOST_NOT_FOUND;
    }
    return g_getaddrinfo_w(node, service, hints, result);
}

INT WSAAPI hk_getaddrinfo_ex_a(PCSTR name, PCSTR service, DWORD ns, LPGUID id, const ADDRINFOEXA* hints,
                               PADDRINFOEXA* result, timeval* timeout, LPOVERLAPPED ov,
                               LPLOOKUPSERVICE_COMPLETION_ROUTINE done, LPHANDLE handle) {
    if (refused(name)) {
        note_lookup("GetAddrInfoExA", name);
        if (result) *result = nullptr;
        WSASetLastError(WSAHOST_NOT_FOUND);
        return WSAHOST_NOT_FOUND;
    }
    return g_getaddrinfo_ex_a(name, service, ns, id, hints, result, timeout, ov, done, handle);
}

INT WSAAPI hk_getaddrinfo_ex_w(PCWSTR name, PCWSTR service, DWORD ns, LPGUID id, const ADDRINFOEXW* hints,
                               PADDRINFOEXW* result, timeval* timeout, LPOVERLAPPED ov,
                               LPLOOKUPSERVICE_COMPLETION_ROUTINE done, LPHANDLE handle) {
    if (refused(name)) {
        note_lookup("GetAddrInfoExW", name);
        if (result) *result = nullptr;
        WSASetLastError(WSAHOST_NOT_FOUND);
        return WSAHOST_NOT_FOUND;
    }
    return g_getaddrinfo_ex_w(name, service, ns, id, hints, result, timeout, ov, done, handle);
}

hostent* WSAAPI hk_gethostbyname(const char* name) {
    if (refused(name)) {
        note_lookup("gethostbyname", name);
        WSASetLastError(WSAHOST_NOT_FOUND);
        return nullptr;
    }
    return g_gethostbyname(name);
}

template <typename Fn>
bool hook_export(HMODULE dll, const char* name, void* hook, Fn* original) {
    const auto at = reinterpret_cast<uintptr_t>(GetProcAddress(dll, name));
    if (!at) {
        g_why = "a name lookup function of ws2_32.dll was not found";
        return false;
    }
    // System code: its bytes differ between Windows builds, so none are expected; SafetyHook decodes the instructions
    // it moves and refuses what it cannot move.
    void* trampoline = detour_abs(at, nullptr, 0, hook);
    if (!trampoline) {
        static char why[200];
        std::snprintf(why, sizeof(why), "ws2_32.dll's %s could not be hooked (%s)", name, last_error());
        g_why = why;
        return false;
    }
    *original = reinterpret_cast<Fn>(trampoline);
    return true;
}

// ------------------------------------------------------------------ 3./4. the game's login
// The login request (0x7FE2C0) asks 0x7F67C0(this, std::string* out) for its server's address: the plain one,
// "tcp://fhd-steam-prod.fromsoftware-game.net:10901" (0x7FEE40, string at 0x1403C18), or, with this+0x1CC set, one
// Arxan's encrypted code makes (0x7FBA00). It then connects (0x7FCC90). The replacement builds the string as 0x7FEE40
// does (empty std::string, then the game's assign 0x10DF50(str, text, length), so the game's allocator owns the text
// and frees it) with an address that cannot resolve: the login fails as with no network, and the game takes its own
// offline path.
constexpr uintptr_t kServerAddress = 0x7F67C0;
constexpr uintptr_t kLoginCall = 0x7FE327;  // call 0x7F67C0 in the login request 0x7FE2C0
constexpr uintptr_t kStringAssign = 0x10DF50;
constexpr uintptr_t kPlainAddress = 0x1403C18;
// push rbx ; sub rsp,30h ; cmp byte ptr [rcx+1CCh],0 ; mov rbx,rdx ; mov dword ptr [rsp+20h],0
const uint8_t kServerAddressHead[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x80, 0xB9, 0xCC, 0x01, 0x00, 0x00,
                                      0x00, 0x48, 0x8B, 0xDA, 0xC7, 0x44, 0x24, 0x20, 0x00, 0x00, 0x00, 0x00};
// mov [rsp+8],rbx ; mov [rsp+10h],rsi ; push rdi ; sub rsp,20h ; mov rdi,r8 ; mov rsi,rdx ; mov rbx,rcx
const uint8_t kAssignHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48,
                               0x83, 0xEC, 0x20, 0x49, 0x8B, 0xF8, 0x48, 0x8B, 0xF2, 0x48, 0x8B, 0xD9};
const char kPlainText[] = "tcp://fhd-steam-prod.fromsoftware-game.net:10901";
const char kBlocked[] = "tcp://fromsoftware-login-blocked.invalid:10901";

using AssignFn = void* (*)(void* str, const char* text, size_t length);

bool login_code_matches() {
    uint8_t call[5] = {};
    if (!read(image() + kLoginCall, call, sizeof(call)) || call[0] != 0xE8) return false;
    int32_t rel = 0;
    std::memcpy(&rel, call + 1, 4);
    if (kLoginCall + 5 + static_cast<intptr_t>(rel) != kServerAddress) return false;
    return bytes_match(kServerAddress, kServerAddressHead, sizeof(kServerAddressHead)) &&
           bytes_match(kStringAssign, kAssignHead, sizeof(kAssignHead)) &&
           bytes_match(kPlainAddress, kPlainText, sizeof(kPlainText));
}

void* hk_server_address(void* /*login*/, void* out) {
    const int n = ++g_logins;
    // std::string (MSVC): text or buffer +0, size +0x10, capacity +0x18; empty as 0x7FEE40 makes it.
    auto* s = static_cast<uint8_t*>(out);
    const uint64_t size = 0, capacity = 15;
    std::memcpy(s + 0x10, &size, 8);
    std::memcpy(s + 0x18, &capacity, 8);
    s[0] = 0;
    reinterpret_cast<AssignFn>(image() + kStringAssign)(out, kBlocked, sizeof(kBlocked) - 1);
    startlog::info("[coop] FromSoftware server cut-off: blocked the game's login to FromSoftware's server (attempt %d; "
                   "its address is now %s)", n, kBlocked);
    return out;
}

}  // namespace

bool install_before_neuter(uint32_t app_id) {
    g_why = "";
    // 1. Steam: before the game starts it (SteamAPI_Init in WinMain, after the entry point).
    if (app_id == 0 || app_id == 570940) {
        g_why = "SteamAppId must be another app than Dark Souls Remastered's own (480, Spacewar)";
        return false;
    }
    wchar_t id[16];
    _snwprintf_s(id, _TRUNCATE, L"%u", app_id);
    if (!SetEnvironmentVariableW(L"SteamAppId", id) || !SetEnvironmentVariableW(L"SteamGameId", id)) {
        g_why = "the Steam app id could not be set";
        return false;
    }
    wchar_t check[16] = {};
    GetEnvironmentVariableW(L"SteamAppId", check, 16);
    startlog::info("[coop] FromSoftware server cut-off: Steam app %ls (SteamAppId and SteamGameId)", check);
    // 2. Name lookups. ws2_32.dll is one of the game's imports, so it is loaded before this DLL starts.
    HMODULE ws2 = GetModuleHandleW(L"ws2_32.dll");
    if (!ws2) ws2 = LoadLibraryW(L"ws2_32.dll");
    if (!ws2) {
        g_why = "ws2_32.dll is not loaded";
        return false;
    }
    if (!hook_export(ws2, "getaddrinfo", reinterpret_cast<void*>(&hk_getaddrinfo), &g_getaddrinfo) ||
        !hook_export(ws2, "GetAddrInfoW", reinterpret_cast<void*>(&hk_getaddrinfo_w), &g_getaddrinfo_w) ||
        !hook_export(ws2, "GetAddrInfoExA", reinterpret_cast<void*>(&hk_getaddrinfo_ex_a), &g_getaddrinfo_ex_a) ||
        !hook_export(ws2, "GetAddrInfoExW", reinterpret_cast<void*>(&hk_getaddrinfo_ex_w), &g_getaddrinfo_ex_w) ||
        !hook_export(ws2, "gethostbyname", reinterpret_cast<void*>(&hk_gethostbyname), &g_gethostbyname)) {
        return false;
    }
    startlog::info("[coop] FromSoftware server cut-off: name lookups of FromSoftware's hosts are refused "
                   "(getaddrinfo, GetAddrInfoW, GetAddrInfoExA, GetAddrInfoExW, gethostbyname)");
    // 3. The game's login code, read only (Arxan is still on).
    if (!login_code_matches()) {
        g_why = "the game's login code (0x7F67C0) is not the expected one: this is not the 1.03.1 executable";
        return false;
    }
    startlog::info("[coop] FromSoftware server cut-off: the game's login code is the expected one (0x7F67C0)");
    return true;
}

bool install_after_neuter() {
    if (!detour(kServerAddress, kServerAddressHead, sizeof(kServerAddressHead),
                reinterpret_cast<void*>(&hk_server_address))) {
        static char why[200];
        std::snprintf(why, sizeof(why), "the game's login could not be blocked (0x7F67C0: %s)", last_error());
        g_why = why;
        return false;
    }
    startlog::info("[coop] FromSoftware server cut-off: the game's login is blocked in its code (0x7F67C0)");
    return true;
}

const char* why() { return g_why; }
int lookups_blocked() { return g_lookups.load(); }
int logins_blocked() { return g_logins.load(); }

}  // namespace coop::cutoff
