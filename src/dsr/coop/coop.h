// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Prepare to Co-op Edition: co-op for Dark Souls: Prepare to Die Edition ([PrepareToCoop] in
// PTDE-Coop-FPS-Unlock.ini). Remastered: the twin of src/coop/coop.h ([PrepareToCoop] in DSR-Coop-FPS-Unlock.ini).
//
// A reimplementation for PTDE of the ideas of Yui's Dark Souls Remastered Seamless Co-op (ds1sc),
// written from reverse engineering notes; no code of that mod is used. Play the whole game together:
//
//  * Players with the same password find each other through an invisible Steam lobby (under Spacewar,
//    app 480, because PTDE's own lobbies are switched off) and a private peer-to-peer channel.
//  * Joining uses the game's own session and summon path (the host's session invitation), but the guest
//    keeps their own body (human or hollow), can pick up items, rest, level up and talk to NPCs, and
//    stays in the host's world through deaths, boss kills, area changes and the host's warps.
//  * Progress made in the host's world (event flags) is also written to the guest's own world.
//  * Optional invasions, per-player enemy scaling, overhead player info, a separate save file.
//
// See docs/PREPARE-TO-COOP.md for the design and the game functions involved.

#include "config.h"

#include <string>

// Remastered: dearxan's callback at the game's entry point, once Arxan is neutered and the FromSoftware server cut-off
// is complete (src/dsr/extension.cpp); never called with PrepareToCoop off. Steam app id and the per-frame hook (must
// run before the game initialises Steam). PTDE: DllMain.
void coop_install_early(const CoopConfig& config);
// Worker thread (the FPS Unlock's start-up thread), before the FPS Unlock's patches: game hooks. Remastered: returns
// why the co-op could not be installed after coop_install_early had run (the shell then turns it off and shows its
// refusal box, src/dsr/extension.cpp), or an empty string (installed, or config.enabled false). PTDE's returns nothing.
std::string coop_install(const CoopConfig& config);
// True while seamless co-op is switched on (settings), for other modules.
bool coop_enabled();
// Diagnostics (RemoteControl `fakeemu 1|0`): the Steam check (coop.cpp, steam_check) runs again on the next tick and
// sees no official Steam client (true, as under a Steam emulator) or what is there (false).
void coop_fake_emu(bool on);

// Remastered (D33): what the game must not see of the controller and the keyboard while a co-op view of its own is
// open (knell's): `fn` is asked on every one of the game's input reads, from whatever thread reads, and returns the
// buttons and keys to hide or nullptr for none; it must be quick and must not block. The co-op reads the real state
// itself. DsrInputMask: fps-unlock/src/dsr/extension.h. nullptr: nothing hidden.
struct DsrInputMask;
void coop_set_input_mask(const DsrInputMask* (*fn)());
