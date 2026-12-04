// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The title screen logo while Prepare to Co-op is on: "PREPARE TO CO-OP EDITION" in place of "PREPARE TO DIE
// EDITION". The game's logo texture is swapped as the game creates it, and the title movie that leads into it
// as the game opens it (see title.cpp). `coop` is the PrepareToCoop setting; with it off the game keeps its own
// logo and movie.
bool title_install(bool coop);
// 2.9.0 (coop.cpp, app_off): Prepare to Co-op turned itself off for this run once Steam was ready (Steam answers as
// another app than the one it asked for). The logo and the title movie the game makes or opens from here on are its
// own; Steam is ready before the game makes its logo.
void title_set_off();
// How many times the game has opened its title movie (the title screen begins: at start, after Quit Game, and after
// any other return to the title), and whether that is watched at all (the movie hook is in).
unsigned title_entries();
bool title_watched();
