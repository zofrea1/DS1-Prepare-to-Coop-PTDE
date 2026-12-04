// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Remastered's title.h (PTDE: src/title.h). While Prepare to Co-op is on, the title screen's logo reads "PREPARE TO
// CO-OP EDITION" in place of "REMASTERED", and the game's menu textures get the co-op's art (the Death Knell's and the
// Vigil Soapstone's icons, the death text's "YOUR TEAM DIED"): src/dsr/title.cpp lays pre-encoded BC3 blocks over them
// as the game creates them (ID3D11Device::CreateTexture2D; the one Direct3D 11 texture path, D23/D29/D68).

// dearxan's callback (coop_install_early), before the game creates its device; only while the co-op is on, so the
// plain FPS Unlock is unchanged: hooks the game's D3D11CreateDevice and BinkOpen imports.
void title_install_early();
// The start-up thread (DsrExtension::start): reports what title_install_early put in. `coop` is the co-op being on.
bool title_install(bool coop);
// 2.9.0 (coop.cpp, app_off): Prepare to Co-op turned itself off for this run once Steam was ready (Steam answers as
// another app than the one it asked for). The logo and the title movie the game makes or opens from here on are its
// own; Steam is ready before the game makes its logo.
void title_set_off();
// How many times the game has opened its title movie (the title screen begins: at start, after Quit Game, and after
// any other return to the title), and whether that is watched at all (the movie hook is in).
unsigned title_entries();
bool title_watched();
// D68. Render thread (the overlay's present, i.e. DsrExtension::present). Puts "YOUR TEAM DIED" (team true) or the
// game's "YOU DIED" (false) into the death text's band of the menu atlas (Menu14). Returns 1 when the band shows it,
// 0 while the atlas has not been created yet (ask again next frame), -1 when it cannot be changed (title.cpp has
// logged why; the game's text stays).
int title_death_band(bool team);
