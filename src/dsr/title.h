// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Remastered: copied from src/title.h for the title port (still to do; src/dsr/stubs/title.cpp until then).
// The title screen logo while Prepare to Co-op is on: "PREPARE TO CO-OP EDITION" in place of "PREPARE TO DIE
// EDITION". The game's logo texture is swapped as the game creates it, and the title movie that leads into it
// as the game opens it (see title.cpp). `coop` is the PrepareToCoop setting; with it off the game keeps its own
// logo and movie.
bool title_install(bool coop);
// How many times the game has opened its title movie (the title screen begins: at start, after Quit Game, and after
// any other return to the title), and whether that is watched at all (the movie hook is in).
unsigned title_entries();
bool title_watched();
