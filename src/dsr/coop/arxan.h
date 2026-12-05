// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Remastered only (no PTDE twin): Arxan, the protection on DarkSoulsRemastered.exe, neutered with tremwil's dearxan
// (MIT OR Apache-2.0, third_party/dearxan; tools/fetch_dearxan.ps1 fetches its pinned library). Arxan's start-up stubs
// check the game's code before its entry point, and its guards later put patched code back; with it neutered, the
// co-op's hooks and the FPS Unlock's patches stay in. src/dsr/extension.cpp calls neuter() from DllMain, only with
// PrepareToCoop = true and once the FromSoftware server cut-off is in (cutoff.h).
//
// Every hook goes in from the callback or later, never before it: the callback runs at the game's entry point, after
// Arxan's own start-up stub has run and before the game's C runtime and WinMain (dearxan blocks the entry point until
// the callback returns), so the game has run none of its own code yet.

#include <string>

namespace coop::arxan {

struct Status {
    bool success = false;           // dearxan reports success (Arxan neutered, or none found)
    bool detected = false;          // Arxan was found in the executable
    bool at_entry_point = false;    // the callback blocked the entry point (else: a thread of dearxan's; also false
                                    // from a dearxan that does not report it). False keeps the co-op off.
    int status = 0;                 // DearxanStatus: 1 success, 2 error, 3 panic
    std::string error;              // dearxan's message for an error or a panic
};

// Starts dearxan (DllMain). `done` runs once, on whatever thread dearxan calls back on, with the outcome.
void neuter(void (*done)(const Status& status));
// True once the callback reported success with Arxan found.
bool neutered();
// One line for the log.
std::string describe(const Status& status);

}  // namespace coop::arxan
