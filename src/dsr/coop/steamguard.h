// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

#include <cstdint>

// SteamPauseGuard for Remastered: the PTDE FPS Unlock's steamguard.h/.cpp (fps-unlock src/ptde), moved to the co-op
// because the Remastered FPS Unlock has none (D52: it goes to agent "sess"). Same API and same rules; the comments
// below are PTDE's, with the Remastered differences marked.
//
// Steam's Windows client checks Wi-Fi about every 5 s on the thread that answers games (WlanOpenHandle, an RPC to the
// WLAN AutoConfig service: 15 ms on a PC with an Intel AX200). Every Steam call a game makes meanwhile waits for it.
// The game calls Steam every frame (SteamAPI_RunCallbacks; on PTDE also its matchmaking task's
// AddRequestLobbyListDistanceFilter, which Remastered has no node search for) and Prepare to Co-op reads its packets
// every frame, so at 200+ FPS a frame waits every 5 s.
//
// A canary thread asks Steam the time every 10 ms, and the game's every-frame Steam calls go ahead only in the 1.5 ms
// after a quick answer (5 ms for a call that has waited 50 ms); only when Steam gave no quick answer for 500 ms do they
// go whenever no canary question is stuck. The gate is in force only while Steam has paused (a canary answer over
// 4 ms) in the last minute. Prepare to Co-op sends and reads its packets on a thread of its own.
//
// Remastered: only Prepare to Co-op starts it (steam.cpp, once Steam is ready); `hook_game_imports` must be false (the
// co-op hooks the game's steam_api64.dll imports itself and asks the functions below). The INI key is PTDE's FPS
// Unlock key SteamPauseGuard; the Remastered FPS Unlock does not read it yet, so the co-op starts the guard on (PTDE's
// default).
void steamguard_start(bool enabled, bool hook_game_imports);

// For a Steam call made every frame: true when it may go ahead now (and then *last is set to now). With the guard
// off it always may.
bool steamguard_frame_call(int64_t* last);
// True while a canary question is stuck: Steam is in a pause. For occasional calls that can use an older answer.
bool steamguard_paused();
// A Steam call made elsewhere and how long it took (any thread); slow ones are counted for the log.
void steamguard_note(double ms, int64_t end_qpc);

// The matchmaking interface's vtable copy (ISteamMatchmaking009, 38 slots, already in place on Steam's object): its
// AddRequestLobbyListDistanceFilter (slot 9) is replaced with one that only keeps the value.
void steamguard_take_distance_filter(void** vtable_copy);
// Just before RequestLobbyList on that object: hands Steam the distance filter kept since the last search.
void steamguard_before_lobby_request(void* matchmaking);

// The networking interface (ISteamNetworking005, Steam's own object; the game and Prepare to Co-op share it). Its
// vtable is swapped for a copy in which SendP2PPacket, AcceptP2PSessionWithUser, CloseP2PSessionWithUser and
// CloseP2PChannelWithUser go to a queue that a sender thread works through in order, and report success at once (the
// data is copied). Reading stays as it is. (Remastered: the game's session frames go through Prepare to Co-op's
// channel (D1), so the queue mostly carries the game's accepts and closes.)
void steamguard_wrap_networking(void* networking);
// An original method of the networking interface (slot 0 SendP2PPacket, 3 Accept, 4 CloseSession, 5 CloseChannel),
// for callers already on a thread of their own; nullptr until steamguard_wrap_networking.
void* steamguard_networking_original(int slot);

// The game is shutting the Steam API down (steam.cpp's hk_steam_shutdown): the canary and the networking queue's
// sender end, each waited for up to WAIT_MS. True when both have ended (or never ran). Queued calls are not sent.
bool steamguard_stop(unsigned long wait_ms);
