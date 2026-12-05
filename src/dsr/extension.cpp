// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Prepare to Co-op Edition inside the Remastered FPS Unlock's dinput8.dll: the FPS Unlock calls these at fixed points of
// its own start-up (fps-unlock/src/dsr/extension.h). This file takes the place of its extension_none.cpp. The Remastered
// twin of src/extension.cpp.
//
// Order (Remastered's Arxan rules it):
//   DllMain (attach): the INI. PrepareToCoop = false: nothing else, and the DLL is the plain FPS Unlock (no dearxan, no
//     cut-off). true: the FromSoftware server cut-off's first part (cutoff.h: Steam app 480, FromSoftware's names
//     refused, the login code checked); only when all of it is in, dearxan is started. When it is not, Arxan stays
//     on, the co-op stays off, and the log and a message box say why.
//   dearxan's callback (the game's entry point): the login blocked in the game's code first, then the co-op's early
//     hooks (coop_install_early), then the FPS Unlock's own DllMain work (`early`); then the FPS Unlock's start-up
//     thread may patch (wait_patching).
//   The start-up thread (start): the log lines kept until now, then the co-op's hooks (coop_install). When those fail,
//     the co-op is off from there as for any refusal, with the same box; the early hooks' Steam calls pass through.
#include "extension.h"

#include "config.h"
#include "fpsu_buildcfg.h"
#include "remote.h"
#include "coop/arxan.h"
#include "coop/coop.h"
#include "coop/cutoff.h"
#include "coop/logupload.h"
#include "coop/overlay.h"
#include "coop/startlog.h"
#include "log.h"
#include "title.h"
#include "version.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace coop::spectate {
bool remote_ext(const char* line, char* reply, size_t size);  // spectate.cpp: the co-op's remote commands
}

namespace {

CoopConfig g_config;
bool g_loaded = false;
bool g_coop_mode = false;          // attach started dearxan (PrepareToCoop on and the cut-off's first part in)
volatile bool g_coop_on = false;   // the co-op may run: Arxan neutered, the cut-off complete, then coop_install done
std::string g_refusal;             // why the co-op is off although PrepareToCoop is on (for the message box)
HANDLE g_patch_ok = nullptr;       // set once the FPS Unlock may patch (dearxan's callback has finished)
void (*g_early)() = nullptr;

void load(HMODULE dll) {
    if (g_loaded) return;
    g_loaded = true;
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(dll, path, MAX_PATH);
    g_config = coop_config_load(path);
}

// Diagnostics (RemoteControl): "coopbox notice|panel|prompt [TEXT]" shows TEXT ('|' starts a new line) in the co-op's
// box, for checking the overlay's slots 4-6 without the feature that fills the box; no TEXT hides it. The FPS Unlock
// keeps one extension, so every other line goes on to the co-op's own (spectate.cpp registers it in coop_install:
// `kneeltest`, then stress's `coophost`, `coopjoin`, `npcs` ...); registering this one in its place had cut them off.
bool remote_command(const char* line, char* reply, size_t size) {
    if (std::strncmp(line, "coopbox ", 8) != 0) return coop::spectate::remote_ext(line, reply, size);
    std::string rest = line + 8;
    const size_t space = rest.find(' ');
    const std::string which = rest.substr(0, space);
    const std::string text = space == std::string::npos ? std::string() : rest.substr(space + 1);
    std::vector<std::wstring> lines;
    size_t at = 0;
    while (!text.empty() && at <= text.size()) {
        const size_t bar = text.find('|', at);
        const std::string part = text.substr(at, bar == std::string::npos ? std::string::npos : bar - at);
        lines.emplace_back(part.begin(), part.end());
        if (bar == std::string::npos) break;
        at = bar + 1;
    }
    if (which == "notice") {
        coop::overlay::set_notice(lines);
    } else if (which == "panel") {
        coop::overlay::set_lines(lines);
    } else if (which == "prompt") {
        coop::overlay::set_prompt(lines);
    } else {
        std::snprintf(reply, size, "coopbox: notice, panel or prompt");
        return true;
    }
    std::snprintf(reply, size, "coopbox %s: %zu line(s)", which.c_str(), lines.size());
    return true;
}

void refuse(const std::string& why) {
    g_refusal = why;
    coop::startlog::error("[coop] Prepare to Co-op is OFF: %s", why.c_str());
}

// dearxan's callback: the game's entry point, before its C runtime and WinMain.
void on_neutered(const coop::arxan::Status& s) {
    coop::startlog::info("[coop] Arxan: %s", coop::arxan::describe(s).c_str());
    if (!s.success) {
        refuse("dearxan could not neuter Arxan (" + coop::arxan::describe(s) +
               "). The co-op stays off; FromSoftware's servers stay cut off for this run.");
    } else if (!s.detected) {
        refuse("dearxan found no Arxan in this executable: it is not the 1.03.1 Steam build the co-op is made for.");
    } else if (!s.at_entry_point || (FPSU_DIAGNOSTICS && std::strcmp(g_config.test_refusal, "entry") == 0)) {
        // dearxan calls back at the game's entry point, holding it, when it is started before it (from DllMain, as
        // here); else on a thread of its own while the game may already run. The login block and the co-op's early
        // hooks must go in before the game's WinMain (RC review, platform suggestion 2), so none of them go in.
        // TestRefusal = entry (diagnostics builds) takes this path for the in-game test.
        refuse(std::string("dearxan's callback did not come at the game's entry point") +
               (s.at_entry_point ? " (TestRefusal = entry)" : "") +
               ", so the game may already be running. The co-op stays off; the name lookups of FromSoftware's servers "
               "stay refused.");
    } else if (!coop::cutoff::install_after_neuter()) {
        refuse(std::string("the FromSoftware server cut-off is incomplete: ") + coop::cutoff::why() +
               ". The co-op stays off; the name lookups of FromSoftware's servers stay refused.");
    } else {
        g_coop_on = true;
        coop_install_early(g_config);
    }
    if (g_early) g_early();
    SetEvent(g_patch_ok);
}

bool attach(HMODULE dll, void (*early)()) {
    load(dll);
    if (!g_config.enabled) return false;  // the plain FPS Unlock: it runs `early` itself
    g_early = early;
    if (!coop::cutoff::install_before_neuter(static_cast<uint32_t>(g_config.app_id))) {
        refuse(std::string("the FromSoftware server cut-off could not be put in place: ") + coop::cutoff::why() +
               ". Arxan is left as it is.");
        return false;  // Arxan stays on; the FPS Unlock works around it as on its own
    }
    g_patch_ok = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_patch_ok) {
        refuse("no event for the start-up order. Arxan is left as it is.");
        return false;
    }
    g_coop_mode = true;
    coop::startlog::info("[coop] Arxan: starting dearxan 0.5.8 (it calls back at the game's entry point)");
    coop::arxan::neuter(&on_neutered);
    return true;
}

bool wait_patching() {
    if (!g_coop_mode) return false;
    // The callback comes at the game's entry point, right after this DLL's DllMain; a minute is far more than it takes.
    if (WaitForSingleObject(g_patch_ok, 60000) != WAIT_OBJECT_0) {
        g_refusal = "dearxan's callback has not come after a minute: the FPS Unlock patches as with Arxan on";
        LOG_ERROR("[coop] %s", g_refusal.c_str());
        return false;
    }
    return coop::arxan::neutered();
}

DWORD WINAPI refusal_box(void*) {
    std::string text = "Prepare to Co-op is off for this run:\n\n" + g_refusal +
                       "\n\nThe game runs as with the FPS Unlock alone. See DSR-FPS-Unlock.log next to the game.";
    // MB_TOPMOST: the game's window comes up over a box from this thread and keeps the foreground, so without it the
    // box opened behind the game where the player never saw it (RC6 test, xa F1).
    MessageBoxA(nullptr, text.c_str(), "Prepare to Co-op Edition",
                MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
    return 0;
}

void start(HMODULE dll) {
    load(dll);
    coop::startlog::flush();
    CoopConfig run = g_config;
    run.enabled = g_coop_on;
    // The co-op's own install can still fail after its early hooks went in (the game's Steam imports, or the rules',
    // world's or summons' hooks; RC review, platform #4): the shell is then off as for any other refusal, so the box,
    // the launch step, the overlay, the title and the FPS Unlock's StartOffline are decided after it. The early Steam
    // hooks pass the game's calls straight on (steam::activate is never called).
    const std::string late = coop_install(run);
    if (!late.empty()) {
        g_coop_on = false;
        refuse(late);
    }
    if (g_config.enabled && !g_coop_on) {
        // The box on a thread of its own: the FPS Unlock's start-up goes on.
        if (HANDLE t = CreateThread(nullptr, 0, refusal_box, nullptr, 0, nullptr)) CloseHandle(t);
    }
    // D64: no login dialog at start-up (cutoff.h, 5).
    if (g_coop_on) coop::cutoff::install_launch_step();
    if (FPSU_DIAGNOSTICS && g_coop_on) remote_set_extension(&remote_command);
    title_install(g_coop_on);
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(dll, path, MAX_PATH);
    coop::logupload::install(path, g_config.upload_logs, g_config.upload_logs_to, g_config.upload_logs_name);
}

bool wants_present() { return g_config.enabled; }

// The player panel draws in the game's frame (coop/overlay.h).
void swap_chain_created(IDXGISwapChain* swap_chain) {
    if (!g_coop_on) return;
    coop::overlay::attach(swap_chain);
}

void present(IDXGISwapChain* swap_chain) {
    if (g_coop_on) coop::overlay::present(swap_chain);
}

// The co-op hooks the game's Steam imports itself only while it is on (coop_install_early). After a late install
// failure its import hooks stay in the slots but pass every call straight to Steam (steam.h, activate), so it does not
// handle them: false, as for any refusal.
bool hooks_steam_imports() { return g_coop_on; }

bool arxan_neutered() { return coop::arxan::neutered(); }

// The co-op plays online through its own sessions, with FromSoftware's servers cut off: the FPS Unlock's StartOffline
// leaves the launch setting alone.
bool runs_networking() { return g_coop_on; }

// D33: the input a co-op view hides from the game (coop_set_input_mask).
std::atomic<const DsrInputMask* (*)()> g_input_mask{nullptr};
const DsrInputMask* input_mask() {
    const auto fn = g_input_mask.load(std::memory_order_acquire);
    return fn && g_coop_on ? fn() : nullptr;
}

const DsrExtension kExtension = {"Prepare to Co-op Edition v" PREPARE_TO_COOP_VERSION " (Remastered)",
                                 &attach,
                                 &wait_patching,
                                 &start,
                                 &wants_present,
                                 &swap_chain_created,
                                 &present,
                                 &hooks_steam_imports,
                                 &arxan_neutered,
                                 &runs_networking,
                                 &input_mask};

}  // namespace

const DsrExtension* dsr_extension() { return &kExtension; }

void coop_set_input_mask(const DsrInputMask* (*fn)()) { g_input_mask.store(fn, std::memory_order_release); }
