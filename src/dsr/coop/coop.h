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

#include <cstdint>

#include "config.h"

// Remastered: dearxan's callback at the game's entry point, once Arxan is neutered and the FromSoftware server cut-off
// is complete (src/dsr/extension.cpp); never called with PrepareToCoop off. Steam app id and the per-frame hook (must
// run before the game initialises Steam). PTDE: DllMain.
void coop_install_early(const CoopConfig& config);
// Worker thread (the FPS Unlock's start-up thread), before the FPS Unlock's patches: game hooks.
void coop_install(const CoopConfig& config);
// True while seamless co-op is switched on (settings), for other modules.
bool coop_enabled();
// Diagnostics (RemoteControl `fakeappid N`): the Steam app check (coop.cpp, app_off) sees app N in place of the one
// Steam reports, once, on the next tick. A co-op turned off stays off for the run.
void coop_fake_app_id(uint32_t app);
// True once the co-op turned itself off for this run: Steam answers as another app than the one it asked for.
bool coop_off_for_run();

// Remastered (D33): what the game must not see of the controller and the keyboard while a co-op view of its own is
// open (knell's): `fn` is asked on every one of the game's input reads, from whatever thread reads, and returns the
// buttons and keys to hide or nullptr for none; it must be quick and must not block. The co-op reads the real state
// itself. DsrInputMask: fps-unlock/src/dsr/extension.h. nullptr: nothing hidden.
struct DsrInputMask;
void coop_set_input_mask(const DsrInputMask* (*fn)());
