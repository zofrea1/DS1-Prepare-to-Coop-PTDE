// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "logupload.h"

#include "arxan.h"
#include "log.h"
#include "version.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>

#pragma comment(lib, "winhttp.lib")

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace coop::logupload {

namespace {

constexpr wchar_t kLogName[] = L"DSR-FPS-Unlock.log";  // PTDE PTDE-FPS-Unlock.log
constexpr wchar_t kPrevName[] = L"DSR-FPS-Unlock.log.prev";  // the FPS Unlock's log_init keeps the last run's
// The start of the last log sent at a close (its first line's time), so that each log is sent once.
constexpr wchar_t kSentName[] = L"DSR-Coop-Log-Sent.txt";  // PTDE PTDE-Coop-Log-Sent.txt
// A last run's log not sent when it closed is moved out of log_init's way at the start, before anything is sent, as
// DSR-Coop-Unsent-<stamp>.log, and deleted once it is sent: log_init replaces the .prev at every start, so a run that
// died while its start was still sending the one before (a crash loop at startup) lost that log. The newest few kept.
constexpr wchar_t kUnsentPrefix[] = L"DSR-Coop-Unsent-";  // PTDE PTDE-Coop-Unsent-
// Remastered: the game is named in what goes up, so that the server tells the two games' logs apart: its folder is
// <UploadLogsName or the PC's name>-DSR (PTDE's is the name alone), and the upload's User-Agent says Remastered. The
// file names keep PTDE's form (<stamp>[-n].log), which the server's name check takes.
constexpr wchar_t kFolderSuffix[] = L"-DSR";
constexpr char kGame[] = "Remastered";
constexpr size_t kUnsentKept = 5;
constexpr DWORD kMaxBytes = 31u << 20;  // the drop takes up to 32 MiB a file: of a longer log, its end
constexpr DWORD kTimeoutMs = 5000;
constexpr DWORD kExitWaitMs = 12000;    // the game's close waits this long for it at most
// The start of the line install() writes into the log of every run that has uploads on (UploadLogs and an http(s)
// UploadLogsTo), worded so since 1.5.0, a crashed or killed run's included. Only a log with it is ever sent: an earlier
// run's log is that run's own business when its uploads were off (the FPS Unlock alone, UploadLogs off).
#define LOG_UPLOAD_ON_LINE "[coop] Log upload: on: this log goes to "
constexpr DWORD kOnLineScan = 256u << 10;  // the line comes within the log's first ~10 KB: read up to it, this at most

std::wstring g_dir;   // our DLL's folder, with its backslash
std::wstring g_to;    // UploadLogsTo
std::wstring g_name;  // the folder there: UploadLogsName, else the PC's name (and kFolderSuffix)
volatile LONG g_exit_sent = 0;
// Remastered: the game links the CRT as a DLL (api-ms-win-crt-runtime), so its close goes through its import of
// exit (0x137F57, after the game's loop, and four more calls; PTDE's static CRT called KERNEL32!ExitProcess from
// the game's own code), and ExitProcess is not among the game's imports at all. exit and _exit are watched in its
// place (so the log goes before the CRT's exit handlers run, where PTDE's went after them); TerminateProcess is the
// game's KERNEL32 import, as on PTDE.
using ExitFn = void(__cdecl*)(int);
using TerminateProcessFn = BOOL(WINAPI*)(HANDLE, UINT);
ExitFn g_exit = nullptr;
ExitFn g_exit_now = nullptr;
TerminateProcessFn g_terminate_process = nullptr;

std::wstring widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    std::wstring out(s.size(), L'\0');
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0],
                                      static_cast<int>(out.size()));
    out.resize(n > 0 ? n : 0);
    return out;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return std::string();
    std::string out(w.size() * 3, '\0');
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &out[0],
                                      static_cast<int>(out.size()), nullptr, nullptr);
    out.resize(n > 0 ? n : 0);
    return out;
}

// A folder name the drop takes: letters, digits, - and _, 40 at most (Remastered: 36, kFolderSuffix after it).
std::wstring folder_name(const std::wstring& in) {
    std::wstring out;
    for (wchar_t c : in) {
        if (out.size() >= 40 - (sizeof(kFolderSuffix) / sizeof(wchar_t) - 1)) break;
        const bool ok = (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'-' ||
                        c == L'_';
        out += ok ? c : L'_';
    }
    return out;
}

// Up to `max` bytes of the file: its start (`tail` false) or its end.
bool read_file(const std::wstring& path, std::vector<char>* out, DWORD max, bool tail) {
    out->clear();
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(f, &size) != 0;
    if (ok) {
        const LONGLONG want = size.QuadPart > static_cast<LONGLONG>(max) ? static_cast<LONGLONG>(max) : size.QuadPart;
        if (tail && size.QuadPart > want) {
            LARGE_INTEGER at{};
            at.QuadPart = size.QuadPart - want;
            SetFilePointerEx(f, at, nullptr, FILE_BEGIN);
        }
        out->resize(static_cast<size_t>(want));
        DWORD got = 0;
        if (want > 0) ok = ReadFile(f, out->data(), static_cast<DWORD>(want), &got, nullptr) != 0;
        out->resize(ok ? got : 0);
    }
    CloseHandle(f);
    return ok;
}

// The time a log was started, from its first line ("[2026-11-05 18:33:12.123] ..."), as 2026-11-05_18-33-12; empty
// when the file is not there or not a log of ours.
std::wstring stamp_of(const std::wstring& path) {
    std::vector<char> head;
    if (!read_file(path, &head, 32, false) || head.size() < 21 || head[0] != '[') return std::wstring();
    const char* p = head.data() + 1;  // YYYY-MM-DD HH:MM:SS
    for (int i = 0; i < 19; ++i) {
        const char want = i == 4 || i == 7 ? '-' : i == 10 ? ' ' : i == 13 || i == 16 ? ':' : 0;
        if (want ? p[i] != want : (p[i] < '0' || p[i] > '9')) return std::wstring();
    }
    std::string s(p, 19);
    s[10] = '_';
    s[13] = '-';
    s[16] = '-';
    return widen(s);
}

std::wstring sent_stamp() {
    std::vector<char> v;
    if (!read_file(g_dir + kSentName, &v, 64, false)) return std::wstring();
    std::string s(v.begin(), v.end());
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return widen(s);
}

void record_sent(const std::wstring& stamp) {
    HANDLE f = CreateFileW((g_dir + kSentName).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    const std::string s = narrow(stamp) + "\n";
    DWORD wrote = 0;
    WriteFile(f, s.data(), static_cast<DWORD>(s.size()), &wrote, nullptr);
    CloseHandle(f);
}

std::string base64(const std::string& in) {
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        const uint32_t v = static_cast<uint8_t>(in[i]) << 16 | static_cast<uint8_t>(in[i + 1]) << 8 |
                           static_cast<uint8_t>(in[i + 2]);
        out += t[v >> 18 & 63];
        out += t[v >> 12 & 63];
        out += t[v >> 6 & 63];
        out += t[v & 63];
    }
    if (i + 1 == in.size()) {
        const uint32_t v = static_cast<uint8_t>(in[i]) << 16;
        out += t[v >> 18 & 63];
        out += t[v >> 12 & 63];
        out += "==";
    } else if (i + 2 == in.size()) {
        const uint32_t v = static_cast<uint8_t>(in[i]) << 16 | static_cast<uint8_t>(in[i + 1]) << 8;
        out += t[v >> 18 & 63];
        out += t[v >> 12 & 63];
        out += t[v >> 6 & 63];
        out += '=';
    }
    return out;
}

struct Target {
    std::wstring host, user, password, path;
    INTERNET_PORT port = 0;
    bool https = false;
};

bool crack(const std::wstring& url, Target* t) {
    wchar_t host[256] = {}, user[128] = {}, pass[128] = {}, path[1024] = {};
    URL_COMPONENTS u{};
    u.dwStructSize = sizeof(u);
    u.lpszHostName = host;
    u.dwHostNameLength = 256;
    u.lpszUserName = user;
    u.dwUserNameLength = 128;
    u.lpszPassword = pass;
    u.dwPasswordLength = 128;
    u.lpszUrlPath = path;
    u.dwUrlPathLength = 1024;
    if (!WinHttpCrackUrl(url.c_str(), 0, ICU_DECODE, &u) || !host[0]) return false;
    if (u.nScheme != INTERNET_SCHEME_HTTPS && u.nScheme != INTERNET_SCHEME_HTTP) return false;
    t->host = host;
    t->user = user;
    t->password = pass;
    t->path = path;
    if (t->path.empty() || t->path.back() != L'/') t->path += L'/';
    t->port = u.nPort;
    t->https = u.nScheme == INTERNET_SCHEME_HTTPS;
    return true;
}

// The log at `path` to <UploadLogsTo>/<name>/<stamp>.log. The HTTP status (201: there), or 0 with `why`.
int send(const std::wstring& path, const std::wstring& stamp, std::string* why) {
    Target t;
    if (!crack(g_to, &t)) {
        *why = "UploadLogsTo is not an http(s) address";
        return 0;
    }
    std::vector<char> body;
    if (!read_file(path, &body, kMaxBytes, true) || body.empty()) {
        *why = "the log could not be read";
        return 0;
    }
    const std::wstring object = t.path + g_name + L"/" + stamp + L".log";
    const std::wstring agent =
        widen(std::string("PrepareToCoop-LogUpload/" PREPARE_TO_COOP_VERSION " (") + kGame + ")");
    HINTERNET session = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        *why = "WinHttpOpen " + std::to_string(GetLastError());
        return 0;
    }
    WinHttpSetTimeouts(session, kTimeoutMs, kTimeoutMs, kTimeoutMs * 2, kTimeoutMs * 2);
    int status = 0;
    HINTERNET connect = WinHttpConnect(session, t.host.c_str(), t.port, 0);
    HINTERNET request = connect ? WinHttpOpenRequest(connect, L"PUT", object.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                     WINHTTP_DEFAULT_ACCEPT_TYPES, t.https ? WINHTTP_FLAG_SECURE : 0)
                                : nullptr;
    if (!request) {
        *why = "connect " + std::to_string(GetLastError());
    } else {
        std::wstring headers = L"Content-Type: text/plain; charset=utf-8\r\n";
        if (!t.user.empty()) {
            headers += L"Authorization: Basic " + widen(base64(narrow(t.user) + ":" + narrow(t.password))) + L"\r\n";
        }
        const DWORD n = static_cast<DWORD>(body.size());
        if (!WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1), body.data(), n, n, 0) ||
            !WinHttpReceiveResponse(request, nullptr)) {
            *why = "send " + std::to_string(GetLastError());
        } else {
            DWORD code = 0, size = sizeof(code);
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX);
            status = static_cast<int>(code);
            if (status != 201 && status != 200) *why = "the server refused it";
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return status;
}

// Sends the log at `path` as <stamp>.log; `what` says which, for our own log. The HTTP status (0: no answer).
int send_logged(const std::wstring& path, const std::wstring& stamp, const char* what) {
    std::string why;
    const int status = send(path, stamp, &why);
    const bool sent = status == 201 || status == 200;
    LOG_INFO("[coop] Log upload: %s %s as %s/%s.log (%d%s%s)", what, sent ? "sent" : "NOT sent", narrow(g_name).c_str(),
             narrow(stamp).c_str(), status, why.empty() ? "" : ", ", why.c_str());
    return status;
}

// Whether the log at `path` has the line of a run with uploads on (LOG_UPLOAD_ON_LINE): read from its start, in steps,
// as far as the line.
bool uploads_were_on(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    static constexpr char kLine[] = LOG_UPLOAD_ON_LINE;
    constexpr size_t kLen = sizeof(kLine) - 1;
    std::string text;
    std::vector<char> chunk(16u << 10);
    bool on = false;
    while (!on && text.size() < kOnLineScan) {
        DWORD got = 0;
        if (!ReadFile(f, chunk.data(), static_cast<DWORD>(chunk.size()), &got, nullptr) || got == 0) break;
        // From where a line that began in the part read before could end in this one.
        const size_t from = text.size() >= kLen ? text.size() - kLen + 1 : 0;
        text.append(chunk.data(), got);
        on = text.find(kLine, from) != std::string::npos;
    }
    CloseHandle(f);
    return on;
}

// Sends the log at `path` unless it was sent already, and records it once sent.
void send_once(const std::wstring& path, const char* what) {
    const std::wstring stamp = stamp_of(path);
    if (stamp.empty() || stamp == sent_stamp()) return;
    const int status = send_logged(path, stamp, what);
    if (status == 201 || status == 200) record_sent(stamp);
}

// The logs waiting to be sent (kUnsentPrefix), oldest first: their names hold their start, which sorts by time.
std::vector<std::wstring> unsent_logs() {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((g_dir + kUnsentPrefix + L"*.log").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

// The name the last run's log waits under: its start, with -2, -3 ... after it when a log of the same second waits
// already (the start is kept to the second, and that one is not to be replaced). It is also its name on the server.
std::wstring unsent_path(const std::wstring& stamp) {
    std::wstring to = g_dir + kUnsentPrefix + stamp + L".log";
    for (int n = 2; n < 100 && GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES; ++n) {
        to = g_dir + kUnsentPrefix + stamp + L"-" + std::to_wstring(n) + L".log";
    }
    return to;
}

// At the start, before any send: the last run's log, if that run had uploads on and it was not sent when it closed, is
// moved where the next start's log_init does not replace it; copied there when it cannot be moved (another program
// holding it open, as a virus scanner can), since left as the .prev it would be gone at the next start (Grok review
// 064550aa). A log without the line of uploads on is left as it is and never sent: whatever wrote it, its run did not
// opt in (xplay19 sent a run of the FPS Unlock alone, from before UploadLogs was turned on). The logs waiting already
// came from runs that had the line. Only the newest kUnsentKept wait.
void keep_unsent() {
    const std::wstring prev = g_dir + kPrevName;
    const std::wstring stamp = stamp_of(prev);
    const bool unsent = !stamp.empty() && stamp != sent_stamp();
    if (unsent && !uploads_were_on(prev)) {
        LOG_INFO("[coop] Log upload: the last run's log (%s) is not sent: uploads were off for that run",
                 narrow(stamp).c_str());
    } else if (unsent) {
        const std::wstring to = unsent_path(stamp);
        if (!MoveFileExW(prev.c_str(), to.c_str(), 0)) {
            const DWORD moved = GetLastError();
            if (CopyFileW(prev.c_str(), to.c_str(), TRUE)) {
                LOG_INFO("[coop] Log upload: the last run's log could not be moved aside (%lu): copied", moved);
            } else {
                LOG_INFO("[coop] Log upload: the last run's log could not be kept aside (move %lu, copy %lu): it is not "
                         "sent", moved, GetLastError());
            }
        }
    }
    std::vector<std::wstring> waiting = unsent_logs();
    for (size_t i = 0; i + kUnsentKept < waiting.size(); ++i) DeleteFileW((g_dir + waiting[i]).c_str());
}

DWORD WINAPI start_thread(void*) {
    const size_t prefix = std::wcslen(kUnsentPrefix);
    for (const std::wstring& name : unsent_logs()) {
        const std::wstring path = g_dir + name;
        // Its name without the prefix and the ".log": its start, and the -2 ... of a second log of that second.
        std::wstring stamp = name.substr(prefix, name.size() - prefix - 4);
        if (stamp.empty()) stamp = stamp_of(path);
        // No answer (no network, the server down): this one and the rest wait for the next start. One the server
        // answered and refused would be refused again, and is not kept.
        if (send_logged(path, stamp, "an earlier run's log (not sent when it closed)") == 0) {
            LOG_INFO("[coop] Log upload: the logs not sent yet wait for the next start");
            break;
        }
        DeleteFileW(path.c_str());
    }
    return 0;
}

DWORD WINAPI exit_thread(void* what) {
    send_once(g_dir + kLogName, static_cast<const char*>(what));
    return 0;
}

// On the game's way out, once: on a thread of its own, so that a slow or absent network holds the close kExitWaitMs at
// most.
void send_at_exit(const char* what) {
    if (InterlockedExchange(&g_exit_sent, 1) != 0) return;
    HANDLE t = CreateThread(nullptr, 0, exit_thread, const_cast<char*>(what), 0, nullptr);
    if (!t) return;
    WaitForSingleObject(t, kExitWaitMs);
    CloseHandle(t);
}

void __cdecl hk_exit(int code) {
    send_at_exit("this run's log (the game closed)");
    g_exit(code);
}

void __cdecl hk_exit_now(int code) {
    send_at_exit("this run's log (the game closed)");
    g_exit_now(code);
}

BOOL WINAPI hk_terminate_process(HANDLE process, UINT code) {
    if (process == GetCurrentProcess() || GetProcessId(process) == GetCurrentProcessId()) {
        send_at_exit("this run's log (the game ended itself)");
    }
    return g_terminate_process(process, code);
}

// The game's import of `dll`!`name` points at `hook` (the old target in `*orig`). Remastered: the import's DLL is a
// parameter (PTDE: KERNEL32 always); every import descriptor of that name is searched (the game has two for KERNEL32).
bool patch_import(const char* dll, const char* name, void* hook, void** orig) {
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return false;
    for (auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp) {
        if (_stricmp(reinterpret_cast<const char*>(base + imp->Name), dll) != 0 || !imp->OriginalFirstThunk) {
            continue;
        }
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->OriginalFirstThunk);
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            const auto* by_name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(by_name->Name), name) != 0) continue;
            DWORD old = 0;
            if (!VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), PAGE_READWRITE, &old)) return false;
            *orig = reinterpret_cast<void*>(slots->u1.Function);
            slots->u1.Function = reinterpret_cast<ULONG_PTR>(hook);
            VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), old, &old);
            return *orig != nullptr;
        }
    }
    return false;
}

}  // namespace

void install(const wchar_t* dll_path, bool on, const char* to, const char* name) {
    if (!on) {
        LOG_INFO("[coop] Log upload: off (UploadLogs)");
        return;
    }
    Target t;
    if (!to || !*to || !crack(widen(to), &t)) {
        LOG_INFO("[coop] Log upload: UploadLogs is on, but UploadLogsTo is %s: nothing is sent",
                 to && *to ? "not an http(s) address" : "empty");
        return;
    }
    g_to = widen(to);
    g_dir = dll_path;
    const size_t slash = g_dir.find_last_of(L"\\/");
    g_dir = slash == std::wstring::npos ? std::wstring() : g_dir.substr(0, slash + 1);
    std::wstring who = name && *name ? widen(name) : std::wstring();
    if (who.empty()) {
        wchar_t pc[MAX_COMPUTERNAME_LENGTH + 1] = {};
        DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
        if (GetComputerNameW(pc, &n)) who = pc;
    }
    g_name = folder_name(who);
    if (g_name.empty()) g_name = L"unnamed";
    g_name += kFolderSuffix;
    void* o = nullptr;
    bool exit_hook = false, term_hook = false;
    // Remastered: the game's imports are changed only with Arxan neutered (the co-op on this run): with Arxan on, the
    // game is left as the FPS Unlock alone leaves it, and the log goes at the next start.
    const bool may_patch = coop::arxan::neutered();
    if (may_patch) {
        constexpr char kCrt[] = "api-ms-win-crt-runtime-l1-1-0.dll";
        exit_hook = patch_import(kCrt, "exit", reinterpret_cast<void*>(&hk_exit), &o);
        if (exit_hook) g_exit = reinterpret_cast<ExitFn>(o);
        if (patch_import(kCrt, "_exit", reinterpret_cast<void*>(&hk_exit_now), &o)) {
            g_exit_now = reinterpret_cast<ExitFn>(o);
        }
        term_hook =
            patch_import("kernel32.dll", "TerminateProcess", reinterpret_cast<void*>(&hk_terminate_process), &o);
        if (term_hook) g_terminate_process = reinterpret_cast<TerminateProcessFn>(o);
    }
    // The address without its user and password, for the log.
    LOG_INFO(LOG_UPLOAD_ON_LINE "%s://%s%s%s/ when the game closes (its exit %s)",
             t.https ? "https" : "http", narrow(t.host).c_str(), narrow(t.path).c_str(), narrow(g_name).c_str(),
             exit_hook   ? "watched"
             : may_patch ? "NOT watched: it goes at the next start"
                         : "NOT watched, Arxan being on: it goes at the next start");
    keep_unsent();
    if (HANDLE h = CreateThread(nullptr, 0, start_thread, nullptr, 0, nullptr)) CloseHandle(h);
}

}  // namespace coop::logupload
