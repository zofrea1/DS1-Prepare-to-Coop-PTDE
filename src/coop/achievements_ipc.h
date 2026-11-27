// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
// What the game's DLL (achievements.cpp) and its Steam achievements helper (PTC-Achievements.exe,
// src/helper/ptc_achievements.cpp) share.
//
// The helper runs as Dark Souls (SteamAppId 211420) while the game runs as Spacewar. The DLL starts it with the
// game's process id as its only argument and its standard input and output as two pipes:
//   to the helper, one line each:  "set N" (unlock ACH_N, 1..40), "store" (StoreStats)
//   from the helper:               "ready MASK" / "state MASK" (hex, bit N = ACH_N unlocked), "log TEXT", "fail TEXT"
// It ends when its input closes or the game's process does.
#pragma once

#include <cstdint>

namespace coop::achievements {

constexpr uint32_t kDarkSouls = 211420;
constexpr int kCount = 41;  // ACH_00 (every other one) .. ACH_40
// ISteamUserStats011 slots (PTDE's steam_api).
constexpr int kRequestCurrentStats = 0;
constexpr int kGetAchievement = 6;
constexpr int kSetAchievement = 7;
constexpr int kStoreStats = 10;
using GetFn = bool(__thiscall*)(void*, const char*, bool*);
using SetFn = bool(__thiscall*)(void*, const char*);
using StoreFn = bool(__thiscall*)(void*);
// The helper's file, next to the game's xinput1_3.dll.
constexpr const wchar_t* kHelperExe = L"PTC-Achievements.exe";

}  // namespace coop::achievements
