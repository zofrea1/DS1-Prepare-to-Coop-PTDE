// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Remastered only (no PTDE twin): the FromSoftware server cut-off. A game with Arxan neutered must never reach
// FromSoftware's servers, so with PrepareToCoop = true, before dearxan runs:
//   1. Steam: the game runs as Spacewar (app 480, SteamAppId/SteamGameId), as Prepare to Co-op does on PTDE.
//   2. The network: the process's name lookups (ws2_32: getaddrinfo, GetAddrInfoW, GetAddrInfoExA/W, gethostbyname)
//      refuse every FromSoftware host name (and the .invalid names below), each refusal logged.
//   3. The game's login: its login code is checked byte for byte (read only: Arxan is still on).
// After dearxan's callback, first of all:
//   4. The login blocked in the game's code: the function that gives the login request its server address
//      (0x7F67C0, called by the login request 0x7FE2C0) answers with an address that cannot resolve
//      (tcp://fromsoftware-login-blocked.invalid:10901), so the game's own failed-login path runs (it goes on
//      offline), and each attempt is logged.
// extension.cpp neuters Arxan only when 1-3 are in, and turns the co-op off when 4 is not.

#include <cstdint>

namespace coop::cutoff {

// DllMain, before dearxan. False when a part could not go in (why()).
bool install_before_neuter(uint32_t app_id);
// dearxan's callback, before any other hook. False when it could not go in (why()).
bool install_after_neuter();
// Why the last install failed.
const char* why();
// The attempts blocked so far: name lookups, and the game's logins.
int lookups_blocked();
int logins_blocked();

}  // namespace coop::cutoff
