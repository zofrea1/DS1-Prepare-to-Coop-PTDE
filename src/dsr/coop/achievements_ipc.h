// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
// What the game's DLL (achievements.cpp) and its Steam achievements helper (PTC-Achievements.exe,
// src/helper/ptc_achievements.cpp) share. Remastered's copy: the helper's x64 build (build_dsr.bat, PTC_REMASTERED)
// includes this one in place of src/coop/achievements_ipc.h, so the names below are the ones the helper's source uses.
//
// The helper runs as DARK SOULS: REMASTERED (SteamAppId 570940; PTDE: Dark Souls, 211420) while the game runs as
// Spacewar. The DLL starts it with the game's process id as its only argument and its standard input and output as
// two pipes (unchanged from PTDE):
//   to the helper, one line each:  "set N" (unlock achievement N, 1..40), "store" (StoreStats)
//   from the helper:               "ready MASK" / "state MASK" (hex, bit N = achievement N unlocked), "log TEXT",
//                                  "fail TEXT"
// It ends when its input closes or the game's process does.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace coop::achievements {

// The game's own Steam app (Remastered: 570940; PTDE 211420). The name is PTDE's, as the helper's source shares it.
constexpr uint32_t kDarkSouls = 570940;
constexpr int kCount = 41;  // achievement 00 (every other one) .. 40
// ISteamUserStats011 slots (STEAMUSERSTATS_INTERFACE_VERSION011, as the game asks for it): the same places as PTDE's.
// Remastered's game also asks GetNumAchievements and GetAchievementName to build its list (0x183060).
constexpr int kRequestCurrentStats = 0;
constexpr int kGetAchievement = 6;
constexpr int kSetAchievement = 7;
constexpr int kStoreStats = 10;
constexpr int kGetNumAchievements = 14;
constexpr int kGetAchievementName = 15;
// x64: one calling convention, `this` first (PTDE __thiscall).
using GetFn = bool (*)(void*, const char*, bool*);
using SetFn = bool (*)(void*, const char*);
using StoreFn = bool (*)(void*);
using RequestFn = bool (*)(void*);
using NumFn = uint32_t (*)(void*);
using NameFn = const char* (*)(void*, uint32_t);
// The helper's file, next to the game's dinput8.dll.
constexpr const wchar_t* kHelperExe = L"PTC-Achievements.exe";

// Remastered only (PTDE's helper writes these as literals).
constexpr const wchar_t* kAppIdText = L"570940";
constexpr const wchar_t* kSteamApiDll = L"steam_api64.dll";
constexpr const char* kGameName = "DARK SOULS: REMASTERED";
constexpr const char* kUserStatsVersion = "STEAMUSERSTATS_INTERFACE_VERSION011";  // as the game asks for it
constexpr const char* kUtilsVersion = "SteamUtils009";                           // as the game asks for it
// The API name of achievement n (PTDE "ACH_%02d"), as the game's table builds them (0x1824B0).
constexpr size_t kNameSize = 40;
inline void achievement_name(char* out, size_t size, int n) {
    std::snprintf(out, size, "ACHIEVEMENT_FRPG_ACHIEVEMENTS_%02d", n);
}

}  // namespace coop::achievements
