// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "crterror.h"

#include "hook.h"
#include "log.h"
#include "startlog.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>

#include <cstdint>
#include <cstdio>
#include <cwchar>

#pragma comment(lib, "dbghelp.lib")

// PTDE: the game's C runtime (linked into DARKSOULS.exe) reports its fatal errors in a box of its own, through
// _NMSG_WRITE: R6025 pure virtual function call, R6010 abort() and the rest. None of them is an exception, so the crash
// handler sees nothing. On 2026-11-02 a seventh player's game stopped at one a moment after arriving and left no trace.
// Remastered: DarkSoulsRemastered.exe uses the shared runtime (ucrtbase.dll through api-ms-win-crt-*, vcruntime140.dll)
// and has no _NMSG_WRITE; its errors go through the runtime's handlers instead: a pure virtual call
// (_set_purecall_handler), abort() (SIGABRT, signal) and an invalid parameter (_set_invalid_parameter_handler). Each
// is set in the game's runtime (ucrtbase.dll's, not this DLL's static one) and hands on to the handler it replaced.
// Before that, once: the error, the return addresses on the stack (the game's as DarkSoulsRemastered+RVA, ours as
// dinput8+offset), and a minidump next to the game (DSR-Coop-runtime-error.dmp).

namespace coop::crterror {

namespace {

using PurecallHandler = void(__cdecl*)();
using InvalidParameterHandler = void(__cdecl*)(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t);
using SignalHandler = void(__cdecl*)(int);
using SetPurecallFn = PurecallHandler(__cdecl*)(PurecallHandler);
using SetInvalidParameterFn = InvalidParameterHandler(__cdecl*)(InvalidParameterHandler);
using SignalFn = SignalHandler(__cdecl*)(int, SignalHandler);
constexpr int kSigAbrt = 22;                                              // SIGABRT
const SignalHandler kSigDfl = nullptr;                                    // SIG_DFL
const SignalHandler kSigIgn = reinterpret_cast<SignalHandler>(1);         // SIG_IGN
const SignalHandler kSigErr = reinterpret_cast<SignalHandler>(-1);        // SIG_ERR

PurecallHandler g_old_purecall = nullptr;
InvalidParameterHandler g_old_invalid = nullptr;
SignalHandler g_old_abort = nullptr;
volatile LONG g_reported = 0;

struct Range {
    uintptr_t lo, hi;
};
Range g_exe[16] = {};  // the game's executable sections (the code and Arxan's)
int g_exe_count = 0;
uintptr_t g_exe_base = 0;
Range g_dll[4] = {};  // ours
int g_dll_count = 0;
uintptr_t g_dll_base = 0;

int code_ranges(HMODULE m, Range* out, int max) {
    const auto base = reinterpret_cast<uintptr_t>(m);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    int n = 0;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections && n < max; ++i, ++s) {
        if (s->Characteristics & IMAGE_SCN_MEM_EXECUTE) {
            out[n].lo = base + s->VirtualAddress;
            out[n].hi = out[n].lo + s->Misc.VirtualSize;
            ++n;
        }
    }
    return n;
}

bool inside(const Range* r, int n, uintptr_t v) {
    for (int i = 0; i < n; ++i) {
        if (v >= r[i].lo + 7 && v < r[i].hi) return true;
    }
    return false;
}

// `ret` follows a call instruction (x64): E8 rel32; FF /2 through a register or memory, a REX prefix before it changing
// nothing here.
bool after_call(uintptr_t ret) {
    const auto* p = reinterpret_cast<const uint8_t*>(ret);
    if (p[-5] == 0xE8) return true;
    if (p[-6] == 0xFF && p[-5] == 0x15) return true;                                     // call [rip+d32]
    if (p[-2] == 0xFF && (p[-1] & 0xF8) == 0xD0) return true;                            // call reg
    if (p[-2] == 0xFF && (p[-1] & 0xF8) == 0x10 && (p[-1] & 7) != 4 && (p[-1] & 7) != 5) return true;  // call [reg]
    if (p[-3] == 0xFF && (p[-2] & 0xF8) == 0x50 && (p[-2] & 7) != 4) return true;       // call [reg+d8]
    if (p[-6] == 0xFF && (p[-5] & 0xF8) == 0x90 && (p[-5] & 7) != 4) return true;       // call [reg+d32]
    if (p[-4] == 0xFF && p[-3] == 0x54) return true;                                     // call [sib+d8]
    if (p[-7] == 0xFF && p[-6] == 0x94) return true;                                     // call [sib+d32]
    if (p[-3] == 0xFF && p[-2] == 0x14) return true;                                     // call [sib]
    return false;
}

void report(const char* what) {
    LOG_ERROR("CRASH: the game's C runtime error: %s", what);
    // The stack, from here to its base.
    const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    uintptr_t at = reinterpret_cast<uintptr_t>(&what);
    const uintptr_t top = reinterpret_cast<uintptr_t>(tib->StackBase);
    char line[1024];
    int len = 0, shown = 0;
    for (; at + 8 <= top && shown < 48; at += 8) {
        const uintptr_t v = *reinterpret_cast<const uintptr_t*>(at);
        const bool exe = inside(g_exe, g_exe_count, v);
        const bool dll = !exe && inside(g_dll, g_dll_count, v);
        if ((!exe && !dll) || !after_call(v)) continue;
        if (exe) {
            len += std::snprintf(line + len, sizeof(line) - len, " DarkSoulsRemastered+%llX",
                                 static_cast<unsigned long long>(v - g_exe_base));
        } else {
            len += std::snprintf(line + len, sizeof(line) - len, " dinput8+%llX",
                                 static_cast<unsigned long long>(v - g_dll_base));
        }
        ++shown;
        if (len > 900 || shown % 8 == 0) {
            LOG_ERROR("CRASH: return addresses on the stack:%s", line);
            len = 0;
        }
    }
    if (len) LOG_ERROR("CRASH: return addresses on the stack:%s", line);
    // The minidump.
    wchar_t path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t* slash = n ? std::wcsrchr(path, L'\\') : nullptr;
    if (!slash) return;
    wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"DSR-Coop-runtime-error.dmp");
    const HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        LOG_ERROR("CRASH: the runtime error's minidump could not be written");
        return;
    }
    CONTEXT ctx{};
    RtlCaptureContext(&ctx);
    EXCEPTION_RECORD rec{};
    rec.ExceptionCode = 0xE0436F00u;  // ours: "Co"
    rec.ExceptionAddress = reinterpret_cast<void*>(ctx.Rip);
    EXCEPTION_POINTERS ep{&rec, &ctx};
    MINIDUMP_EXCEPTION_INFORMATION mei{GetCurrentThreadId(), &ep, FALSE};
    const BOOL ok = MiniDumpWriteDump(
        GetCurrentProcess(), GetCurrentProcessId(), file,
        static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory), &mei, nullptr,
        nullptr);
    CloseHandle(file);
    LOG_ERROR("CRASH: the runtime error's minidump %s (DSR-Coop-runtime-error.dmp next to the game)",
              ok ? "was written" : "could not be written");
}

void report_once(const char* what) {
    if (InterlockedExchange(&g_reported, 1) != 0) return;
    __try {
        report(what);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG_ERROR("CRASH: the runtime error (%s) could not be described further", what);
    }
}

void __cdecl on_purecall() {
    report_once("R6025 pure virtual function call");
    if (g_old_purecall) g_old_purecall();
    // With no handler before ours the runtime aborts, as it would have.
}

void __cdecl on_abort(int sig) {
    report_once("R6010 abort() has been called");
    if (g_old_abort != kSigDfl && g_old_abort != kSigIgn && g_old_abort != kSigErr) g_old_abort(sig);
}

void __cdecl on_invalid_parameter(const wchar_t* expr, const wchar_t* func, const wchar_t* file, unsigned line,
                                  uintptr_t reserved) {
    report_once("invalid parameter passed to a C runtime function");
    if (g_old_invalid) g_old_invalid(expr, func, file, line, reserved);
}

}  // namespace

void install() {
    const HMODULE exe = GetModuleHandleW(nullptr);
    g_exe_base = reinterpret_cast<uintptr_t>(exe);
    g_exe_count = code_ranges(exe, g_exe, 16);
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&install), &self)) {
        g_dll_count = code_ranges(self, g_dll, 4);
        g_dll_base = reinterpret_cast<uintptr_t>(self);
    }
    // The game's runtime: ucrtbase.dll (the api-ms-win-crt-* names forward to it).
    const HMODULE ucrt = GetModuleHandleW(L"ucrtbase.dll");
    const auto set_purecall =
        ucrt ? reinterpret_cast<SetPurecallFn>(GetProcAddress(ucrt, "_set_purecall_handler")) : nullptr;
    const auto set_invalid =
        ucrt ? reinterpret_cast<SetInvalidParameterFn>(GetProcAddress(ucrt, "_set_invalid_parameter_handler")) : nullptr;
    const auto set_signal = ucrt ? reinterpret_cast<SignalFn>(GetProcAddress(ucrt, "signal")) : nullptr;
    if (!set_purecall || !set_invalid || !set_signal) {
        coop::startlog::error("[coop] The game's C runtime (ucrtbase.dll) has not the expected handlers (its errors not logged)");
        return;
    }
    g_old_purecall = set_purecall(&on_purecall);
    g_old_invalid = set_invalid(&on_invalid_parameter);
    g_old_abort = set_signal(kSigAbrt, &on_abort);
}

}  // namespace coop::crterror
